REPO_ROOT := $(realpath .)
BUILD_DIR := $(REPO_ROOT)/build

# Tool locations are overridable via environment or command line, e.g.:
#   make CROSS_PREFIX=/opt/axiome/cross/bin
#   make CC=/path/to/x86_64-elf-gcc LD=/path/to/x86_64-elf-ld   (command line only)
#   make OVMF=/path/to/OVMF.fd EFI_PREFIX=/usr SUDO=
PYTHON       ?= python3
# Host toolchain for the native unit tests. `cc`/`c++` resolve to the system
# compiler everywhere (gcc on Linux, clang on macOS, the nix stdenv wrappers
# inside `nix develop`); bare gcc is not present in every environment.
HOSTCC       ?= cc
HOSTCXX      ?= c++
CROSS_TRIPLE ?= x86_64-elf
CROSS_PREFIX ?= $(HOME)/opt/axiome/bin
# OVMF_FD is exported by the nix dev shell (flake.nix).
OVMF         ?= $(if $(OVMF_FD),$(OVMF_FD),/usr/share/ovmf/OVMF.fd)
SUDO         ?= sudo

# The edk2 code image shipped with qemu on macOS is a split firmware that
# `-bios` refuses to load ("could not load PC BIOS"); it has to be exposed as
# a (read-only) pflash device. Linux's combined OVMF.fd works with -bios.
ifeq ($(shell uname -s),Darwin)
OVMF_ARGS    := -drive if=pflash,format=raw,readonly=on,file=$(OVMF)
else
OVMF_ARGS    := -bios $(OVMF)
endif

# Use the cross toolchain from PATH if there is one (nix dev shell),
# otherwise fall back to CROSS_PREFIX.
ifeq ($(shell command -v $(CROSS_TRIPLE)-gcc 2>/dev/null),)
CROSS_BIN := $(CROSS_PREFIX)/
endif

# Cross-compiler for building kernel + userspace (hosted axiome ELFs).
#
# Defaults to the hosted x86_64-elf+sysroot toolchain installed by
# `make toolchain` ($HOME/opt/axiome/bin), so plain `make` builds userspace
# like a normal hosted system (-lc finds sysroot/usr/lib/libc.a, crt0/crti/
# crtn added by the driver via the specs file).  The freestanding toolchain
# at $HOME/opt/cross/bin remains available via
#   make CROSS_PREFIX=$HOME/opt/cross/bin
#
# Do NOT use ?= for these: make predefines CC=cc, CXX=g++, AS=as, LD=ld and
# nix's stdenv exports CC/CXX/AS/LD too, so ?= silently kept the host tools
# (on macOS: Apple's ld, which has no -shared). Only a command-line override
# (make CC=...) replaces the cross tools.
ifeq ($(filter command line override,$(origin CC)),)
CC  := $(CROSS_BIN)$(CROSS_TRIPLE)-gcc
endif
ifeq ($(filter command line override,$(origin CXX)),)
CXX := $(CROSS_BIN)$(CROSS_TRIPLE)-g++
endif
ifeq ($(filter command line override,$(origin AS)),)
AS  := $(CROSS_BIN)$(CROSS_TRIPLE)-as
endif
ifeq ($(filter command line override,$(origin LD)),)
LD  := $(CROSS_BIN)$(CROSS_TRIPLE)-ld
endif
# Hand the cross tools to the kernel/ and bootloader/ sub-makes.
export CC CXX AS LD

DEV ?= /dev/sdx
USB_IMG ?= $(BUILD_DIR)/axiome-usb.img

# .aximage staging + build (make aximage RELEASE=0.1.0).
RELEASE ?= 0.1.0
STAGE ?= $(BUILD_DIR)/stage
AXIMAGE ?= $(BUILD_DIR)/axiome.aximage

# QEMU 3D: virtio-gpu VirGL. Requires host virglrenderer + GL display (Linux-like).
# See ~/linux/drivers/gpu/drm/virtio/virtgpu_drv.c:features[] + virtio_has_feature().
# Default is 3D (virgl) like Linux DRM_VIRTIO_GPU_KMS; for 2D fallback:
#   make run-2d                # sdl + virtio-vga (no virgl, no gl)
#   make run QEMU_DISPLAY=sdl QEMU_GPU_DEVICE=virtio-vga
# For Venus/GFXStream (blob): make run QEMU_GPU_DEVICE="virtio-gpu-gl-pci,hostmem=4G,blob=true"
# macOS has no virglrenderer, so it defaults to Cocoa + plain virtio-vga.
ifeq ($(shell uname -s),Darwin)
QEMU_DISPLAY    ?= cocoa
QEMU_GPU_DEVICE ?= virtio-vga
QEMU_DISPLAY_2D ?= cocoa
else
QEMU_DISPLAY    ?= sdl,gl=on
QEMU_GPU_DEVICE ?= virtio-vga-gl
QEMU_DISPLAY_2D ?= sdl
endif
# Linux-like aliases: discrete vs integrated VGA variant
QEMU_GPU_2D ?= virtio-vga

# Logical CPUs presented to QEMU. SMP bring-up is exercised with
# `make run QEMU_CPUS=4` or the `run-smp` convenience target.
QEMU_CPUS ?= 1

# Kernel subsystem configuration is Kconfig-style: edit kernel/.config or run
# `make menuconfig` (see kernel/Kconfig and kernel/configs/axiome_defconfig).
KERNEL_KCONFIG := $(REPO_ROOT)/kernel/Kconfig
KERNEL_KCONFIG_DEFCONFIG := $(REPO_ROOT)/kernel/configs/axiome_defconfig
KERNEL_CONFIG := $(REPO_ROOT)/kernel/.config

# Partition geometry (must stay in sync with tools/mkpart.py).
BOOT_PART_LBA     := 2048
BOOT_PART_SECTORS := 129024
ROOT_PART_LBA     := 131072
ROOT_PART_SECTORS := 393216
DISK_SECTORS      := 524288          # 256 MiB

# Each partition is built as its own artifact, so `make disk.img` only re-runs
# the steps whose inputs actually changed instead of reformatting the whole
# disk from scratch on every edit. disk.img itself is assembled in place with
# `dd conv=notrunc`, so untouched partitions (and any runtime state on them,
# e.g. a user created by the first-boot OOBE) are preserved.
BOOT_FAT  := $(BUILD_DIR)/boot.fat
ROOT_AXFS := $(BUILD_DIR)/root.axfs
DISK_PATH := $(BUILD_DIR)/disk.img

# Host files embedded verbatim via `bin:` lines in root_manifest.txt. When any
# of them changes (a userspace .elf or a .kxt), the ROOT partition rebuilds.
MANIFEST_BINS := $(shell sed -n 's/.*[[:space:]]bin:\([^[:space:]]*\).*/\1/p' root_manifest.txt)

.PHONY: all kernel bootloader userspace toolchain deploy iso run run-2d run-3d run-venus run-iso run-fb run-usb run-smp debug test test-hid clean distclean install disk.img assets aximage installer preconfig menuconfig defconfig olddefconfig FORCE

all: iso

KERNEL_ELF     := $(BUILD_DIR)/kernel/kernel.elf
BOOTLOADER_EFI := $(BUILD_DIR)/bootloader/BOOTX64.EFI

kernel: $(KERNEL_ELF)

bootloader: $(BOOTLOADER_EFI)

# Build the x86_64-axiome cross toolchain (binutils + GCC with sysroot +
# axiome libc headers + static libc). Installs into $HOME/opt/cross beside
# the existing x86_64-elf freestanding toolchain.  Use with
#   make CROSS_TRIPLE=x86_64-axiome userspace
toolchain:
	bash toolchain/build-axiome-gcc.sh

deploy: $(BUILD_DIR)/deploy/aximage $(BUILD_DIR)/deploy/axupdate \
	$(BUILD_DIR)/deploy/axdeploy $(BUILD_DIR)/deploy/axinstaller

# Kconfig-style kernel configuration: kernel/.config is the source of truth.
# A changed .config (or Kconfig/defconfig) re-enters the kernel sub-make even
# when kernel.elf already exists from an unmodified build.
$(KERNEL_CONFIG): $(KERNEL_KCONFIG_DEFCONFIG)
	$(PYTHON) $(REPO_ROOT)/tools/kconfig.py --kconfig $(KERNEL_KCONFIG) \
		--config $@ --defconfig $(KERNEL_KCONFIG_DEFCONFIG) defconfig

menuconfig:
	$(PYTHON) $(REPO_ROOT)/tools/kconfig.py --kconfig $(KERNEL_KCONFIG) \
		--config $(KERNEL_CONFIG) --defconfig $(KERNEL_KCONFIG_DEFCONFIG) menuconfig

defconfig:
	$(PYTHON) $(REPO_ROOT)/tools/kconfig.py --kconfig $(KERNEL_KCONFIG) \
		--config $(KERNEL_CONFIG) --defconfig $(KERNEL_KCONFIG_DEFCONFIG) defconfig

