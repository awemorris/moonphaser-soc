# Moonphaser SoC v1 — HamGeek XCKU5P Makefile (xcku5p-ffvb676-2-i)
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

ROOT        := $(abspath ../..)
include $(ROOT)/mk/external.mk
TOP         := moonphaser_xcku5p_top
PERIPH_DIR  := $(ROOT)/rtl/mp1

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
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_state.v \
	$(PERIPH_DIR)/pcierp/mp_pcie_rp_xcku5p.v

PCIERP_STUB := $(PERIPH_DIR)/pcierp/mp_pcie4_uscale_plus_rp_stub.v

BOARD_SRCS := \
	$(CURDIR)/lib/moonphaser_clk.v \
	$(CURDIR)/lib/moonphaser_mig.v \
	$(CURDIR)/lib/moonphaser_jtag.v \
	$(CURDIR)/lib/moonphaser_jtag_dbg.v \
	$(CURDIR)/moonphaser_xcku5p_top.v

.PHONY: all synth bootrom gpu-config lint-periph lint-top lint-board-tcl test-error-regs test-ddr-alias test-ddr-alias-top test-disp-only test-disp-only-run card clean

gpu-config:
	$(MAKE) -C $(ROOT) gpu-config >/dev/null

all: gpu-config
	$(ROOT)/mk/vivado-build.sh soc-mp1-xcku5p $(TOP)

synth: gpu-config
	VIVADO_SYNTH_ONLY=1 $(ROOT)/mk/vivado-build.sh soc-mp1-xcku5p $(TOP)

bootrom:
	$(MAKE) -C $(ROOT)/fw/mp1-bootrom all

lint-periph:
	verilator --lint-only -Wall --top-module mp_uart16550 $(PERIPH_DIR)/uart/mp_uart16550.v
	verilator --lint-only -Wall --top-module mp_sysregs   $(PERIPH_DIR)/sysregs/mp_sysregs.v
	verilator --lint-only -Wall --top-module mp_ddr_err_rec \
		$(LIB_RTL_DIR)/arith/am_add.v $(PERIPH_DIR)/sysregs/mp_ddr_err_rec.v
	verilator --lint-only -Wall --top-module mp_fan_pwm_out $(PERIPH_DIR)/sysregs/mp_fan_pwm_out.v
	verilator --lint-only -Wall --top-module mp_bootrom   $(PERIPH_DIR)/bootrom/mp_bootrom.v
	verilator --lint-only -Wall --top-module mp_ocm       $(PERIPH_DIR)/bootrom/mp_ocm.v
	verilator --lint-only -Wall -Wno-DECLFILENAME --top-module mp_sdio \
		$(PERIPH_DIR)/sdio/mp_sdio_crc.v $(PERIPH_DIR)/sdio/mp_sdio.v
	verilator --lint-only -Wall -Wno-DECLFILENAME --top-module mp_eth_gmii \
		$(PERIPH_DIR)/eth/mp_eth_crc32.v $(PERIPH_DIR)/eth/mp_eth_mdio.v \
		$(PERIPH_DIR)/eth/mp_eth_dma.v $(PERIPH_DIR)/eth/mp_eth_gmii.v
	verilator --lint-only -Wall -Wno-DECLFILENAME --top-module mp_soc_xbar \
		$(PERIPH_DIR)/axi/mp_soc_xbar.v
	verilator --lint-only -Wall --top-module mp_jtag_debug \
		$(LIB_RTL_DIR)/bus/am_sync.v $(PERIPH_DIR)/jtag/mp_jtag_debug.v
	verilator --lint-only -Wall --top-module mp_jtag_ddr_mux \
		$(PERIPH_DIR)/jtag/mp_jtag_ddr_mux.v
	verilator --lint-only -Wall -Wno-DECLFILENAME --top-module mp_pcie_rp_xcku5p \
		$(PCIERP_SRCS) $(PCIERP_STUB) $(STUBS)

