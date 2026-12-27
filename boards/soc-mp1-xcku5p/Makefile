# Moonphaser SoC v1 — HamGeek XCKU5P Makefile (xcku5p-ffvb676-2-i)
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

ROOT        := $(abspath ../..)
TOP         := moonphaser_xcku5p_top
GPU_RTL_DIR := $(ROOT)/rtl/mp1/gpu/gpu-ultrascale+
MPU_RTL_DIR := $(ROOT)/rtl/mp1/mpu/mpu-ultrascale+
LIB_RTL_DIR := $(ROOT)/rtl/mp1/lib/lib-ultrascale+
PERIPH_DIR  := $(ROOT)/rtl/mp1
BSP_DIR     := $(ROOT)/boards/bsp
STUBS       := $(ROOT)/sim/lint/xilinx_stubs.v

PERIPH_SRCS := \
	$(PERIPH_DIR)/sdio/mp_sdio_crc.v \
	$(PERIPH_DIR)/sdio/mp_sdio.v \
	$(PERIPH_DIR)/eth/mp_eth_crc32.v \
	$(PERIPH_DIR)/eth/mp_eth_mdio.v \
	$(PERIPH_DIR)/eth/mp_eth_dma.v \
	$(PERIPH_DIR)/eth/mp_eth_gmii.v \
	$(PERIPH_DIR)/uart/mp_uart16550.v \
	$(PERIPH_DIR)/sysregs/mp_sysregs.v \
	$(PERIPH_DIR)/sysregs/mp_ddr_err_rec.v \
	$(PERIPH_DIR)/sysregs/mp_fan_pwm_out.v \
	$(PERIPH_DIR)/bootrom/mp_bootrom.v \
	$(PERIPH_DIR)/bootrom/mp_ocm.v \
	$(PERIPH_DIR)/axi/mp_soc_xbar.v \
	$(PERIPH_DIR)/jtag/mp_jtag_debug.v \
	$(PERIPH_DIR)/jtag/mp_jtag_ddr_mux.v

PCIERP_SRCS := \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_csr.v \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_ecam.v \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_out_mmio.v \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_rq_arb.v \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_rc_demux.v \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_inb_dma.v \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_core.v \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_xcku5p.v

PCIERP_STUB := $(PERIPH_DIR)/pcierp/mp_pcie4_uscale_plus_rp_stub.v

BOARD_SRCS := \
	$(CURDIR)/lib/moonphaser_clk.v \
	$(CURDIR)/lib/moonphaser_mig.v \
	$(CURDIR)/lib/moonphaser_jtag.v \
	$(CURDIR)/lib/moonphaser_jtag_dbg.v \
	$(CURDIR)/moonphaser_xcku5p_top.v

.PHONY: all synth bootrom lint-top lint-board-tcl clean

all:
	$(ROOT)/mk/vivado-build.sh soc-mp1-xcku5p $(TOP)

synth:
	VIVADO_SYNTH_ONLY=1 $(ROOT)/mk/vivado-build.sh soc-mp1-xcku5p $(TOP)

bootrom:
	$(MAKE) -C $(ROOT)/fw/mp1-bootrom all

lint-top:
	verilator --lint-only -Wall -DSYNTH_KINTEX_ULTRASCALE -fno-dedup \
		-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
		-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-SYNCASYNCNET \
		-Wno-UNOPTFLAT \
		-I$(PERIPH_DIR)/include -I$(GPU_RTL_DIR)/rop -I$(MPU_RTL_DIR)/include \
		--top-module $(TOP) \
		$(BOARD_SRCS) $(PERIPH_SRCS) $(PCIERP_SRCS) $(PCIERP_STUB) \
		$(ROOT)/rtl/mp1/mpu/sukuna_top.v \
		$(shell find $(MPU_RTL_DIR) -name '*.v' | sort) \
		$(shell find $(GPU_RTL_DIR) -name '*.v' | sort) \
		$(shell find $(LIB_RTL_DIR) -name '*.v' | sort) \
		$(BSP_DIR)/generic/am_jtag_regs.v \
		$(STUBS)

lint-board-tcl:
	@set -e; \
	files=$$(printf 'set ::vivado_build_board_sourcing 1; source board.tcl; puts [join [board_rtl_files %s %s %s] " "]\n' "$(ROOT)" "$(CURDIR)" "$(TOP)" | tclsh); \
	incdirs=$$(printf 'set ::vivado_build_board_sourcing 1; source board.tcl; set out {}; foreach d [board_include_dirs %s %s] { lappend out "-I$$d" }; puts [join $$out " "]\n' "$(ROOT)" "$(CURDIR)" | tclsh); \
	extras=$$(printf 'set ::vivado_build_board_sourcing 1; source board.tcl; set out {}; set a [board_synth_extra_args %s %s %s xcku5p]; for {set i 0} {$$i < [llength $$a]} {incr i} { set k [lindex $$a $$i]; if {$$k eq "-verilog_define"} { incr i; lappend out "-D[lindex $$a $$i]" } elseif {$$k eq "-generic"} { incr i; lappend out "-G[lindex $$a $$i]" } }; puts [join $$out " "]\n' "$(ROOT)" "$(CURDIR)" "$(TOP)" | tclsh); \
	verilator --lint-only -DSYNTH_KINTEX_ULTRASCALE -fno-dedup \
		-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
		-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-SYNCASYNCNET \
		-Wno-UNOPTFLAT -Wno-BLKSEQ -Wno-INITIALDLY -Wno-CASEINCOMPLETE \
		$$incdirs $$extras --top-module $(TOP) $$files $(STUBS)

clean:
	$(MAKE) -C $(ROOT)/fw/mp1-bootrom clean