olddefconfig:
	$(PYTHON) $(REPO_ROOT)/tools/kconfig.py --kconfig $(KERNEL_KCONFIG) \
		--config $(KERNEL_CONFIG) --defconfig $(KERNEL_KCONFIG_DEFCONFIG) olddefconfig

# The sub-makes own dependency tracking; the top level only needs to run them
# before anything compares their outputs (the ESP image, the disk image).
$(KERNEL_ELF): userspace include/bootsplash_assets.h \
		$(KERNEL_CONFIG) $(KERNEL_KCONFIG) $(KERNEL_KCONFIG_DEFCONFIG)
	$(MAKE) -C kernel BUILD_DIR=$(BUILD_DIR)/kernel

# Userspace build variables (defined before the target so prerequisites expand at parse time)
USER_PROGS := init hello cat echo sh ls mkdir cp mv rm touch whoami uname \
	login su chmod chown vfs_test ipc_test proc_test driver_test net_test \
	netconfig httpget ntpdate ping \
	nslookup dig ifconfig fetch wget nc telnet arping traceroute \
	kill kxtload kxtunload syslogd oobe date burn forkt \
	axterm evtest axinfo axlogin axoobe axdisplay-server axpanel \
	pwd ps true false sleep test basename dirname rmdir clear nologin \
	reboot poweroff hostname id env seq yes printf head tail wc grep \
	sort uniq cut tr tee xargs cmp stat du df mount umount ln readlink \
	find uptime free which timeout journal truncate fault_test hog wdtest quotatest schedtest \
USER_ELFS := $(addprefix userspace/,$(addsuffix .elf,$(USER_PROGS)))
# The browser UI lives in its own folder under userspace (userspace/axbrowser/).
BROWSER_ELF := userspace/axbrowser/axbrowser.elf
# In-OS deploy tool ELFs (userspace/<tool>.elf).
DEPLOY_ELF_PROGS := axdeploy mkfs_vfat mcopy mmd mkfs_axfs2
DEPLOY_ELFS := $(addprefix userspace/,$(addsuffix .elf,$(DEPLOY_ELF_PROGS)))

USER_BASE_CFLAGS := -ffreestanding -nostdlib -nostartfiles -fno-builtin \
	-fno-stack-protector -fPIC -mcmodel=small -O2 -g -pipe \
	-mno-red-zone -Wall -Wextra -I userspace -I userspace/libaxweb -I userspace/libc -I userspace/libaxw \
	-I userspace/libaluminium -I ports/aluminium/include -I$(REPO_ROOT)/kernel \
	-I ports/freetype-axiome -I ports/freetype/include -DFT2_BUILD_LIBRARY \
	-I userspace/libtls/inc -I userspace/libtls/axiome \
	-I userspace/libquickjs
USER_CFLAGS := $(USER_BASE_CFLAGS) -fpie

LIBC_CFLAGS := $(USER_BASE_CFLAGS) -D__AXIOMEOS__

CRT0_OBJ := $(BUILD_DIR)/user_crt0.o

# Header dependencies for userspace objects: without these, header-only
# changes (syscall.h stat layout, util.h ax_strerror, errno.h additions)
# silently leave stale objects linked into the ELFs.
USER_HEADERS := $(wildcard userspace/libc/*.h userspace/*.h \
	userspace/libaxw/*.h userspace/libaluminium/*.h userspace/axmui/*.h \
	userspace/deploy/*.h)

LIBC_SRCS := userspace/libc/errno.c userspace/libc/string.c \
	userspace/libc/stdlib.c userspace/libc/stdio.c \
	userspace/libc/syscall.c userspace/libc/signal.c \
	userspace/libc/time.c userspace/libc/getopt.c userspace/libc/fnmatch.c \
	userspace/libc/utf8.c userspace/libc/math.c
LIBC_S_ASM := userspace/libc/setjmp.S
LIBC_OBJS := $(patsubst userspace/libc/%.c, $(BUILD_DIR)/libc_%.o, $(LIBC_SRCS))
LIBC_OBJS += $(BUILD_DIR)/libc_setjmp.o
LIBC_SL := userspace/libc.sl

# Deployment library sources (json, tar, deploylib, gpt, mkfs_vfat,
# fatimg, mmd, mcopy, mkfs_axfs2, axfs2_manifest, axdeploy)
# ported into userspace/deploy for the in-OS axdeploy.
DEPLOY_SRCS := userspace/deploy/json.c userspace/deploy/tar.c \
	userspace/deploy/deploylib.c userspace/deploy/gpt.c \
	userspace/deploy/mkfs_vfat.c userspace/deploy/fatimg.c \
	userspace/deploy/mmd.c userspace/deploy/mcopy.c \
	userspace/deploy/mkfs_axfs2.c \
	userspace/deploy/axfs2_manifest.c \
	userspace/deploy/axdeploy.c
DEPLOY_OBJS := $(patsubst userspace/deploy/%.c, $(BUILD_DIR)/deploy/%.o, $(DEPLOY_SRCS))

# axfs2 core sources (fs/axfs2/core/*.c) linked by the in-OS
# mkfs_axfs2 tool.
AXFS2_CORE_SRCS := $(wildcard fs/axfs2/core/*.c)
AXFS2_CORE_OBJS := $(patsubst fs/axfs2/core/%.c, $(BUILD_DIR)/deploy/axfs2_core/%.o, $(AXFS2_CORE_SRCS))

# Include dirs for the axfs2 format, storage and core headers.
AXFS2_CORE_INC := -I$(REPO_ROOT)/fs/axfs2/format \
                   -I$(REPO_ROOT)/fs/axfs2/storage \
                   -I$(REPO_ROOT)/fs/axfs2/core

LIB_ALUMINIUM_OBJS := \
	$(BUILD_DIR)/libaluminium_aluminium.o \
	$(BUILD_DIR)/libaluminium_core.o \
	$(BUILD_DIR)/libaluminium_backend.o \
	$(BUILD_DIR)/libaluminium_sync.o \
	$(BUILD_DIR)/libaluminium_ext.o \
	$(BUILD_DIR)/libaluminium_software.o \
	$(BUILD_DIR)/libaluminium_axiome.o
LIB_ALUMINIUM_SL := userspace/libaluminium.sl
LIB_FREETYPE_SL := userspace/libfreetype.sl
LIB_TLS_SL := userspace/libtls.sl

# ---- BearSSL TLS library (userspace/libtls) ----
# BearSSL sources are compiled verbatim from userspace/libtls/src; the
# axiomeOS-specific glue (entropy seeder, trust anchors) lives in
# userspace/libtls/axiome.
BEARSSL_SRCS := $(shell find userspace/libtls/src -name '*.c')
BEARSSL_OBJS := $(patsubst userspace/libtls/src/%.c,$(BUILD_DIR)/tls/%.o,$(BEARSSL_SRCS))
TLS_AXIOME_SRCS := userspace/libtls/axiome/sysrng.c \
                   userspace/libtls/axiome/tls_pem.c
TLS_AXIOME_OBJS := $(patsubst userspace/libtls/axiome/%.c,$(BUILD_DIR)/tls_axiome/%.o,$(TLS_AXIOME_SRCS))
TLS_CFLAGS := $(USER_BASE_CFLAGS) \
	-I userspace/libtls/inc -I userspace/libtls/src -I userspace/libc \
	-I userspace/libtls/axiome \
	-DBR_USE_UNIX_TIME=1

LIB_AXW_OBJ := $(BUILD_DIR)/libaxw_axw-client.o

# libaxweb — the portable browser engine (userspace/libaxweb/*/).
# Exclude Linux-only platform/text backends (built via Makefile.linux).
LIB_AXWEB_SRCS := $(shell find userspace/libaxweb -name '*.c' ! -name 'platform_linux.c' ! -name 'text_linux.c')
LIB_AXWEB_OBJS := $(patsubst userspace/libaxweb/%.c,$(BUILD_DIR)/libaxweb/%.o,$(LIB_AXWEB_SRCS))

# quickjs-ng JavaScript engine (pinned at v0.19.0, userspace/libquickjs/).
# Core engine objects needed to embed a JS runtime in the browser.
LIB_QUICKJS_SRCS := \
	userspace/libquickjs/quickjs.c \
	userspace/libquickjs/libregexp.c \
	userspace/libquickjs/libunicode.c \
	userspace/libquickjs/dtoa.c
LIB_QUICKJS_OBJS := $(patsubst userspace/libquickjs/%.c,$(BUILD_DIR)/libquickjs/%.o,$(LIB_QUICKJS_SRCS))

AXMUI_SRCS := userspace/axmui/axmui.c
AXMUI_OBJS := $(patsubst userspace/axmui/%.c, $(BUILD_DIR)/axmui/%.o, $(AXMUI_SRCS))
FT_FONT_OBJ := $(BUILD_DIR)/axmui/ft_font.o
AXMU_OBJS := $(AXMUI_OBJS) $(FT_FONT_OBJ)
AXMU_SL := userspace/axmui.sl

