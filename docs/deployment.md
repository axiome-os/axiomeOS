# axiomeOS Deployment & Update Architecture

**Document type:** Technical Design Specification  
**Project:** axiomeOS  
**Architecture:** x86_64  
**Boot environment:** UEFI  
**Status:** Proposed Design

---

## 1. Overview

This document describes the deployment, installation, and update architecture of axiomeOS.

The primary goal is to establish a consistent way to:

- Install axiomeOS onto physical storage devices.
- Deploy system images from removable installation media.
- Configure the UEFI boot environment.
- Update an existing axiomeOS installation.
- Preserve user data and system configuration during updates.
- Recover from interrupted or unsuccessful deployment operations.

The deployment architecture is designed around a shared system image format and two primary utilities:

| Component | Responsibility |
|---|---|
| `aximage` | System image format and metadata specification. |
| `axdeploy` | Initial system installation and deployment. |
| `axupdate` | Updating an existing axiomeOS installation. |

The installer and updater should share the same image parsing and verification infrastructure.

This ensures that both operations follow consistent rules when handling system files, metadata, and filesystem layouts.

### 1.1 Design Principles

The architecture follows several principles:

1. **UEFI-only:** Installation targets x86_64 UEFI systems.
2. **Predictability:** Deployment must produce a consistent and reproducible system layout.
3. **Data preservation:** Updates must not overwrite user data or user-managed configuration.
4. **Integrity:** System images must be verified before deployment.
5. **Recoverability:** Interrupted operations should not leave the installation in an unknown state.
6. **Simplicity:** The initial implementation should avoid unnecessary complexity, particularly A/B system slots.
7. **Separation of concerns:** Installation, updating, boot configuration, and image handling should remain logically independent.

---

## 2. System Image Format

### 2.1 Overview

axiomeOS releases are distributed as system images.

The proposed image format is `.aximage`.

An `.aximage` file represents a complete deployable system tree, including the files required to boot and operate axiomeOS.

The image must not depend on the physical disk layout of the target machine.

This allows the same release artifact to be used for:

- USB installation media.
- Physical SSDs and HDDs.
- NVMe storage devices.
- Virtual machine disks.
- Recovery and reinstallation operations.

### 2.2 Proposed Image Structure

An example image structure:

```text
axiomeOS-0.1.0.aximage
|
+-- manifest.json
|
+-- boot/
|   +-- axboot.efi
|   +-- kernel.elf
|
+-- system/
|   +-- bin/
|   +-- lib/
|   +-- usr/
|   +-- etc/
|   +-- var/
|   +-- home/
|
+-- metadata/
    +-- version
    +-- checksums
```

This is a logical structure. The actual container representation may use an archive or another suitable storage format.

### 2.3 Manifest

Every image must contain a manifest describing its contents and compatibility requirements.

Example:

```json
{
    "format_version": 1,
    "distribution": "axiomeOS",
    "release": "0.1.0",
    "architecture": "x86_64",
    "boot_mode": "uefi",
    "filesystem": "axfs2",
    "minimum_deploy_version": "0.1.0",
    "components": [
        "bootloader",
        "kernel",
        "system"
    ]
}
```

The manifest is authoritative for image metadata.

The deployment utility must reject images with unsupported format versions or incompatible architectures.

### 2.4 Image Integrity

Every deployable image must provide checksums for its contents.

SHA-256 is recommended.

The deployment utility must verify image integrity before modifying the target installation.

Cryptographic release signatures should additionally be supported to establish release authenticity.

Checksums alone do not establish the identity of the publisher.

---

## 3. Disk Layout

### 3.1 Partitioning Scheme

axiomeOS uses GPT partition tables and UEFI boot.

Legacy BIOS and CSM boot are outside the supported installation model.

The recommended initial disk layout consists of two partitions:

| Partition | Type | Filesystem | Purpose |
|---|---|---|---|
| EFI System Partition | ESP | FAT32 | UEFI boot files |
| System Partition | Linux filesystem GUID or project-defined GUID | axfs2 | axiomeOS system files |

The exact partition GUID for the system partition should be defined by the project.

### 3.2 EFI System Partition

The EFI System Partition contains the files required by the UEFI firmware and bootloader.

Example:

```text
/EFI/
    /BOOT/
        BOOTX64.EFI
    /axiomeOS/
        axboot.efi
```

The fallback bootloader path should be supported:

```text
/EFI/BOOT/BOOTX64.EFI
```

The project-specific bootloader should be installed in its designated directory.

The EFI System Partition must remain readable by standard UEFI firmware.

### 3.3 System Partition

The system partition contains the axiomeOS installation.

Example logical layout:

```text
/
+-- boot/
+-- bin/
+-- lib/
+-- usr/
+-- etc/
+-- var/
+-- home/
+-- dev/
+-- proc/
+-- sys/
+-- tmp/
```

