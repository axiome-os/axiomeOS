# axiomeos

a simple, lightweight operating system

(this repo contains kernel, basic utilities, etc.)

## Quick Start

* Clone repo: use `git clone --recurse-submodules https://github.com/axiome-os/axiomeOS`
* Report a bug: Write an issue on GitHub Issues
* Build the kernel: use `make`

## Essential Documentation

- [Building the Toolchain](docs/toolchain.md) — install the required dependencies, build the `x86_64-elf` cross-compiler, and set up QEMU.
- [Building axiomeOS](docs/building.md)
- [Boot splash and debug mode](docs/boot-splash.md) — logo/progress-bar configuration and `debug=1` framebuffer logs.
- [axmui — native HTML+CSS UI toolkit](docs/axmui.md) — the de-facto GUI library for all built-in desktop apps (no WebKit, pure native raster).
- [axdrivers implementation plan](docs/axdrivers-plan.md) — phased plan for the axdrivers driver kit (core, kernel SDK, resource manager, userspace runtime, axdriverd, classes, isolation).
- [AXFS2 architecture report](docs/axfs2-architecture-report.md) — investigation of the existing axiomefs implementation and the proposed AXFS2 architecture.
- [AXFS2 format specification](axiomefs2.md) — normative on-disk format for AXFS2 (version 2).
- [AXFS2 kernel mount glue](docs/axfs2-kernel-mount.md) — how the kernel mounts the AXFS2 root partition.