FT_CFLAGS := $(USER_BASE_CFLAGS) -DFT_CONFIG_MODULES_H='<freetype/config/ftmodule.h>' -I ports/freetype-axiome -I ports/freetype/include -DFT2_BUILD_LIBRARY

USER_BASE_CFLAGS := -ffreestanding -nostdlib -nostartfiles -fno-builtin \
	-fno-stack-protector -fPIC -mcmodel=small -O2 -g -pipe \
	-mno-red-zone -Wall -Wextra -I userspace -I userspace/libaxweb -I userspace/libc -I userspace/libaxw \
	-I userspace/libaluminium -I ports/aluminium/include -I$(REPO_ROOT)/kernel \
	-I ports/freetype-axiome -I ports/freetype/include -DFT2_BUILD_LIBRARY \
	-I userspace/libtls/inc -I userspace/libtls/axiome \
	-I userspace/libquickjs
USER_CFLAGS := $(USER_BASE_CFLAGS) -fpie

# When userspace is built with the hosted x86_64-elf+sysroot toolchain
# ($HOME/opt/axiome, installed by `make toolchain`), compile like a normal
# hosted system: plain #include <...>, the gcc driver adds crt0/crti/crtn and
# -lc (the static sysroot libc.a), and segments load at USERSPACE_BASE
# (0x10000000000).  No -ffreestanding/-nostdlib/-nostartfiles/-fpie required.
ifeq ($(findstring axiome,$(CROSS_PREFIX)),axiome)
AXIOME_HOSTED := 1
USER_BASE_CFLAGS := -mcmodel=large -mno-red-zone -fno-builtin -fno-stack-protector \
	-O2 -g -pipe -Wall -Wextra -I userspace -I userspace/libaxweb -I userspace/libc -I userspace/libaxw \
	-I userspace/libaluminium -I ports/aluminium/include -I$(REPO_ROOT)/kernel \
	-I ports/freetype-axiome -I ports/freetype/include -DFT2_BUILD_LIBRARY \
	-I userspace/libtls/inc -I userspace/libtls/axiome \
	-I userspace/libquickjs
USER_CFLAGS := $(USER_BASE_CFLAGS)
LIBC_CFLAGS := $(USER_BASE_CFLAGS) -D__AXIOMEOS__
# All axiome defaults (-mcmodel=large, -T userspace/link.ld, crt0/crti/crtn,
# -lc) are baked into the gcc driver itself (see toolchain/build-axiome-gcc.sh),
# so linking through the plain gcc driver produces a DYNAMIC axiome ELF by
# default: -lc finds sysroot/usr/lib/libc.so (shared) before libc.a.  Pass
# -static for a static binary.  -specs= is no longer needed.
USER_LD := $(CC)
# GUI shared libraries are passed as explicit file paths (gcc can't find
# .sl files with -l).  --as-needed (added at the link rule) keeps DT_NEEDED
# limited to the libraries the program actually consumes.
AXIOME_HOSTED_LIBS := $(LIBC_SL) $(LIB_ALUMINIUM_SL) $(AXMU_SL) $(LIB_FREETYPE_SL)
else
USER_LD := $(LD)
endif

ifeq ($(AXIOME_HOSTED),1)
# Hosted toolchain: build the shared libraries too (installed to the root
# partition by root_manifest.txt as Libraries/*.sl).  Linking is dynamic by
# default: the gcc driver adds -lc which finds sysroot/usr/lib/libc.so.
# Pass -static for a static binary.
userspace: $(USER_ELFS) $(BROWSER_ELF) $(DEPLOY_ELFS) $(LIBC_SL) $(LIB_ALUMINIUM_SL) $(AXMU_SL) $(LIB_FREETYPE_SL) $(LIB_TLS_SL)
else
userspace: $(USER_ELFS) $(BROWSER_ELF) $(DEPLOY_ELFS) $(LIBC_SL) $(LIB_ALUMINIUM_SL) $(AXMU_SL) $(LIB_FREETYPE_SL) $(LIB_TLS_SL)
endif
	@:

$(BUILD_DIR)/user_crt0.o: userspace/libc/crt0.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD_DIR)/libc_%.o: userspace/libc/%.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD_DIR)/libc_setjmp.o: userspace/libc/setjmp.S $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(LIB_AXW_OBJ): userspace/libaxw/axw-client.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -I userspace/libaxw -c $< -o $@

$(LIB_AXWEB_OBJS): $(BUILD_DIR)/libaxweb/%.o: userspace/libaxweb/%.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -c $< -o $@

# quickjs-ng engine objects.
$(LIB_QUICKJS_OBJS): $(BUILD_DIR)/libquickjs/%.o: userspace/libquickjs/%.c
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -I userspace/libquickjs -c $< -o $@