lint-top: gpu-config
	verilator --lint-only -Wall -DSYNTH_KINTEX_ULTRASCALE -fno-dedup \
		-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
		-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-SYNCASYNCNET \
		-Wno-UNOPTFLAT -Wno-BLKSEQ \
		-I$(GPU_INC_DIR) -I$(GPU_RTL_DIR)/rop -I$(MPU_RTL_DIR)/include \
		--top-module $(TOP) \
		$(BOARD_SRCS) $(PERIPH_SRCS) $(PCIERP_SRCS) $(PCIERP_STUB) \
		$(MPU_TOP) \
		$(call rtl_files,$(MPU_RTL_DIR)) \
		$(call rtl_files,$(GPU_RTL_DIR)) \
		$(call rtl_files,$(LIB_RTL_DIR)) \
		$(BSP_DIR)/generic/am_jtag_regs.v \
		$(STUBS)

lint-board-tcl: gpu-config
	@set -e; \
	files=$$(printf 'set ::vivado_build_board_sourcing 1; source board.tcl; puts [join [board_rtl_files %s %s %s] " "]\n' "$(ROOT)" "$(CURDIR)" "$(TOP)" | tclsh); \
	incdirs=$$(printf 'set ::vivado_build_board_sourcing 1; source board.tcl; set out {}; foreach d [board_include_dirs %s %s] { lappend out "-I$$d" }; puts [join $$out " "]\n' "$(ROOT)" "$(CURDIR)" | tclsh); \
	extras=$$(printf 'set ::vivado_build_board_sourcing 1; source board.tcl; set out {}; set a [board_synth_extra_args %s %s %s xcku5p]; for {set i 0} {$$i < [llength $$a]} {incr i} { set k [lindex $$a $$i]; if {$$k eq "-verilog_define"} { incr i; lappend out "-D[lindex $$a $$i]" } elseif {$$k eq "-generic"} { incr i; lappend out "-G[lindex $$a $$i]" } }; puts [join $$out " "]\n' "$(ROOT)" "$(CURDIR)" "$(TOP)" | tclsh); \
	verilator --lint-only -DSYNTH_KINTEX_ULTRASCALE -fno-dedup \
		-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
		-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-SYNCASYNCNET \
		-Wno-UNOPTFLAT -Wno-BLKSEQ -Wno-INITIALDLY -Wno-CASEINCOMPLETE \
		$$incdirs $$extras --top-module $(TOP) $$files $(STUBS)

