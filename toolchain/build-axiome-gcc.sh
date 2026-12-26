#!/usr/bin/env bash
#
# Build a cross toolchain for axiomeOS userspace.
#
# The target triple is `x86_64-elf` (a bare-metal ELF target GCC supports
# natively), configured with `--with-sysroot` so the driver finds the
# axiome libc headers/libraries automatically.  Userspace programs can then
# be compiled like a normal hosted system:
#
#   x86_64-elf-gcc foo.c -o foo          # -lc finds sysroot/usr/lib/libc.a
#   make CROSS_PREFIX=$HOME/opt/axiome/bin userspace
#
# No `-ffreestanding -nostdlib -nostartfiles` is required; the gcc driver
# adds crt1.o (_start -> main) + crti/crtn automatically.
#
# Installs into $PREFIX (default $HOME/opt/axiome) alongside the existing
# $HOME/opt/cross freestanding x86_64-elf toolchain; the two coexist.
#
#   make toolchain          # build it
#   make CROSS_PREFIX=$HOME/opt/axiome/bin CROSS_TRIPLE=x86_64-elf userspace
#
set -euo pipefail

: "${TARGET:=x86_64-elf}"
: "${PREFIX:=$HOME/opt/axiome}"
: "${SYSROOT:=$PREFIX/$TARGET/sysroot}"
: "${BINUTILS_VER:=2.43.1}"
: "${GCC_VER:=14.2.0}"
: "${JOBS:=$(nproc)}"
: "${WORK_DIR:=$HOME/src/axiome-cross-build}"
: "${REPO_ROOT:=$(cd "$(dirname "$0")/.." && pwd)}"

PROTO="https://"
GNU_MIRROR="${PROTO}ftp.gnu.org/gnu"

PATH="$PREFIX/bin:$PATH"
export PATH

mkdir -p "$WORK_DIR" "$PREFIX"
cd "$WORK_DIR"

STAMP_DIR="$WORK_DIR/.stamps"
mkdir -p "$STAMP_DIR"

stamp_done() { touch "$STAMP_DIR/$1"; }
stamp_is_done() { [ -f "$STAMP_DIR/$1" ]; }

LIBC_DIR="$REPO_ROOT/userspace/libc"

# ---------------------------------------------------------------------------
# Stage 1: sources
# ---------------------------------------------------------------------------
if ! stamp_is_done sources; then
    echo "==> [1/6] Downloading binutils ${BINUTILS_VER} and GCC ${GCC_VER} ..."
    curl -fL -o "binutils-${BINUTILS_VER}.tar.xz" \
        "${GNU_MIRROR}/binutils/binutils-${BINUTILS_VER}.tar.xz"
    curl -fL -o "gcc-${GCC_VER}.tar.xz" \
        "${GNU_MIRROR}/gcc/gcc-${GCC_VER}/gcc-${GCC_VER}.tar.xz"
    tar -xf "binutils-${BINUTILS_VER}.tar.xz"
    tar -xf "gcc-${GCC_VER}.tar.xz"
    (cd "gcc-${GCC_VER}" && ./contrib/download_prerequisites)
    stamp_done sources
fi

# ---------------------------------------------------------------------------
# Stage 2: binutils (x86_64-elf is natively supported; no config.sub patch)
# ---------------------------------------------------------------------------
if ! stamp_is_done binutils; then
    echo "==> [2/6] Building binutils for ${TARGET} ..."
    rm -rf build-binutils
    mkdir -p build-binutils && cd build-binutils
    ../binutils-${BINUTILS_VER}/configure \
        --target="$TARGET" \
        --prefix="$PREFIX" \
        --with-sysroot="$SYSROOT" \
        --disable-nls \
        --disable-werror
    make -j"$JOBS"
    make install
    cd "$WORK_DIR"
    stamp_done binutils
fi

# ---------------------------------------------------------------------------
# Stage 3: install axiome libc headers into $SYSROOT/usr/include.
# Must run BEFORE the bootstrap gcc, whose fixincludes step scans the
# sysroot headers.
# ---------------------------------------------------------------------------
if ! stamp_is_done libc-headers; then
    echo "==> [3/6] Installing axiome libc headers to ${SYSROOT}/usr/include ..."
    mkdir -p "$SYSROOT/usr/include"
    # Copy the whole tree (including any subdirs such as sys/) so that
    # headers like <sys/types.h> are available to the cross compiler.
    cp -r "$LIBC_DIR"/. "$SYSROOT/usr/include/"
    stamp_done libc-headers
fi

# ---------------------------------------------------------------------------
# Stage 4: bootstrap GCC (C only, --without-headers) + target libgcc
# ---------------------------------------------------------------------------
if ! stamp_is_done gcc-bootstrap; then
    echo "==> [4/6] Building bootstrap gcc (${TARGET}, C, no headers) ..."
    rm -rf build-gcc-bootstrap
    mkdir -p build-gcc-bootstrap && cd build-gcc-bootstrap
    ../gcc-${GCC_VER}/configure \
        --target="$TARGET" \
        --prefix="$PREFIX" \
        --with-sysroot="$SYSROOT" \
        --disable-nls \
        --disable-werror \
        --enable-languages=c \
        --without-headers \
        --enable-initfini-array \
        --disable-libgcov
    make -j"$JOBS" all-gcc all-target-libgcc
    make install-gcc install-target-libgcc
    cd "$WORK_DIR"
    stamp_done gcc-bootstrap
