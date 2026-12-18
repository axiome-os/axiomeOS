"""axdeploy - install axiomeOS system images onto storage targets.

Usage:
  axdeploy list-disks
  axdeploy inspect TARGET
  axdeploy verify IMAGE
  axdeploy install --image IMAGE --target TARGET [--yes] [--mkfs-axfs2 PATH]
"""

import argparse
import glob
import os
import shutil
import stat as statmod
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import deploylib

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))


def _run(cmd, **kwargs):
    return subprocess.run(cmd, capture_output=True, text=True, **kwargs)


def _check_run(cmd, what):
    run = _run(cmd)
    if run.returncode != 0:
        raise deploylib.DeployError(
            "%s failed: %s" % (what, (run.stderr or run.stdout).strip()))
    return run


def list_disks():
    """List candidate storage devices."""
    devs = set()
    for pattern in ("/dev/sd*", "/dev/nvme*", "/dev/mmc*", "/dev/loop*"):
        devs.update(glob.glob(pattern))
    result = []
    for dev in sorted(devs):
        try:
            st = os.stat(dev)
        except OSError:
            continue
        if statmod.S_ISBLK(st.st_mode):
            result.append(dev)
    return result


def cmd_list_disks(_args):
    for dev in list_disks():
        print(dev)
    return 0


def cmd_inspect(args):
    path, _total = deploylib.resolve_target(args.target)
    gpt = deploylib.read_gpt(path)
    print("target: %s" % path)
    print("disk GUID: %s" % gpt["disk_guid"])
    for part in gpt["partitions"]:
        print("partition %d: name=%r type=%s first_lba=%d last_lba=%d"
              % (part["index"], part["name"], part["type"],
                 part["first_lba"], part["last_lba"]))
    return 0


def cmd_verify(args):
    manifest = deploylib.verify_image(args.image)
    print("axdeploy: %s is a valid image (release %s)"
          % (args.image, manifest["release"]))
    return 0


# --- install helpers ------------------------------------------------------

def esp_dest(relname):
    """Map a file from the image `boot/` tree to its ESP path."""
    if relname == "BOOTX64.EFI":
        return "EFI/BOOT/BOOTX64.EFI"
    if relname == "axboot.efi":
        return "axiomeOS/axboot.efi"
    return relname


def default_mkfs_axfs2():
    """Locate the host-side axfs2 formatter built by the top-level Makefile."""
    candidate = os.path.join(REPO_ROOT, "build", "kernel", "mkfs_axfs2")
    return candidate


def axfs2_manifest_from_tree(system_dir, manifest_path):
    """Generate an mkfs_axfs2 root manifest from the extracted `system/` tree."""
    dirs, files = deploylib.scan_tree(system_dir)
    lines = []
    for d in dirs:
        if d:
            lines.append("%s 0755 0 0 d" % d)
    for rel in files:
        src = os.path.join(system_dir, rel)
        mode = 0o755 if os.access(src, os.X_OK) else 0o644
        mode_str = oct(mode)[2:]
        if os.path.getsize(src) > 0:
            lines.append("%s %s 0 0 f bin:%s" % (rel, mode_str, src))
        else:
            lines.append("%s %s 0 0 f content:" % (rel, mode_str))
    with open(manifest_path, "w") as f:
        f.write("\n".join(lines) + "\n")
    return manifest_path


def extract_partition(target, first_lba, sectors, tmpdir, tag):
    """Extract a partition to a temp file and return its path."""
    path = os.path.join(tmpdir, tag)
    size = sectors * deploylib.SECTOR
    with open(target, "rb") as src, open(path, "wb") as dst:
        src.seek(first_lba * deploylib.SECTOR)
        remaining = size
        while remaining > 0:
            block = src.read(min(1 << 20, remaining))
            if not block:
                break
            dst.write(block)
            remaining -= len(block)
    return path


