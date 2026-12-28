# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Linux for mp1.
#
#     make -C external/linux                  gets the sources and patches them
#     make -C external/linux fetch            gets the sources only
#     make -C external/linux linux-tree       makes the patched kernel tree,
#                                             build/linux/src/linux
#     make -C external/linux refresh-patches  makes linux-patches/ again from
#                                             the commits of that tree
#     make -C external/linux check            runs the tests on the host
#
# Everything made goes into OUT=DIR, build/linux of the repository by default.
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

.PHONY: all fetch linux-tree refresh-patches check

all: linux-tree

fetch:
	$(SOURCES) fetch

linux-tree: fetch
	$(SOURCES) tree linux $(OUTDIR)

refresh-patches:
	$(SOURCES) refresh linux $(OUTDIR)

check:
	tests/test-sources.sh $(OUTDIR)/tests
