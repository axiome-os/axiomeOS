# Installer Redesign Plan

This document is the detailed plan for the axiomeOS installer
redesign. It supersedes the ad-hoc behavior of `userspace/axinstall.c`
(whole-disk copy of the preconfig image) with a real installation:
create a GPT on the target disk, format the EFI System Partition
(ESP) as FAT32, populate it with the image boot files, format the
system partition as axfs2, populate it with the image system files,
verify, and report.

## 1. Problem

The current `axinstall` GUI does two things:

1. **extract** - unpacks the `.aximage` tar's `system/` files into
   the *running* preconfig root.
2. **copy** - byte-copies the entire source disk (`/dev/ide0`, the
   preconfig image) to the target (`/dev/ide1`).

The target therefore ends up as a clone of the preconfig disk: same
MBR, same partition contents. That is not an install. The target
disk must be re-partitioned and re-populated from the image.

## 2. Goals and non-goals

Goals:

- The target disk receives a GPT with two partitions:
  - ESP (type GUID `c12a7328-f81f-11d2-ba4b-00a0c93ec93b`) at
    LBA 2048, 129024 sectors.
  - system partition (type GUID `7c3a9f1b-2d4e-4f5a-9b6c-8d7e6f5a4b3c`)
    at LBA 131072, at least 393216 sectors.
- The ESP is a FAT32 volume (mkfs.vfat semantics) containing:
  - `kernel.elf` (image `boot/kernel.elf`)
  - `axiomeOS/axboot.efi` (image `boot/axboot.efi`)
  - `EFI/BOOT/BOOTX64.EFI` (the repo fallback bootloader)
- The system partition is an axfs2 volume containing the image
  `system/` files (Binaries/, Libraries/, System/, Devices/, ...).
- The install verifies the target afterwards.
- `axinstall` no longer extracts into the running root; it only
  selects the target and runs the deployment.

Non-goals:

- The sched-thread syscall (CLONE_VM-style) is out of scope here;
  it remains a separate work item.

## 3. Decisions

- **Partition table: GPT** (not MBR). Layout constants from
  `tools/deploy/gpt.h`: `GPT_ESP_FIRST_LBA 2048`,
  `GPT_ESP_SECTORS 129024`, `GPT_SYSTEM_FIRST_LBA 131072`,
  `GPT_SYSTEM_MIN_SECTORS 393216`.
- **Tool placement**: new directory `userspace/deploy/` holds the
  ported tools as freestanding userspace programs (C11, built with
  the cross toolchain, linked against the userspace libc).
- **Tool CLIs mirror the host tools** (so the host and in-OS tools
  share interfaces):
  - `mkfs_vfat -F 32 -n BOOT <img>` (port of mkfs.vfat)
  - `mcopy -i <img> <src> ::<dest>` (port of mcopy)
  - `mmd -i <img> ::<dir>` (port of mmd; needed for directory
    creation in the FAT image)
  - `mkfs_axfs2 <img> <part_offset_lba> <root_manifest.txt>`
  - `axdeploy install --image <img> --target <dev> [--yes]`
- **File-based tool operation**: the in-OS `axdeploy` extracts a
  target partition to a temp file, runs the file-based tools on
  that file, then copies the file back to the target at the
  partition offset. This mirrors the host `axdeploy` flow.
- **mkfs_axfs2 stays manifest-driven**. The manifest is generated
  from the extracted image `system/` tree (port of
  `axfs2_manifest_from_tree`). Manifest line format (from
  `tools/mkfs_axfs2.c`):
  - dir: `<path> <mode> <uid> <gid> d`
  - file with inline content: `<path> <mode> <uid> <gid> f content:<data>`
  - file with host source: `<path> <mode> <uid> <gid> f bin:<host>`
- The sched-thread syscall is unchanged (separate work item).

Alternatives considered (and rejected):

- Mount the ESP via `SYS_MOUNT` (`FS_FAT32`) and create the boot
  files through normal VFS file syscalls. Rejected: `sys_mount`
  requires `CAP_MOUNT`, and the ESP partition must still be
  formatted as FAT32 first.