test-error-regs: lint-periph lint-board-tcl
	$(PYTHON) $(GPU_DIR)/mk/arith_lint.py $(PERIPH_DIR)/sysregs/mp_ddr_err_rec.v
	cd $(ROOT) && ./sim/run.sh mp_ddr_err_rec mp_err_intg
	mkdir -p $(ROOT)/build/sim
	gcc -O2 -Wall -Wextra -Werror -DMP1_JTAG_SIM -Dmain=mp1_jtag_main \
		-I$(ROOT)/tools/mp1-jtag -c $(ROOT)/tools/mp1-jtag/mp1-jtag.c \
		-o $(ROOT)/build/sim/mp1_jtag_sim.o
	g++ -O2 -Wall -Wextra -Werror -I$(ROOT)/tools/mp1-jtag \
		$(ROOT)/sim/tb/tb_mp1_jtag_errs.cpp $(ROOT)/build/sim/mp1_jtag_sim.o \
		-o $(ROOT)/build/sim/tb_mp1_jtag_errs
	$(ROOT)/build/sim/tb_mp1_jtag_errs
	rm -f $(ROOT)/build/sim/tb_mp1_jtag_errs_rtl
	verilator --cc --exe --build -j 2 -Wall --top-module mp_jtag_debug \
		--Mdir $(ROOT)/build/sim/obj_mp1_jtag_errs_rtl \
		-o ../tb_mp1_jtag_errs_rtl \
		-CFLAGS "-O2 -Wall -Wextra -Werror -I$(ROOT)/tools/mp1-jtag" \
		-LDFLAGS "$(ROOT)/build/sim/mp1_jtag_sim.o" \
		$(LIB_RTL_DIR)/bus/am_sync.v $(PERIPH_DIR)/jtag/mp_jtag_debug.v \
		$(ROOT)/sim/tb/tb_mp1_jtag_errs_rtl.cpp
	$(ROOT)/build/sim/tb_mp1_jtag_errs_rtl
	rm -f $(ROOT)/build/sim/tb_mp1_jtag_reset_overlap
	verilator --cc --exe --build -j 1 -Wall --top-module mp_jtag_debug \
		--Mdir $(ROOT)/build/sim/obj_mp1_jtag_reset_overlap \
		-o ../tb_mp1_jtag_reset_overlap \
		-CFLAGS "-O2 -Wall -Wextra -Werror -I$(ROOT)/tools/mp1-jtag" \
		-LDFLAGS "$(ROOT)/build/sim/mp1_jtag_sim.o" \
		$(LIB_RTL_DIR)/bus/am_sync.v $(PERIPH_DIR)/jtag/mp_jtag_debug.v \
		$(ROOT)/sim/tb/tb_mp1_jtag_reset_overlap.cpp
	$(ROOT)/build/sim/tb_mp1_jtag_reset_overlap
	rm -f $(ROOT)/build/sim/tb_mp_jtag_rst_replay
	verilator --cc --exe --build -j 2 -Wall --top-module mp_jtag_debug \
		--Mdir $(ROOT)/build/sim/obj_mp_jtag_rst_replay \
		-o ../tb_mp_jtag_rst_replay \
		-CFLAGS "-O2 -Wall -Wextra -Werror" \
		$(LIB_RTL_DIR)/bus/am_sync.v $(PERIPH_DIR)/jtag/mp_jtag_debug.v \
		$(ROOT)/sim/tb/tb_mp_jtag_rst_replay.cpp
	$(ROOT)/build/sim/tb_mp_jtag_rst_replay
	rm -f $(ROOT)/build/sim/tb_mp_jtag_uart_fifo
	verilator --cc --exe --build -j 1 -Wall --top-module mp_jtag_debug \
		--Mdir $(ROOT)/build/sim/obj_mp_jtag_uart_fifo \
		-o ../tb_mp_jtag_uart_fifo \
		-CFLAGS "-O2 -Wall -Wextra -Werror" \
		$(LIB_RTL_DIR)/bus/am_sync.v $(PERIPH_DIR)/jtag/mp_jtag_debug.v \
		$(ROOT)/sim/tb/tb_mp_jtag_uart_fifo.cpp
	$(ROOT)/build/sim/tb_mp_jtag_uart_fifo
	verilator --binary --timing -j 1 -O2 -Mdir $(ROOT)/build/sim/obj_mp_noeth_err_top \
		-DSYNTH_KINTEX_ULTRASCALE -DMP1_NO_PCIERP_PORTS -fno-dedup \
		-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
		-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-SYNCASYNCNET \
		-Wno-UNOPTFLAT -Wno-TIMESCALEMOD -Wno-BLKSEQ -Wno-INITIALDLY -Wno-CASEINCOMPLETE \
		-I$(GPU_INC_DIR) -I$(MPU_RTL_DIR)/include \
		--top-module mp_noeth_err_top_tb \
		$(ROOT)/sim/tb/mp_noeth_err_top_tb.v \
		$(CURDIR)/lib/moonphaser_clk.v $(CURDIR)/lib/moonphaser_mig.v \
		$(CURDIR)/lib/moonphaser_jtag_dbg.v $(CURDIR)/moonphaser_xcku5p_top.v \
		$(PERIPH_DIR)/sdio/mp_sdio_crc.v $(PERIPH_DIR)/sdio/mp_sdio.v \
		$(PERIPH_DIR)/uart/mp_uart16550.v $(PERIPH_DIR)/sysregs/mp_sysregs.v \
		$(PERIPH_DIR)/sysregs/mp_ddr_err_rec.v $(PERIPH_DIR)/sysregs/mp_fan_pwm_out.v \
		$(PERIPH_DIR)/bootrom/mp_bootrom.v $(PERIPH_DIR)/bootrom/mp_ocm.v \
		$(PERIPH_DIR)/axi/mp_soc_xbar.v $(PERIPH_DIR)/jtag/mp_jtag_debug.v \
		$(PERIPH_DIR)/jtag/mp_jtag_ddr_mux.v $(MPU_TOP) \
		$(call rtl_files,$(MPU_RTL_DIR) $(LIB_RTL_DIR))
	$(ROOT)/build/sim/obj_mp_noeth_err_top/Vmp_noeth_err_top_tb

