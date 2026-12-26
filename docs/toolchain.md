# Toolchain Setup

This guide describes how to prepare a development environment for axiomeOS.

The recommended host platform is Linux. WSL2 (Ubuntu) is also supported.

---

# Requirements

axiomeOS requires:

- GCC cross-compiler targeting `x86_64-elf`
- Binutils for `x86_64-elf`
- QEMU
- OVMF (UEFI firmware)
- gnu-efi (UEFI bootloader library)
- mtools
- xorriso
- Python 3
- GNU Make

---

# Installing Dependencies

## Debian / Ubuntu

```bash
sudo apt update

sudo apt install -y \
    build-essential \
    bison \
    flex \
    libgmp3-dev \
    libmpc-dev \
    libmpfr-dev \
    texinfo \
    nasm \
    python3 \
    qemu-system-x86 \
    ovmf \
    gnu-efi \
    xorriso \
    mtools \
    gdb
```

---

# Building the Cross Compiler

axiomeOS is built using a freestanding `x86_64-elf` toolchain.

Using your host compiler is **not supported**.

Create a cross compiler using GCC and Binutils following the OSDev Wiki:

https://wiki.osdev.org/GCC_Cross-Compiler

or use the provided helper script:

```bash
bash toolchain/build-cross-compiler.sh
```

After installation, make sure the compiler is in your `PATH`:

```bash
export PATH="$HOME/opt/cross/bin:$PATH"
```

Verify:

```bash
x86_64-elf-gcc --version
x86_64-elf-ld --version
x86_64-elf-as --version
```

---

# Cross toolchain targeting axiomeOS (`x86_64-axiome`)

The default `x86_64-elf` toolchain is freestanding: userspace must pass
`-ffreestanding -nostdlib -nostartfiles` and link `userspace/libc.sl` by
hand.  To compile userspace like a normal hosted system (plain
`#include <stdio.h>`, `-lc` finds `libc.a`, `_start → main` via `crt1.o`),
build the `x86_64-axiome` cross toolchain:

```bash
make toolchain
```

This runs `toolchain/build-axiome-gcc.sh`, which (resumably) builds:

1. binutils for `x86_64-axiome`
2. a bootstrap C-only GCC (`--without-headers`) + target libgcc
3. the axiome libc headers into `$HOME/opt/cross/x86_64-axiome/sysroot/usr/include`
4. a static `libc.a` plus `crt1.o`/`crti.o`/`crtn.o` into `sysroot/usr/lib`
5. the final C and C++ GCC with `--with-sysroot`

It installs alongside the existing `x86_64-elf` toolchain under
`$HOME/opt/cross`, so both triples coexist.  The custom `axiome` OS is
added to `config.sub` in both binutils and GCC so the `x86_64-axiome`
triple is recognized as a bare-metal ELF target.

Use it:

```bash
make CROSS_TRIPLE=x86_64-axiome userspace
```

or put it on `PATH`:

```bash
export PATH="$HOME/opt/cross/bin:$PATH"
```

Note: userspace still links with the explicit `userspace/link.ld`, which
places segments at `0x10000000000` (`USERSPACE_BASE`); the ELF loader maps
segments at their `p_vaddr` and does not relocate, so any binary you
produce must load in the user window.  To drop `-ffreestanding`/
`-nostdlib` `-nostartfiles`, switch to the sysroot headers (so `-lc`
finds `sysroot/usr/lib/libc.a`) and let the gcc driver add `crt1`/`crti`/
`crtn`.

---

# QEMU

Verify that OVMF is installed:

```bash
ls /usr/share/ovmf/OVMF.fd
```

If the file exists, the emulator is ready.

---

# UEFI bootloader (axboot)

The `bootloader/` directory builds `BOOTX64.EFI` with the same
`x86_64-elf` cross toolchain, linked against the system gnu-efi
(`crt0-efi-x86_64.o`, `libgnuefi.a`, `elf_x86_64_efi.lds`). Only the final
PE32+ conversion uses the host `objcopy` (the cross objcopy has no PE
target). No other host dependencies are involved.

---

# WSL Notes

WSL2 is supported.

Typical workflow:

1. Edit code from Windows or WSL.
2. Build inside WSL.
3. Run using `make run`.

The repository may live anywhere accessible from WSL, for example:

```
/mnt/c/Users/<username>/Documents/axiomeOS
```