- Copy a prepared FAT image (e.g. `build/boot.fat`) into the ESP
  partition and leave it untouched. Rejected: the ESP must
  contain the image's boot files, not the preconfig's.

## 4. Port inventory

| Host source | New in-OS source |
|---|---|
| `tools/deploy/deploylib.c` | `userspace/deploy/deploylib.c` |
| `tools/deploy/gpt.c` | `userspace/deploy/gpt.c` |
| `tools/mkfs_axfs2.c` + `fs/axfs2/` | `userspace/deploy/mkfs_axfs2.c` |
| mtools `mkfs.vfat` | `userspace/deploy/mkfs_vfat.c` |
| mtools `mcopy` | `userspace/deploy/mcopy.c` |
| mtools `mmd` | `userspace/deploy/mmd.c` |
| `tools/deploy/axdeploy.c` | `userspace/deploy/axdeploy.c` |
| `userspace/axinstall.c` | `userspace/axinstall.c` |

Roles:

- `deploylib` - `.aximage` verify/extract (manifest, SHA-256, tar).
- `gpt` - GPT plan/write/read/resolve.
- `mkfs_axfs2` - axfs2 volume creation from manifest.
- `mkfs_vfat` - FAT32 format of a file.
- `mcopy` - copy file into a FAT image.
- `mmd` - create dir in a FAT image.
- `axdeploy` - orchestrator.
- `axinstall` - GUI rework.

## 5. Work items

### WIP-1: Port deploylib

Port `dl_verify_image`, `dl_extract_image`, manifest parse/serialize,
and SHA-256 from `tools/deploy/deploylib.c` into
`userspace/deploy/deploylib.c` + `deploylib.h`.

- `dl_verify_image(image, &manifest)` - parse `manifest.json`,
  validate format version/architecture/boot mode/filesystem,
  check `metadata/version` against the manifest release, re-check
  every file SHA-256.
- `dl_extract_image(image, dest)` - extract the tar to `dest`
  (produces `boot/`, `system/`, `metadata/`, `manifest.json`).

### WIP-2: Port GPT

Port `tools/deploy/gpt.c` into `userspace/deploy/gpt.c` /
`gpt.h`:

- `gpt_plan(total_sectors, &plan)` - plan the two partitions
  (ESP at 2048..131071, system at 131072..last usable).
- `gpt_write(path, &table, total_sectors)` - write protective MBR
  + GPT header + entries (CRC32).
- `gpt_read(path, &table)` - read back.
- `gpt_resolve_target(target, &path, &sectors)` - accept a block
  device path or image path.

### WIP-3: Port mkfs.vfat

Port mtools' mkfs.vfat (FAT32 only) into `userspace/deploy/mkfs_vfat.c`.

- CLI: `mkfs_vfat -F 32 -n BOOT <img>`.
- Must produce a volume the kernel's FAT32 driver can mount:
  - boot sector (0x55AA signature, BPB with `FAT32` media byte,
    sectors per cluster, reserved sectors, 2 FATs, root dir).
  - FSInfo sector (recommended; the kernel's parser must accept
    both with and without).
- The tool operates on a plain file (the partition image).

### WIP-4: Port mcopy and mmd

Port mtools' mcopy/mmd into `userspace/deploy/mcopy.c` and
`userspace/deploy/mmd.c`.

- `mmd -i <img> ::<dir>` - create a directory in the FAT image.
- `mcopy -i <img> <src> ::<dest>` - copy a file (recursively for
  directories) into the FAT image at `::dest`, creating parent
  directories as needed. Must allocate FAT clusters, write file
  data, build directory entries, and keep the FAT chains valid.

### WIP-5: Port mkfs_axfs2

Port `tools/mkfs_axfs2.c` into `userspace/deploy/mkfs_axfs2.c`,
linking the axfs2 core from `fs/axfs2/core/*.c`.

- CLI: `mkfs_axfs2 <img> <part_offset_lba> <root_manifest.txt>`.
- Reads the manifest (see section 3), creates an axfs2 volume
  starting at byte offset `part_offset_lba * 512` in the file,
  and populates it from the manifest.
- The manifest-driven logic is kept; the "slight change" is that
  the manifest is generated by the ported `axfs2_manifest_from_tree`
  (WIP-6) instead of hand-written.

