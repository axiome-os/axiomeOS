"""Host-side tests for the axdeploy install command."""

import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import deploylib
import axdeploy

MKFS_AXFS2 = os.path.join(ROOT, "build", "kernel", "mkfs_axfs2")


def _have(cmd):
    return shutil.which(cmd) is not None


def make_staging(base, release, files):
    """Create a staging tree with the given {relpath: bytes} files."""
    import json
    root = tempfile.mkdtemp(dir=base)
    manifest = {
        "format_version": 1,
        "distribution": "axiomeOS",
        "release": release,
        "architecture": "x86_64",
        "boot_mode": "uefi",
        "filesystem": "axfs2",
        "minimum_deploy_version": release,
        "components": ["bootloader", "kernel", "system"],
    }
    with open(os.path.join(root, "manifest.json"), "w") as f:
        json.dump(manifest, f, indent=2)
    os.makedirs(os.path.join(root, "metadata"))
    with open(os.path.join(root, "metadata", "version"), "w") as f:
        f.write(release + "\n")
    for rel, data in files.items():
        path = os.path.join(root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if isinstance(data, str):
            data = data.encode()
        with open(path, "wb") as f:
            f.write(data)
    return root


def default_files(release):
    return {
        "boot/kernel.elf": b"kernel-" + release.encode(),
        "boot/axboot.efi": b"axboot-" + release.encode(),
        "system/bin/init": b"#!/bin/sh\n",
        "system/etc/conf": "key=%s\n" % release,
        "system/home/data": "user data\n",
    }


@unittest.skipUnless(
    all(_have(c) for c in ("mkfs.vfat", "mcopy", "mmd")) and os.path.exists(MKFS_AXFS2),
    "host tools for install not available")


class InstallTests(unittest.TestCase):
    def setUp(self):
        self.base = tempfile.mkdtemp(prefix="axinstall-")

    def tearDown(self):
        shutil.rmtree(self.base, ignore_errors=True)

    def test_install(self):
        image = os.path.join(self.base, "img.aximage")
        root = make_staging(self.base, "0.1.0", default_files("0.1.0"))
        deploylib.build_image(root, image)
        target = os.path.join(self.base, "disk.img")
        rc = axdeploy.main(["install", "--image", image, "--target", target,
                             "--yes", "--mkfs-axfs2", MKFS_AXFS2])
        self.assertEqual(rc, 0)
        gpt = deploylib.read_gpt(target)
        self.assertEqual(len(gpt["partitions"]), 2)
        self.assertEqual(gpt["partitions"][0]["type"].lower(),
                         deploylib.GUID_EFI_SYSTEM.lower())
        self.assertEqual(gpt["partitions"][1]["type"].lower(),
                         deploylib.GUID_AXFS2_SYSTEM.lower())
        # ESP partition holds kernel.elf at the root and axboot.efi under
        # axiomeOS/, plus the fallback bootloader under EFI/BOOT.
        esp = gpt["partitions"][0]
        with open(target, "rb") as f:
            f.seek(esp["first_lba"] * deploylib.SECTOR)
            part = f.read((esp["last_lba"] - esp["first_lba"] + 1)
                          * deploylib.SECTOR)
        esp_file = os.path.join(self.base, "esp.img")
        with open(esp_file, "wb") as f:
            f.write(part)
        out = subprocess.run(["mdir", "-i", esp_file, "::/"],
                             capture_output=True, text=True).stdout
        self.assertIn("kernel", out)
        out = subprocess.run(["mdir", "-i", esp_file, "::/axiomeOS"],
                              capture_output=True, text=True).stdout
        self.assertIn("axboot", out)
        out = subprocess.run(["mdir", "-i", esp_file, "::/EFI/BOOT"],
                              capture_output=True, text=True).stdout
        self.assertIn("BOOTX64", out)
        # System partition starts with the axfs2 superblock magic.
        with open(target, "rb") as f:
            f.seek(gpt["partitions"][1]["first_lba"] * deploylib.SECTOR)
            magic = f.read(8)
        self.assertEqual(magic[:5], b"AXFS2")
        # inspect command works on the target.
        rc = axdeploy.main(["inspect", target])
        self.assertEqual(rc, 0)


if __name__ == "__main__":
    unittest.main()