The actual mount and directory semantics are controlled by axiomeOS.

The installer must not assume that the system partition is FAT32.

The system partition should use axfs2 when supported by the deployment environment.

### 3.4 Partition Sizing

The installer should support automatic partition sizing as well as manual partition configuration.

The minimum required sizes must be determined by the release manifest and filesystem requirements.

The installer must account for:

- EFI boot files.
- Kernel and system components.
- Filesystem metadata.
- Future system updates.
- Temporary deployment data.

The installer must not silently create partitions smaller than the required minimum.

---

## 4. Installation Utility: axdeploy

### 4.1 Purpose

`axdeploy` is responsible for deploying axiomeOS onto a target storage device.

It should operate independently of the currently installed operating system.

The preferred environment is a dedicated axiomeOS installation or recovery environment booted from USB.

### 4.2 Responsibilities

`axdeploy` is responsible for:

1. Discovering available storage devices.
2. Inspecting existing partition tables.
3. Validating deployment targets.
4. Creating or modifying GPT partition tables.
5. Creating required partitions.
6. Formatting filesystems.
7. Extracting the system image.
8. Installing UEFI boot files.
9. Configuring the boot environment.
10. Verifying the resulting installation.

### 4.3 Proposed Command-Line Interface

Example commands:

```sh
axdeploy list-disks
```

Lists available storage devices.

```sh
axdeploy inspect /dev/nvme0n1
```

Displays partition and filesystem information.

```sh
axdeploy verify /media/usb/axiomeOS.aximage
```

Verifies the selected system image.

```sh
axdeploy install \
    --image /media/usb/axiomeOS.aximage \
    --target /dev/nvme0n1
```

Installs axiomeOS onto the selected disk.

The exact device naming scheme depends on the storage subsystem implementation.

### 4.4 Installation Procedure

A standard installation consists of the following stages.

**Stage 1: Environment validation**

The installer verifies:

- UEFI boot environment.
- CPU architecture compatibility.
- Image compatibility.
- Availability of required storage drivers.
- Availability of sufficient target storage.

**Stage 2: Target selection**

The user selects the target storage device.

The installer displays the selected device's identifying information, including its capacity and existing partitions.

The installer must never silently select an arbitrary disk.

**Stage 3: Partitioning**

The installer creates a GPT partition table and the required partitions.

Existing data must not be destroyed without explicit user confirmation.

**Stage 4: Filesystem creation**

The installer formats the EFI System Partition as FAT32 and initializes the system partition using the selected supported filesystem.

**Stage 5: System deployment**

The installer extracts the image contents into the target filesystem.

All paths must be validated to prevent files from escaping the intended installation directory.

**Stage 6: Boot configuration**

The installer places the bootloader in the EFI System Partition.

It should create a UEFI boot entry when supported.

The fallback boot path should also be installed where appropriate.

**Stage 7: Verification**

The installer verifies:

- Required system files.
- Kernel availability.
- Bootloader availability.
- Filesystem accessibility.
- Image checksums.

**Stage 8: Completion**

The installer reports successful deployment and instructs the user to remove installation media before rebooting.

### 4.5 Safety Requirements

Disk modification is destructive.

Therefore:

- The installer must explicitly identify the target disk.
- Destructive operations require confirmation.
- The installer must reject invalid or ambiguous targets.
- The installer must not modify unrelated disks.
- Image verification must happen before destructive operations whenever possible.

---

## 5. Update Architecture

### 5.1 Overview

axiomeOS uses an in-place update model.

Updates modify the existing installation rather than maintaining multiple complete system installations.

A/B system slots are not required by the initial architecture.

The update mechanism should prioritize simplicity, predictable behavior, and preservation of user data.

### 5.2 Update Utility: axupdate

`axupdate` is responsible for applying system updates.

It should use the same image format and verification infrastructure as `axdeploy`.

Proposed commands:

```sh
axupdate check
```

Checks for available updates.

```sh
axupdate verify /media/usb/update.aximage
```

Verifies an update image.

```sh
axupdate apply /media/usb/update.aximage
```

Applies an update.

The update source may be removable media or another supported distribution mechanism.

### 5.3 Update Procedure

A standard update follows these stages.

**Stage 1: System identification**

The updater identifies the currently installed axiomeOS version and its filesystem layout.

**Stage 2: Image verification**

The update image is checked for:

- Valid manifest.
- Supported image format.
- Compatible architecture.
- Compatible release metadata.
- File integrity.
- Release authenticity, when signatures are enabled.

**Stage 3: Compatibility checks**

The updater verifies that the update can be applied to the installed release.

Unsupported upgrade paths must be rejected.

**Stage 4: Preparation**

The updater creates a staging area for temporary files.