def copy_partition(target, first_lba, sectors, src_path):
    """Write `src_path` back into the partition of `target`."""
    size = sectors * deploylib.SECTOR
    with open(src_path, "rb") as src, open(target, "r+b") as dst:
        dst.seek(first_lba * deploylib.SECTOR)
        remaining = size
        while remaining > 0:
            block = src.read(min(1 << 20, remaining))
            if not block:
                break
            dst.write(block)
            remaining -= len(block)
    end = first_lba * deploylib.SECTOR + size
    with open(target, "r+b") as dst:
        cur = dst.seek(0, os.SEEK_END)
        if cur < end:
            dst.truncate(end)


def find_repo_bootloader():
    """Find the UEFI fallback bootloader in the repo, if present."""
    for rel in ("build/bootloader/BOOTX64.EFI", "bootloader/BOOTX64.EFI"):
        candidate = os.path.join(REPO_ROOT, rel)
        if os.path.isfile(candidate):
            return candidate
    return None


def build_esp(target, staging, tmpdir):
    """Format the ESP partition as FAT32 and copy the boot files into it."""
    total = os.path.getsize(target) // deploylib.SECTOR
    esp = deploylib.plan_partitions(total)[0]
    part_sectors = esp["last_lba"] - esp["first_lba"] + 1
    part_path = extract_partition(target, esp["first_lba"], part_sectors,
                                  tmpdir, "esp-part.img")
    _check_run(["mkfs.vfat", "-F", "32", "-n", "BOOT", part_path],
               "mkfs.vfat")

    # Directories needed by the ESP contents.
    needed_dirs = set()
    boot_dir = os.path.join(staging, "boot")
    for rel in os.listdir(boot_dir):
        d = os.path.dirname(esp_dest(rel))
        while d:
            needed_dirs.add(d)
            d = os.path.dirname(d)
    # The fallback boot path is always installed.
    needed_dirs.add("EFI")
    needed_dirs.add("EFI/BOOT")
    for d in sorted(needed_dirs, key=lambda d: (d.count("/"), d)):
        _check_run(["mmd", "-i", part_path, "::" + d], "mmd")

    # Copy the image boot files into the FAT volume.
    for rel in sorted(os.listdir(boot_dir)):
        src = os.path.join(boot_dir, rel)
        if not os.path.isfile(src):
            continue
        dest = esp_dest(rel)
        _check_run(["mcopy", "-i", part_path, src, "::" + dest], "mcopy")

    # Also install the UEFI fallback bootloader if the tree provides it.
    repo_bootloader = find_repo_bootloader()
    if repo_bootloader:
        _check_run(["mcopy", "-i", part_path, repo_bootloader,
                     "::EFI/BOOT/BOOTX64.EFI"], "mcopy")

    copy_partition(target, esp["first_lba"], part_sectors, part_path)
    return part_path


def fat_read_file(part_path, fat_path):
    """Read a file from a FAT image via mtools; returns its bytes."""
    out = part_path + ".out"
    run = _run(["mcopy", "-i", part_path, fat_path, out])
    if run.returncode != 0:
        raise deploylib.DeployError(
            "mcopy failed for %s: %s" % (fat_path,
                                          (run.stderr or run.stdout).strip()))
    with open(out, "rb") as f:
        data = f.read()
    os.remove(out)
    return data