DDR_ALIAS_WIN_BASE ?= 0x840000000
DDR_ALIAS_TRUNC    ?= 1
DDR_ALIAS_MASK     ?= 0x3fe
DDR_ALIAS_SEEDS    ?= 10
DDR_ALIAS_ITERS    ?= 6000

test-ddr-alias: gpu-config
	mkdir -p $(ROOT)/build/sim
	riscv64-linux-gnu-gcc -march=rv64g_zicbom -mabi=lp64d -O2 -ffreestanding -fno-builtin -Wall -Wextra -Werror \
		-nostdlib -nostartfiles -static -Wl,--build-id=none -Wl,--no-warn-rwx-segments \
		-Wl,-T$(CPU_DIR)/tb/sw/ddr_alias.ld \
		-o $(ROOT)/build/sim/ddr_alias_test.elf \
		$(CPU_DIR)/tb/sw/ddr_alias_crt0.S \
		$(CPU_DIR)/tb/sw/ddr_alias_test.c
	riscv64-linux-gnu-objcopy -O binary \
		$(ROOT)/build/sim/ddr_alias_test.elf \
		$(ROOT)/build/sim/ddr_alias_test.bin
	verilator --cc --exe --build -j 1 -O2 \
		-Wno-fatal -Wno-lint -Wno-PINMISSING \
		--x-assign 0 --x-initial 0 \
		-GTRUNC_HIGH_TO_UNMAPPED=$(DDR_ALIAS_TRUNC) \
		-I$(MPU_RTL_DIR)/include \
		--top-module mp_ddr_alias_sim_top \
		--Mdir $(ROOT)/build/sim/obj_mp_ddr_alias \
		-o ../tb_mp_ddr_alias \
		-CFLAGS "-O2 -Wall -Wextra -Werror" \
		$(ROOT)/sim/tb/mp_ddr_alias_sim_top.v \
		$(PERIPH_DIR)/axi/mp_soc_xbar.v \
		$(PERIPH_DIR)/sysregs/mp_sysregs.v \
		$(MPU_TOP) \
		$(call rtl_files,$(MPU_RTL_DIR) $(LIB_RTL_DIR)) \
		$(ROOT)/sim/tb/tb_mp_ddr_alias.cpp
	$(ROOT)/build/sim/tb_mp_ddr_alias \
		+bin=$(ROOT)/build/sim/ddr_alias_test.bin \
		+win_base=$(DDR_ALIAS_WIN_BASE) \
		+mask=$(DDR_ALIAS_MASK) \
		+seeds=$(DDR_ALIAS_SEEDS) \
		+iters=$(DDR_ALIAS_ITERS)