$(AXMUI_OBJS): $(BUILD_DIR)/axmui/%.o: userspace/axmui/%.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD_DIR)/axmui/ft_font.o: userspace/ft_font.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(FT_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c -o $@ $<

$(AXMU_SL): $(AXMU_OBJS) userspace/axmui.ld $(LIB_FREETYPE_SL)
	@mkdir -p $(@D)
	$(LD) -shared -T userspace/axmui.ld --hash-style=sysv \
		-soname axmui.sl -z max-page-size=0x1000 -o $@ $(AXMU_OBJS) $(LIB_FREETYPE_SL)

$(LIBC_SL): $(LIBC_OBJS) userspace/libc.ld
	@mkdir -p $(@D)
	$(LD) -shared -T userspace/libc.ld --hash-style=sysv \
		-soname libc.sl -z max-page-size=0x1000 -o $@ $(LIBC_OBJS)

$(BUILD_DIR)/libaluminium_aluminium.o: userspace/libaluminium/aluminium.c
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

ALUMINIUM_INC := -I ports/aluminium/include -I ports/aluminium/include/aluminium -I ports/aluminium/src

$(BUILD_DIR)/libaluminium_core.o: ports/aluminium/src/core.c
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(ALUMINIUM_INC) -c $< -o $@

$(BUILD_DIR)/libaluminium_backend.o: ports/aluminium/src/backend.c
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(ALUMINIUM_INC) -c $< -o $@

$(BUILD_DIR)/libaluminium_sync.o: ports/aluminium/src/sync.c
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(ALUMINIUM_INC) -c $< -o $@

$(BUILD_DIR)/libaluminium_ext.o: ports/aluminium/src/ext.c
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(ALUMINIUM_INC) -c $< -o $@

$(BUILD_DIR)/libaluminium_software.o: ports/aluminium/backends/software/aluminium_software.c
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(ALUMINIUM_INC) -c $< -o $@

$(BUILD_DIR)/libaluminium_axiome.o: ports/aluminium/backends/axiome/aluminium_axiome.c ports/aluminium/backends/axiome/aluminium_axiome.h
	@mkdir -p $(@D)
	$(CC) $(LIBC_CFLAGS) $(ALUMINIUM_INC) -c $< -o $@

$(LIB_ALUMINIUM_SL): $(LIB_ALUMINIUM_OBJS) userspace/libaluminium.ld
	@mkdir -p $(@D)
	$(LD) -shared -T userspace/libaluminium.ld --hash-style=sysv \
		-soname libaluminium.sl -z max-page-size=0x1000 -o $@ $(LIB_ALUMINIUM_OBJS)

# FreeType shared library (ports/freetype pinned at VER-2-15-0; config in
# ports/freetype-axiome disables zlib/bzip2/png/harfbuzz/iconv and enables
# only the TrueType driver + smooth/alpha8 rasterizer).
FREETYPE_CFLAGS := $(LIBC_CFLAGS) -DFT2_BUILD_LIBRARY \
	-I ports/freetype-axiome -I ports/freetype/include

FREETYPE_SRCS := \
	ports/freetype/src/base/ftbase.c \
	ports/freetype/src/base/ftbitmap.c \
	ports/freetype/src/base/ftdebug.c \
	ports/freetype/src/base/ftinit.c \
	ports/freetype/src/base/ftglyph.c \
	ports/freetype/src/base/ftmm.c \
	ports/freetype/src/base/ftsystem.c \
	ports/freetype/src/autofit/autofit.c \
	ports/freetype/src/raster/raster.c \
	ports/freetype/src/smooth/smooth.c \
	ports/freetype/src/sfnt/sfnt.c \
	ports/freetype/src/truetype/truetype.c
FREETYPE_OBJS := $(patsubst ports/freetype/%.c,$(BUILD_DIR)/freetype/%.o,$(FREETYPE_SRCS))

$(FREETYPE_OBJS): $(BUILD_DIR)/freetype/%.o: ports/freetype/%.c
	@mkdir -p $(@D)
	$(CC) $(FREETYPE_CFLAGS) -MMD -MP -MF $(@:.o=.d) -c -o $@ $<

$(LIB_FREETYPE_SL): $(FREETYPE_OBJS) userspace/libfreetype.ld
	@mkdir -p $(@D)
	$(LD) -shared -T userspace/libfreetype.ld --hash-style=sysv \
		-soname libfreetype.sl -z max-page-size=0x1000 -o $@ $(FREETYPE_OBJS)

-include $(FREETYPE_OBJS:.o=.d)

# BearSSL source objects (preserve src/ subdirectory layout under build/tls/).
$(BEARSSL_OBJS): $(BUILD_DIR)/tls/%.o: userspace/libtls/src/%.c $(wildcard userspace/libtls/inc/*.h)
	@mkdir -p $(@D)
	$(CC) $(TLS_CFLAGS) -c -o $@ $<

$(TLS_AXIOME_OBJS): $(BUILD_DIR)/tls_axiome/%.o: userspace/libtls/axiome/%.c $(wildcard userspace/libtls/inc/*.h) userspace/libtls/axiome/tls_pem.h
	@mkdir -p $(@D)
	$(CC) $(TLS_CFLAGS) -c -o $@ $<

$(LIB_TLS_SL): $(BEARSSL_OBJS) $(TLS_AXIOME_OBJS) userspace/libtls.ld
	@mkdir -p $(@D)
	$(LD) -shared -T userspace/libtls.ld --hash-style=sysv \
		-soname libtls.sl -z max-page-size=0x1000 -o $@ $(BEARSSL_OBJS) $(TLS_AXIOME_OBJS)

-include $(BEARSSL_OBJS:.o=.d)

# All shared libraries are passed to the linker, but --as-needed keeps
# DT_NEEDED limited to the ones the program actually consumes (symbols it
# references or that its needed libraries require).
ifeq ($(AXIOME_HOSTED),1)
# Hosted toolchain: link dynamically against the sysroot libc.so by default
# (-lc finds shared before static); pass -static for a static binary.  The
# gcc driver adds crt0/crti/crtn and -lc automatically.  GUI shared libs are
# passed as explicit paths; --as-needed drops unused ones from DT_NEEDED.
userspace/%.elf: $(BUILD_DIR)/%_user.o $(LIB_AXW_OBJ) $(LIB_ALUMINIUM_SL) $(AXMU_SL) $(LIB_FREETYPE_SL) $(LIB_TLS_SL)
	@mkdir -p $(@D)
	$(USER_LD) -Wl,--as-needed $(USER_CFLAGS) -o $@ $(filter %.o,$^) $(AXIOME_HOSTED_LIBS) $(LIB_TLS_SL)

# axbrowser links the portable libaxweb engine objects in addition to the
# usual shared libraries.
userspace/axbrowser/axbrowser.elf: $(BUILD_DIR)/axbrowser/axbrowser_user.o \
	$(LIB_AXWEB_OBJS) $(LIB_QUICKJS_OBJS) $(LIB_AXW_OBJ) $(LIB_ALUMINIUM_SL) $(AXMU_SL) \
	$(LIB_FREETYPE_SL) $(LIB_TLS_SL)
	@mkdir -p $(@D)
	$(USER_LD) -Wl,--as-needed $(USER_CFLAGS) -o $@ $(filter %.o,$^) \
		$(AXIOME_HOSTED_LIBS) $(LIB_TLS_SL)
else
userspace/%.elf: $(BUILD_DIR)/%_user.o $(CRT0_OBJ) $(LIBC_SL) $(LIB_ALUMINIUM_SL) $(AXMU_SL) $(LIB_FREETYPE_SL) $(LIB_TLS_SL) $(LIB_AXW_OBJ)
	@mkdir -p $(@D)
	$(LD) -pie -T userspace/link.ld --hash-style=sysv \
		-z max-page-size=0x1000 -e _start --as-needed -o $@ $^

userspace/axbrowser/axbrowser.elf: $(BUILD_DIR)/axbrowser/axbrowser_user.o \
	$(LIB_AXWEB_OBJS) $(LIB_QUICKJS_OBJS) $(CRT0_OBJ) $(LIBC_SL) $(LIB_ALUMINIUM_SL) $(AXMU_SL) \
	$(LIB_FREETYPE_SL) $(LIB_TLS_SL) $(LIB_AXW_OBJ)
	@mkdir -p $(@D)
	$(LD) -pie -T userspace/link.ld --hash-style=sysv \
		-z max-page-size=0x1000 -e _start --as-needed -o $@ $^
endif

$(BUILD_DIR)/%_user.o: userspace/%.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -c $< -o $@
# fetch.c/wget.c #include http_client.c: make it an explicit prerequisite so
# edits to the shared protocol engine relink those binaries.
$(BUILD_DIR)/fetch_user.o $(BUILD_DIR)/wget_user.o: userspace/http_client.c

# libtoml (TOML parser for /Applications/*.app Info.toml files).
$(BUILD_DIR)/libtoml.o: userspace/libtoml.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -c $< -o $@

# axpanel links libtoml to parse application bundle metadata.
userspace/axpanel.elf: $(BUILD_DIR)/libtoml.o

$(BUILD_DIR)/deploy/%.o: userspace/deploy/%.c $(USER_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -I userspace/deploy $(AXFS2_CORE_INC) -c $< -o $@

# axfs2 core objects (fs/axfs2/core/*.c) for the in-OS mkfs_axfs2.
$(BUILD_DIR)/deploy/axfs2_core/%.o: fs/axfs2/core/%.c
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) $(AXFS2_CORE_INC) -c $< -o $@

# In-OS deploy tool ELFs (cross link step). Each tool links its
# own object plus the objects it needs, with crt0 and the
# userspace libc (the same link recipe as userspace/%.elf).
AXDEPLOY_ELF_OBJS := $(BUILD_DIR)/deploy/axdeploy.o \
	$(BUILD_DIR)/deploy/deploylib.o \
	$(BUILD_DIR)/deploy/gpt.o \
	$(BUILD_DIR)/deploy/json.o \
	$(BUILD_DIR)/deploy/tar.o \
	$(BUILD_DIR)/deploy/axfs2_manifest.o
MKSFVFAT_ELF_OBJS := $(BUILD_DIR)/deploy/mkfs_vfat.o
MCOPY_ELF_OBJS := $(BUILD_DIR)/deploy/mcopy.o $(BUILD_DIR)/deploy/fatimg.o
MMD_ELF_OBJS := $(BUILD_DIR)/deploy/mmd.o $(BUILD_DIR)/deploy/fatimg.o
MKFSAXFS2_ELF_OBJS := $(BUILD_DIR)/deploy/mkfs_axfs2.o \
	$(BUILD_DIR)/deploy/axfs2_core/volume.o \
	$(BUILD_DIR)/deploy/axfs2_core/dir.o \
	$(BUILD_DIR)/deploy/axfs2_core/extent_tree.o \
	$(BUILD_DIR)/deploy/axfs2_core/file.o

ifeq ($(AXIOME_HOSTED),1)
userspace/axdeploy.elf: $(AXDEPLOY_ELF_OBJS) $(AXIOME_HOSTED_LIBS)
	@mkdir -p $(@D)
	$(USER_LD) -Wl,--as-needed $(USER_CFLAGS) -o $@ $^ $(AXIOME_HOSTED_LIBS)
else
userspace/axdeploy.elf: $(AXDEPLOY_ELF_OBJS) $(CRT0_OBJ) $(LIBC_SL)
	@mkdir -p $(@D)
	$(LD) -pie -T userspace/link.ld --hash-style=sysv \
		-z max-page-size=0x1000 -e _start --as-needed -o $@ $^
endif

ifeq ($(AXIOME_HOSTED),1)
userspace/mkfs_vfat.elf: $(MKSFVFAT_ELF_OBJS) $(AXIOME_HOSTED_LIBS)
	@mkdir -p $(@D)
	$(USER_LD) -Wl,--as-needed $(USER_CFLAGS) -o $@ $^ $(AXIOME_HOSTED_LIBS)
else
userspace/mkfs_vfat.elf: $(MKSFVFAT_ELF_OBJS) $(CRT0_OBJ) $(LIBC_SL)
	@mkdir -p $(@D)
	$(LD) -pie -T userspace/link.ld --hash-style=sysv \
		-z max-page-size=0x1000 -e _start --as-needed -o $@ $^
endif

ifeq ($(AXIOME_HOSTED),1)
userspace/mcopy.elf: $(MCOPY_ELF_OBJS) $(AXIOME_HOSTED_LIBS)
	@mkdir -p $(@D)
	$(USER_LD) -Wl,--as-needed $(USER_CFLAGS) -o $@ $^ $(AXIOME_HOSTED_LIBS)
else
userspace/mcopy.elf: $(MCOPY_ELF_OBJS) $(CRT0_OBJ) $(LIBC_SL)
	@mkdir -p $(@D)
	$(LD) -pie -T userspace/link.ld --hash-style=sysv \
		-z max-page-size=0x1000 -e _start --as-needed -o $@ $^
endif

ifeq ($(AXIOME_HOSTED),1)
userspace/mmd.elf: $(MMD_ELF_OBJS) $(AXIOME_HOSTED_LIBS)
	@mkdir -p $(@D)
	$(USER_LD) -Wl,--as-needed $(USER_CFLAGS) -o $@ $^ $(AXIOME_HOSTED_LIBS)
else
userspace/mmd.elf: $(MMD_ELF_OBJS) $(CRT0_OBJ) $(LIBC_SL)
	@mkdir -p $(@D)
	$(LD) -pie -T userspace/link.ld --hash-style=sysv \
		-z max-page-size=0x1000 -e _start --as-needed -o $@ $^
endif

ifeq ($(AXIOME_HOSTED),1)
userspace/mkfs_axfs2.elf: $(MKFSAXFS2_ELF_OBJS) $(AXIOME_HOSTED_LIBS)
	@mkdir -p $(@D)
	$(USER_LD) -Wl,--as-needed $(USER_CFLAGS) -o $@ $^ $(AXIOME_HOSTED_LIBS)
else
userspace/mkfs_axfs2.elf: $(MKFSAXFS2_ELF_OBJS) $(CRT0_OBJ) $(LIBC_SL)
	@mkdir -p $(@D)
	$(LD) -pie -T userspace/link.ld --hash-style=sysv \
		-z max-page-size=0x1000 -e _start --as-needed -o $@ $^
endif

# Host-side AXFS2 formatter (enhanced to take a disk image + offset).
$(BUILD_DIR)/kernel/mkfs_axfs2: tools/mkfs_axfs2.c \
	fs/axfs2/core/volume.c fs/axfs2/core/dir.c fs/axfs2/core/file.c \
	fs/axfs2/core/extent_tree.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/format/dir.h \
	fs/axfs2/format/extent.h fs/axfs2/format/extent_leaf.h \
	fs/axfs2/format/extent_index.h \
	fs/axfs2/storage/block_io.h \
	fs/axfs2/core/volume.h fs/axfs2/core/dir_tree.h \
	fs/axfs2/core/file.h fs/axfs2/core/extent_tree.h
	@mkdir -p $(dir $@)
	$(HOSTCC) -O2 -Wall \
		-I$(REPO_ROOT)/fs/axfs2/format -I$(REPO_ROOT)/fs/axfs2/storage \
		-I$(REPO_ROOT)/fs/axfs2/core -o $@ $^

# The UEFI loader binary. Rebuilt by the bootloader sub-make when any of its
# sources or the shared splash headers change.
$(BOOTLOADER_EFI): $(wildcard bootloader/*.c bootloader/*.h bootloader/Makefile include/axboot.h) \
		include/bootsplash.h include/bootsplash_assets.h
	$(MAKE) -C bootloader

iso: $(BOOT_FAT)
	rm -rf $(BUILD_DIR)/isowork
	mkdir -p $(BUILD_DIR)/isowork
	cp $(BOOT_FAT) $(BUILD_DIR)/isowork/esp.img
	xorriso -as mkisofs -R -f -e esp.img -no-emul-boot \
		-o $(BUILD_DIR)/axiome.iso $(BUILD_DIR)/isowork 2>/dev/null

# Installation media (UEFI ISO) built from the .aximage.
installer: $(AXIMAGE) $(BOOT_FAT) $(BUILD_DIR)/deploy/axinstaller \
		$(BUILD_DIR)/deploy/axdeploy $(BUILD_DIR)/deploy/axupdate
	rm -rf $(BUILD_DIR)/mediastage
	mkdir -p $(BUILD_DIR)/mediastage
	$(BUILD_DIR)/deploy/axinstaller stage \
		--image $(AXIMAGE) \
		--boot-image $(BOOT_FAT) \
		--axdeploy $(BUILD_DIR)/deploy/axdeploy \
		--axupdate $(BUILD_DIR)/deploy/axupdate \
		--output $(BUILD_DIR)/mediastage
	xorriso -as mkisofs -R -f -e esp.img -no-emul-boot \
		-o $(BUILD_DIR)/axiome-installer.iso $(BUILD_DIR)/mediastage

# BOOT partition: a FAT32 ESP image holding the UEFI bootloader and the
# kernel. Rebuilt when either of them changes. The bootloader reads
# \kernel.elf from the volume root via SimpleFileSystem.
$(BOOT_FAT): $(BUILD_DIR)/kernel/kernel.elf $(BUILD_DIR)/bootloader/BOOTX64.EFI config/axboot.cfg
	@mkdir -p $(dir $@)
	rm -f $@
	dd if=/dev/zero of=$@ bs=512 count=$(BOOT_PART_SECTORS) 2>/dev/null
	mformat -F -i $@ -v BOOT ::
	mcopy -i $@ $(BUILD_DIR)/kernel/kernel.elf ::kernel.elf
	mcopy -i $@ config/axboot.cfg ::axboot.cfg
	mmd -i $@ ::EFI ::EFI/BOOT
	mcopy -i $@ $(BUILD_DIR)/bootloader/BOOTX64.EFI ::EFI/BOOT/BOOTX64.EFI

# ROOT partition: a standalone AXFS2 volume populated from the manifest.
# mkfs_axfs2 gets offset 0 because this file *is* the whole partition.
$(ROOT_AXFS): $(BUILD_DIR)/kernel/mkfs_axfs2 root_manifest.txt $(MANIFEST_BINS)
	@mkdir -p $(dir $@)
	rm -f $@
	dd if=/dev/zero of=$@ bs=512 count=$(ROOT_PART_SECTORS) 2>/dev/null
	$(BUILD_DIR)/kernel/mkfs_axfs2 $@ 0 root_manifest.txt

# Preconfiguration disk image: boot partition (boot.fat) + axfs2 root
# (build/preconfig.axfs) built from preconfig.manifest (Binaries/
# axinstall, Binaries/axdeploy, Binaries/mkfs_vfat, Binaries/mcopy,
# Binaries/mmd, Binaries/mkfs_axfs2, Binaries/axdisplay-server,
# Binaries/init ->
# init.elf, Libraries/libc.sl, Libraries/axmui.sl,
# System/Configuration/axiome-init.conf, images/axiomeOS.aximage).
PRECONFIG_AXFS := $(BUILD_DIR)/preconfig.axfs
PRECONFIG_IMG := $(BUILD_DIR)/preconfig.img

$(PRECONFIG_AXFS): $(BUILD_DIR)/kernel/mkfs_axfs2 preconfig.manifest \
		userspace/init.elf userspace/axinstall.elf \
		userspace/axdisplay-server.elf userspace/axmui.sl \
		config/axiome-install.conf $(AXIMAGE) \
		userspace/axdeploy.elf userspace/mkfs_vfat.elf \
		userspace/mcopy.elf userspace/mmd.elf \
		userspace/mkfs_axfs2.elf
	@mkdir -p $(@D)
	rm -f $@
	dd if=/dev/zero of=$@ bs=512 count=$(ROOT_PART_SECTORS) 2>/dev/null
	$(BUILD_DIR)/kernel/mkfs_axfs2 $@ 0 preconfig.manifest

$(PRECONFIG_IMG): $(BOOT_FAT) $(PRECONFIG_AXFS) tools/mkpart.py
	@mkdir -p $(@D)
	rm -f $@
	dd if=/dev/zero of=$@ bs=512 count=$(DISK_SECTORS) 2>/dev/null
	$(PYTHON) tools/mkpart.py $@
	dd if=$(BOOT_FAT) of=$@ bs=512 seek=$(BOOT_PART_LBA) conv=notrunc 2>/dev/null
	dd if=$(PRECONFIG_AXFS) of=$@ bs=512 seek=$(ROOT_PART_LBA) conv=notrunc 2>/dev/null

# Preconfiguration environment disk image (boot + preconfig system).
preconfig: $(PRECONFIG_IMG)

# Assemble a 256MB MBR disk:
#   * partition 0: FAT32 ESP "BOOT" (LBA 2048) holding EFI/BOOT/BOOTX64.EFI
#     and kernel.elf at the volume root
#   * partition 1: axiomefs "ROOT" (LBA 131072) populated from root_manifest.txt
# The disk image is only zeroed/partitioned when missing or when mkpart.py
# changed; existing partitions are overlaid into it only when they changed.
#
# Staleness is tracked with per-partition stamp files (build/.stamp-boot,
# build/.stamp-root), NOT with disk.img's mtime: every QEMU run bumps the
# image mtime through guest writes (journal, OOBE), which used to make a
# just-built partition look older than the image and silently skip its
# overlay forever (stale kernel with new userspace). QEMU never touches the
# stamps, so a missed overlay self-heals on the next build.
BOOT_STAMP := $(BUILD_DIR)/.stamp-boot
ROOT_STAMP := $(BUILD_DIR)/.stamp-root
$(DISK_PATH): $(BUILD_DIR)/kernel/mkfs_axfs2 $(BOOT_FAT) $(ROOT_AXFS) tools/mkpart.py
	@mkdir -p $(BUILD_DIR)
	@target=$(DISK_PATH); \
		if [ ! -f "$$target" ] || find tools/mkpart.py -newer "$$target" >/dev/null 2>&1; then \
		printf '%s\n' 'disk.img: creating fresh image + MBR'; \
		dd if=/dev/zero of="$$target" bs=512 count=$(DISK_SECTORS) 2>/dev/null; \
		$(PYTHON) tools/mkpart.py "$$target"; \
		need_boot=1; need_root=1; \
	else \
		need_boot=0; need_root=0; \
	fi; \
	if [ ! -f "$(BOOT_STAMP)" ] || find $(BOOT_FAT) -newer $(BOOT_STAMP) >/dev/null 2>&1; then \
		need_boot=1; \
	fi; \
	if [ ! -f "$(ROOT_STAMP)" ] || find $(ROOT_AXFS) -newer $(ROOT_STAMP) >/dev/null 2>&1; then \
		need_root=1; \
	fi; \
	if [ "$$need_boot" -eq 1 ]; then \
		printf '%s\n' 'disk.img: overlay BOOT partition'; \
		dd if=$(BOOT_FAT) of="$$target" bs=512 seek=$(BOOT_PART_LBA) conv=notrunc 2>/dev/null; \
		touch "$(BOOT_STAMP)"; \
	fi; \
	if [ "$$need_root" -eq 1 ]; then \
		printf '%s\n' 'disk.img: overlay ROOT partition'; \
		dd if=$(ROOT_AXFS) of="$$target" bs=512 seek=$(ROOT_PART_LBA) conv=notrunc 2>/dev/null; \
		touch "$(ROOT_STAMP)"; \
	fi; \
	touch "$$target"

# Regenerate the embedded bootsplash masks from resources/ (checked in, so a
# normal build does not need to run this).
include/bootsplash_assets.h: resources/axiome.svg tools/mkbootassets.py
	$(PYTHON) tools/mkbootassets.py

assets: include/bootsplash_assets.h

# Convenience alias so `make disk.img` / `make run` / `make install` work.
disk.img: $(DISK_PATH)

# Default boot: the axboot UEFI loader on disk.img, straight into OVMF.
# No CD-ROM needed. `run-iso` keeps the ISO path for hardware testing.
run: disk.img
	qemu-system-x86_64 $(OVMF_ARGS) \
		-drive file=$(BUILD_DIR)/disk.img,format=raw,if=ide,index=0,media=disk \
		-m 512M -smp $(QEMU_CPUS) -serial stdio -display $(QEMU_DISPLAY) \
		-device $(QEMU_GPU_DEVICE) \
		-netdev user,id=net0 \
		-device virtio-net-pci,netdev=net0

# Linux-like 2D fallback (no virgl, like DRM_VIRTIO_GPU_KMS=n or VIRGL not offered)
run-2d: disk.img
	qemu-system-x86_64 $(OVMF_ARGS) \
		-drive file=$(BUILD_DIR)/disk.img,format=raw,if=ide,index=0,media=disk \
		-m 512M -smp $(QEMU_CPUS) -serial stdio -display $(QEMU_DISPLAY_2D) \
		-device $(QEMU_GPU_2D) \
		-netdev user,id=net0 \
		-device virtio-net-pci,netdev=net0

# Explicit 3D alias (same as default run, for symmetry)
run-3d: run

# SMP smoke target: 4 logical CPUs (see docs/smp.md).
run-smp: QEMU_CPUS=4
run-smp: run

# Venus/GFXStream blob path (Linux virtio_gpu_object.c blob + host_visible_mm)
# Requires QEMU 6.0+ with -object memory-backend-memfd and hostmem
run-venus: disk.img
	qemu-system-x86_64 $(OVMF_ARGS) \
		-drive file=$(BUILD_DIR)/disk.img,format=raw,if=ide,index=0,media=disk \
		-m 512M -smp $(QEMU_CPUS) -serial stdio -display sdl,gl=on \
		-device virtio-gpu-gl-pci,hostmem=4G,blob=true,venus=true \
		-netdev user,id=net0 \
		-device virtio-net-pci,netdev=net0

run-iso: iso disk.img
	qemu-system-x86_64 $(OVMF_ARGS) \
		-cdrom $(BUILD_DIR)/axiome.iso \
		-drive file=$(BUILD_DIR)/disk.img,format=raw,if=ide,index=0,media=disk \
		-m 512M -smp $(QEMU_CPUS) -serial stdio -display $(QEMU_DISPLAY) \
		-device $(QEMU_GPU_DEVICE) \
		-netdev user,id=net0 \
		-device virtio-net-pci,netdev=net0

run-fb: disk.img
	qemu-system-x86_64 $(OVMF_ARGS) \
		-drive file=$(BUILD_DIR)/disk.img,format=raw,if=ide,index=0,media=disk \
		-m 512M -smp $(QEMU_CPUS) -serial stdio -display $(QEMU_DISPLAY) -device $(QEMU_GPU_DEVICE)

run-usb: disk.img
	qemu-system-x86_64 $(OVMF_ARGS) \
		-drive file=$(BUILD_DIR)/disk.img,format=raw,if=ide,index=0,media=disk \
		-m 512M -smp $(QEMU_CPUS) -serial stdio -display $(QEMU_DISPLAY) \
		-device $(QEMU_GPU_DEVICE) \
		-device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 \
		-device usb-mouse,bus=xhci.0 \
		-netdev user,id=net0 \
		-device virtio-net-pci,netdev=net0

# ---------------------------------------------------------------------------
# Host-side unit tests.  Each test compiles the real kernel/userspace sources
# (never copies of them) against the host toolchain and runs as a native
# binary, so pure-logic units are exercised without booting the OS.
# ---------------------------------------------------------------------------
# The libc tests deliberately compare pointers returned by str*/mem* against
# the addresses of string literals, which clang diagnoses as
# -Wstring-compare / -Wstring-plus-int. GCC ignores these flags.
TEST_CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -fno-builtin
TEST_CFLAGS += -Wno-string-compare -Wno-string-plus-int
# macOS marks sprintf deprecated, but libc_stdio_test exercises it on purpose.
TEST_CFLAGS += -Wno-deprecated-declarations
KERNEL_INC  := -I$(REPO_ROOT)/kernel
# Prefer the freestanding headers only for quoted includes. Angle includes
# (<stdio.h> in test_util.h) keep using the host headers, so
# fprintf(stderr, ...) binds to the host libc instead of the axiome FILE.
LIBC_INC    := -iquote $(REPO_ROOT)/userspace/libc
LIBC_STUBS  := tests/libc_stubs_host.c

KERNEL_TESTS := \
	$(BUILD_DIR)/tests/hid_boot_test \
	$(BUILD_DIR)/tests/kernel_string_test \
	$(BUILD_DIR)/tests/kernel_net_util_test \
	$(BUILD_DIR)/tests/rtl8168_test \
	$(BUILD_DIR)/tests/kernel_layout_test \
	$(BUILD_DIR)/tests/acpi_s5_test \
	$(BUILD_DIR)/tests/dynlink_regress_test \
	$(BUILD_DIR)/tests/axfs2_format_test \
	$(BUILD_DIR)/tests/axfs2_volume_test \
	$(BUILD_DIR)/tests/axfs2_extent_tree_test \
	$(BUILD_DIR)/tests/axfs2_file_test \
	$(BUILD_DIR)/tests/axfs2_dir_test \
	$(BUILD_DIR)/tests/axfs2_xattr_test \
	$(BUILD_DIR)/tests/axfs2_transaction_test \
	$(BUILD_DIR)/tests/bugcheck_format_test \
	$(BUILD_DIR)/tests/fault_classify_test \
	$(BUILD_DIR)/tests/kallsyms_test \
	$(BUILD_DIR)/tests/oom_policy_test \
	$(BUILD_DIR)/tests/lockdep_graph_test \
	$(BUILD_DIR)/tests/sched_policy_test \
	$(BUILD_DIR)/tests/tsc_timer_test

LIBC_TESTS := \
	$(BUILD_DIR)/tests/libc_string_test \
	$(BUILD_DIR)/tests/libc_stdlib_test \
	$(BUILD_DIR)/tests/libc_util_test \
	$(BUILD_DIR)/tests/libc_time_test \
	$(BUILD_DIR)/tests/libc_stdio_test

TEST_BINS := $(KERNEL_TESTS) $(LIBC_TESTS) $(BUILD_DIR)/tests/gfx_clip_test $(BUILD_DIR)/tests/input_abi_test $(BUILD_DIR)/tests/wm_abi_test $(BUILD_DIR)/tests/virtio_gpu_test $(BUILD_DIR)/tests/deploy_aximage_test $(BUILD_DIR)/tests/deploy_axupdate_test $(BUILD_DIR)/tests/deploy_axdeploy_test $(BUILD_DIR)/tests/deploy_axinstaller_test

.PHONY: test test-hid test-deploy

test: $(TEST_BINS)
	@set -e; for t in $(TEST_BINS); do echo "== $$t =="; $$t; done; \
	echo "All tests passed."

# Host-side tests for the deployment utilities (aximage/axdeploy/axupdate).
# The C CLIs are built under $(BUILD_DIR)/deploy; the tests locate them via
# -DDEPLOY_<TOOL>_BIN.
test-deploy: $(BUILD_DIR)/tests/deploy_aximage_test \
		$(BUILD_DIR)/tests/deploy_axupdate_test \
		$(BUILD_DIR)/tests/deploy_axdeploy_test \
		$(BUILD_DIR)/tests/deploy_axinstaller_test
	@set -e; for t in $(BUILD_DIR)/tests/deploy_aximage_test \
		$(BUILD_DIR)/tests/deploy_axupdate_test \
		$(BUILD_DIR)/tests/deploy_axdeploy_test \
		$(BUILD_DIR)/tests/deploy_axinstaller_test; do \
		echo "== $$t =="; $$t; \
	done

$(BUILD_DIR)/deploy/aximage: tools/deploy/aximage.c \
		tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -I tools/deploy -o $@ tools/deploy/aximage.c tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c

$(BUILD_DIR)/deploy/axinstaller: tools/deploy/axinstaller.c \
		tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -I tools/deploy -o $@ tools/deploy/axinstaller.c tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c

$(BUILD_DIR)/deploy/axupdate: tools/deploy/axupdate.c \
		tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -I tools/deploy -o $@ tools/deploy/axupdate.c tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c

$(BUILD_DIR)/deploy/axdeploy: tools/deploy/axdeploy.c \
		tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c \
		tools/deploy/gpt.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -I tools/deploy -o $@ tools/deploy/axdeploy.c tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c tools/deploy/gpt.c

$(BUILD_DIR)/stage_fs: tools/stage_fs.c
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -o $@ tools/stage_fs.c

# Stage the filesystem from root_manifest.txt and build an .aximage.
# The release defaults to 0.1.0; override with: make aximage RELEASE=0.2.0
aximage: $(BUILD_DIR)/stage_fs $(MANIFEST_BINS) $(KERNEL_ELF) $(BOOTLOADER_EFI) $(BUILD_DIR)/deploy/aximage
	@rm -rf $(STAGE)
	$(BUILD_DIR)/stage_fs root_manifest.txt $(STAGE) $(RELEASE) $(KERNEL_ELF) $(BOOTLOADER_EFI)
	$(BUILD_DIR)/deploy/aximage build --root $(STAGE) --output $(AXIMAGE)
	@echo "aximage: wrote $(AXIMAGE)"

$(BUILD_DIR)/tests/deploy_aximage_test: tests/deploy_aximage_test.c \
		tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I tools/deploy -I tests \
		-DDEPLOY_AXIMAGE_BIN="\"$(BUILD_DIR)/deploy/aximage\"" \
		-o $@ tests/deploy_aximage_test.c tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c

$(BUILD_DIR)/tests/deploy_axinstaller_test: tests/deploy_axinstaller_test.c \
		tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I tools/deploy -I tests \
		-DDEPLOY_AXINSTALLER_BIN="\"$(BUILD_DIR)/deploy/axinstaller\"" \
		-o $@ tests/deploy_axinstaller_test.c tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c

$(BUILD_DIR)/tests/deploy_axupdate_test: tests/deploy_axupdate_test.c \
		tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I tools/deploy -I tests \
		-DDEPLOY_AXUPDATE_BIN="\"$(BUILD_DIR)/deploy/axupdate\"" \
		-o $@ tests/deploy_axupdate_test.c tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c

$(BUILD_DIR)/tests/deploy_axdeploy_test: tests/deploy_axdeploy_test.c \
		tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c \
		tools/deploy/gpt.c
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I tools/deploy -I tests \
		-DDEPLOY_AXDEPLOY_BIN="\"$(BUILD_DIR)/deploy/axdeploy\"" \
		-o $@ tests/deploy_axdeploy_test.c tools/deploy/deploylib.c tools/deploy/json.c tools/deploy/tar.c tools/deploy/gpt.c

$(BUILD_DIR)/tests/hid_boot_test: tests/hid_boot_test.c kernel/hid_boot.c
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ $^

# Native (host) C++ binary: must use HOSTCXX, not the cross CXX.
$(BUILD_DIR)/tests/gfx_clip_test: tests/gfx_clip_test.c kernel/gfx/gfx_types.h
	@mkdir -p $(@D)
	$(HOSTCXX) -x c++ -std=c++17 -O2 -Wall -Wextra -Werror -fno-builtin $(KERNEL_INC) -o $@ $<

$(BUILD_DIR)/tests/input_abi_test: tests/input_abi_test.c kernel/input_abi.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ $<

$(BUILD_DIR)/tests/wm_abi_test: tests/wm_abi_test.c kernel/wm_abi.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ $<

$(BUILD_DIR)/tests/kernel_string_test: tests/kernel_string_test.c kernel/string.c
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ $^

$(BUILD_DIR)/tests/kernel_net_util_test: tests/kernel_net_util_test.c kernel/net_util.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ $<

$(BUILD_DIR)/tests/rtl8168_test: tests/rtl8168_test.c \
		kernel/modules/rtl8168_hw.c kernel/modules/rtl8168.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I$(REPO_ROOT)/kernel/modules -o $@ \
		tests/rtl8168_test.c kernel/modules/rtl8168_hw.c

$(BUILD_DIR)/tests/kernel_layout_test: tests/kernel_layout_test.c kernel/elf.h kernel/axiomefs.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ $<

$(BUILD_DIR)/tests/acpi_s5_test: tests/acpi_s5_test.c kernel/acpi.h kernel/acpi_s5.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ $<

# AXFS2 format layout: CRC-64, fixed structure sizes/offsets, and
# superblock validation. The format core lives in fs/axfs2/format.
$(BUILD_DIR)/tests/axfs2_format_test: tests/axfs2_format_test.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/format/extent.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I$(REPO_ROOT)/fs/axfs2/format -o $@ $^

# AXFS2 volume: create/open, block allocation and deallocation.
$(BUILD_DIR)/tests/axfs2_volume_test: tests/axfs2_volume_test.c \
	fs/axfs2/core/volume.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/storage/block_io.h \
	fs/axfs2/core/volume.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) \
		-I$(REPO_ROOT)/fs/axfs2/format -I$(REPO_ROOT)/fs/axfs2/storage \
		-I$(REPO_ROOT)/fs/axfs2/core -o $@ $^

# AXFS2 file mapping: inode load, size handling, holes, and
# extent lookup through a file handle.
$(BUILD_DIR)/tests/axfs2_file_test: tests/axfs2_file_test.c \
	fs/axfs2/core/file.c fs/axfs2/core/extent_tree.c fs/axfs2/core/volume.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/format/extent.h \
	fs/axfs2/format/extent_leaf.h fs/axfs2/format/extent_index.h \
	fs/axfs2/storage/block_io.h \
	fs/axfs2/core/volume.h fs/axfs2/core/extent_tree.h fs/axfs2/core/file.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) \
		-I$(REPO_ROOT)/fs/axfs2/format -I$(REPO_ROOT)/fs/axfs2/storage \
		-I$(REPO_ROOT)/fs/axfs2/core -o $@ $^

