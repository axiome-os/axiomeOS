# Deployment utilities

Host-side tools implementing the deployment architecture described in
`docs/deployment.md`. They are C11 programs (no C++), built with the host
compiler:

```sh
make deploy          # builds build/deploy/aximage, axupdate, axdeploy, axinstaller
make aximage         # stages the filesystem and builds build/axiome.aximage
./build/deploy/aximage build --root STAGE --output out.aximage
./build/deploy/aximage verify out.aximage
./build/deploy/axinstaller stage --image out.aximage --boot-image boot.img \
    --axdeploy build/deploy/axdeploy --axupdate build/deploy/axupdate --output stage
./build/deploy/axdeploy list-disks
./build/deploy/axdeploy inspect TARGET
./build/deploy/axdeploy verify out.aximage
./build/deploy/axdeploy install --image out.aximage --target /dev/nvme0n1 --yes
./build/deploy/axupdate verify out.aximage
./build/deploy/axupdate check out.aximage
./build/deploy/axupdate apply OLD.aximage NEW.aximage --work DIR
./build/deploy/axupdate recover --work DIR
```

Run the host-side tests with `make test` (the deployment tests are part of
`TEST_BINS`) or `make test-deploy` (the deployment test binaries only).

## Building an .aximage from the filesystem

`make aximage` stages the axiomeOS filesystem from `root_manifest.txt`
(via the `tools/stage_fs` host tool) and builds `build/axiome.aximage`
with the `aximage` CLI:

```sh
make aximage RELEASE=0.1.0
```

The release defaults to `0.1.0`; override it with `RELEASE=...`.
The staging step reads `bin:` sources from the repository (userspace ELFs,
kernel modules, config files), copies `kernel.elf` and
`BOOTX64.EFI` into `boot/`, writes `metadata/version` and
`manifest.json`, and places the manifest paths under `system/`
(`boot/` itself maps to the top-level `boot/`). The stage directory
(`build/stage`) is recreated on every `make aximage` run.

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

### axinstaller

`axinstaller stage --image IMAGE --boot-image PATH --axdeploy PATH --axupdate PATH --output DIR`
verifies the .aximage first, then stages an installation media tree:

* `esp.img` - copy of the UEFI boot image (e.g. the boot FAT image).
* `axiomeOS/installer/axdeploy` - the deployment CLI.
* `axiomeOS/images/axiomeOS.aximage` - copy of the .aximage.
* `recovery/axupdate` - the update CLI.

`make installer` stages that tree into `build/mediastage` and packs it
into `build/axiome-installer.iso` with xorriso (UEFI boot image =
`esp.img`).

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
* Ownership policy: files under `boot/` and non-preserved paths are
  replaced; the paths under `system/System/Configuration/`,
  `system/Users/`, and `system/System/Variable/` (the VFS alias
  targets for `/etc`, `/home`, and `/var`) are preserved.
* Critical files scheduled for replacement are backed up outside the
  staging tree, and an update journal (`update.journal`) records the
  previous/target version, the scheduled files, and the current stage.
* The resulting tree is rebuilt as an image and verified.
* `axupdate recover --work DIR` restores the previous versions of
  files whose update operations did not complete.

Configuration migration (version-aware migration of `/etc` formats) is
not part of the initial implementation; preserved configuration files
are kept as-is.

## Legacy installer

`tools/install.sh` is deprecated. Use the .aximage-based flow instead:

```sh
make install          # installs build/axiome.aximage via axdeploy
axdeploy install --image out.aximage --target /dev/nvme0n1 --yes
```
