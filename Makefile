# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
#     make            builds the firmware of mp1 (boot ROM, boot loader, SBI)
#     make fw-check   runs the firmware's host tests
#     make lint       checks the RTL of the UltraScale+ trees with Verilator
#     make clean
#
# The firmware takes CROSS=, TOOLCHAIN=clang and OUT= as described in
# fw/mp1-common/toolchain.mk.
#

RTL := rtl/mp1
VERILATOR ?= verilator

# The widths and unused signals of the GPU and the CPU are not reported here.
LINT := $(VERILATOR) --lint-only -Wall -fno-dedup \
	-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
	-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC \
	-Wno-SYNCASYNCNET -Wno-UNOPTFLAT
STUBS := sim/lint/xilinx_stubs.v

files = $(sort $(shell find "$(1)" -name '*.v'))

LIB_FPGA := $(call files,$(RTL)/lib/lib-ultrascale+)
LIB_ASIC := $(call files,$(RTL)/lib/lib-asic/asic)
GPU_FPGA := $(call files,$(RTL)/gpu/gpu-ultrascale+)
GPU_ASIC := $(call files,$(RTL)/gpu/gpu-asic)
MPU_FPGA := $(RTL)/mpu/sukuna_top.v $(call files,$(RTL)/mpu/mpu-ultrascale+)

.PHONY: all fw bootrom fw-check lint lint-periph lint-mpu lint-gpu lint-gpu-asic clean

all: fw

fw: bootrom
	$(MAKE) -C fw/mp1-sbi
	$(MAKE) -C fw/mp1-bootloader

bootrom:
	$(MAKE) -C fw/mp1-bootrom

fw-check:
	$(MAKE) -C fw/mp1-sbi check
	$(MAKE) -C fw/mp1-bootloader check

lint: lint-periph lint-mpu lint-gpu

lint-periph:
	$(LINT) --top-module mp_uart16550 $(RTL)/uart/mp_uart16550.v
	$(LINT) --top-module mp_sysregs $(RTL)/sysregs/mp_sysregs.v
	$(LINT) --top-module mp_ddr_err_rec $(LIB_FPGA) $(STUBS) $(RTL)/sysregs/mp_ddr_err_rec.v
	$(LINT) --top-module mp_fan_pwm_out $(RTL)/sysregs/mp_fan_pwm_out.v
	$(LINT) --top-module mp_bootrom $(RTL)/bootrom/mp_bootrom.v
	$(LINT) --top-module mp_ocm $(RTL)/bootrom/mp_ocm.v
	$(LINT) --top-module mp_sdio $(call files,$(RTL)/sdio)
	$(LINT) --top-module mp_eth_gmii $(call files,$(RTL)/eth)
	$(LINT) --top-module mp_soc_xbar $(call files,$(RTL)/axi)
	$(LINT) --top-module mp_jtag_debug $(LIB_FPGA) $(STUBS) $(RTL)/jtag/mp_jtag_debug.v
	$(LINT) --top-module mp_jtag_ddr_mux $(RTL)/jtag/mp_jtag_ddr_mux.v
	$(LINT) --top-module mp_pcie_rp_xcku5p $(call files,$(RTL)/pcierp) $(STUBS)

# mpu-asic is an earlier revision of the core and does not fit sukuna_top.v yet.
lint-mpu:
	$(LINT) -DSYNTH_KINTEX_ULTRASCALE -I$(RTL)/mpu/mpu-ultrascale+/include \
		--top-module sukuna_top $(MPU_FPGA) $(LIB_FPGA) $(STUBS)

lint-gpu:
	$(LINT) -DSYNTH_KINTEX_ULTRASCALE -I$(RTL)/include -I$(RTL)/gpu/gpu-ultrascale+/rop \
		--top-module atg_top $(GPU_FPGA) $(LIB_FPGA) $(STUBS)

# Not part of lint: Verilator warns (MULTIDRIVEN) of registers whose bits are
# written in separate always blocks.
lint-gpu-asic:
	$(LINT) -DSYNTH_ASIC -I$(RTL)/include -I$(RTL)/gpu/gpu-asic/rop \
		--top-module atg_top $(GPU_ASIC) $(LIB_ASIC)

clean:
	$(MAKE) -C fw/mp1-sbi clean
	$(MAKE) -C fw/mp1-bootloader clean