# AXFS2 extent tree: index root, leaf children, insert/lookup,
# and leaf split on a formatted volume.
$(BUILD_DIR)/tests/axfs2_extent_tree_test: tests/axfs2_extent_tree_test.c \
	fs/axfs2/core/extent_tree.c fs/axfs2/core/volume.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/format/extent.h \
	fs/axfs2/format/extent_leaf.h fs/axfs2/format/extent_index.h \
	fs/axfs2/storage/block_io.h \
	fs/axfs2/core/volume.h fs/axfs2/core/extent_tree.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) \
		-I$(REPO_ROOT)/fs/axfs2/format -I$(REPO_ROOT)/fs/axfs2/storage \
		-I$(REPO_ROOT)/fs/axfs2/core -o $@ $^

# AXFS2 directory: B+ tree insert/lookup/remove.
$(BUILD_DIR)/tests/axfs2_dir_test: tests/axfs2_dir_test.c \
	fs/axfs2/core/dir.c fs/axfs2/core/volume.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/format/extent.h \
	fs/axfs2/format/dir.h fs/axfs2/format/extent_index.h \
	fs/axfs2/storage/block_io.h \
	fs/axfs2/core/volume.h fs/axfs2/core/dir_tree.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) \
		-I$(REPO_ROOT)/fs/axfs2/format -I$(REPO_ROOT)/fs/axfs2/storage \
		-I$(REPO_ROOT)/fs/axfs2/core -o $@ $^

