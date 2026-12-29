# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Linux for mp1.
#
#     make -C external/linux                  builds everything up to the SD
#                                             card image, build/linux/card.img
#     make -C external/linux fetch            gets the sources only
#     make -C external/linux linux-tree       makes the patched kernel tree,
#                                             build/linux/src/linux
#     make -C external/linux kernel           builds the kernel and its modules
#     make -C external/linux modules          the same
#     make -C external/linux test-modules     builds the module that tests the
#                                             uncached alias on the board
#     make -C external/linux musl             builds musl
#     make -C external/linux runtime          builds the compiler runtime and
#                                             build/linux/bin/mp1-linux-cc
#     make -C external/linux busybox          builds busybox
#     make -C external/linux rootfs           makes the initial ramdisk,
#                                             build/linux/rootfs.cpio.gz
#     make -C external/linux fw               builds the boot ROM, the boot
#                                             loader and the SBI firmware
#     make -C external/linux dtb              makes the device tree of the card
#     make -C external/linux card             writes the SD card image
#     make -C external/linux rootfs-ext4      makes the ext4 root file system,
#                                             build/linux/rootfs.ext4
#     make -C external/linux card-ext4        writes the SD card image whose
#                                             root is that file system
#     make -C external/linux refresh-patches  makes linux-patches/ again from
#                                             the commits of that tree
#     make -C external/linux check            builds, then runs the tests on
#                                             the host
#     make -C external/linux source-bundle    writes the sources of what the
#                                             image holds into one archive
#     make -C external/linux check-source-bundle
#                                             the same, then compares the files
#                                             of the archive with the trees
#     make -C external/linux qemu-check       boots the kernel in QEMU
#
# Everything made goes into OUT=DIR, build/linux of the repository by default.
# CROSS= is the prefix of the gcc cross tools, riscv64-linux-gnu- by default.
# CARD= names the image, CMDLINE= the arguments of the kernel, and PCIE=1 and
# GPU=1 turn those devices on in the device tree of the card.  CARD_EXT4=,
# CMDLINE_EXT4= and ROOT_MIB= are those of the card with the ext4 root.
#
# GPU=1 also builds a kernel with the driver of the GPU, in a directory of its
# own, and puts gpu-check in the root file systems.  GHCI_SOURCE= is the tree
# of lumiere-gpu that the driver comes from, external/lumiere-gpu by default.
# See README.md.
#

LINUX_DIR := $(CURDIR)
ROOT := $(abspath $(LINUX_DIR)/../..)

OUT ?= $(ROOT)/build/linux

# The paths are words of command lines.
ifneq ($(words x$(OUT)x),1)
$(error OUT must be one path without spaces)
endif
ifeq ($(OUT),)
$(error OUT must be one path without spaces)
endif

# A relative OUT= is taken from this directory, as make -C does.
OUTDIR := $(abspath $(OUT))

SOURCES := $(LINUX_DIR)/sources.sh
CROSS ?= riscv64-linux-gnu-
PYTHON ?= /usr/bin/python3
HOSTCC ?= cc

# The harts are RV64G: no compressed instructions, and misaligned accesses
# trap.  The kernel chooses its own flags; these are for the userland.
USER_ARCH := -march=rv64imafd_zicsr_zifencei -mabi=lp64d -mno-relax -mstrict-align

# Devices the device tree of the card turns on.  A device that the bitstream
# does not have stops the kernel at its first access.
PCIE ?= 0
GPU ?= 0
VENDOR_GPU ?= 0
ifneq ($(filter-out 0 1,$(PCIE) $(GPU) $(VENDOR_GPU)),)
$(error PCIE, GPU and VENDOR_GPU are 0 or 1)
endif
ifeq ($(GPU)$(VENDOR_GPU),11)
$(error GPU=1 and VENDOR_GPU=1 cannot be set together)
endif

# The kernel.
KERNEL_CONFIG := $(LINUX_DIR)/linux-patches/mp1.config
KSRC := $(OUTDIR)/src/linux
KOBJ := $(OUTDIR)/linux
KERNEL_LOG := $(OUTDIR)/log/linux.log

# With GPU=1 the kernel also has the driver of the GPU, which is under the zlib
# License and is not part of the patches: the build copies it from GHCI_SOURCE
# into the patched tree.  That kernel is built in a directory of its own, from
# mp1.config with the settings of gpu.config in place of its own.
GHCI_SOURCE ?= $(ROOT)/external/lumiere-gpu
GHCI_SRC := $(abspath $(GHCI_SOURCE))
GHCI_DRIVER := $(GHCI_SRC)/drivers/linux-dri
GHCI_DIR := $(KSRC)/drivers/gpu/drm/ghci
GPU_CONFIG := $(LINUX_DIR)/linux-patches/gpu.config
GPU_FRAGMENT := $(OUTDIR)/linux-gpu.config
ifeq ($(GPU),1)
ifneq ($(words x$(GHCI_SOURCE)x),1)
$(error GHCI_SOURCE must be one path without spaces)
endif
ifeq ($(wildcard $(GHCI_DRIVER)/ghci_platform.c),)
$(error GPU=1 needs a tree of lumiere-gpu whose driver takes a GPU named by the device tree: \
	$(GHCI_DRIVER)/ghci_platform.c is missing.  Give such a tree with GHCI_SOURCE=DIR)
endif
KERNEL_CONFIG := $(GPU_FRAGMENT)
KOBJ := $(OUTDIR)/linux-gpu
KERNEL_LOG := $(OUTDIR)/log/linux-gpu.log
GPU_DRIVER := ghci-driver
endif

VENDOR_GPU_CONFIG := $(LINUX_DIR)/linux-patches/vendor-gpu.config
VENDOR_GPU_FRAGMENT := $(OUTDIR)/linux-vendor-gpu.config
ifeq ($(VENDOR_GPU),1)
KERNEL_CONFIG := $(VENDOR_GPU_FRAGMENT)
KOBJ := $(OUTDIR)/linux-vendor-gpu
KERNEL_LOG := $(OUTDIR)/log/linux-vendor-gpu.log
endif

