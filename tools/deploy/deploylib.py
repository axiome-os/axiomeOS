"""Shared library for the axiomeOS deployment utilities.

Implements the `.aximage` format (see docs/deployment.md section 2),
GPT partition table handling, and the helpers used by `aximage`,
`axdeploy`, and `axupdate`.
"""

import hashlib
import json
import os
import posixpath
import stat as statmod
import struct
import subprocess
import tarfile
from io import BytesIO
import uuid
import zlib

SECTOR = 512

# Values required by docs/deployment.md section 2.3.
DISTRIBUTION = "axiomeOS"
IMAGE_FORMAT_VERSION = 1
SUPPORTED_ARCHITECTURE = "x86_64"
BOOT_MODE_UEFI = "uefi"
FILESYSTEM_AXFS2 = "axfs2"

MANIFEST_NAME = "manifest.json"
VERSION_NAME = "metadata/version"
CHECKSUMS_NAME = "metadata/checksums"

REQUIRED_MANIFEST_FIELDS = (
    "format_version",
    "distribution",
    "release",
    "architecture",
    "boot_mode",
    "filesystem",
    "minimum_deploy_version",
    "components",
)

# Top-level entries every image must provide.
REQUIRED_TOP_DIRS = ("boot", "system", "metadata")

# GPT partition type GUIDs.
GUID_EFI_SYSTEM = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
GUID_AXFS2_SYSTEM = "7C3A9F1B-2D4E-4F5A-9B6C-8D7E6F5A4B3C"

# Default layout used by axdeploy (matches tools/mkpart.py and the Makefile).
ESP_FIRST_LBA = 2048
ESP_SECTORS = 129024
SYSTEM_FIRST_LBA = 131072
SYSTEM_MIN_SECTORS = 393216

# Number of GPT entries / bytes per entry.
GPT_ENTRIES = 128
GPT_ENTRY_SIZE = 128
GPT_ENTRIES_SECTORS = (GPT_ENTRIES * GPT_ENTRY_SIZE + SECTOR - 1) // SECTOR


class DeployError(Exception):
    """Base class for deployment utility errors."""


class ImageError(DeployError):
    """Raised when an image is malformed or fails verification."""


class TargetError(DeployError):
    """Raised when a target device or partition layout is invalid."""


# ---------------------------------------------------------------------------
# hashing and version helpers
# ---------------------------------------------------------------------------

def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            block = f.read(65536)
            if not block:
                break
            h.update(block)
    return h.hexdigest()


def version_key(version):
    """Turn a dotted version string into a comparable tuple of ints."""
    parts = []
    for piece in str(version).split("."):
        try:
            parts.append(int(piece))
        except ValueError:
            digits = "".join(ch for ch in piece if ch.isdigit())
            parts.append(int(digits) if digits else 0)
    return tuple(parts)


def version_at_least(version, minimum):
    return version_key(version) >= version_key(minimum)


# ---------------------------------------------------------------------------
# manifest handling
# ---------------------------------------------------------------------------