# AXFS2 xattr tree: set/get/replace/remove (design mirrors the
# directory B+ tree).
$(BUILD_DIR)/tests/axfs2_xattr_test: tests/axfs2_xattr_test.c \
	fs/axfs2/core/xattr.c fs/axfs2/core/volume.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/format/extent.h \
	fs/axfs2/format/xattr.h fs/axfs2/format/extent_index.h \
	fs/axfs2/storage/block_io.h \
	fs/axfs2/core/volume.h fs/axfs2/core/xattr_tree.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) \
		-I$(REPO_ROOT)/fs/axfs2/format -I$(REPO_ROOT)/fs/axfs2/storage \
		-I$(REPO_ROOT)/fs/axfs2/core -o $@ $^

# AXFS2 read-write patterns: inode slot reuse/free, inode_count
# persistence at commit, transactional file write/truncate/remove.
$(BUILD_DIR)/tests/axfs2_rw_test: tests/axfs2_rw_test.c \
	fs/axfs2/core/transaction.c fs/axfs2/core/volume.c \
	fs/axfs2/core/dir.c fs/axfs2/core/file.c \
	fs/axfs2/core/extent_tree.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/format/dir.h \
	fs/axfs2/format/extent_index.h \
	fs/axfs2/format/extent.h fs/axfs2/format/extent_leaf.h \
	fs/axfs2/storage/block_io.h \
	fs/axfs2/core/volume.h fs/axfs2/core/transaction.h \
	fs/axfs2/core/dir_tree.h fs/axfs2/core/file.h \
	fs/axfs2/core/extent_tree.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) \
		-I$(REPO_ROOT)/fs/axfs2/format -I$(REPO_ROOT)/fs/axfs2/storage \
		-I$(REPO_ROOT)/fs/axfs2/core -o $@ $^

