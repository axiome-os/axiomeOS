#!/usr/bin/env bash
#
# Build a cross toolchain for axiomeOS userspace.
#
# The target triple is `x86_64-elf` (a bare-metal ELF target GCC supports
# natively), configured with `--with-sysroot` so the driver finds the
# axiome libc headers/libraries automatically.  Userspace programs can then
# be compiled like a normal hosted system:
#
#   x86_64-elf-gcc foo.c -o foo          # -lc finds sysroot/usr/lib/libc.so
#                                          (dynamic by default; -static uses
#                                          sysroot/usr/lib/libc.a)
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
# Building a cross toolchain requires the HOST compiler.  The top-level
# Makefile exports CC/CXX/AS/LD pointing at the (not-yet-built) cross tools,
# so unset them here to avoid configure picking up a not-yet-installed
# x86_64-axiome-gcc as the host compiler.
unset CC CXX AS LD AR NM RANLIB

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
# Stage 5: build axiome libc (static libc.a + shared libc.so) with the
# bootstrap compiler
# ---------------------------------------------------------------------------
if ! stamp_is_done libc; then
    echo "==> [5/6] Building axiome libc for ${TARGET} ..."
    rm -rf build-libc
    mkdir -p build-libc && cd build-libc
    CC="$TARGET-gcc"
    # Compile all objects once with -fPIC -mcmodel=large: PIC objects work
    # in both the static archive (libc.a, for -static linking) and the
    # shared object (libc.so, for default dynamic linking).  mcmodel=large
    # is required because axiome userspace loads at USERSPACE_BASE
    # (0x10000000000); small-model 32-bit relocations can't reach it.
    $CC -ffreestanding -nostdlib -fno-builtin -fno-stack-protector \
        -fPIC -mcmodel=large -mno-red-zone -O2 -pipe \
        -I"$SYSROOT/usr/include" \
        -c "$LIBC_DIR/errno.c" "$LIBC_DIR/string.c" "$LIBC_DIR/stdlib.c" \
        "$LIBC_DIR/stdio.c" "$LIBC_DIR/syscall.c" "$LIBC_DIR/signal.c" \
        "$LIBC_DIR/time.c" "$LIBC_DIR/getopt.c" "$LIBC_DIR/fnmatch.c" \
        "$LIBC_DIR/utf8.c"
    # crt0.c provides _start -> main; install as crt0.o so plain `foo.c`
    # links without -nostartfiles.
    $CC -ffreestanding -nostdlib -fno-builtin -fno-stack-protector \
        -fPIC -mcmodel=large -mno-red-zone -O2 -pipe \
        -I"$SYSROOT/usr/include" \
        -c "$LIBC_DIR/crt0.c" -o crt0.o
    cp crt0.o crt1.o
    # crti / crtn: empty init/fini so default linking works.
    printf '.text\n.globl _init\n.type _init,@function\n_init:\n\tretq\n.size _init,.-_init\n.previous\n' > crti.S
    printf '.text\n.globl _fini\n.type _fini,@function\n_fini:\n\tretq\n.size _fini,.-_fini\n.previous\n' > crtn.S
    $TARGET-as -o crti.o crti.S
    $TARGET-as -o crtn.o crtn.S
    # libc object files (library proper — no crt files; those come from
    # STARTFILE_SPEC at link time).
    LIBC_OBJS="errno.o string.o stdlib.o stdio.o syscall.o signal.o \
               time.o getopt.o fnmatch.o utf8.o"
    # Static archive: linked when the user passes -static.
    $TARGET-ar rcs libc.a $LIBC_OBJS
    # Shared object: linked by default (-lc finds libc.so before libc.a).
    # Soname libc.sl so the kernel's dynamic linker resolves DT_NEEDED to
    # Libraries/libc.sl on the root partition.
    $TARGET-ld -shared -T "$REPO_ROOT/userspace/libc.ld" \
        -soname libc.sl -z max-page-size=0x1000 -o libc.so $LIBC_OBJS
    mkdir -p "$SYSROOT/usr/lib"
    cp libc.a libc.so "$SYSROOT/usr/lib/"
    cp crt0.o crt1.o crti.o crtn.o "$SYSROOT/usr/lib/"
    # Also install the crt files into the gcc lib dir so the baked-in
    # STARTFILE_SPEC (absolute paths) finds them at link time.
    mkdir -p "$PREFIX/lib/gcc/$TARGET/$GCC_VER"
    cp crt0.o crti.o crtn.o "$PREFIX/lib/gcc/$TARGET/$GCC_VER/"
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
    # Bake axiome's default specs into gcc itself so plain invocation works:
    #   * cc1:   -mcmodel=large -mno-red-zone   (reach the 1 TiB load address)
    #   * link:  -T <prefix>/lib/gcc/x86_64-elf/<ver>/axiome.ld
    #   * startfile: crt0/crti/crtn (absolute paths, large-model)
    #   * lib:   -lc only (no -lg)
    # Must run before configure/make.
    python3 - "$PREFIX" "$GCC_VER" <<'PY'