test-ddr-alias-top: gpu-config
	mkdir -p $(ROOT)/build/sim
	riscv64-linux-gnu-gcc -march=rv64g_zicbom -mabi=lp64d -O2 -ffreestanding -fno-builtin \
		-nostdlib -nostartfiles -static -Wl,--build-id=none -Wl,--no-warn-rwx-segments \
		-Wl,-T$(CPU_DIR)/tb/sw/ddr_alias.ld \
		-o $(ROOT)/build/sim/ddr_alias_top_test.elf \
		$(CPU_DIR)/tb/sw/ddr_alias_top_test.S
	riscv64-linux-gnu-objcopy -O binary \
		$(ROOT)/build/sim/ddr_alias_top_test.elf \
		$(ROOT)/build/sim/ddr_alias_top_test.bin
	$(PYTHON) -c 'import struct,sys; d=open(sys.argv[1],"rb").read(); d+=b"\x00"*((4-len(d)%4)%4); open(sys.argv[2],"w").write("\n".join(f"{w:08x}" for (w,) in struct.iter_unpack("<I",d))+"\n")' \
		$(ROOT)/build/sim/ddr_alias_top_test.bin $(ROOT)/build/sim/ddr_alias_top_test.hex
	verilator --binary --timing -j 1 -O2 -Mdir $(ROOT)/build/sim/obj_mp_ddr_alias_top \
		-DSYNTH_KINTEX_ULTRASCALE -DMP1_NO_PCIERP_PORTS -fno-dedup \
		-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
		-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-SYNCASYNCNET \
		-Wno-UNOPTFLAT -Wno-TIMESCALEMOD -Wno-BLKSEQ -Wno-INITIALDLY -Wno-CASEINCOMPLETE \
		-I$(GPU_INC_DIR) -I$(MPU_RTL_DIR)/include \
		--top-module mp_ddr_alias_top_tb \
		$(ROOT)/sim/tb/tb_mp_ddr_alias_top.v \
		$(CURDIR)/lib/moonphaser_clk.v $(CURDIR)/lib/moonphaser_mig.v \
		$(CURDIR)/lib/moonphaser_jtag_dbg.v $(CURDIR)/moonphaser_xcku5p_top.v \
		$(PERIPH_DIR)/sdio/mp_sdio_crc.v $(PERIPH_DIR)/sdio/mp_sdio.v \
		$(PERIPH_DIR)/uart/mp_uart16550.v $(PERIPH_DIR)/sysregs/mp_sysregs.v \
		$(PERIPH_DIR)/sysregs/mp_ddr_err_rec.v $(PERIPH_DIR)/sysregs/mp_fan_pwm_out.v \
		$(PERIPH_DIR)/bootrom/mp_bootrom.v $(PERIPH_DIR)/bootrom/mp_ocm.v \
		$(PERIPH_DIR)/axi/mp_soc_xbar.v $(PERIPH_DIR)/jtag/mp_jtag_debug.v \
		$(PERIPH_DIR)/jtag/mp_jtag_ddr_mux.v $(MPU_TOP) \
		$(call rtl_files,$(MPU_RTL_DIR) $(LIB_RTL_DIR))
	$(ROOT)/build/sim/obj_mp_ddr_alias_top/Vmp_ddr_alias_top_tb \
		+hex=$(ROOT)/build/sim/ddr_alias_top_test.hex

DISP_ONLY_MUT ?= none

# The display-only configuration replaces the GPU's header for the test; the
# board's configuration comes back afterwards, also when the test fails.
test-disp-only:
	$(MAKE) -C $(ROOT) gpu-config GPU_CFG=$(CURDIR)/disp-only.mk >/dev/null
	@$(MAKE) test-disp-only-run; rc=$$?; \
	$(MAKE) -C $(ROOT) gpu-config GPU_CFG=$(BOARD_GPU_CFG) >/dev/null || rc=1; \
	exit $$rc