# AXFS2 transactions: begin/commit/abort and the superblock
# transaction id as the commit point.
$(BUILD_DIR)/tests/axfs2_transaction_test: tests/axfs2_transaction_test.c \
	fs/axfs2/core/transaction.c fs/axfs2/core/volume.c \
	fs/axfs2/core/dir.c \
	fs/axfs2/format/checksum.h fs/axfs2/format/endian.h \
	fs/axfs2/format/layout.h fs/axfs2/format/superblock.h \
	fs/axfs2/format/inode.h fs/axfs2/format/dir.h \
	fs/axfs2/format/extent_index.h \
	fs/axfs2/storage/block_io.h \
	fs/axfs2/core/volume.h fs/axfs2/core/transaction.h \
	fs/axfs2/core/dir_tree.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) \
		-I$(REPO_ROOT)/fs/axfs2/format -I$(REPO_ROOT)/fs/axfs2/storage \
		-I$(REPO_ROOT)/fs/axfs2/core -o $@ $^

# Dynamic-linker regression: build a real PIE executable + shared library, then
# run kernel/dynlink.c against them (raw buffers, load bias 0, no execution -
# the same contract as the in-kernel loader). The fixtures are only *parsed*,
# never executed, so they are built with the cross compiler. That keeps them
# ELF even when the host compiler emits Mach-O (macOS), and -nostdlib keeps
# them free of libc runtime dependencies (crt, gcc support libs,
# __gmon_start__...) that no axiome binary ever has.
$(BUILD_DIR)/tests/dynlink_fixture_lib.o: tests/dynlink_fixture_lib.c
	@mkdir -p $(@D)
	$(CC) $(TEST_CFLAGS) -fPIC -c -o $@ $<