fi

# ---------------------------------------------------------------------------
# Stage 5: build axiome libc.a + crt1/crti/crtn with the bootstrap compiler
# ---------------------------------------------------------------------------
if ! stamp_is_done libc; then
    echo "==> [5/6] Building axiome libc for ${TARGET} ..."
    rm -rf build-libc
    mkdir -p build-libc && cd build-libc
    CC="$TARGET-gcc"
    # NOTE: axiome userspace is loaded at a fixed high address
    # (USERSPACE_BASE = 0x10000000000) by the kernel ELF loader, which maps
    # PT_LOAD segments at their p_vaddr and does not relocate.  -mcmodel=small
    # emits 32-bit absolute relocations that cannot reach 1 TiB, and -fPIC
    # emits GOT relocations that the static link cannot resolve.  -mcmodel=large
    # (64-bit absolute addressing, no -fPIC) is what makes static -lc linking
    # at USERSPACE_BASE work.
    $CC -ffreestanding -nostdlib -fno-builtin -fno-stack-protector \
        -mcmodel=large -mno-red-zone -O2 -pipe \
        -I"$SYSROOT/usr/include" \
        -c "$LIBC_DIR/errno.c" "$LIBC_DIR/string.c" "$LIBC_DIR/stdlib.c" \
        "$LIBC_DIR/stdio.c" "$LIBC_DIR/syscall.c" "$LIBC_DIR/signal.c" \
        "$LIBC_DIR/time.c" "$LIBC_DIR/getopt.c" "$LIBC_DIR/fnmatch.c" \
        "$LIBC_DIR/utf8.c"
    # crt0.c provides _start -> main; install as crt0.o (the name the gcc
    # driver adds by default) so plain `foo.c` links without -nostartfiles.
    $CC -ffreestanding -nostdlib -fno-builtin -fno-stack-protector \
        -mcmodel=large -mno-red-zone -O2 -pipe \
        -I"$SYSROOT/usr/include" \
        -c "$LIBC_DIR/crt0.c" -o crt0.o
    cp crt0.o crt1.o
    # crti / crtn: empty init/fini so default linking works.
    printf '.text\n.globl _init\n.type _init,@function\n_init:\n\tretq\n.size _init,.-_init\n.previous\n' > crti.S
    printf '.text\n.globl _fini\n.type _fini,@function\n_fini:\n\tretq\n.size _fini,.-_fini\n.previous\n' > crtn.S
    $TARGET-as -o crti.o crti.S
    $TARGET-as -o crtn.o crtn.S
    $TARGET-ar rcs libc.a *.o
    mkdir -p "$SYSROOT/usr/lib"
    cp libc.a crt0.o crt1.o crti.o crtn.o "$SYSROOT/usr/lib/"
    cd "$WORK_DIR"
    stamp_done libc
fi

# ---------------------------------------------------------------------------
# Stage 6: final GCC (C and C++, --with-sysroot)
# ---------------------------------------------------------------------------
if ! stamp_is_done gcc-final; then
    echo "==> [6/6] Building final gcc (${TARGET}, C+C++, sysroot=${SYSROOT}) ..."
    rm -rf build-gcc-final
    mkdir -p build-gcc-final && cd build-gcc-final
    ../gcc-${GCC_VER}/configure \
        --target="$TARGET" \
        --prefix="$PREFIX" \
        --with-sysroot="$SYSROOT" \
        --disable-nls \
        --disable-werror \
        --enable-languages=c,c++ \
        --enable-initfini-array \
        --disable-libgcov
    make -j"$JOBS" all-gcc all-target-libgcc
    make install-gcc install-target-libgcc
    # libstdc++ is best-effort: axiome's libc is freestanding/minimal, so a
    # full hosted libstdc++ may not port cleanly.  The C compiler is already
    # installed above regardless of this step's outcome.
    if make -j"$JOBS" all-target-libstdc++-v3 >/tmp/opencode/axiome-libstdc++.log 2>&1; then
        make install-target-libstdc++-v3
        echo "    libstdc++ built and installed."
    else
        echo "    libstdc++ build skipped/failed (see /tmp/opencode/axiome-libstdc++.log)."
        echo "    x86_64-elf-gcc (C) is still fully usable."
    fi
    cd "$WORK_DIR"
    stamp_done gcc-final
fi

echo
echo "==> Done. Installed to ${PREFIX}"
echo "    Binaries: ${PREFIX}/bin/${TARGET}-*"
echo "    Sysroot:  ${SYSROOT}"
echo
echo "    Use it:   make CROSS_PREFIX=${PREFIX}/bin CROSS_TRIPLE=x86_64-elf userspace"
echo "    Or:       export PATH=\"${PREFIX}/bin:\$PATH\""
echo "    Test:     ${TARGET}-gcc --version"
echo
echo "    Note: userspace still links with the explicit userspace/link.ld (load"
echo "    address 0x10000000000 = USERSPACE_BASE).  The ELF loader maps segments"
echo "    at their p_vaddr and does not relocate, so binaries must load in the"
echo "    user window.  To drop -ffreestanding/-nostdlib/-nostartfiles, switch to"
echo "    the sysroot headers (so -lc finds sysroot/usr/lib/libc.a) and let the"
echo "    gcc driver add crt1/crti/crtn."