def parse_manifest(data):
    try:
        manifest = json.loads(data.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise ImageError("manifest.json is not valid JSON: %s" % exc)
    return manifest


def validate_manifest(manifest, where="manifest"):
    if not isinstance(manifest, dict):
        raise ImageError("%s: manifest must be a JSON object" % where)
    for field in REQUIRED_MANIFEST_FIELDS:
        if field not in manifest:
            raise ImageError("%s: missing required field %r" % (where, field))
    if manifest["format_version"] != IMAGE_FORMAT_VERSION:
        raise ImageError("%s: unsupported format_version %r"
                         % (where, manifest["format_version"]))
    if manifest["distribution"] != DISTRIBUTION:
        raise ImageError("%s: unsupported distribution %r"
                         % (where, manifest["distribution"]))
    if manifest["architecture"] != SUPPORTED_ARCHITECTURE:
        raise ImageError("%s: unsupported architecture %r"
                         % (where, manifest["architecture"]))
    if manifest["boot_mode"] != BOOT_MODE_UEFI:
        raise ImageError("%s: unsupported boot_mode %r"
                         % (where, manifest["boot_mode"]))
    if manifest["filesystem"] != FILESYSTEM_AXFS2:
        raise ImageError("%s: unsupported filesystem %r"
                         % (where, manifest["filesystem"]))
    for field in ("release", "minimum_deploy_version"):
        if not isinstance(manifest[field], str) or not manifest[field]:
            raise ImageError("%s: field %r must be a non-empty string"
                             % (where, field))
    if not version_at_least(manifest["release"],
                            manifest["minimum_deploy_version"]):
        raise ImageError("%s: release %s is older than minimum_deploy_version %s"
                         % (where, manifest["release"],
                            manifest["minimum_deploy_version"]))
    if (not isinstance(manifest["components"], list)
            or not manifest["components"]
            or not all(isinstance(c, str) and c for c in manifest["components"])):
        raise ImageError("%s: components must be a non-empty list of strings"
                         % where)
    if "checksums" in manifest:
        checksums = manifest["checksums"]
        if not isinstance(checksums, dict):
            raise ImageError("%s: checksums must be an object" % where)


def check_version_file(root, release, where="image"):
    path = os.path.join(root, VERSION_NAME)
    if not os.path.isfile(path):
        raise ImageError("%s: missing %s" % (where, VERSION_NAME))
    with open(path, "r", encoding="utf-8") as f:
        content = f.read().strip()
    if content != release:
        raise ImageError("%s: version file %r does not match manifest release %r"
                         % (where, content, release))


# ---------------------------------------------------------------------------
# tree scanning and safe archive names
# ---------------------------------------------------------------------------

def is_safe_member_name(name):
    """Return True if `name` is a safe, relative POSIX archive path."""
    if not name or name.startswith("/") or "\\" in name:
        return False
    parts = name.split("/")
    if any(part in ("", "..") for part in parts):
        return False
    return True


def scan_tree(root):
    """Walk `root` and return (dirs, files) as sorted POSIX relative paths.

    Directories include the root itself as "".
    """
    dirs = [""]
    files = []
    for dirpath, dirnames, filenames in os.walk(root):
        rel = os.path.relpath(dirpath, root)
        for d in sorted(dirnames):
            sub = d if rel == "." else posixpath.join(rel, d)
            dirs.append(sub.replace(os.sep, "/"))
        for f in sorted(filenames):
            sub = f if rel == "." else posixpath.join(rel, f)
            files.append(sub.replace(os.sep, "/"))
    return sorted(set(dirs)), sorted(files)


def check_image_layout(root, where="image"):
    """Validate the on-disk image layout (root dir)."""
    for top in REQUIRED_TOP_DIRS:
        if not os.path.isdir(os.path.join(root, top)):
            raise ImageError("%s: missing top-level directory %r" % (where, top))
    if not os.path.isfile(os.path.join(root, MANIFEST_NAME)):
        raise ImageError("%s: missing %s" % (where, MANIFEST_NAME))
    if not os.path.isfile(os.path.join(root, VERSION_NAME)):
        raise ImageError("%s: missing %s" % (where, VERSION_NAME))


# ---------------------------------------------------------------------------
# .aximage build and verify
# ---------------------------------------------------------------------------

def build_image(root, output):
    """Build a `.aximage` tar from the staging directory `root`."""
    if not os.path.isdir(root):
        raise ImageError("image root %r is not a directory" % root)
    check_image_layout(root, "image root")
    with open(os.path.join(root, MANIFEST_NAME), "rb") as f:
        manifest = parse_manifest(f.read())
    validate_manifest(manifest, "manifest")
    check_version_file(root, manifest["release"])

    dirs, files = scan_tree(root)
    # Checksum every file except the manifest and the derived checksums
    # file (they are synthesized below).
    checksums = {}
    for rel in files:
        if rel in (MANIFEST_NAME, CHECKSUMS_NAME):
            continue
        checksums[rel] = sha256_file(os.path.join(root, rel))

    manifest = dict(manifest)
    manifest["checksums"] = checksums
    manifest_data = json.dumps(manifest, indent=2, sort_keys=True) + "\n"

    # `metadata/checksums` mirrors the manifest checksums (docs/deployment.md
    # section 2.2 lists it as part of the image structure).
    checksum_data = "".join(
        "%s  %s\n" % (checksums[rel], rel) for rel in sorted(checksums))

    with tarfile.open(output, "w") as tar:
        for rel in dirs:
            if rel:
                _add_dir(tar, rel)
        _add_file(tar, MANIFEST_NAME, manifest_data.encode("utf-8"))
        _add_file(tar, CHECKSUMS_NAME, checksum_data.encode("utf-8"))
        for rel in files:
            if rel in (MANIFEST_NAME, CHECKSUMS_NAME):
                continue
            with open(os.path.join(root, rel), "rb") as f:
                _add_file(tar, rel, f.read())
    return output


def _add_dir(tar, name):
    info = tarfile.TarInfo(name)
    info.type = tarfile.DIRTYPE
    info.mode = 0o755
    tar.addfile(info)


def _add_file(tar, name, data):
    info = tarfile.TarInfo(name)
    info.size = len(data)
    info.mode = 0o644
    tar.addfile(info, BytesIO(data))


def _tar_members(image_path):
    """Return the list of (name, is_dir) for the tar members."""
    members = []
    with tarfile.open(image_path, "r:") as tar:
        for member in tar.getmembers():
            name = member.name.rstrip("/")
            if not is_safe_member_name(name):
                raise ImageError("unsafe archive member %r" % member.name)
            members.append((name, member.isdir()))
    return members


def verify_image(image_path):
    """Verify a `.aximage` and return its manifest."""
    if not os.path.isfile(image_path):
        raise ImageError("image %r does not exist" % image_path)
    try:
        members = _tar_members(image_path)
    except tarfile.TarError as exc:
        raise ImageError("cannot read image %s: %s" % (image_path, exc))

    names = set(name for name, _ in members)
    for required in (MANIFEST_NAME, VERSION_NAME, CHECKSUMS_NAME):
        if required not in names:
            raise ImageError("image is missing %s" % required)
    for top in REQUIRED_TOP_DIRS:
        if top not in names:
            raise ImageError("image is missing top-level directory %r" % top)

    with tarfile.open(image_path, "r:") as tar:
        manifest_data = tar.extractfile(MANIFEST_NAME).read()
        version_data = tar.extractfile(VERSION_NAME).read()

    manifest = parse_manifest(manifest_data)
    validate_manifest(manifest, "manifest")
    version = version_data.decode("utf-8").strip()
    if version != manifest["release"]:
        raise ImageError("version file %r does not match release %r"
                         % (version, manifest["release"]))

    files = set(name for name, is_dir in members if not is_dir)
    expected = set(manifest.get("checksums", {}))
    allowed = {MANIFEST_NAME, CHECKSUMS_NAME}
    if files != expected | allowed:
        missing = sorted(expected - files)
        extra = sorted(files - expected - allowed)
        if missing:
            raise ImageError("checksums reference missing files: %s"
                             % ", ".join(missing))
        if extra:
            raise ImageError("image contains files without checksums: %s"
                             % ", ".join(extra))

    with tarfile.open(image_path, "r:") as tar:
        for rel, digest in sorted(manifest["checksums"].items()):
            data = tar.extractfile(rel).read()
            actual = sha256_bytes(data)
            if actual != digest:
                raise ImageError("checksum mismatch for %s: expected %s, got %s"
                                 % (rel, digest, actual))
        checksum_data = tar.extractfile(CHECKSUMS_NAME).read()
    lines = {}
    for line in checksum_data.decode("utf-8").splitlines():
        digest, _, rel = line.partition("  ")
        lines[rel] = digest
    if lines != manifest["checksums"]:
        raise ImageError("metadata/checksums does not match manifest checksums")
    return manifest


def extract_image(image_path, dest):
    """Safely extract a `.aximage` into `dest`."""
    if not os.path.isdir(dest):
        raise ImageError("extraction destination %r is not a directory" % dest)
    with tarfile.open(image_path, "r:") as tar:
        for member in tar.getmembers():
            if not is_safe_member_name(member.name.rstrip("/")):
                raise ImageError("unsafe archive member %r" % member.name)
        try:
            tar.extractall(dest, filter="data")
        except TypeError:  # Python < 3.12 has no filter= argument
            tar.extractall(dest)


# ---------------------------------------------------------------------------
# GPT partition tables
# ---------------------------------------------------------------------------

def _guid_bytes(guid):
    return uuid.UUID(guid).bytes_le


def _guid_from_bytes(data):
    return str(uuid.UUID(bytes_le=data))


def read_gpt(path):
    """Read the GPT partition table from `path` (image file or block device)."""
    with open(path, "rb") as f:
        f.seek(SECTOR)
        header = f.read(SECTOR)
    if header[:8] != b"EFI PART":
        raise TargetError("no GPT found on %s" % path)
    (sig, rev, hsize, hcrc, reserved, current, backup,
     first_usable, last_usable, disk_guid, entries_lba,
     num_entries, entry_size, entries_crc) = struct.unpack(
        "<8sIIIIQQQQ16sQIII", header[:92])
    partitions = []
    with open(path, "rb") as f:
        f.seek(entries_lba * SECTOR)
        raw = f.read(num_entries * entry_size)
    for i in range(num_entries):
        entry = raw[i * entry_size:(i + 1) * entry_size]
        if entry[:16] == b"\0" * 16:
            continue
        ptype = _guid_from_bytes(entry[:16])
        first, last = struct.unpack_from("<QQ", entry, 32)
        name = entry[56:128].decode("utf-16-le").rstrip("\0")
        partitions.append({
            "index": i,
            "type": ptype,
            "first_lba": first,
            "last_lba": last,
            "name": name,
        })
    return {
        "disk_guid": _guid_from_bytes(disk_guid),
        "current_lba": current,
        "backup_lba": backup,
        "partitions": partitions,
    }


def plan_partitions(total_sectors):
    """Plan the default axdeploy GPT layout for `total_sectors` sectors."""
    entries_backup_lba = total_sectors - 1 - GPT_ENTRIES_SECTORS
    if entries_backup_lba < SYSTEM_FIRST_LBA + SYSTEM_MIN_SECTORS:
        raise TargetError(
            "insufficient target storage: need at least %d sectors"
            % (SYSTEM_FIRST_LBA + SYSTEM_MIN_SECTORS + GPT_ENTRIES_SECTORS + 1))
    last_usable = entries_backup_lba - 1
    esp_last = min(ESP_FIRST_LBA + ESP_SECTORS - 1, last_usable)
    if esp_last < ESP_FIRST_LBA:
        raise TargetError("insufficient target storage for the ESP")
    sys_last = last_usable
    if sys_last - SYSTEM_FIRST_LBA + 1 < SYSTEM_MIN_SECTORS:
        raise TargetError(
            "insufficient target storage for the system partition "
            "(need at least %d sectors)" % SYSTEM_MIN_SECTORS)
    esp = {
        "type": GUID_EFI_SYSTEM,
        "name": "EFI System Partition",
        "first_lba": ESP_FIRST_LBA,
        "last_lba": esp_last,
    }
    system = {
        "type": GUID_AXFS2_SYSTEM,
        "name": "axiomeOS system",
        "first_lba": SYSTEM_FIRST_LBA,
        "last_lba": sys_last,
    }
    return [esp, system]


def _partition_entry(index, part):
    entry = bytearray(GPT_ENTRY_SIZE)
    entry[0:16] = _guid_bytes(part["type"])
    entry[16:32] = _guid_bytes(str(uuid.uuid4()))
    struct.pack_into("<QQ", entry, 32, part["first_lba"], part["last_lba"])
    struct.pack_into("<Q", entry, 48, 0)
    name = part.get("name", "Partition %d" % index)
    raw = name.encode("utf-16-le") + b"\0\0"
    entry[56:56 + len(raw)] = raw[:72]
    return bytes(entry)


def write_gpt(path, partitions, total_sectors):
    """Write a GPT with the given partitions into the file at `path`."""
    blob = bytearray(total_sectors * SECTOR)
    # Protective MBR.
    mbr = bytearray(SECTOR)
    mbr[510] = 0x55
    mbr[511] = 0xAA
    struct.pack_into("<BBBBBBBB", mbr, 446,
                     0x00, 0x00, 0x00, 0x00,
                     0xEE, 0xFF, 0xFF, 0xFF)
    struct.pack_into("<II", mbr, 446 + 8, 1, max(total_sectors - 1, 1))
    blob[0:SECTOR] = mbr

    entries = bytearray(GPT_ENTRIES * GPT_ENTRY_SIZE)
    for i, part in enumerate(partitions):
        entries[i * GPT_ENTRY_SIZE:(i + 1) * GPT_ENTRY_SIZE] = \
            _partition_entry(i, part)
    entries_crc = zlib.crc32(bytes(entries)) & 0xFFFFFFFF

    entries_lba = 2
    backup_entries_lba = total_sectors - GPT_ENTRIES_SECTORS
    header = bytearray(SECTOR)
    struct.pack_into("<8s", header, 0, b"EFI PART")
    struct.pack_into("<I", header, 8, 0x00010000)
    struct.pack_into("<I", header, 12, 92)
    struct.pack_into("<I", header, 16, 0)  # crc, computed later
    struct.pack_into("<I", header, 20, 0)
    struct.pack_into("<Q", header, 24, 1)          # current LBA
    struct.pack_into("<Q", header, 32, total_sectors - 1)  # backup LBA
    struct.pack_into("<Q", header, 40, 34)        # first usable
    struct.pack_into("<Q", header, 48, backup_entries_lba - 1)
    header[56:72] = _guid_bytes(str(uuid.uuid4()))
    struct.pack_into("<Q", header, 72, entries_lba)
    struct.pack_into("<I", header, 80, GPT_ENTRIES)
    struct.pack_into("<I", header, 84, GPT_ENTRY_SIZE)
    struct.pack_into("<I", header, 88, entries_crc)
    header_crc = zlib.crc32(bytes(header[:92])) & 0xFFFFFFFF
    struct.pack_into("<I", header, 16, header_crc)

    blob[SECTOR:2 * SECTOR] = header
    blob[entries_lba * SECTOR:(entries_lba + GPT_ENTRIES_SECTORS) * SECTOR] = entries

    with open(path, "r+b" if os.path.exists(path) else "w+b") as f:
        f.write(blob[:total_sectors * SECTOR])
        f.truncate(total_sectors * SECTOR)


# ---------------------------------------------------------------------------
# target resolution
# ---------------------------------------------------------------------------

def _device_size(path):
    """Return the sector count of a block device."""
    try:
        out = subprocess.run(
            ["blockdev", "--getsize64", path],
            capture_output=True, text=True, check=True)
        return int(out.stdout.strip()) // SECTOR
    except (OSError, ValueError, subprocess.CalledProcessError):
        pass
    raise TargetError(
        "cannot determine the size of block device %s; use an image file "
        "as the target" % path)


def resolve_target(target):
    """Resolve `target` to (path, total_sectors).

    `target` may be a block device or a path to a (possibly new) disk
    image file.
    """
    if os.path.isdir(target):
        raise TargetError("target %s is a directory" % target)
    if not os.path.exists(target):
        # Create a new disk image with the default capacity.
        total_sectors = 524400  # 255 MiB + GPT backup entries
        with open(target, "wb") as f:
            f.truncate(total_sectors * SECTOR)
        return target, total_sectors
    if not (os.path.isfile(target) or statmod.S_ISBLK(os.stat(target).st_mode)):
        raise TargetError("target %s is not a block device or a file" % target)
    st = os.stat(target)
    if statmod.S_ISBLK(st.st_mode):
        total = _device_size(target)
    else:
        total = st.st_size // SECTOR
        if total == 0:
            raise TargetError("target file %s is empty" % target)
    if total <= 0:
        raise TargetError("target %s has no capacity" % target)
    return target, total
