# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
#     make                   builds the firmware of mp1 (boot ROM, boot loader, SBI)
#     make fw-check          runs the firmware's host tests
#     make lint              checks the RTL with Verilator: the peripherals, the
#                            CPU, the GPU and the board top
#     make sim               runs the SoC's testbenches (sim/run.sh)
#     make board-tcl-check   tests board.tcl and the Vivado scripts, with
#                            stand-ins for Vivado
#     make external-check    checks that external/ is as it was pulled
#     make gpu-config        makes the GPU's configuration header (GPU_CFG)
#     make clean
#
# The firmware takes CROSS=, TOOLCHAIN=clang and OUT= as described in
# fw/mp1-common/toolchain.mk.
#

ROOT := $(CURDIR)
include $(ROOT)/mk/external.mk

RTL := rtl/mp1
VERILATOR ?= verilator

# The widths and unused signals of the GPU and the CPU are not reported here.
LINT := $(VERILATOR) --lint-only -Wall -fno-dedup \
	-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
	-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC \
	-Wno-SYNCASYNCNET -Wno-UNOPTFLAT

LIB_SRCS := $(call rtl_files,$(LIB_RTL_DIR))
GPU_SRCS := $(call rtl_files,$(GPU_RTL_DIR))
MPU_SRCS := $(MPU_TOP) $(call rtl_files,$(MPU_RTL_DIR))

.PHONY: all fw bootrom fw-check lint lint-periph lint-mpu lint-gpu lint-top sim board-tcl-check external-check gpu-config clean

all: fw

fw: bootrom
	$(MAKE) -C fw/mp1-sbi
	$(MAKE) -C fw/mp1-bootloader

bootrom:
	$(MAKE) -C fw/mp1-bootrom

fw-check:
	$(MAKE) -C fw/mp1-sbi check
	$(MAKE) -C fw/mp1-bootloader check

# The GPU reads its configuration from a generated header.
gpu-config:
	$(MAKE) -B -C $(GPU_DIR) include/atg_config.vh CFG=$(GPU_CFG)

lint: lint-periph lint-mpu lint-gpu lint-top

lint-periph: gpu-config
	$(LINT) --top-module mp_uart16550 $(RTL)/uart/mp_uart16550.v
	$(LINT) --top-module mp_sysregs $(RTL)/sysregs/mp_sysregs.v
	$(LINT) --top-module mp_ddr_err_rec $(LIB_SRCS) $(STUBS) $(RTL)/sysregs/mp_ddr_err_rec.v
	$(LINT) --top-module mp_fan_pwm_out $(RTL)/sysregs/mp_fan_pwm_out.v
	$(LINT) --top-module mp_bootrom $(RTL)/bootrom/mp_bootrom.v
	$(LINT) --top-module mp_ocm $(RTL)/bootrom/mp_ocm.v
	$(LINT) --top-module mp_sdio $(call rtl_files,$(RTL)/sdio)
	$(LINT) --top-module mp_eth_gmii $(call rtl_files,$(RTL)/eth)
	$(LINT) --top-module mp_soc_xbar $(call rtl_files,$(RTL)/axi)
	$(LINT) --top-module mp_jtag_debug $(LIB_SRCS) $(STUBS) $(RTL)/jtag/mp_jtag_debug.v
	$(LINT) --top-module mp_jtag_ddr_mux $(RTL)/jtag/mp_jtag_ddr_mux.v
	$(LINT) --top-module mp_pcie_rp_xcku5p $(call rtl_files,$(RTL)/pcierp) $(STUBS)

lint-mpu:
	$(LINT) -DSYNTH_KINTEX_ULTRASCALE -I$(MPU_RTL_DIR)/include \
		--top-module sukuna_top $(MPU_SRCS) $(LIB_SRCS) $(STUBS)

# BLKSEQ: a simulation-only reference function of the rasterizer (under
# `ifndef SYNTHESIS) assigns with = and is called from clocked blocks.
lint-gpu: gpu-config
	$(LINT) -Wno-BLKSEQ -DSYNTH_KINTEX_ULTRASCALE -I$(GPU_INC_DIR) -I$(GPU_RTL_DIR)/rop \
		--top-module atg_top $(GPU_SRCS) $(LIB_SRCS) $(STUBS)

lint-top:
	$(MAKE) -C boards/soc-mp1-xcku5p lint-board-tcl

sim: gpu-config
	sim/run.sh

board-tcl-check:
	tclsh mk/test-board-tcl.tcl

external-check:
	LIB_RTL_DIR=$(LIB_RTL_DIR) tools/check-external.sh

clean:
	$(MAKE) -C fw/mp1-sbi clean
	$(MAKE) -C fw/mp1-bootloader clean
