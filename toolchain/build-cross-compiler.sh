#!/usr/bin/env bash
set -euo pipefail

# --- Configuration ---
export TARGET="x86_64-elf"          # Change to i686-elf, aarch64-elf, arm-none-eabi, etc.
export PREFIX="$HOME/opt/cross"
export PATH="$PREFIX/bin:$PATH"

BINUTILS_VER="2.43.1"
GCC_VER="14.2.0"
JOBS=$(nproc)

PROTO="https://"
HOST="ftp.gnu."
GNU_MIRROR="${PROTO}${HOST}org/gnu"

WORK_DIR="$HOME/src/cross-build"
mkdir -p "$WORK_DIR" "$PREFIX"
cd "$WORK_DIR"

# --- 1. Download & Extract ---
echo "Downloading sources..."
curl -fLO "${GNU_MIRROR}/binutils/binutils-${BINUTILS_VER}.tar.xz"
curl -fLO "${GNU_MIRROR}/gcc/gcc-${GCC_VER}/gcc-${GCC_VER}.tar.xz"

tar -xf "binutils-${BINUTILS_VER}.tar.xz"
tar -xf "gcc-${GCC_VER}.tar.xz"

# Download GMP, MPFR, MPC, and ISL automatically
cd "gcc-${GCC_VER}"
./contrib/download_prerequisites
cd "$WORK_DIR"

# --- 2. Build Binutils ---
echo "Building Binutils..."
mkdir -p build-binutils && cd build-binutils
"../binutils-${BINUTILS_VER}/configure" \
    --target="$TARGET" \
    --prefix="$PREFIX" \
    --with-sysroot \
    --disable-nls \
    --disable-werror
make -j"$JOBS"
make install
cd "$WORK_DIR"

# --- 3. Build GCC ---
echo "Building GCC..."
mkdir -p build-gcc && cd build-gcc
"../gcc-${GCC_VER}/configure" \
    --target="$TARGET" \
    --prefix="$PREFIX" \
    --disable-nls \
    --enable-languages=c,c++ \
    --without-headers \
    --enable-initfini-array
make -j"$JOBS" all-gcc
make -j"$JOBS" all-target-libgcc
make install-gcc
make install-target-libgcc

echo "Done! Add 'export PATH=\"$PREFIX/bin:\$PATH\"' to your ~/.bashrc or ~/.zshrc."