It prepares the required filesystem operations and records the intended changes.

**Stage 5: Applying changes**

System files are replaced or installed according to the update manifest.

User data and user-managed configuration must remain untouched unless an explicit migration is required.

**Stage 6: Boot component update**

Bootloader and kernel files are updated as part of the same release operation.

The updater must avoid leaving incompatible bootloader and kernel versions.

**Stage 7: Verification**

The updater verifies the installed files and records the resulting system version.

**Stage 8: Completion**

The updater reports the result and indicates whether a reboot is required.

---

## 6. Filesystem Preservation

### 6.1 System Files vs. User Data

The update mechanism must distinguish between distribution-managed files and user-managed data.

Recommended ownership model:

| Path | Ownership | Update behavior |
|---|---|---|
| `/bin` | System | Replace |
| `/lib` | System | Replace |
| `/usr` | System | Replace |
| `/boot` | System | Update when required |
| `/etc` | Administrator | Preserve and migrate |
| `/home` | User | Preserve |
| `/var` | System / applications | Preserve according to subsystem semantics |
| `/tmp` | Temporary | May be cleared |

This table defines the intended policy, not necessarily the final directory implementation.

### 6.2 Configuration Migration

Configuration files must not be blindly overwritten during updates.

If an update introduces a new configuration format, the updater should provide a migration mechanism.

Migration operations should be:

- Version-aware.
- Explicitly defined.
- Repeatable where possible.
- Validated before modifying existing configuration.

The original configuration should be preserved until migration succeeds.

### 6.3 User Data

The updater must never treat user data as disposable system image contents.

In particular, `/home` must not be replaced during a normal system update.

---

## 7. Update Recovery and Failure Handling

### 7.1 General Requirements

In-place updates introduce a potential risk: an interrupted operation may leave some system files updated and others unchanged.

The updater must therefore implement a recovery strategy.

A full transactional filesystem is not required.

### 7.2 Update Journal

Before applying changes, `axupdate` should create a persistent update journal.

The journal should contain:

- Previous system version.
- Target system version.
- Update identifier.
- Files scheduled for replacement.
- Completed operations.
- Backup locations.
- Current update stage.

The journal must be updated as operations complete.

### 7.3 Recovery

If an update is interrupted, the updater should detect the incomplete operation during the next recovery or update session.

Recovery should either:

1. Resume the remaining operations safely; or
2. Restore the previous versions of files that were modified.

The selected behavior must be deterministic.

### 7.4 Backup Strategy

Critical boot components and files that cannot be regenerated should be backed up before replacement.

Backups must be stored outside the temporary staging directory.

The updater should remove obsolete backups only after successful verification.

### 7.5 Update Environment

The preferred initial implementation should apply updates from a recovery or maintenance environment.

This avoids replacing files that are actively being used by the running system.

Online updates may be introduced later, provided that the updater can safely handle open files, active processes, and filesystem consistency.

---

## 8. Bootloader Integration

The bootloader is an essential part of the deployment lifecycle.

`axdeploy` and `axupdate` must both understand the bootloader's installation layout.

### 8.1 Initial Installation

During installation:

- The EFI executable is copied to the ESP.
- The required boot configuration is generated.
- The UEFI boot entry is configured when supported.
- The fallback executable is installed when appropriate.

### 8.2 Updates

When a release contains bootloader changes, the updater must install the new bootloader files.

The updater should verify the bootloader files before replacing the currently installed versions.

A failed bootloader update must be recoverable.

### 8.3 Boot Compatibility

Every release should declare its bootloader and kernel compatibility requirements.

An update must not leave the system with an incompatible combination of boot components.

---

## 9. Installation Media

The official installation medium should be a bootable UEFI-compatible USB device.

It contains (the UEFI boot image is stored as `esp.img` and referenced
by the ISO El Torito boot record):

```text
ISO/
+-- esp.img                      (UEFI boot image: kernel.elf, axboot.cfg, EFI/BOOT/BOOTX64.EFI)
+-- axiomeOS/
|   +-- installer/
|   |   +-- axdeploy
|   +-- images/
|       +-- axiomeOS.aximage
+-- recovery/
|   +-- axupdate
```

The exact contents depend on the selected installation environment.

The installation medium provides:

- A bootable environment.
- The `axdeploy` utility (`axiomeOS/installer/axdeploy`).
- The selected system image (`axiomeOS/images/axiomeOS.aximage`).
- Required filesystem and storage drivers.
- Diagnostic and recovery utilities (`recovery/axupdate`).

The same environment may eventually provide additional recovery
utilities.

---

## 10. Error Handling

All deployment utilities must provide meaningful error messages.

Errors should identify the failing operation and, when possible, provide a recovery recommendation.

Examples:

| Error | Expected behavior |
|---|---|
| Invalid image | Reject before deployment |
| Unsupported architecture | Reject image |
| Insufficient storage | Abort before partition modification |
| Invalid partition layout | Explain the incompatibility |
| Filesystem creation failure | Abort and report the affected partition |
| Image extraction failure | Preserve recovery information |
| Bootloader installation failure | Report failure and retain recovery data |
| Update interrupted | Detect incomplete transaction and recover |

Silent failures are unacceptable.

Diagnostic output should be available for troubleshooting.

---

## 11. Security Considerations

Deployment and update operations have privileged access to storage devices and system files.

The following security requirements apply:

- Validate image metadata before extraction.
- Verify file checksums.
- Support signed release images.
- Reject path traversal during archive extraction.
- Validate target devices before destructive operations.
- Avoid following untrusted symbolic links during deployment.
- Restrict update operations to authorized execution contexts.
- Never execute arbitrary scripts embedded in an image without an explicit trusted execution mechanism.

Release signing should use a trusted public-key verification mechanism.

The private signing key must never be distributed with installation media.

---

## 12. Implementation Roadmap

The architecture should be implemented incrementally.

| Phase | Deliverable |
|---|---|
| 1 | Define `.aximage` format |
| 2 | Implement image metadata parsing |
| 3 | Implement image integrity verification |
| 4 | Implement `axdeploy` disk discovery |
| 5 | Implement GPT partitioning |
| 6 | Implement filesystem creation and deployment |
| 7 | Implement UEFI bootloader installation |
| 8 | Implement `axupdate` |
| 9 | Implement update journaling and recovery |
| 10 | Implement configuration migration |
| 11 | Implement release signatures |
| 12 | Develop a graphical installation interface |

The initial implementation should prioritize a reliable command-line deployment workflow.

A graphical installer is a separate user-interface layer and should not contain its own deployment logic.

---

## 13. Future Extensions

The architecture should leave room for future functionality without requiring it in the initial implementation.

Potential extensions include:

- Network-based installation.
- Online update delivery.
- Graphical installation interface.
- Automated disk partitioning profiles.
- Release channels (stable, testing, development).
- Recovery environments.
- Installation verification tools.
- Optional A/B system deployments.
- Automated backup and restore.
- Package-level updates.

These extensions must not compromise the simplicity of the initial deployment model.

---

## Preconfiguration Environment (preconfig)

The preconfiguration environment is an install medium for the
axiomeOS disk image path. `make preconfig` assembles
`build/preconfig.img`: a 256MB MBR disk whose first partition is
the FAT32 ESP (boot.fat) and whose second partition is an axfs2
root. The axfs2 root is built from `preconfig.manifest` and holds
`Binaries/axinstall` (the GUI installer), `Binaries/axdeploy`,
`Binaries/mkfs_vfat`, `Binaries/mcopy`, `Binaries/mmd`,
`Binaries/mkfs_axfs2`, `Binaries/axdisplay-server`,
`Binaries/init` (aliased to the init service manager), the minimal
service config `System/Configuration/axiome-install.conf` (only the
display server and GUI installer services), `Libraries/libc.sl`,
`Libraries/axmui.sl` and `images/axiomeOS.aximage`. The display
server service command carries the `--no-session` flag, so the
display server skips the OOBE/login bootstrap; the preconfig is
an install environment, not a desktop.

On boot, the kernel mounts the FAT32 ESP at `/boot` and the
axfs2 root at `/`. `/bin/init` (aliased to `/Binaries/init`)
is the init service manager; the trimmed config
(`System/Configuration/axiome-init.conf`) starts only the
display server (with `--no-session`) and the GUI installer
(`axinstall`).

---

## 14. Design Decisions Summary

The following decisions define the proposed initial architecture:

| Area | Decision |
|---|---|
| Boot architecture | x86_64 UEFI |
| Partition table | GPT |
| EFI filesystem | FAT32 |
| System filesystem | axfs2 |
| Distribution format | `.aximage` |
| Installation utility | `axdeploy` |
| Update utility | `axupdate` |
| Update model | In-place |
| A/B deployment | Not required |
| User data | Preserved |
| Configuration | Preserved and migrated |
| Update recovery | Journal and backups |
| Release integrity | SHA-256 |
| Release authenticity | Digital signatures |

## 15. Conclusion

The axiomeOS deployment architecture should provide a single, consistent mechanism for installing and maintaining the operating system.

By sharing the image format and verification infrastructure, `axdeploy` and `axupdate` can perform their respective operations without duplicating deployment logic.

The initial implementation deliberately favors in-place updates over A/B deployments.

This reduces storage requirements and implementation complexity while providing a practical foundation for a maintainable operating system distribution.

The architecture is intended to evolve alongside axiomeOS without making the kernel, bootloader, or filesystem implementation dependent on a particular installation utility.