import sys
prefix, gcc_ver = sys.argv[1], sys.argv[2]
p = f"../gcc-{gcc_ver}/gcc/gcc.cc"
lines = open(p).read().split("\n")
out = []
i = 0
while i < len(lines):
    ln = lines[i]
    if " %{m*} %{aux-info*}" in ln:
        out.append(ln.replace(" %{m*} %{aux-info*}",
                              " %{m*} %{!mcmodel=*:-mcmodel=large -mno-red-zone} %{aux-info*}"))
    elif ln.startswith("#define LINK_SPEC"):
        out.append('#define LINK_SPEC "%%{!T*:-T %s/lib/gcc/x86_64-elf/%s/axiome.ld} %%{static:-static}"'
                   % (prefix, gcc_ver))
    elif ln.startswith("#define LIB_SPEC"):
        out.append('#define LIB_SPEC "%{!shared:%{!p:%{!pg:-lc}}%{p:-lc_p}%{pg:-lc_p}}"')
    elif ln.startswith("#define STARTFILE_SPEC"):
        out.append('#define STARTFILE_SPEC  \\')
        out.append('  "%s/lib/gcc/x86_64-elf/%s/crt0.o" \\'
                   % (prefix, gcc_ver))
        out.append('  "%s/lib/gcc/x86_64-elf/%s/crti.o" \\'
                   % (prefix, gcc_ver))
        out.append('  "%s/lib/gcc/x86_64-elf/%s/crtn.o"'
                   % (prefix, gcc_ver))
        # Skip the original continuation lines, but keep the #endif.
        i += 1
        while i < len(lines) and not lines[i].startswith("#endif"):
            i += 1
        if i < len(lines):
            out.append(lines[i])  # append #endif
            i += 1  # move past it
            continue  # skip outer i += 1
    else:
        out.append(ln)
    i += 1
open(p, "w").write("\n".join(out))
print("baked axiome specs into gcc.cc")
PY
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

# ---------------------------------------------------------------------------
# Stage 7: copy the axiome linker script into the gcc lib dir so the baked-in
# LINK_SPEC (-T axiome.ld) finds it at link time.
# ---------------------------------------------------------------------------
if ! stamp_is_done specs; then
    echo "==> [7/8] Installing axiome linker script ..."
    mkdir -p "$PREFIX/lib/gcc/$TARGET/$GCC_VER"
    cp "$REPO_ROOT/userspace/link.ld" "$PREFIX/lib/gcc/$TARGET/$GCC_VER/axiome.ld"
    stamp_done specs
fi

# ---------------------------------------------------------------------------
# Stage 8: x86_64-axiome-* aliases (wrapper scripts + binutils symlinks).
#
# All axiome defaults (-mcmodel=large, -T axiome.ld, crt0/crti/crtn, -lc)
# are baked into gcc itself, so the wrappers are thin: they just exec the
# real x86_64-elf-gcc/g++.  The ideal works with no extra flags:
#   x86_64-axiome-gcc -O2 -g wget.c -o wget.elf
# ---------------------------------------------------------------------------
if ! stamp_is_done aliases; then
    echo "==> [8/8] Installing x86_64-axiome-* aliases ..."
    bindir="$PREFIX/bin"
    rm -f "$bindir/x86_64-axiome-gcc" "$bindir/x86_64-axiome-g++"
    for prog in gcc g++; do
        cat > "$bindir/x86_64-axiome-$prog" <<EOF
#!/bin/sh
# x86_64-axiome-$prog: hosted cross compiler for axiomeOS.
# Plain invocation works: x86_64-axiome-$prog -O2 -g wget.c -o wget.elf
# All axiome defaults are baked into gcc itself.
SELF="\$0"
case "\$SELF" in
  */*) ;;
  *) SELF=\$(command -v -- "\$SELF") || exit 1 ;;
esac
DIR=\$(dirname -- "\$SELF")
exec "\$DIR/x86_64-elf-$prog" "\$@"
EOF
        chmod +x "$bindir/x86_64-axiome-$prog"
    done
    # Symlink the binutils (they need no specs).
    for b in ar as ld nm objcopy objdump ranlib readelf strip; do
        ln -sf "$bindir/x86_64-elf-$b" "$bindir/x86_64-axiome-$b"
    done
    stamp_done aliases
fi

echo
echo "==> Done. Installed to ${PREFIX}"
echo "    Binaries: ${PREFIX}/bin/${TARGET}-*  (x86_64-elf, the native GCC triple)"
echo "    Aliases:  ${PREFIX}/bin/x86_64-axiome-gcc/g++  (wrappers; all defaults baked into gcc)"
echo "    Sysroot:  ${SYSROOT}"
echo
echo "    Ideal:    x86_64-axiome-gcc -O2 -g wget.c -o wget.elf   (no extra flags)"
echo "    Use it:   make CROSS_PREFIX=${PREFIX}/bin CROSS_TRIPLE=x86_64-elf userspace"
echo "    Or:       export PATH=\"${PREFIX}/bin:\$PATH\""
echo "    Test:     x86_64-axiome-gcc --version"
echo
echo "    Note: userspace links at USERSPACE_BASE (0x10000000000) via the baked-in"
echo "    -T axiome.ld.  The ELF loader maps segments at their p_vaddr and does"
echo "    not relocate, so binaries must load in the user window."
