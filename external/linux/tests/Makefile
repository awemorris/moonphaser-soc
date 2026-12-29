# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# gpu-scene, the 3D demo: a test pattern, a cube, a torus, and a cube with the
# digits 1 to 6 on its faces.
#
#     make            builds gpu-scene for the machine that runs make
#     make run        builds it and shows the textured cube, as root, on a
#                     machine that has the GPU and its Linux driver
#     make check      runs the tests that need no GPU
#     make card       builds the SD card image of Linux for mp1, which has
#                     gpu-scene in /bin
#     make clean      removes what this file built
#
# SCENE chooses the scene of "make run": pattern, cube, torus, texcube or
# texcube-smooth.  GHCI_SOURCE is a tree of lumiere-gpu, by default the
# submodule: git submodule update --init external/lumiere-gpu.
#
# For mp1 use "make card": its CPU has no compressed instructions, which the C
# library of an ordinary riscv64 compiler contains.
#

HERE := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
ROOT := $(abspath $(HERE)/../../..)
OUT ?= $(ROOT)/build/gpu-scene
GHCI_SOURCE ?= $(ROOT)/external/lumiere-gpu
GHCI_SRC := $(abspath $(GHCI_SOURCE))
SCENE ?= texcube

CFLAGS ?= -O2 -Wall -Wextra
DRM_CFLAGS ?= -idirafter /usr/include/drm -idirafter /usr/include/libdrm
GHCI_CFLAGS := -I$(GHCI_SRC)/drivers/linux-dri/include/uapi/drm -I$(GHCI_SRC)/include
GHCI_HEADERS := $(GHCI_SRC)/drivers/linux-dri/include/uapi/drm/ghci_drm.h \
	$(GHCI_SRC)/include/ghci_cmd.h

SOURCES := $(addprefix $(HERE)/,gpu-scene.c gpu-scene-render.c gpu-scene-edit.c gpu-scene-ref.c)
HEADERS := $(addprefix $(HERE)/,gpu-scene-render.h gpu-scene-edit.h gpu-scene-ref.h \
	gpu-scene-shaders.h)

.PHONY: all run check card clean

all: $(OUT)/gpu-scene

$(OUT)/gpu-scene: $(SOURCES) $(HEADERS) $(GHCI_HEADERS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(DRM_CFLAGS) $(GHCI_CFLAGS) $(SOURCES) -lm -o $@

$(GHCI_HEADERS):
	@echo "$@ is missing: git submodule update --init external/lumiere-gpu" >&2; exit 1

run: $(OUT)/gpu-scene
	$(OUT)/gpu-scene -n 0 $(SCENE)

$(OUT)/test-gpu-scene-ref: $(HERE)/test-gpu-scene-ref.c $(HERE)/gpu-scene-ref.c \
		$(HERE)/gpu-scene-ref.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -I$(HERE) $(HERE)/test-gpu-scene-ref.c $(HERE)/gpu-scene-ref.c -lm -o $@

check: $(OUT)/test-gpu-scene-ref
	$(OUT)/test-gpu-scene-ref

card:
	$(MAKE) -C $(HERE)/.. card GPU=1 GHCI_SOURCE=$(GHCI_SRC)

clean:
	rm -f $(OUT)/gpu-scene $(OUT)/test-gpu-scene-ref