# The files of the driver: those of a DKMS tree of lumiere-gpu (its "make
# dkms-source") without dkms.conf, and the two headers of GHCI in hw/.
GHCI_FILES := Kbuild $(filter-out %.mod.c,$(notdir $(wildcard $(GHCI_DRIVER)/*.c $(GHCI_DRIVER)/*.h))) \
	compat/stdint.h include/uapi/drm/ghci_drm.h
GHCI_HEADERS := ghci_regs.h ghci_cmd.h

# An empty LOCALVERSION keeps the "+" of a tree with commits of its own out of
# the version.  The user, host, time and number of the build are fixed, so that
# the same sources give the same image.
KBUILD_ARGS = -C $(KSRC) O=$(KOBJ) ARCH=riscv CROSS_COMPILE=$(CROSS) LOCALVERSION= \
	KBUILD_BUILD_USER=mp1 KBUILD_BUILD_HOST=mp1 KBUILD_BUILD_VERSION=1 \
	KBUILD_BUILD_TIMESTAMP="$$(cat $(KOBJ)/.timestamp)"

# Two other kernels, each in its own directory: the same configuration with the
# test of the uncached alias added, and without the alias for QEMU, whose
# machine has none.
TEST_CONFIG := $(LINUX_DIR)/linux-patches/test.config
TEST_KOBJ := $(OUTDIR)/linux-test
TEST_FRAGMENT := $(OUTDIR)/linux-test.config
TEST_MODULE := $(TEST_KOBJ)/lib/test_riscv_uncached_alias.ko
QEMU_KOBJ := $(OUTDIR)/linux-qemu
QEMU_FRAGMENT := $(OUTDIR)/linux-qemu.config
QEMU_IMAGE := $(QEMU_KOBJ)/arch/riscv/boot/Image

# musl, and the compiler runtime from the sources of zedBSD.
MUSL_SRC := $(LINUX_DIR)/musl
MUSL_OBJ := $(OUTDIR)/musl-build
MUSL := $(OUTDIR)/musl
MUSL_STAMP := $(MUSL)/.built
RT := $(OUTDIR)/runtime
RT_LIB := $(RT)/libmp1rt.a
ZEDBSD := $(ROOT)/external/zedBSD
RT_SOURCES := $(addprefix $(ZEDBSD)/src/libc/,softfloat.c softfloat128.c \
	compiler-runtime128.c rt/rt-helpers.c rt/rt-conv-helpers.c rt/rt-int32.c \
	rt/rt-int64.c rt/rt-int128.c rt/rt-conv.c rt/rt-conv-tf.c rt/rt-complex.c rt/rt-powi.c \
	rt/rt-complex-tf.c rt/rt-powi-tf.c)
CC_MP1 := $(OUTDIR)/bin/mp1-linux-cc
SAMPLE := $(OUTDIR)/sample/sample
GPU_CHECK := $(OUTDIR)/sample/gpu-check
GPU_SCENE := $(OUTDIR)/sample/gpu-scene
GPU_SCENE_REF_TEST := $(OUTDIR)/tests/test-gpu-scene-ref
ifeq ($(GPU),1)
GPU_PROGRAMS := $(GPU_CHECK) $(GPU_SCENE)
GPU_HOST_TESTS := $(GPU_SCENE_REF_TEST)
endif
UNALIGNED := $(OUTDIR)/sample/unaligned
SWITCH := $(OUTDIR)/sample/switch
COMPRESSED := $(OUTDIR)/sample/compressed

# busybox, and the headers of the kernel it is compiled with.
BB_SRC := $(LINUX_DIR)/busybox
BB_FRAGMENT := $(LINUX_DIR)/busybox-patches/mp1.config
BB_OBJ := $(OUTDIR)/busybox
BUSYBOX := $(BB_OBJ)/busybox
BB_BUILT := $(BB_OBJ)/.built
BB_LOG := $(OUTDIR)/log/busybox.log
HDRS := $(OUTDIR)/linux-headers
HDR_OBJ := $(OUTDIR)/linux-headers-obj
HDR_LOG := $(OUTDIR)/log/headers.log

# busybox takes the date in its banner from SOURCE_DATE_EPOCH.
BB_ARGS = ARCH=riscv CROSS_COMPILE=$(CROSS) CC='$(CC_MP1) -idirafter $(HDRS)/include'
BB_ENV = SOURCE_DATE_EPOCH="$$(git -C $(BB_SRC) log -1 --format=%ct)" TZ=UTC0

# The initial ramdisk.  Every file has the time of the commit of the kernel.
IMAGE := $(KOBJ)/arch/riscv/boot/Image
GEN_INIT_CPIO := $(KOBJ)/usr/gen_init_cpio
ROOTFS_DIR := $(OUTDIR)/rootfs
ROOTFS := $(OUTDIR)/rootfs.cpio.gz
CPIO_LIST := $(LINUX_DIR)/rootfs/cpio-list.sh
LICENSE_PATH := /usr/share/licenses
ROOTFS_LICENSES := \
	$(LICENSE_PATH)/linux/COPYING=$(LINUX_DIR)/linux/COPYING \
	$(LICENSE_PATH)/linux/GPL-2.0=$(LINUX_DIR)/linux/LICENSES/preferred/GPL-2.0 \
	$(LICENSE_PATH)/linux/Linux-syscall-note=$(LINUX_DIR)/linux/LICENSES/exceptions/Linux-syscall-note \
	$(LICENSE_PATH)/busybox/LICENSE=$(BB_SRC)/LICENSE \
	$(LICENSE_PATH)/musl/COPYRIGHT=$(MUSL_SRC)/COPYRIGHT \
	$(LICENSE_PATH)/zedbsd-runtime/LICENSE=$(ZEDBSD)/LICENSE \
	$(LICENSE_PATH)/moonphaser/LICENSE=$(ROOT)/LICENSE

# The firmware of the card and the boot ROM, built by their own Makefiles.
FW_OUT := $(OUTDIR)/fw
FW_FILES := $(addprefix $(FW_OUT)/,stage1.bin stage2.bin sbi.bin mp1.dtb)
FW_ARGS = CROSS=$(CROSS) PYTHON=$(PYTHON)
# The Makefile of the boot ROM writes beside its sources, so it gets copies.
BOOTROM_DIR := $(FW_OUT)/bootrom
BOOTROM_SOURCES := $(addprefix $(ROOT)/fw/mp1-bootrom/,Makefile boot.S bootrom.c link.ld)

# The card.
CARD ?= $(OUTDIR)/card.img
ifneq ($(words x$(CARD)x),1)
$(error CARD must be one path without spaces)
endif
CARD_PATH := $(abspath $(CARD))
CARD_DIR := $(OUTDIR)/card
CARD_TOOL := $(ROOT)/fw/mp1-bootloader/tools/mp1-card.py
STAGE_TOOL := $(ROOT)/fw/mp1-bootloader/tools/mp1-stage.py
# The arguments of the kernel, name=value only: the loader takes no other.
ifeq ($(GPU),1)
CMDLINE ?= console=tty0 console=ttyS0,115200 earlycon=sbi rdinit=/init panic=10
else
CMDLINE ?= console=ttyS0,115200 earlycon=sbi rdinit=/init panic=10
endif
export CARD_CMDLINE = $(CMDLINE)
CARD_BASE_ARGS = --stage1 $(FW_OUT)/stage1.bin --stage2 $(FW_OUT)/stage2.bin --sbi $(FW_OUT)/sbi.bin \
	--dtb $(CARD_DIR)/mp1.dtb --kernel $(IMAGE) --kernel-name Image
CARD_ARGS = $(CARD_BASE_ARGS) --config $(CARD_DIR)/zedbsd.cfg --ramdisk $(ROOTFS)

# The root file system on the card: the files of the ramdisk and those that
# busybox init reads, in an ext4 file system of ROOT_MIB MiB.
ROOT_DIR := $(OUTDIR)/root-ext4
ROOTFS_EXT4 := $(OUTDIR)/rootfs.ext4
ROOT_MIB ?= 512
ROOT_UUID := 6d703172-6f6f-4f74-8d70-316c696e7578
ROOTFS_TAR_TOOL := $(LINUX_DIR)/rootfs-tar.py
MKE2FS ?= mke2fs
E2FSCK ?= e2fsck
# The tools of e2fsprogs are in sbin, which the PATH of a user may not have.
SBIN_PATH := PATH="$$PATH:/usr/sbin:/sbin"

# The card with that root, and no ramdisk.
CARD_EXT4 ?= $(OUTDIR)/card-ext4.img
ifneq ($(words x$(CARD_EXT4)x),1)
$(error CARD_EXT4 must be one path without spaces)
endif
CARD_EXT4_PATH := $(abspath $(CARD_EXT4))
ifeq ($(GPU),1)
CMDLINE_EXT4 ?= console=tty0 console=ttyS0,115200 earlycon=sbi root=/dev/mmcblk0p2 rootfstype=ext4 rootwait=30 panic=10
else
CMDLINE_EXT4 ?= console=ttyS0,115200 earlycon=sbi root=/dev/mmcblk0p2 rootfstype=ext4 rootwait=30 panic=10
endif
export CARD_CMDLINE_EXT4 = $(CMDLINE_EXT4)
CARD_EXT4_ARGS = $(CARD_BASE_ARGS) --config $(CARD_DIR)/zedbsd-ext4.cfg \
	--partition linux-root,linux,$(ROOTFS_EXT4)

# The archive of the sources.
BUNDLE := $(OUTDIR)/source-bundle.tar.gz
BUNDLE_ARGS = --root $(ROOT) --kernel-tree $(KSRC) --kernel-config $(KOBJ)/.config \
	--busybox-config $(BB_OBJ)/.config --runtime-deps $(OUTDIR)/source-bundle.deps --output $(BUNDLE)
# The driver of the GPU is in the kernel tree, though not in its commits.
ifeq ($(GPU),1)
BUNDLE_ARGS += --ghci-source $(GHCI_SRC) $(addprefix --ghci-file ,$(GHCI_FILES) $(addprefix hw/,$(GHCI_HEADERS)))
endif

NO_COMPRESSED := $(ROOT)/fw/mp1-common/no-compressed.py
CHECK_OBJECTS = $(PYTHON) $(LINUX_DIR)/check-objects.py --cross $(CROSS)
# The sections of vmlinux that hold data among their code.  The object files
# they come from are checked instead.
VMLINUX_DATA := .head.text .init.pi

# $(call logged,FILE,COMMAND) runs the command and adds its output to FILE.
logged = { $(2) 2>&1; echo $$? > $(1).status; } | tee -a $(1); exit $$(cat $(1).status)

# $(call keep,FILE) replaces FILE with FILE.new when they differ, so that what
# depends on FILE is made again only then.
keep = cmp -s $(1).new $(1) || cp $(1).new $(1)

.PHONY: all fetch linux-tree kernel modules test-modules qemu-kernel musl runtime busybox rootfs fw \
	dtb card rootfs-ext4 card-ext4 refresh-patches check qemu-check source-bundle check-source-bundle \
	ghci-driver FORCE

all: fw kernel runtime busybox rootfs card

fetch:
	$(SOURCES) fetch

linux-tree: fetch
	$(SOURCES) tree linux $(OUTDIR)

refresh-patches:
	$(SOURCES) refresh linux $(OUTDIR)

# The configuration of the kernel with the driver of the GPU.
$(GPU_FRAGMENT): FORCE $(LINUX_DIR)/linux-patches/mp1.config $(GPU_CONFIG)
	@mkdir -p $(@D)
	@cp $(LINUX_DIR)/linux-patches/mp1.config $@.new
	@$(LINUX_DIR)/merge-config.sh $(GPU_CONFIG) $@.new
	@$(call keep,$@)

# The configuration of the kernel for out-of-tree vendor GPU modules.
$(VENDOR_GPU_FRAGMENT): FORCE $(LINUX_DIR)/linux-patches/mp1.config $(VENDOR_GPU_CONFIG)
	@mkdir -p $(@D)
	@cp $(LINUX_DIR)/linux-patches/mp1.config $@.new
	@$(LINUX_DIR)/merge-config.sh $(VENDOR_GPU_CONFIG) $@.new
	@$(call keep,$@)

# The files of the driver, copied into the patched tree.  A file that is the
# same is not written, so that the kernel is not built again for it.  The
# .gitignore of the directory keeps them out of the state of the tree.
ghci-driver: linux-tree
	@mkdir -p $(GHCI_DIR)/hw $(GHCI_DIR)/compat $(GHCI_DIR)/include/uapi/drm
	@set -e; for f in $(GHCI_FILES); do \
		cmp -s $(GHCI_DRIVER)/$$f $(GHCI_DIR)/$$f || cp $(GHCI_DRIVER)/$$f $(GHCI_DIR)/$$f; \
	done
	@set -e; for f in $(GHCI_HEADERS); do \
		cmp -s $(GHCI_SRC)/include/$$f $(GHCI_DIR)/hw/$$f || cp $(GHCI_SRC)/include/$$f $(GHCI_DIR)/hw/$$f; \
	done

# What the configuration is made from: the fragment, the tree and the compiler.
$(KOBJ)/.inputs: FORCE $(filter $(GPU_FRAGMENT) $(VENDOR_GPU_FRAGMENT),$(KERNEL_CONFIG)) | linux-tree
	@mkdir -p $(@D)
	@{ sha256sum < $(KERNEL_CONFIG); cat $(OUTDIR)/src/linux.stamp; \
		echo '$(CROSS)'; $(CROSS)gcc --version | head -n 1; } > $@.new
	@$(call keep,$@)

# The log of the kernel starts again only with a new build directory, as a
# build that is up to date prints no warning again.
$(KOBJ)/.configured: $(KOBJ)/.inputs
	@mkdir -p $(dir $(KERNEL_LOG))
	@[ -f $(KOBJ)/.config ] || : > $(KERNEL_LOG)
	git -C $(KSRC) log -1 --format=%cD $$(git -C $(ROOT) rev-parse :external/linux/linux) > $(KOBJ)/.timestamp
	@$(call logged,$(KERNEL_LOG),$(MAKE) $(KBUILD_ARGS) KCONFIG_ALLCONFIG=$(KERNEL_CONFIG) allnoconfig)
	@$(call logged,$(KERNEL_LOG),$(MAKE) $(KBUILD_ARGS) olddefconfig)
	touch $@

# A setting of the fragment that the configuration does not have stops here.
kernel: $(KOBJ)/.configured $(GPU_DRIVER)
	$(LINUX_DIR)/check-config.sh $(KERNEL_CONFIG) $(KOBJ)/.config
	@$(call logged,$(KERNEL_LOG),$(MAKE) $(KBUILD_ARGS) Image modules)

modules: kernel

# The other two kernels are built after the main one, which has made the tree.
$(TEST_FRAGMENT): FORCE $(KERNEL_CONFIG) $(TEST_CONFIG)
	@mkdir -p $(@D)
	@cat $(KERNEL_CONFIG) $(TEST_CONFIG) > $@.new
	@$(call keep,$@)

test-modules: kernel $(TEST_FRAGMENT)
	$(MAKE) kernel OUT=$(OUTDIR) KOBJ=$(TEST_KOBJ) KERNEL_CONFIG=$(TEST_FRAGMENT) \
		KERNEL_LOG=$(OUTDIR)/log/linux-test.log
	$(PYTHON) $(NO_COMPRESSED) $(TEST_MODULE)
	grep -i 'warning:' $(OUTDIR)/log/linux-test.log; test $$? -eq 1

$(QEMU_FRAGMENT): FORCE $(KERNEL_CONFIG)
	@mkdir -p $(@D)
	@{ grep -v 'CONFIG_RISCV_UNCACHED_ALIAS[= ]' $(KERNEL_CONFIG); \
		echo '# CONFIG_RISCV_UNCACHED_ALIAS is not set'; } > $@.new
	@$(call keep,$@)

qemu-kernel: kernel $(QEMU_FRAGMENT)
	$(MAKE) kernel OUT=$(OUTDIR) KOBJ=$(QEMU_KOBJ) KERNEL_CONFIG=$(QEMU_FRAGMENT) \
		KERNEL_LOG=$(OUTDIR)/log/linux-qemu.log
	grep -i 'warning:' $(OUTDIR)/log/linux-qemu.log; test $$? -eq 1

# What the build of the kernel also makes.
$(IMAGE) $(GEN_INIT_CPIO): kernel ;

$(MUSL_OBJ)/.inputs: FORCE | fetch
	@mkdir -p $(@D)
	@{ git -C $(MUSL_SRC) rev-parse HEAD; $(CROSS)gcc --version | head -n 1; \
		echo '$(CROSS) $(USER_ARCH)'; } > $@.new
	@$(call keep,$@)

# musl is built outside its source.
$(MUSL_STAMP): $(MUSL_OBJ)/.inputs
	if [ -f $(MUSL_OBJ)/config.mak ]; then $(MAKE) -C $(MUSL_OBJ) clean; fi
	cd $(MUSL_OBJ) && $(MUSL_SRC)/configure --disable-shared --disable-wrapper --prefix=$(MUSL) \
		CROSS_COMPILE=$(CROSS) CC='$(CROSS)gcc $(USER_ARCH)' CFLAGS=-O2
	$(MAKE) -C $(MUSL_OBJ)
	$(MAKE) -C $(MUSL_OBJ) install
	touch $@

musl: $(MUSL_STAMP)

# The runtime that takes the place of the host's libgcc.
$(RT_LIB): $(MUSL_STAMP) $(LINUX_DIR)/Makefile $(wildcard $(RT_SOURCES) $(ZEDBSD)/src/libc/*.h $(ZEDBSD)/src/libc/rt/*.h)
	@mkdir -p $(RT)/obj
	@: > $(RT)/build.log
	@set -e; for source in $(RT_SOURCES); do \
		object=$(RT)/obj/$$(basename $$source .c).o; \
		echo "CC $$source"; \
		( $(call logged,$(RT)/build.log,$(CROSS)gcc $(USER_ARCH) -O2 -fno-pie -ffreestanding \
			-fno-builtin -Wall -Wextra -nostdinc -isystem $(MUSL)/include \
			-isystem "$$($(CROSS)gcc -print-file-name=include)" -I$(ZEDBSD) \
			-c $$source -o $$object) ); \
	done
	$(CROSS)ar rcs $@.new $(addprefix $(RT)/obj/,$(notdir $(RT_SOURCES:.c=.o)))
	mv $@.new $@

$(CC_MP1): $(RT_LIB) $(LINUX_DIR)/runtime/mp1.specs.in $(LINUX_DIR)/runtime/mp1-linux-cc.in
	@mkdir -p $(@D)
	sed -e 's|@MUSL@|$(MUSL)|g' -e 's|@RTLIB@|$(RT_LIB)|g' \
		$(LINUX_DIR)/runtime/mp1.specs.in > $(RT)/mp1.specs
	sed -e 's|@CROSS@|$(CROSS)|g' -e 's|@FLAGS@|$(USER_ARCH)|g' -e 's|@SPECS@|$(RT)/mp1.specs|g' \
		$(LINUX_DIR)/runtime/mp1-linux-cc.in > $@.new
	chmod +x $@.new
	mv $@.new $@

runtime: $(CC_MP1)

# The headers of the kernel for the userland, in an output directory of their
# own: the build of the kernel is not touched by it.
$(HDRS).inputs: FORCE | linux-tree
	@mkdir -p $(@D)
	@{ cat $(OUTDIR)/src/linux.stamp; echo '$(CROSS)'; } > $@.new
	@$(call keep,$@)

$(HDRS)/.installed: $(HDRS).inputs
	@mkdir -p $(dir $(HDR_LOG)) $(HDRS)
	@: > $(HDR_LOG)
	@$(call logged,$(HDR_LOG),$(MAKE) -C $(KSRC) O=$(HDR_OBJ) ARCH=riscv CROSS_COMPILE=$(CROSS) \
		INSTALL_HDR_PATH=$(HDRS) headers_install)
	touch $@

# The userland headers of the kernel, the PIC compiler runtime, the shared musl
# sysroot and the dynamic compiler wrapper.  None of these is called from all
# or card.
RT_SHARED := $(OUTDIR)/runtime-shared
RT_PIC_LIB := $(RT_SHARED)/libmp1rt-pic.a
MUSL_SHARED_OBJ := $(OUTDIR)/musl-shared-build
MUSL_SHARED := $(OUTDIR)/musl-shared
MUSL_SHARED_STAMP := $(MUSL_SHARED)/.built
CC_MP1_SHARED := $(OUTDIR)/bin/mp1-linux-cc-shared

# Refuse an empty or root DESTDIR for the shared musl install.
ifeq ($(filter-out /,$(strip $(MUSL_SHARED))),)
$(error MUSL_SHARED must not be empty)
endif

.PHONY: headers musl-shared runtime-shared

headers: $(HDRS)/.installed

# The PIC compiler runtime, compiled against the headers of the static musl
# with hidden visibility so that shared libraries do not export its symbols.
$(RT_PIC_LIB): $(MUSL_STAMP) $(LINUX_DIR)/Makefile $(wildcard $(RT_SOURCES) $(ZEDBSD)/src/libc/*.h $(ZEDBSD)/src/libc/rt/*.h)
	@mkdir -p $(RT_SHARED)/obj
	@: > $(RT_SHARED)/build.log
	@set -e; for source in $(RT_SOURCES); do \
		object=$(RT_SHARED)/obj/$$(basename $$source .c).o; \
		echo "CC $$source"; \
		( $(call logged,$(RT_SHARED)/build.log,$(CROSS)gcc $(USER_ARCH) -O2 -fPIC -fvisibility=hidden \
			-ffreestanding -fno-builtin -Wall -Wextra -nostdinc -isystem $(MUSL)/include \
			-isystem "$$($(CROSS)gcc -print-file-name=include)" -I$(ZEDBSD) \
			-c $$source -o $$object) ); \
	done
	$(CROSS)ar rcs $@.new $(addprefix $(RT_SHARED)/obj/,$(notdir $(RT_SOURCES:.c=.o)))
	mv $@.new $@

$(MUSL_SHARED_OBJ)/.inputs: FORCE | fetch
	@mkdir -p $(@D)
	@{ git -C $(MUSL_SRC) rev-parse HEAD; $(CROSS)gcc --version | head -n 1; \
		echo '$(CROSS) $(USER_ARCH) $(RT_PIC_LIB)'; } > $@.new
	@$(call keep,$@)

# Shared musl installed into a sysroot layout.  LIBCC points to the PIC runtime
# so configure does not pick up the host's libgcc, which has compressed
# instructions.  The loader symlink is made relative so it resolves inside any
# sysroot.
$(MUSL_SHARED_STAMP): $(MUSL_SHARED_OBJ)/.inputs $(RT_PIC_LIB)
	$(if $(filter-out /,$(strip $(MUSL_SHARED))),,$(error MUSL_SHARED must not be empty))
	if [ -f $(MUSL_SHARED_OBJ)/config.mak ]; then $(MAKE) -C $(MUSL_SHARED_OBJ) clean; fi
	cd $(MUSL_SHARED_OBJ) && $(MUSL_SRC)/configure --disable-wrapper --prefix=/usr --syslibdir=/lib \
		CROSS_COMPILE=$(CROSS) CC='$(CROSS)gcc $(USER_ARCH)' CFLAGS=-O2 LIBCC='$(RT_PIC_LIB)'
	$(MAKE) -C $(MUSL_SHARED_OBJ)
	$(MAKE) -C $(MUSL_SHARED_OBJ) DESTDIR=$(MUSL_SHARED) install
	ln -sfn ../usr/lib/libc.so $(MUSL_SHARED)/lib/ld-musl-riscv64.so.1
	touch $@

musl-shared: $(MUSL_SHARED_STAMP)

$(CC_MP1_SHARED): $(RT_PIC_LIB) $(MUSL_SHARED_STAMP) $(LINUX_DIR)/runtime/mp1-shared.specs.in \
		$(LINUX_DIR)/runtime/mp1-linux-cc-shared.in
	@mkdir -p $(@D)
	sed -e 's|@MUSL@|$(MUSL_SHARED)|g' -e 's|@RTLIB@|$(RT_PIC_LIB)|g' \
		$(LINUX_DIR)/runtime/mp1-shared.specs.in > $(RT_SHARED)/mp1-shared.specs.new
	mv $(RT_SHARED)/mp1-shared.specs.new $(RT_SHARED)/mp1-shared.specs
	sed -e 's|@CROSS@|$(CROSS)|g' -e 's|@FLAGS@|$(USER_ARCH)|g' -e 's|@SPECS@|$(RT_SHARED)/mp1-shared.specs|g' \
		$(LINUX_DIR)/runtime/mp1-linux-cc-shared.in > $@.new
	chmod +x $@.new
	mv $@.new $@

runtime-shared: $(CC_MP1_SHARED)

# What busybox is made from: the source, the settings, the compiler and its
# libraries, and the headers.
$(BB_OBJ)/.inputs: FORCE $(CC_MP1) $(HDRS)/.installed | fetch
	@mkdir -p $(@D)
	@{ git -C $(BB_SRC) rev-parse HEAD; git -C $(BB_SRC) status --porcelain; \
		sha256sum < $(BB_FRAGMENT); sha256sum < $(RT_LIB); sha256sum < $(RT)/mp1.specs; \
		sha256sum < $(CC_MP1); cat $(HDRS).inputs; $(CROSS)gcc --version | head -n 1; } > $@.new
	@$(call keep,$@)

# defconfig reads answers from its standard input, which may be closed.
$(BB_OBJ)/.configured: $(BB_OBJ)/.inputs
	@mkdir -p $(dir $(BB_LOG))
	@: > $(BB_LOG)
	if [ -f $(BB_OBJ)/Makefile ]; then $(BB_ENV) $(MAKE) -C $(BB_OBJ) $(BB_ARGS) clean; fi
	yes '' | $(BB_ENV) $(MAKE) -C $(BB_SRC) O=$(BB_OBJ) $(BB_ARGS) defconfig >> $(BB_LOG)
	$(LINUX_DIR)/merge-config.sh $(BB_FRAGMENT) $(BB_OBJ)/.config
	yes '' | $(BB_ENV) $(MAKE) -C $(BB_OBJ) $(BB_ARGS) oldconfig >> $(BB_LOG)
	$(LINUX_DIR)/check-config.sh $(BB_FRAGMENT) $(BB_OBJ)/.config
	touch $@

$(BB_BUILT): $(BB_OBJ)/.configured
	@$(call logged,$(BB_LOG),$(BB_ENV) $(MAKE) -C $(BB_OBJ) $(BB_ARGS) busybox)
	@$(call logged,$(BB_LOG),$(BB_ENV) $(MAKE) -C $(BB_OBJ) $(BB_ARGS) busybox.links)
	touch $@

busybox: $(BB_BUILT)

# The list of the ramdisk, and what it names: it is made again when they change.
$(ROOTFS_DIR)/.inputs: FORCE $(BB_BUILT) $(SAMPLE) $(GPU_PROGRAMS) $(GEN_INIT_CPIO) | fetch
	@mkdir -p $(@D)
	@{ $(CPIO_LIST) $(LINUX_DIR)/rootfs/init $(BUSYBOX) $(BB_OBJ)/busybox.links $(SAMPLE) \
		$(LINUX_DIR)/rootfs/udhcpc.script $(ROOTFS_LICENSES) && \
		$(if $(GPU_PROGRAMS),echo 'file /bin/gpu-check $(GPU_CHECK) 0755 0 0' && \
		echo 'file /bin/gpu-scene $(GPU_SCENE) 0755 0 0',:); } > $(@D)/list.new
	@$(call keep,$(@D)/list)
	@{ sha256sum < $(@D)/list; awk '$$1 == "file" { print $$3 }' $(@D)/list | xargs sha256sum; \
		sha256sum < $(GEN_INIT_CPIO); git -C $(LINUX_DIR)/linux log -1 --format=%ct; } > $@.new
	@$(call keep,$@)

$(ROOTFS): $(ROOTFS_DIR)/.inputs
	$(GEN_INIT_CPIO) -t "$$(git -C $(LINUX_DIR)/linux log -1 --format=%ct)" $(ROOTFS_DIR)/list > $(ROOTFS_DIR)/rootfs.cpio
	gzip -n -9 -c $(ROOTFS_DIR)/rootfs.cpio > $@.new
	mv $@.new $@

rootfs: $(ROOTFS)

fw:
	$(MAKE) -C $(ROOT)/fw/mp1-bootloader OUT=$(FW_OUT) $(FW_ARGS)
	$(MAKE) -C $(ROOT)/fw/mp1-sbi OUT=$(FW_OUT) $(FW_ARGS)
	@mkdir -p $(BOOTROM_DIR)
	@for f in $(BOOTROM_SOURCES); do \
		cmp -s $$f $(BOOTROM_DIR)/$$(basename $$f) || cp $$f $(BOOTROM_DIR)/ || exit 1; \
	done
	PATH="$(patsubst %/,%,$(dir $(PYTHON))):$$PATH" $(MAKE) -C $(BOOTROM_DIR) CROSS=$(CROSS)

# Made by the rule of fw, and looked at again after it.
$(FW_FILES): fw ;

$(CARD_DIR)/.options: FORCE
	@mkdir -p $(@D)
	@echo 'PCIE=$(PCIE) GPU=$(GPU) VENDOR_GPU=$(VENDOR_GPU)' > $@.new
	@$(call keep,$@)

# The tree of the loader, with the devices of the settings turned on.
$(CARD_DIR)/mp1.dtb: $(FW_OUT)/mp1.dtb $(CARD_DIR)/.options
	cp $(FW_OUT)/mp1.dtb $@.new
	$(if $(filter 1,$(PCIE)),fdtput -t s $@.new /soc/pcie@30000000 status okay)
	$(if $(filter 1,$(GPU) $(VENDOR_GPU)),fdtput -t s $@.new /soc/gpu@20000000 status okay)
	mv $@.new $@

dtb: $(CARD_DIR)/mp1.dtb

# The configuration of the loader: the kernel, then one argument a line.
$(CARD_DIR)/zedbsd.cfg: FORCE
	@mkdir -p $(@D)
	@set -f; printf '%s\n' kernel=Image $$CARD_CMDLINE > $@.new
	@$(call keep,$@)

$(CARD_PATH): $(FW_FILES) $(CARD_DIR)/mp1.dtb $(CARD_DIR)/zedbsd.cfg $(IMAGE) $(ROOTFS) $(CARD_TOOL) $(STAGE_TOOL)
	$(PYTHON) $(CARD_TOOL) disk $(CARD_ARGS) $@

card: $(CARD_PATH)

# The list of the root file system: that of the ramdisk without the ramdisk's
# own /init, and the files that busybox init reads.
$(ROOT_DIR)/.inputs: FORCE $(ROOTFS_DIR)/.inputs $(ROOTFS_TAR_TOOL)
	@mkdir -p $(@D)
	@{ grep -v '^file /init ' $(ROOTFS_DIR)/list; \
		echo 'dir /etc/init.d 0755 0 0'; \
		echo 'file /etc/inittab $(LINUX_DIR)/rootfs/inittab 0644 0 0'; \
		echo 'file /etc/init.d/rcS $(LINUX_DIR)/rootfs/rcS 0755 0 0'; } > $(@D)/list.new
	@$(call keep,$(@D)/list)
	@{ sha256sum < $(@D)/list; awk '$$1 == "file" { print $$3 }' $(@D)/list | xargs sha256sum; \
		sha256sum < $(ROOTFS_TAR_TOOL); echo '$(ROOT_MIB) $(ROOT_UUID) $(MKE2FS)'; \
		$(SBIN_PATH) $(MKE2FS) -V 2>&1; git -C $(LINUX_DIR)/linux log -1 --format=%ct; } > $@.new
	@$(call keep,$@)

# mke2fs makes the file system from a tar archive, so that its files belong to
# root without the rights of root.  Their times are that of the commit of the
# kernel.
$(ROOTFS_EXT4): $(ROOT_DIR)/.inputs
	$(PYTHON) $(ROOTFS_TAR_TOOL) $(ROOT_DIR)/list "$$(git -C $(LINUX_DIR)/linux log -1 --format=%ct)" \
		$(ROOT_DIR)/rootfs.tar
	: > $@.new
	$(SBIN_PATH) E2FSPROGS_FAKE_TIME="$$(git -C $(LINUX_DIR)/linux log -1 --format=%ct)" $(MKE2FS) -q -F \
		-t ext4 -L linux-root -U $(ROOT_UUID) -E hash_seed=$(ROOT_UUID),root_owner=0:0 \
		-d $(ROOT_DIR)/rootfs.tar $@.new $(ROOT_MIB)M || \
		{ $(SBIN_PATH) $(MKE2FS) -V; \
		  echo 'mke2fs cannot make this from a tar archive: e2fsprogs 1.47.1 or newer with libarchive is needed' >&2; \
		  exit 1; }
	mv $@.new $@

rootfs-ext4: $(ROOTFS_EXT4)

# The configuration of the loader for the card with the ext4 root.
$(CARD_DIR)/zedbsd-ext4.cfg: FORCE
	@mkdir -p $(@D)
	@set -f; printf '%s\n' kernel=Image $$CARD_CMDLINE_EXT4 > $@.new
	@$(call keep,$@)

$(CARD_EXT4_PATH): $(FW_FILES) $(CARD_DIR)/mp1.dtb $(CARD_DIR)/zedbsd-ext4.cfg $(IMAGE) $(ROOTFS_EXT4) \
		$(CARD_TOOL) $(STAGE_TOOL)
	$(PYTHON) $(CARD_TOOL) disk $(CARD_EXT4_ARGS) $@

card-ext4: $(CARD_EXT4_PATH)

# The sources of what the image holds.
$(OUTDIR)/source-bundle.deps: FORCE $(RT_LIB)
	@$(CROSS)gcc $(USER_ARCH) -ffreestanding -nostdinc -isystem $(MUSL)/include \
		-isystem "$$($(CROSS)gcc -print-file-name=include)" -I$(ZEDBSD) -MM $(RT_SOURCES) > $@.new
	@$(call keep,$@)

source-bundle: $(BB_BUILT) $(KOBJ)/.configured $(OUTDIR)/source-bundle.deps $(GPU_DRIVER)
	$(PYTHON) $(LINUX_DIR)/source-bundle.py write $(BUNDLE_ARGS)

check-source-bundle: source-bundle
	$(PYTHON) $(LINUX_DIR)/source-bundle.py check $(BUNDLE_ARGS)

# A program made with the compiler, which calls the runtime.
$(SAMPLE): $(LINUX_DIR)/tests/sample.c $(CC_MP1)
	@mkdir -p $(@D)
	@: > $(@D)/build.log
	@echo "CC $<"
	@$(call logged,$(@D)/build.log,$(CC_MP1) -O2 -Wall -Wextra -pthread $< -o $@)

# The check of the GPU: the uapi header and the command packets come from the
# driver's tree, drm.h from the headers of the kernel.
$(GPU_CHECK).inputs: FORCE
	@mkdir -p $(@D)
	@{ echo '$(GHCI_SRC)'; cat $(GHCI_DRIVER)/include/uapi/drm/ghci_drm.h $(GHCI_SRC)/include/ghci_cmd.h | \
		sha256sum; } > $@.new
	@$(call keep,$@)

$(GPU_CHECK): $(LINUX_DIR)/tests/gpu-check.c $(CC_MP1) $(HDRS)/.installed $(GPU_CHECK).inputs
	@mkdir -p $(@D)
	$(CC_MP1) -O2 -Wall -Wextra -Werror -idirafter $(HDRS)/include -idirafter $(HDRS)/include/drm \
		-I$(GHCI_DRIVER)/include/uapi/drm -I$(GHCI_SRC)/include $< -o $@

# The KMS and 3D scene program: uses the DRM uapi headers and the GHCI headers
# without libdrm.
$(GPU_SCENE).inputs: FORCE
	@mkdir -p $(@D)
	@{ echo '$(GHCI_SRC)'; cat $(GHCI_DRIVER)/include/uapi/drm/ghci_drm.h $(GHCI_SRC)/include/ghci_cmd.h | \
		sha256sum; } > $@.new
	@$(call keep,$@)

$(GPU_SCENE): $(LINUX_DIR)/tests/gpu-scene.c $(LINUX_DIR)/tests/gpu-scene-render.c \
		$(LINUX_DIR)/tests/gpu-scene-render.h $(LINUX_DIR)/tests/gpu-scene-edit.c \
		$(LINUX_DIR)/tests/gpu-scene-edit.h $(LINUX_DIR)/tests/gpu-scene-ref.c \
		$(LINUX_DIR)/tests/gpu-scene-ref.h $(LINUX_DIR)/tests/gpu-scene-shaders.h \
		$(CC_MP1) $(HDRS)/.installed $(GPU_SCENE).inputs
	@mkdir -p $(@D)
	$(CC_MP1) -O2 -Wall -Wextra -Werror -idirafter $(HDRS)/include -idirafter $(HDRS)/include/drm \
		-I$(GHCI_DRIVER)/include/uapi/drm -I$(GHCI_SRC)/include \
		$(LINUX_DIR)/tests/gpu-scene.c $(LINUX_DIR)/tests/gpu-scene-render.c \
		$(LINUX_DIR)/tests/gpu-scene-edit.c $(LINUX_DIR)/tests/gpu-scene-ref.c -lm -o $@

$(GPU_SCENE_REF_TEST): $(LINUX_DIR)/tests/test-gpu-scene-ref.c $(LINUX_DIR)/tests/gpu-scene-ref.c \
		$(LINUX_DIR)/tests/gpu-scene-ref.h
	@mkdir -p $(@D)
	$(HOSTCC) -O2 -Wall -Wextra -Werror -I$(LINUX_DIR)/tests \
		$(LINUX_DIR)/tests/test-gpu-scene-ref.c $(LINUX_DIR)/tests/gpu-scene-ref.c -lm -o $@

# The last line fails on a warning of the builds above, and on a missing log.
$(UNALIGNED) $(SWITCH): $(OUTDIR)/sample/%: $(LINUX_DIR)/tests/qemu/%.c $(CC_MP1)
	@mkdir -p $(@D)
	$(CC_MP1) -O2 -Wall -Wextra -Werror $< -o $@

$(COMPRESSED): $(LINUX_DIR)/tests/qemu/compressed.S
	@mkdir -p $(@D)
	$(CROSS)gcc -nostdlib -static $< -o $@

# Not a part of check: it needs QEMU.
qemu-check: fw qemu-kernel rootfs $(UNALIGNED) $(SWITCH) $(COMPRESSED)
	$(PYTHON) $(LINUX_DIR)/tests/qemu-check.py --sbi $(FW_OUT)/sbi.bin --image $(QEMU_IMAGE) --ramdisk $(ROOTFS) \
		--cpio-tool $(GEN_INIT_CPIO) --work $(OUTDIR)/qemu --release "$$(cat $(QEMU_KOBJ)/include/config/kernel.release)" \
		--compressed $(COMPRESSED) --unaligned $(UNALIGNED) --switch $(SWITCH)

# The build of busybox warns in its own sources, so its log is not looked at.
check: kernel runtime $(SAMPLE) $(UNALIGNED) $(SWITCH) $(GPU_PROGRAMS) $(GPU_HOST_TESTS) busybox rootfs card card-ext4
	$(LINUX_DIR)/tests/test-sources.sh $(OUTDIR)/tests
	PYTHON=$(PYTHON) GPU=$(GPU) HOSTCC="$(HOSTCC)" GHCI_SRC="$(GHCI_SRC)" \
		$(LINUX_DIR)/tests/test-checks.sh $(OUTDIR)/tests $(CROSS) $(KERNEL_CONFIG) $(KOBJ)/.config
	$(LINUX_DIR)/check-config.sh $(KERNEL_CONFIG) $(KOBJ)/.config
	$(PYTHON) $(LINUX_DIR)/tests/test-alias.py --tree $(KSRC) --autoconf $(KOBJ)/include/generated/autoconf.h \
		--work $(OUTDIR)/tests --cc $(HOSTCC)
	$(if $(GPU_HOST_TESTS),$(GPU_SCENE_REF_TEST))
	$(PYTHON) $(NO_COMPRESSED) $(addprefix --data ,$(VMLINUX_DATA)) $(KOBJ)/vmlinux
	$(CHECK_OBJECTS) --tree $(KOBJ) $(addprefix --section ,$(VMLINUX_DATA))
	$(PYTHON) $(NO_COMPRESSED) $(KOBJ)/arch/riscv/kernel/vdso/vdso.so $(SAMPLE) $(UNALIGNED) $(SWITCH) $(BUSYBOX) \
		$(GPU_PROGRAMS)
	find $(KOBJ) -name '*.ko' -print0 | xargs -0 -r $(PYTHON) $(NO_COMPRESSED)
	$(CHECK_OBJECTS) $(MUSL)/lib/libc.a $(MUSL)/lib/crt1.o $(MUSL)/lib/crti.o $(MUSL)/lib/crtn.o $(RT_LIB)
	$(LINUX_DIR)/check-config.sh $(BB_FRAGMENT) $(BB_OBJ)/.config
	$(PYTHON) $(CARD_TOOL) check $(CARD_ARGS) $(CARD_PATH)
	$(SBIN_PATH) $(E2FSCK) -fn $(ROOTFS_EXT4)
	$(PYTHON) $(CARD_TOOL) check $(CARD_EXT4_ARGS) $(CARD_EXT4_PATH)
	grep -i 'warning:' $(KERNEL_LOG) $(HDR_LOG) $(RT)/build.log $(dir $(SAMPLE))build.log; test $$? -eq 1
