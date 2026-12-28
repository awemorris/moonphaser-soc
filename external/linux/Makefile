# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Linux for mp1.
#
#     make -C external/linux                  builds the kernel and the C
#                                             compiler of the userland
#     make -C external/linux fetch            gets the sources only
#     make -C external/linux linux-tree       makes the patched kernel tree,
#                                             build/linux/src/linux
#     make -C external/linux kernel           builds the kernel and its modules
#     make -C external/linux modules          the same
#     make -C external/linux musl             builds musl
#     make -C external/linux runtime          builds the compiler runtime and
#                                             build/linux/bin/mp1-linux-cc
#     make -C external/linux refresh-patches  makes linux-patches/ again from
#                                             the commits of that tree
#     make -C external/linux check            builds, then runs the tests on
#                                             the host
#
# Everything made goes into OUT=DIR, build/linux of the repository by default.
# CROSS= is the prefix of the gcc cross tools, riscv64-linux-gnu- by default.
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

# The harts are RV64G: no compressed instructions, and misaligned accesses
# trap.  The kernel chooses its own flags; these are for the userland.
USER_ARCH := -march=rv64imafd_zicsr_zifencei -mabi=lp64d -mno-relax -mstrict-align

# The kernel.
KERNEL_CONFIG := $(LINUX_DIR)/linux-patches/mp1.config
KSRC := $(OUTDIR)/src/linux
KOBJ := $(OUTDIR)/linux
KERNEL_LOG := $(OUTDIR)/log/linux.log

# An empty LOCALVERSION keeps the "+" of a tree with commits of its own out of
# the version.  The user, host, time and number of the build are fixed, so that
# the same sources give the same image.
KBUILD_ARGS = -C $(KSRC) O=$(KOBJ) ARCH=riscv CROSS_COMPILE=$(CROSS) LOCALVERSION= \
	KBUILD_BUILD_USER=mp1 KBUILD_BUILD_HOST=mp1 KBUILD_BUILD_VERSION=1 \
	KBUILD_BUILD_TIMESTAMP="$$(cat $(KOBJ)/.timestamp)"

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
	rt/rt-int64.c rt/rt-int128.c rt/rt-conv.c rt/rt-conv-tf.c)
CC_MP1 := $(OUTDIR)/bin/mp1-linux-cc
SAMPLE := $(OUTDIR)/sample/sample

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

.PHONY: all fetch linux-tree kernel modules musl runtime refresh-patches check FORCE

all: kernel runtime

fetch:
	$(SOURCES) fetch

linux-tree: fetch
	$(SOURCES) tree linux $(OUTDIR)

refresh-patches:
	$(SOURCES) refresh linux $(OUTDIR)

# What the configuration is made from: the fragment, the tree and the compiler.
$(KOBJ)/.inputs: FORCE | linux-tree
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
kernel: $(KOBJ)/.configured
	$(LINUX_DIR)/check-config.sh $(KERNEL_CONFIG) $(KOBJ)/.config
	@$(call logged,$(KERNEL_LOG),$(MAKE) $(KBUILD_ARGS) Image modules)

modules: kernel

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

# A program made with the compiler, which calls the runtime.
$(SAMPLE): $(LINUX_DIR)/tests/sample.c $(CC_MP1)
	@mkdir -p $(@D)
	@: > $(@D)/build.log
	@echo "CC $<"
	@$(call logged,$(@D)/build.log,$(CC_MP1) -O2 -Wall -Wextra -pthread $< -o $@)

# The last line fails on a warning of the builds above, and on a missing log.
check: kernel runtime $(SAMPLE)
	$(LINUX_DIR)/tests/test-sources.sh $(OUTDIR)/tests
	PYTHON=$(PYTHON) $(LINUX_DIR)/tests/test-checks.sh $(OUTDIR)/tests $(CROSS) $(KERNEL_CONFIG) $(KOBJ)/.config
	$(LINUX_DIR)/check-config.sh $(KERNEL_CONFIG) $(KOBJ)/.config
	$(PYTHON) $(NO_COMPRESSED) $(addprefix --data ,$(VMLINUX_DATA)) $(KOBJ)/vmlinux
	$(CHECK_OBJECTS) --tree $(KOBJ) $(addprefix --section ,$(VMLINUX_DATA))
	$(PYTHON) $(NO_COMPRESSED) $(KOBJ)/arch/riscv/kernel/vdso/vdso.so $(SAMPLE)
	find $(KOBJ) -name '*.ko' -print0 | xargs -0 -r $(PYTHON) $(NO_COMPRESSED)
	$(CHECK_OBJECTS) $(MUSL)/lib/libc.a $(MUSL)/lib/crt1.o $(MUSL)/lib/crti.o $(MUSL)/lib/crtn.o $(RT_LIB)
	grep -i 'warning:' $(KERNEL_LOG) $(RT)/build.log $(dir $(SAMPLE))build.log; test $$? -eq 1
