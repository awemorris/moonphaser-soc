# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Where the CPU and the GPU are, for the Makefiles.  external/ holds them as
# git subtrees; do not edit the files there.  ROOT is the repository's root.
#

CPU_DIR     := $(ROOT)/external/sukuna-risc
GPU_DIR     := $(ROOT)/external/lumiere-gpu
MPU_RTL_DIR := $(CPU_DIR)/rtl/mpu-ultrascale+
MPU_TOP     := $(CPU_DIR)/rtl/sukuna_top.v
GPU_RTL_DIR := $(GPU_DIR)/rtl/gpu/gpu-v003-ultrascale+
LIB_RTL_DIR := $(GPU_DIR)/rtl/lib/lib-v003-ultrascale+
GPU_INC_DIR := $(GPU_DIR)/include
BSP_DIR     := $(GPU_DIR)/boards/bsp
STUBS       := $(GPU_DIR)/sim/lint/xilinx_stubs.v

# The configuration of the GPU on the board, and the one gpu-config makes the
# header from (the name of a file of the GPU's config/, or a path).
BOARD_GPU_CFG := atg3-gfx-vk10-fpga-xcku5p
GPU_CFG       ?= $(BOARD_GPU_CFG)

PYTHON ?= /usr/bin/python3

# The .v files below the directories $(1).  A subdirectory named lib is not
# entered: the CPU's tree carries its own copy of the library, and the GPU's
# tree may carry the one that is listed separately (LIB_RTL_DIR).
rtl_files = $(shell find $(1) -mindepth 1 -type d -name lib -prune -o -type f -name '*.v' -print | sort)
