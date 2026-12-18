# Deployment utilities

Host-side tools implementing the deployment architecture described in
`docs/deployment.md`. They share one Python module, `deploylib.py`, and are
run directly:

```sh
python3 tools/deploy/aximage.py build --root STAGE --output out.aximage
python3 tools/deploy/aximage.py verify out.aximage
python3 tools/deploy/axdeploy.py list-disks
python3 tools/deploy/axdeploy.py inspect TARGET
python3 tools/deploy/axdeploy.py verify out.aximage
python3 tools/deploy/axdeploy.py install --image out.aximage --target /dev/nvme0n1 --yes
python3 tools/deploy/axupdate.py verify out.aximage
python3 tools/deploy/axupdate.py check out.aximage
python3 tools/deploy/axupdate.py apply OLD.aximage NEW.aximage --work DIR
python3 tools/deploy/axupdate.py recover --work DIR
```

Run the host-side tests with `make test-deploy` (the test files are
`test_aximage.py`, `test_axdeploy.py`, and `test_axupdate.py`).

## Implemented pieces

### `.aximage` format

An `.aximage` is an uncompressed tar archive with:

* `manifest.json` - release metadata (format version, distribution,
  architecture, boot mode, filesystem, components) plus a `checksums`
  object mapping every file to its SHA-256.
* `metadata/version` - the release version, matching the manifest.
* `metadata/checksums` - the same checksums, one `digest  path` per line.
* `boot/` - UEFI boot files from the image (kernel, bootloader).
* `system/` - system files (bin, lib, usr, etc, var, home).

`aximage build` computes the checksums; `verify` (used by `axdeploy
verify`, `axupdate verify`, and `axupdate check`) rejects unsupported
format versions, architectures, boot modes, or filesystems, checks the
version file against the manifest release, and re-checks every file
checksum. Archive member names are validated to reject absolute paths
and `..` traversal.

### axdeploy

`axdeploy install --image IMAGE --target TARGET` verifies the image
first, creates a GPT with two partitions (EFI System Partition of type
`C12A7328-F81F-11D2-BA4B-00A0C93EC93B` at LBA 2048, and the axiomeOS
system partition at LBA 131072), formats the ESP as FAT32 (mkfs.vfat +
mtools), installs the image `boot/` files plus the repo fallback
bootloader `BOOTX64.EFI` under `EFI/BOOT/`, and formats the system
partition as axfs2 (host-side `mkfs_axfs2` with a generated root
manifest). The target may be a block device or a disk image file. The
install is verified afterwards: GPT partition types, ESP file contents,
and the axfs2 superblock magic.

### axupdate

`axupdate apply OLD NEW` applies an update in place to a working copy
of the installed image:

* Compatibility checks (architecture must match; the update must not
  require a newer minimum than the installed release).
* Ownership policy: files under `boot/` and non-preserved paths under
  `system/` are replaced; `system/etc/`, `system/home/`,
  `system/var/`, and `system/tmp/` are preserved.
* Critical files scheduled for replacement are backed up outside the
  staging tree, and an update journal (`update.journal`) records the
  previous/target version, the scheduled files, and the current stage.
* The resulting tree is rebuilt as an image and verified.
* `axupdate recover --work DIR` restores the previous versions of
  files whose update operations did not complete.

Configuration migration (version-aware migration of `/etc` formats) is
not part of the initial implementation; preserved configuration files
are kept as-is.