def verify_target(target, staging):
    """Check the installed target: GPT layout, ESP contents, axfs2 magic."""
    total = os.path.getsize(target) // deploylib.SECTOR
    gpt = deploylib.read_gpt(target)
    parts = gpt["partitions"]
    expected_types = [deploylib.GUID_EFI_SYSTEM.lower(),
                      deploylib.GUID_AXFS2_SYSTEM.lower()]
    actual_types = [p["type"].lower() for p in parts]
    if actual_types != expected_types:
        raise deploylib.DeployError(
            "unexpected partition layout: %s" % ", ".join(actual_types))

    # ESP: every image boot file must be present with identical content.
    esp = parts[0]
    verify_dir = tempfile.mkdtemp(prefix="axverify-")
    try:
        part_path = extract_partition(target, esp["first_lba"],
                                       esp["last_lba"] - esp["first_lba"] + 1,
                                       verify_dir, "esp.img")
        boot_dir = os.path.join(staging, "boot")
        for rel in sorted(os.listdir(boot_dir)):
            src = os.path.join(boot_dir, rel)
            if not os.path.isfile(src):
                continue
            dest = esp_dest(rel)
            data = fat_read_file(part_path, "::" + dest)
            with open(src, "rb") as f:
                if data != f.read():
                    raise deploylib.DeployError(
                        "ESP file %s does not match the image" % dest)

        # Fallback bootloader installed from the repo, if present.
        repo_bootloader = find_repo_bootloader()
        if repo_bootloader:
            data = fat_read_file(part_path, "::EFI/BOOT/BOOTX64.EFI")
            with open(repo_bootloader, "rb") as f:
                if data != f.read():
                    raise deploylib.DeployError(
                        "ESP file EFI/BOOT/BOOTX64.EFI does not match the "
                        "repo bootloader")
    finally:
        shutil.rmtree(verify_dir, ignore_errors=True)

    # System partition: the axfs2 superblock magic must be present.
    sys_part = parts[1]
    with open(target, "rb") as f:
        f.seek(sys_part["first_lba"] * deploylib.SECTOR)
        magic = f.read(8)
    if magic[:5] != b"AXFS2":
        raise deploylib.DeployError(
            "system partition does not contain an axfs2 volume")


def install_image(args):
    manifest = deploylib.verify_image(args.image)
    target, total_sectors = deploylib.resolve_target(args.target)
    partitions = deploylib.plan_partitions(total_sectors)
    if not args.yes:
        print("This will DESTROY ALL DATA on %s and create a new GPT "
              "with two partitions." % target)
        confirm = input("Are you sure? (type YES to continue): ")
        if confirm.strip() != "YES":
            print("Aborted.")
            return 1

    with tempfile.TemporaryDirectory(prefix="axdeploy-") as tmpdir:
        staging = os.path.join(tmpdir, "image")
        os.makedirs(staging)
        deploylib.extract_image(args.image, staging)

        # Partition the target.
        deploylib.write_gpt(target, partitions, total_sectors)

        # Filesystem creation and deployment: ESP (FAT32) + system (axfs2).
        build_esp(target, staging, tmpdir)

        system_dir = os.path.join(staging, "system")
        axf_manifest = axfs2_manifest_from_tree(
            system_dir, os.path.join(tmpdir, "root.manifest"))
        mkfs_axfs2 = args.mkfs_axfs2 or default_mkfs_axfs2()
        if not os.path.isfile(mkfs_axfs2):
            raise deploylib.DeployError(
                "mkfs_axfs2 not found at %s; build it with `make kernel`"
                % mkfs_axfs2)
        _check_run([mkfs_axfs2, target, str(partitions[1]["first_lba"]),
                    axf_manifest], "mkfs_axfs2")

        # Verify the resulting target.
        verify_target(target, staging)
        gpt = deploylib.read_gpt(target)
        print("axdeploy: installed %s onto %s"
              % (manifest["release"], target))
        for part in gpt["partitions"]:
            print("  partition %s (%s): LBA %d..%d"
                  % (part["name"], part["type"],
                     part["first_lba"], part["last_lba"]))
    return 0


def cmd_install(args):
    return install_image(args)


def main(argv=None):
    ap = argparse.ArgumentParser(prog="axdeploy")
    sub = ap.add_subparsers(dest="command", required=True)

    p = sub.add_parser("list-disks")
    p.set_defaults(func=cmd_list_disks)

    p = sub.add_parser("inspect")
    p.add_argument("target")
    p.set_defaults(func=cmd_inspect)

    p = sub.add_parser("verify")
    p.add_argument("image")
    p.set_defaults(func=cmd_verify)

    p = sub.add_parser("install")
    p.add_argument("--image", required=True)
    p.add_argument("--target", required=True)
    p.add_argument("--yes", action="store_true")
    p.add_argument("--mkfs-axfs2")
    p.set_defaults(func=cmd_install)

    args = ap.parse_args(argv)
    try:
        return args.func(args)
    except deploylib.DeployError as exc:
        print("axdeploy: error: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