test-disp-only-run:
	mkdir -p $(ROOT)/build/sim
	riscv64-linux-gnu-gcc -march=rv64g_zicbom -mabi=lp64d -O2 -ffreestanding -fno-builtin -Wall -Wextra -Werror \
		-nostdlib -nostartfiles -static -Wl,--build-id=none -Wl,--no-warn-rwx-segments \
		-I$(GPU_INC_DIR) -Wl,-T$(ROOT)/sim/tb/mp_disp_only.ld \
		-o $(ROOT)/build/sim/mp_disp_only_sw.elf \
		$(ROOT)/sim/tb/mp_disp_only_crt0.S \
		$(ROOT)/sim/tb/mp_disp_only_sw.c
	riscv64-linux-gnu-objcopy -O binary \
		$(ROOT)/build/sim/mp_disp_only_sw.elf \
		$(ROOT)/build/sim/mp_disp_only_sw.bin
	$(PYTHON) -c 'import struct,sys; d=open(sys.argv[1],"rb").read(); d+=b"\x00"*((4-len(d)%4)%4); open(sys.argv[2],"w").write("\n".join(f"{w:08x}" for (w,) in struct.iter_unpack("<I",d))+"\n")' \
		$(ROOT)/build/sim/mp_disp_only_sw.bin $(ROOT)/build/sim/mp_disp_only_sw.hex
	verilator --binary --timing -j 2 -O2 -Mdir $(ROOT)/build/sim/obj_mp_disp_only_top \
		-DSYNTH_KINTEX_ULTRASCALE -DMP1_NO_PCIERP_PORTS -fno-dedup \
		-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
		-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-SYNCASYNCNET \
		-Wno-UNOPTFLAT -Wno-TIMESCALEMOD -Wno-BLKSEQ -Wno-INITIALDLY -Wno-CASEINCOMPLETE \
		-I$(GPU_INC_DIR) -I$(GPU_RTL_DIR)/rop -I$(MPU_RTL_DIR)/include \
		--top-module mp_disp_only_top_tb \
		$(ROOT)/sim/tb/mp_disp_only_top_tb.v \
		$(CURDIR)/lib/moonphaser_clk.v $(CURDIR)/lib/moonphaser_mig.v \
		$(CURDIR)/lib/moonphaser_jtag.v $(CURDIR)/lib/moonphaser_jtag_dbg.v \
		$(CURDIR)/moonphaser_xcku5p_top.v \
		$(PERIPH_DIR)/sdio/mp_sdio_crc.v $(PERIPH_DIR)/sdio/mp_sdio.v \
		$(PERIPH_DIR)/uart/mp_uart16550.v $(PERIPH_DIR)/sysregs/mp_sysregs.v \
		$(PERIPH_DIR)/sysregs/mp_ddr_err_rec.v $(PERIPH_DIR)/sysregs/mp_fan_pwm_out.v \
		$(PERIPH_DIR)/bootrom/mp_bootrom.v $(PERIPH_DIR)/bootrom/mp_ocm.v \
		$(PERIPH_DIR)/axi/mp_soc_xbar.v $(PERIPH_DIR)/jtag/mp_jtag_debug.v \
		$(PERIPH_DIR)/jtag/mp_jtag_ddr_mux.v $(MPU_TOP) \
		$(BSP_DIR)/generic/am_jtag_regs.v \
		$(call rtl_files,$(MPU_RTL_DIR) $(GPU_RTL_DIR) $(LIB_RTL_DIR))
	$(ROOT)/build/sim/obj_mp_disp_only_top/Vmp_disp_only_top_tb \
		+hex=$(ROOT)/build/sim/mp_disp_only_sw.hex +mut=$(DISP_ONLY_MUT)

# The SD card: zedBSD of external/zedBSD, configured by zedbsd.mk, with the
# boot loader, the SBI firmware and the device tree of this repository.  The
# device tree leaves the GPU off; the copy the card is made from turns it on
# (CARD_GPU=0 for a bitstream without the GPU).
CARD_GPU ?= 1
CARD_DIR := $(ROOT)/build/card
CARD_DTS := $(CARD_DIR)/moonphaser-soc/fw/mp1-bootloader/dts/mp1.dts
CARD_MAKE = $(MAKE) -C $(ZEDBSD_DIR) CONFIGMK=$(CURDIR)/zedbsd.mk \
	MP1_SOC_TREE=$(CARD_DIR)/moonphaser-soc MP1_SOC_UNVERIFIED=y

card:
	rm -rf $(CARD_DIR)/moonphaser-soc
	mkdir -p $(CARD_DIR)/moonphaser-soc
	cp -R $(ROOT)/fw $(CARD_DIR)/moonphaser-soc/
ifeq ($(CARD_GPU),1)
	sed -i '/gpu@20000000 {/,/};/s/"disabled"/"okay"/' $(CARD_DTS)
	grep -A 8 'gpu@20000000 {' $(CARD_DTS) | grep -q '"okay"'
endif
	$(CARD_MAKE) toolchain-cached
	$(CARD_MAKE) sysroot
	$(CARD_MAKE) disk
	cp $(ZEDBSD_DIR)/build/mp1/hdd-image.img $(CARD_DIR)/mp1-card.img
	sha256sum $(CARD_DIR)/mp1-card.img

clean:
	$(MAKE) -C $(ROOT)/fw/mp1-bootrom clean