### WIP-6: Port axfs2_manifest_from_tree

Port from `tools/deploy/axdeploy.c` into
`userspace/deploy/axdeploy.c` (or a small helper):

- Scan the extracted `system/` tree.
- Emit dir lines: `<dir> 0755 0 0 d`.
- Emit file lines:
  - mode 0755 if the file is executable, else 0644
  - empty file: `<path> <mode> 0 0 f content:`
  - non-empty file: `<path> <mode> 0 0 f bin:<abs path>`

### WIP-7: Port axdeploy (orchestrator)

Port the install flow from `tools/deploy/axdeploy.c`
(`install_image`, `build_esp`, `verify_target`) into
`userspace/deploy/axdeploy.c`.

Steps:

1. Resolve target (`gpt_resolve_target`); plan GPT
   (`gpt_plan`).
2. Confirm destructive operation unless `--yes`.
3. Verify image (`dl_verify_image`).
4. Extract image to staging (`dl_extract_image`) →
   `staging/image/{boot,system,metadata}`.
5. Write GPT to target (`gpt_write`).
6. Build ESP:
   - extract target partition 1 (at the ESP first LBA) to a temp
     file;
   - run `mkfs_vfat -F 32 -n BOOT <tempfile>`;
   - create dirs `EFI`, `EFI/BOOT`, `axiomeOS` (via `mmd`);
   - copy files:
     - `staging/image/boot/kernel.elf` → `::kernel.elf`
     - `staging/image/boot/axboot.efi` → `::axiomeOS/axboot.efi`
     - `bootloader/BOOTX64.EFI` (or the image's boot copy) →
       `::EFI/BOOT/BOOTX64.EFI`
   - copy the temp file back to the target at the ESP first LBA.
7. Build system:
   - generate `root.manifest` from `staging/image/system`
     (WIP-6);
   - run `mkfs_axfs2 <target> <system first LBA> <root.manifest>`.
8. Verify:
   - read back GPT: 2 partitions with the expected type GUIDs and
     LBA ranges;
   - extract the ESP partition and check the three boot files
     (contents match the staging copies);
   - check the axfs2 superblock magic in the system partition.

### WIP-8: Rework axinstall

- Remove `install_image()`, `copy_disk()`, and the extract/copy
  checkboxes.
- The drive list now shows the available target disks.
- The Start button spawns:
  `/bin/axdeploy install --image /images/axiomeOS.aximage
  --target <selected drive> --yes`
- Since the install now runs in a child process, the GUI event
  loop can keep repainting; no `prog_flush()` forcing is needed
  (the click handler returns immediately after the spawn).

### WIP-9: Build and manifest integration

- Add the new sources under `userspace/deploy/` and Makefile
  rules to build them as userspace ELFs (cross gcc from
  `~/opt/cross/bin`).
- Add the new binaries to `preconfig.manifest` (for example
  `Binaries/axdeploy`, `Binaries/mkfs_vfat`, `Binaries/mcopy`,
  `Binaries/mmd`, `Binaries/mkfs_axfs2`) so they are available at
  `/bin/` in the preconfig rootfs.
- `axdeploy` invokes the mkfs tools by absolute path
  (`/bin/mkfs_vfat`, `/bin/mcopy`, `/bin/mmd`, `/bin/mkfs_axfs2`).

## 6. Verification

After the rework, on a blank target disk:

1. `axinstall` shows the target drive; Start spawns axdeploy.
2. axdeploy reports the GPT partitions and the installed files.
3. Boot the target disk alone (QEMU: `-drive file=target.img,format=raw,if=ide,index=0`).
4. Serial log must show:
   - `FAT32: mounted at LBA 2048 (root cluster 2) on /boot`
   - `axfs2: mounted '/' root=... blocks=...`
5. File checks in the target (e.g., `/bin/axinfo` or a small
   userspace check) for `kernel.elf`, `axiomeOS/axboot.efi`,
   `EFI/BOOT/BOOTX64.EFI`, and the system files.

## 7. Out of scope

- The sched-thread syscall (separate work item).
- Changing the `.aximage` format or the axfs2 format.
- OOBE/login suppression (already handled by `--no-session`).