$(BUILD_DIR)/tests/dynlink_fixture_lib.sl: $(BUILD_DIR)/tests/dynlink_fixture_lib.o
	$(LD) -shared -soname dynlink_fixture_lib.sl -o $@ $<

$(BUILD_DIR)/tests/dynlink_fixture_app.o: tests/dynlink_fixture_app.c
	@mkdir -p $(@D)
	$(CC) $(TEST_CFLAGS) -fPIC -c -o $@ $<

$(BUILD_DIR)/tests/dynlink_fixture_app: $(BUILD_DIR)/tests/dynlink_fixture_app.o \
		$(BUILD_DIR)/tests/dynlink_fixture_lib.sl
	$(LD) -pie -e main --hash-style=sysv -o $@ $< \
		$(BUILD_DIR)/tests/dynlink_fixture_lib.sl

$(BUILD_DIR)/tests/dynlink_regress_test: tests/dynlink_regress_test.c kernel/dynlink.c \
		$(BUILD_DIR)/tests/dynlink_fixture_app $(BUILD_DIR)/tests/dynlink_fixture_lib.sl
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ tests/dynlink_regress_test.c kernel/dynlink.c

$(BUILD_DIR)/tests/libc_string_test: tests/libc_string_test.c \
		userspace/libc/string.c userspace/libc/stdlib.c $(LIBC_STUBS)
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(LIBC_INC) -o $@ $^

$(BUILD_DIR)/tests/libc_stdlib_test: tests/libc_stdlib_test.c \
		userspace/libc/stdlib.c userspace/libc/string.c $(LIBC_STUBS)
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(LIBC_INC) -o $@ $^

$(BUILD_DIR)/tests/libc_util_test: tests/libc_util_test.c \
		userspace/libc/getopt.c userspace/libc/fnmatch.c \
		userspace/libc/stdio.c userspace/libc/string.c \
		userspace/libc/stdlib.c $(LIBC_STUBS)
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -U_FORTIFY_SOURCE -Wno-unused-function $(LIBC_INC) -o $@ $^

$(BUILD_DIR)/tests/libc_time_test: tests/libc_time_test.c \
		userspace/libc/time.c $(LIBC_STUBS)
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(LIBC_INC) -o $@ $^

$(BUILD_DIR)/tests/libc_stdio_test: tests/libc_stdio_test.c \
		userspace/libc/stdio.c userspace/libc/string.c \
		userspace/libc/stdlib.c $(LIBC_STUBS)
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -U_FORTIFY_SOURCE -Wno-unused-function -Wno-format-truncation -Wno-format-zero-length -Wno-format-overflow $(LIBC_INC) -o $@ $^

test-hid: $(BUILD_DIR)/tests/hid_boot_test
	$(BUILD_DIR)/tests/hid_boot_test

debug: disk.img
	qemu-system-x86_64 $(OVMF_ARGS) \
		-drive file=$(BUILD_DIR)/disk.img,format=raw,if=ide,index=0,media=disk \
		-m 512M -smp $(QEMU_CPUS) -serial stdio -display $(QEMU_DISPLAY) -device $(QEMU_GPU_DEVICE) -s -S

install: $(AXIMAGE) $(BUILD_DIR)/deploy/axdeploy $(BUILD_DIR)/kernel/mkfs_axfs2
	$(SUDO) $(CURDIR)/build/deploy/axdeploy install --image $(AXIMAGE) --target $(DEV) --yes --mkfs-axfs2 $(BUILD_DIR)/kernel/mkfs_axfs2

usb.img: disk.img
	truncate -s 1G $(USB_IMG)
	@LOOP_DEV=$$($(SUDO) losetup -fP --show $(USB_IMG)); \
	trap '$(SUDO) losetup -d $$LOOP_DEV 2>/dev/null || true' EXIT; \
	$(SUDO) $(CURDIR)/tools/install.sh $$LOOP_DEV $(BUILD_DIR) -y
	@echo "Image ready: $(USB_IMG)"

clean:
	rm -rf $(BUILD_DIR)/isodir $(BUILD_DIR)/isowork $(BUILD_DIR)/boot.fat \
		$(BUILD_DIR)/esp.img $(BUILD_DIR)/root.axfs $(BUILD_DIR)/disk.img \
		$(BUILD_DIR)/axiome.iso $(STAGE) $(AXIMAGE) userspace/libc.sl \
		$(BUILD_DIR)/mediastage $(BUILD_DIR)/axiome-installer.iso \
		$(PRECONFIG_AXFS) $(PRECONFIG_IMG)
	$(MAKE) -C kernel clean BUILD_DIR=$(BUILD_DIR)/kernel
	$(MAKE) -C bootloader clean

distclean:
	rm -rf $(BUILD_DIR)

$(BUILD_DIR)/tests/virtio_gpu_test: tests/virtio_gpu_test.c kernel/virtio_gpu.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) $(KERNEL_INC) -o $@ $<

# Bugcheck formatter: pure logic, no kernel deps.
$(BUILD_DIR)/tests/bugcheck_format_test: tests/bugcheck_format_test.c kernel/bugcheck/bc_format.c kernel/bugcheck/bc_format.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I$(REPO_ROOT)/kernel -o $@ tests/bugcheck_format_test.c kernel/bugcheck/bc_format.c

$(BUILD_DIR)/tests/fault_classify_test: tests/fault_classify_test.c kernel/bugcheck/fault_classify.h kernel/signal.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I$(REPO_ROOT)/kernel -o $@ $<

$(BUILD_DIR)/tests/kallsyms_test: tests/kallsyms_test.c kernel/bugcheck/kallsyms.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I$(REPO_ROOT)/kernel -o $@ $<

$(BUILD_DIR)/tests/oom_policy_test: tests/oom_policy_test.c kernel/oom_policy.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I$(REPO_ROOT)/kernel -o $@ $<

$(BUILD_DIR)/tests/lockdep_graph_test: tests/lockdep_graph_test.c kernel/lockdep_graph.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I$(REPO_ROOT)/kernel -o $@ $<

$(BUILD_DIR)/tests/sched_policy_test: tests/sched_policy_test.c kernel/sched_policy.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I$(REPO_ROOT)/kernel -I tests -o $@ $<

$(BUILD_DIR)/tests/tsc_timer_test: tests/tsc_timer_test.c kernel/tsc_timer.h
	@mkdir -p $(@D)
	$(HOSTCC) $(TEST_CFLAGS) -I tests -o $@ $<
