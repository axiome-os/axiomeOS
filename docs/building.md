# Building axiomeOS

Before building, make sure the toolchain described in
[toolchain.md](toolchain.md) is installed.

---

# Build

Build everything:

```bash
make
```

This produces:

```
build/
├── axiome.iso
├── disk.img
└── kernel/
```

---

# Build Targets

## Kernel

Compile only the kernel:

```bash
make kernel
```

Subsystems are configured through `kernel/.config`, using the Kconfig syntax
declared in `kernel/Kconfig`:

```ini
CONFIG_GFX=y
CONFIG_SERIAL=y
```

| Option | Effect |
|--------|--------|
| `CONFIG_GFX=n` | Omit the graphics stack (framebuffer console, splash, `gfx/`, `drm/`, virtio-gpu, bugcheck screen renderer). The kernel boots serial-only. |
| `CONFIG_SERIAL=n` | Omit the 16550 UART backend and serial console (`/dev/ttyS0`, COM1 input IRQ). Console output falls back to the framebuffer. |

Edit the file directly, or use the config targets:

```bash
make menuconfig      # interactive y/n editor for kernel/.config
make defconfig       # restore kernel/configs/axiome_defconfig
make olddefconfig    # fill in missing symbols with Kconfig defaults
```

The build generates `build/kernel/generated/autoconf.h` from the active
configuration and rebuilds affected kernel objects when it changes.

---

## ISO Image

Build the bootable installation ISO:

```bash
make iso
```

Output:

```
build/axiome.iso
```

---

## Disk Image

Create a bootable virtual disk:

```bash
make disk.img
```

The disk image contains:

- FAT32 boot partition
- axiomeFS root partition

Output:

```
build/disk.img
```

---

# Running

Launch QEMU:

```bash
make run
```

The VM uses:

- OVMF (UEFI)
- E1000 network adapter
- 512 MB RAM
- serial output to the terminal

---

## Framebuffer Mode

Run with a standard VGA framebuffer:

```bash
make run-fb
```

---

## Boot Splash and Debug Logs

The logo + rounded progress-bar splash and the framebuffer debug-log switch are
controlled by `config/axboot.cfg`, which is copied into the boot partition as
`\axboot.cfg`:

```ini
debug=0   # 1 = show kernel logs on the framebuffer
splash=1  # 0 = disable the graphical boot splash
```

After editing it, rebuild the image with `make disk.img`. See
[boot-splash.md](boot-splash.md) for details.

---

# Debugging

Start QEMU waiting for GDB:

```bash
make debug
```

Then connect:

```bash
gdb build/kernel/kernel.elf

(gdb) target remote :1234
```

---

# Cleaning

Remove temporary build files:

```bash
make clean
```

Remove the entire build directory:

```bash
make distclean
```

---

# Build Directory

All generated files are placed inside:

```
build/
```

The source tree itself is never modified during the build process.
