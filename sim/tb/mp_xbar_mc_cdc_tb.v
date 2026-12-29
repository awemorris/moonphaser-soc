/*
 * Moonphaser SoC v1
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Real atg_mc + am_axi4_cdc + mp_mem_xbar_256 + mp_jtag_ddr_mux S15 test:
 *   - GPU client writes via atg_mc (200 MHz) -> am_axi4_cdc -> mp_mem_xbar_256
 *     (100 MHz, MAX_OUT=4) -> mp_jtag_ddr_mux -> B-commit DDR4 MIG model.
 *   - On atg_mc write completion (rsp_valid), CPU (S1) reads the same address
 *     and verifies exact data visibility while ETH (S2) runs concurrent traffic.
 *   - Multi-outstanding GPU reads via atg_mc + CDC verify data integrity.
 */

`timescale 1ns / 1ps
`default_nettype none

module mp_xbar_mc_cdc_tb;
	localparam integer MAX_OUT    = 4;
	localparam integer NCLIENT    = 2;
	localparam integer LINE_BYTES = 64;
	localparam integer LINE_SHIFT = 6;
	localparam integer DATA_W     = 512;
	localparam integer ADDR_W     = 36;
	localparam integer LA_W       = ADDR_W - LINE_SHIFT;
	localparam [35:0]  DDR_BASE   = 36'h0_8000_0000;

	reg gpu_clk = 1'b0;
	reg per_clk = 1'b0;
	always #2.5 gpu_clk = ~gpu_clk; /* 200 MHz */
	always #5.0 per_clk = ~per_clk; /* 100 MHz */

	reg rst_n = 1'b0;

	/* atg_mc client ports */
	reg  [NCLIENT-1:0]            c_req_valid = {NCLIENT{1'b0}};
	wire [NCLIENT-1:0]            c_req_ready;
	reg  [NCLIENT-1:0]            c_req_write = {NCLIENT{1'b0}};
	reg  [NCLIENT*LA_W-1:0]       c_req_line  = {NCLIENT*LA_W{1'b0}};
	reg  [NCLIENT*LINE_BYTES-1:0] c_req_be    = {NCLIENT*LINE_BYTES{1'b1}};
	reg  [NCLIENT*DATA_W-1:0]     c_req_wdata = {NCLIENT*DATA_W{1'b0}};
	reg  [NCLIENT*8-1:0]          c_req_tag   = {NCLIENT*8{1'b0}};
	wire [NCLIENT-1:0]            rsp_valid;
	wire [NCLIENT-1:0]            rsp_write;
	wire [NCLIENT*8-1:0]          rsp_tag;
	wire [NCLIENT*DATA_W-1:0]     rsp_rdata;
	wire [NCLIENT-1:0]            rsp_error;

	/* atg_mc -> am_axi4_cdc (gpu_clk) */
	wire        gm_awid, gm_awvalid, gm_awready, gm_wlast, gm_wvalid, gm_wready;
	wire        gm_bid, gm_bvalid, gm_bready, gm_arid, gm_arvalid, gm_arready;
	wire        gm_rid, gm_rlast, gm_rvalid, gm_rready;
	wire [35:0] gm_awaddr, gm_araddr;
	wire [7:0]  gm_awlen, gm_arlen;
	wire [2:0]  gm_awsize, gm_awprot, gm_arsize, gm_arprot;
	wire [1:0]  gm_awburst, gm_bresp, gm_arburst, gm_rresp;
	wire [3:0]  gm_awcache, gm_arcache;
	wire [511:0] gm_wdata, gm_rdata;
	wire [63:0]  gm_wstrb;

	/* am_axi4_cdc -> mp_mem_xbar_256 S0 (per_clk) */
	wire        s0_awid, s0_awvalid, s0_awready, s0_wlast, s0_wvalid, s0_wready;
	wire        s0_bid, s0_bvalid, s0_bready, s0_arid, s0_arvalid, s0_arready;
	wire        s0_rid, s0_rlast, s0_rvalid, s0_rready;
	wire [35:0] s0_awaddr, s0_araddr;
	wire [7:0]  s0_awlen, s0_arlen;
	wire [2:0]  s0_awsize, s0_awprot, s0_arsize, s0_arprot;
	wire [1:0]  s0_awburst, s0_bresp, s0_arburst, s0_rresp;
	wire [3:0]  s0_awcache, s0_arcache;
	wire [511:0] s0_wdata, s0_rdata;
	wire [63:0]  s0_wstrb;

	/* S1 (CPU 128b) */
	reg  [7:0]   s1_arid = 8'd0, s1_arlen = 8'd0;
	reg  [35:0]  s1_araddr = 36'd0;
	reg          s1_arvalid = 1'b0, s1_rready = 1'b1;
	wire         s1_arready, s1_rlast, s1_rvalid;
	wire [7:0]   s1_rid;
	wire [127:0] s1_rdata;
	wire [1:0]   s1_rresp;

	/* S2 (ETH 64b) */
	reg  [3:0]   s2_awid = 4'd0;
	reg  [35:0]  s2_awaddr = 36'd0;
	reg  [7:0]   s2_awlen = 8'd0;
	reg          s2_awvalid = 1'b0, s2_wlast = 1'b0, s2_wvalid = 1'b0, s2_bready = 1'b1;
	reg  [63:0]  s2_wdata = 64'd0;
	reg  [7:0]   s2_wstrb = 8'hFF;
	wire         s2_awready, s2_wready, s2_bvalid;
	wire [3:0]   s2_bid;
	wire [1:0]   s2_bresp;

	/* xbar <-> mux <-> MIG */
	wire [3:0]   xm_awid, xm_bid, xm_arid, xm_rid, m_awid, m_arid;
	wire [29:0]  xm_awaddr, xm_araddr, m_awaddr, m_araddr;
	wire [7:0]   xm_awlen, xm_arlen, m_awlen, m_arlen;
	wire [2:0]   xm_awsize, xm_awprot, xm_arsize, xm_arprot;
	wire [2:0]   m_awsize, m_awprot, m_arsize, m_arprot;
	wire [1:0]   xm_awburst, xm_bresp, xm_arburst, xm_rresp;
	wire [1:0]   m_awburst, m_arburst;
	wire [3:0]   xm_awcache, xm_arcache, m_awcache, m_arcache;
	wire         xm_awvalid, xm_awready, xm_wlast, xm_wvalid, xm_wready;
	wire         xm_bvalid, xm_bready, xm_arvalid, xm_arready;
	wire         xm_rlast, xm_rvalid, xm_rready;
	wire [255:0] xm_wdata, xm_rdata, m_wdata;
	wire [31:0]  xm_wstrb, m_wstrb;
	wire         m_awvalid, m_wlast, m_wvalid, m_bready, m_arvalid, m_rready;
	wire         soc_rst_n;

	reg          m_awready = 1'b1, m_wready = 1'b1, m_bvalid = 1'b0;
	reg  [3:0]   m_bid = 4'd0;
	reg  [1:0]   m_bresp = 2'b00;
	reg          m_arready = 1'b1, m_rvalid = 1'b0, m_rlast = 1'b0;
	reg  [3:0]   m_rid = 4'd0;
	reg  [1:0]   m_rresp = 2'b00;
	reg  [255:0] m_rdata = 256'd0;

	atg_mc #(
		.NCLIENT(NCLIENT),
		.ADDR_W(ADDR_W),
		.VRAM_AW(ADDR_W),
		.LINE_BYTES(LINE_BYTES),
		.LINE_SHIFT(LINE_SHIFT),
		.DATA_W(DATA_W),
		.OUTSTANDING_LOG2(2),
		.VRAM_BASE(36'd0),
		.HAS_PROT(0),
		.HAS_PMEM(0),
		.HAS_L2(0),
		.HAS_MMU_WALK(0),
		.USE_NOC_FABRIC(0)
	) u_mc (
		.clk(gpu_clk), .rst_n(rst_n),
		.c_req_valid(c_req_valid), .c_req_ready(c_req_ready),
		.c_req_write(c_req_write), .c_req_line(c_req_line),
		.c_req_be(c_req_be), .c_req_wdata(c_req_wdata),
		.c_req_tag(c_req_tag),
		.c_req_chk({NCLIENT{1'b0}}), .c_req_tbl({NCLIENT{1'b0}}),
		.c_req_slot({NCLIENT*6{1'b0}}), .c_req_session({NCLIENT*2{1'b0}}),
		.c_req_exec_type({NCLIENT*2{1'b0}}), .c_req_nocache({NCLIENT{1'b0}}),
		.c_req_prot({NCLIENT{1'b0}}),
		.rsp_valid(rsp_valid), .rsp_write(rsp_write), .rsp_tag(rsp_tag),
		.rsp_rdata(rsp_rdata), .rsp_error(rsp_error), .rsp_nocache(),
		.quiesce(1'b0), .flush(1'b0), .flush_rep(1'b0),
		.l2_flush(1'b0), .l2_flush_done(), .l2_idle_out(),
		.aperture_base(DDR_BASE), .aperture_limit(36'h0_C000_0000),
		.axi_idle(), .mc_bus_stall(),
		.fault(), .fault_client(), .fault_addr(), .fault_write(),
		.fault_prot(), .fault_slot(), .fault_mem(), .fault_tag(),
		.chk_idle(), .unit_idle(),
		.dc_urgent(1'b0), .dc_panic(1'b0), .dc_prot_allow(1'b0),
		.disp_prot_chk_valid(1'b0), .disp_prot_chk_pa(36'd0),
		.disp_prot_chk_ready(), .disp_prot_chk_hit(),
		.prot_tbase(36'd0), .prot_inv_valid(1'b0), .prot_inv_g(1'b0),
		.prot_inv_n(20'd0), .prot_inv_pending(),
		.prot_gw_valid(1'b0), .prot_gw_idx(3'd0), .prot_gw_data(64'd0),
		.mmu_walk_req_valid(1'b0), .mmu_walk_req_ready(),
		.mmu_walk_req_addr(36'd0), .mmu_walk_rsp_valid(),
		.mmu_walk_rsp_data(), .mmu_walk_rsp_error(),
		.m_awid(gm_awid), .m_awaddr(gm_awaddr), .m_awlen(gm_awlen),
		.m_awsize(gm_awsize), .m_awburst(gm_awburst),
		.m_awcache(gm_awcache), .m_awprot(gm_awprot),
		.m_awvalid(gm_awvalid), .m_awready(gm_awready),
		.m_wdata(gm_wdata), .m_wstrb(gm_wstrb), .m_wlast(gm_wlast),
		.m_wvalid(gm_wvalid), .m_wready(gm_wready),
		.m_bid(gm_bid), .m_bresp(gm_bresp), .m_bvalid(gm_bvalid), .m_bready(gm_bready),
		.m_arid(gm_arid), .m_araddr(gm_araddr), .m_arlen(gm_arlen),
		.m_arsize(gm_arsize), .m_arburst(gm_arburst),
		.m_arcache(gm_arcache), .m_arprot(gm_arprot),
		.m_arvalid(gm_arvalid), .m_arready(gm_arready),
		.m_rid(gm_rid), .m_rdata(gm_rdata), .m_rresp(gm_rresp),
		.m_rlast(gm_rlast), .m_rvalid(gm_rvalid), .m_rready(gm_rready),
		.fsm()
	);

	am_axi4_cdc #(
		.A_W(36), .D_W(512), .ID_W(1), .DEPTH_LOG2(3), .USE_BRAM(0)
	) u_cdc (
		.s_clk(gpu_clk), .s_rst_n(rst_n),
		.s_awid(gm_awid), .s_awaddr(gm_awaddr), .s_awlen(gm_awlen),
		.s_awsize(gm_awsize), .s_awburst(gm_awburst), .s_awcache(gm_awcache), .s_awprot(gm_awprot),
		.s_awvalid(gm_awvalid), .s_awready(gm_awready),
		.s_wdata(gm_wdata), .s_wstrb(gm_wstrb), .s_wlast(gm_wlast),
		.s_wvalid(gm_wvalid), .s_wready(gm_wready),
		.s_bid(gm_bid), .s_bresp(gm_bresp), .s_bvalid(gm_bvalid), .s_bready(gm_bready),
		.s_arid(gm_arid), .s_araddr(gm_araddr), .s_arlen(gm_arlen),
		.s_arsize(gm_arsize), .s_arburst(gm_arburst), .s_arcache(gm_arcache), .s_arprot(gm_arprot),
		.s_arvalid(gm_arvalid), .s_arready(gm_arready),
		.s_rid(gm_rid), .s_rdata(gm_rdata), .s_rresp(gm_rresp),
		.s_rlast(gm_rlast), .s_rvalid(gm_rvalid), .s_rready(gm_rready),
		.m_clk(per_clk), .m_rst_n(rst_n && soc_rst_n),
		.m_awid(s0_awid), .m_awaddr(s0_awaddr), .m_awlen(s0_awlen),
		.m_awsize(s0_awsize), .m_awburst(s0_awburst), .m_awcache(s0_awcache), .m_awprot(s0_awprot),
		.m_awvalid(s0_awvalid), .m_awready(s0_awready),
		.m_wdata(s0_wdata), .m_wstrb(s0_wstrb), .m_wlast(s0_wlast),
		.m_wvalid(s0_wvalid), .m_wready(s0_wready),
		.m_bid(s0_bid), .m_bresp(s0_bresp), .m_bvalid(s0_bvalid), .m_bready(s0_bready),
		.m_arid(s0_arid), .m_araddr(s0_araddr), .m_arlen(s0_arlen),
		.m_arsize(s0_arsize), .m_arburst(s0_arburst), .m_arcache(s0_arcache), .m_arprot(s0_arprot),
		.m_arvalid(s0_arvalid), .m_arready(s0_arready),
		.m_rid(s0_rid), .m_rdata(s0_rdata), .m_rresp(s0_rresp),
		.m_rlast(s0_rlast), .m_rvalid(s0_rvalid), .m_rready(s0_rready)
	);

	mp_mem_xbar_256 #(
		.A_W(36), .HAS_SLAVE_RST_IN(1), .MAX_OUT(MAX_OUT)
	) u_xbar (
		.clk(per_clk), .rst_n(rst_n && soc_rst_n),
		.s0_in_rst_i(1'b0), .s2_in_rst_i(1'b0), .s3_in_rst_i(1'b0),
		.s0_awid(s0_awid), .s0_awaddr(s0_awaddr), .s0_awlen(s0_awlen),
		.s0_awsize(s0_awsize), .s0_awburst(s0_awburst), .s0_awcache(s0_awcache), .s0_awprot(s0_awprot),
		.s0_awvalid(s0_awvalid), .s0_awready(s0_awready),
		.s0_wdata(s0_wdata), .s0_wstrb(s0_wstrb), .s0_wlast(s0_wlast),
		.s0_wvalid(s0_wvalid), .s0_wready(s0_wready),
		.s0_bid(s0_bid), .s0_bresp(s0_bresp), .s0_bvalid(s0_bvalid), .s0_bready(s0_bready),
		.s0_arid(s0_arid), .s0_araddr(s0_araddr), .s0_arlen(s0_arlen),
		.s0_arsize(s0_arsize), .s0_arburst(s0_arburst), .s0_arcache(s0_arcache), .s0_arprot(s0_arprot),
		.s0_arvalid(s0_arvalid), .s0_arready(s0_arready),
		.s0_rid(s0_rid), .s0_rdata(s0_rdata), .s0_rresp(s0_rresp),
		.s0_rlast(s0_rlast), .s0_rvalid(s0_rvalid), .s0_rready(s0_rready),
		.s1_awid(8'd0), .s1_awaddr(36'd0), .s1_awlen(8'd0),
		.s1_awsize(3'd4), .s1_awburst(2'b01), .s1_awcache(4'd0), .s1_awprot(3'd0),
		.s1_awvalid(1'b0), .s1_awready(),
		.s1_wdata(128'd0), .s1_wstrb(16'd0), .s1_wlast(1'b0), .s1_wvalid(1'b0), .s1_wready(),
		.s1_bid(), .s1_bresp(), .s1_bvalid(), .s1_bready(1'b1),
		.s1_arid(s1_arid), .s1_araddr(s1_araddr), .s1_arlen(s1_arlen),
		.s1_arsize(3'd4), .s1_arburst(2'b01), .s1_arcache(4'd0), .s1_arprot(3'd0),
		.s1_arvalid(s1_arvalid), .s1_arready(s1_arready),
		.s1_rid(s1_rid), .s1_rdata(s1_rdata), .s1_rresp(s1_rresp),
		.s1_rlast(s1_rlast), .s1_rvalid(s1_rvalid), .s1_rready(s1_rready),
		.s2_awid(s2_awid), .s2_awaddr(s2_awaddr), .s2_awlen(s2_awlen),
		.s2_awsize(3'd3), .s2_awburst(2'b01), .s2_awcache(4'd0), .s2_awprot(3'd0),
		.s2_awvalid(s2_awvalid), .s2_awready(s2_awready),
		.s2_wdata(s2_wdata), .s2_wstrb(s2_wstrb), .s2_wlast(s2_wlast),
		.s2_wvalid(s2_wvalid), .s2_wready(s2_wready),
		.s2_bid(s2_bid), .s2_bresp(s2_bresp), .s2_bvalid(s2_bvalid), .s2_bready(s2_bready),
		.s2_arid(4'd0), .s2_araddr(36'd0), .s2_arlen(8'd0),
		.s2_arsize(3'd3), .s2_arburst(2'b01), .s2_arcache(4'd0), .s2_arprot(3'd0),
		.s2_arvalid(1'b0), .s2_arready(),
		.s2_rid(), .s2_rdata(), .s2_rresp(), .s2_rlast(), .s2_rvalid(), .s2_rready(1'b1),
		.s3_awid(4'd0), .s3_awaddr(36'd0), .s3_awlen(8'd0),
		.s3_awsize(3'd4), .s3_awburst(2'b01), .s3_awcache(4'd0), .s3_awprot(3'd0),
		.s3_awvalid(1'b0), .s3_awready(),
		.s3_wdata(128'd0), .s3_wstrb(16'd0), .s3_wlast(1'b0), .s3_wvalid(1'b0), .s3_wready(),
		.s3_bid(), .s3_bresp(), .s3_bvalid(), .s3_bready(1'b1),
		.s3_arid(4'd0), .s3_araddr(36'd0), .s3_arlen(8'd0),
		.s3_arsize(3'd4), .s3_arburst(2'b01), .s3_arcache(4'd0), .s3_arprot(3'd0),
		.s3_arvalid(1'b0), .s3_arready(),
		.s3_rid(), .s3_rdata(), .s3_rresp(), .s3_rlast(), .s3_rvalid(), .s3_rready(1'b1),
		.m_awid(xm_awid), .m_awaddr(xm_awaddr), .m_awlen(xm_awlen),
		.m_awsize(xm_awsize), .m_awburst(xm_awburst), .m_awcache(xm_awcache), .m_awprot(xm_awprot),
		.m_awvalid(xm_awvalid), .m_awready(xm_awready),
		.m_wdata(xm_wdata), .m_wstrb(xm_wstrb), .m_wlast(xm_wlast),
		.m_wvalid(xm_wvalid), .m_wready(xm_wready),
		.m_bid(xm_bid), .m_bresp(xm_bresp), .m_bvalid(xm_bvalid), .m_bready(xm_bready),
		.m_arid(xm_arid), .m_araddr(xm_araddr), .m_arlen(xm_arlen),
		.m_arsize(xm_arsize), .m_arburst(xm_arburst), .m_arcache(xm_arcache), .m_arprot(xm_arprot),
		.m_arvalid(xm_arvalid), .m_arready(xm_arready),
		.m_rid(xm_rid), .m_rdata(xm_rdata), .m_rresp(xm_rresp),
		.m_rlast(xm_rlast), .m_rvalid(xm_rvalid), .m_rready(xm_rready)
	);

	mp_jtag_ddr_mux #(.MAX_OUT(MAX_OUT)) u_mux (
		.clk(per_clk), .rst_n(rst_n),
		.soc_rst_req_i(1'b0), .soc_rst_n_o(soc_rst_n),
		.s0_awid(xm_awid), .s0_awaddr(xm_awaddr), .s0_awlen(xm_awlen),
		.s0_awsize(xm_awsize), .s0_awburst(xm_awburst), .s0_awcache(xm_awcache), .s0_awprot(xm_awprot),
		.s0_awvalid(xm_awvalid), .s0_awready(xm_awready),
		.s0_wdata(xm_wdata), .s0_wstrb(xm_wstrb), .s0_wlast(xm_wlast),
		.s0_wvalid(xm_wvalid), .s0_wready(xm_wready),
		.s0_bid(xm_bid), .s0_bresp(xm_bresp), .s0_bvalid(xm_bvalid), .s0_bready(xm_bready),
		.s0_arid(xm_arid), .s0_araddr(xm_araddr), .s0_arlen(xm_arlen),
		.s0_arsize(xm_arsize), .s0_arburst(xm_arburst), .s0_arcache(xm_arcache), .s0_arprot(xm_arprot),
		.s0_arvalid(xm_arvalid), .s0_arready(xm_arready),
		.s0_rid(xm_rid), .s0_rdata(xm_rdata), .s0_rresp(xm_rresp),
		.s0_rlast(xm_rlast), .s0_rvalid(xm_rvalid), .s0_rready(xm_rready),
		.s1_awid(4'd0), .s1_awaddr(30'd0), .s1_awlen(8'd0),
		.s1_awsize(3'b101), .s1_awburst(2'b01), .s1_awcache(4'd0), .s1_awprot(3'd0),
		.s1_awvalid(1'b0), .s1_awready(),
		.s1_wdata(256'd0), .s1_wstrb(32'd0), .s1_wlast(1'b0), .s1_wvalid(1'b0), .s1_wready(),
		.s1_bid(), .s1_bresp(), .s1_bvalid(), .s1_bready(1'b1),
		.s1_arid(4'd0), .s1_araddr(30'd0), .s1_arlen(8'd0),
		.s1_arsize(3'b101), .s1_arburst(2'b01), .s1_arcache(4'd0), .s1_arprot(3'd0),
		.s1_arvalid(1'b0), .s1_arready(),
		.s1_rid(), .s1_rdata(), .s1_rresp(), .s1_rlast(), .s1_rvalid(), .s1_rready(1'b1),
		.m_awid(m_awid), .m_awaddr(m_awaddr), .m_awlen(m_awlen),
		.m_awsize(m_awsize), .m_awburst(m_awburst), .m_awcache(m_awcache), .m_awprot(m_awprot),
		.m_awvalid(m_awvalid), .m_awready(m_awready),
		.m_wdata(m_wdata), .m_wstrb(m_wstrb), .m_wlast(m_wlast),
		.m_wvalid(m_wvalid), .m_wready(m_wready),
		.m_bid(m_bid), .m_bresp(m_bresp), .m_bvalid(m_bvalid), .m_bready(m_bready),
		.m_arid(m_arid), .m_araddr(m_araddr), .m_arlen(m_arlen),
		.m_arsize(m_arsize), .m_arburst(m_arburst), .m_arcache(m_arcache), .m_arprot(m_arprot),
		.m_arvalid(m_arvalid), .m_arready(m_arready),
		.m_rid(m_rid), .m_rdata(m_rdata), .m_rresp(m_rresp),
		.m_rlast(m_rlast), .m_rvalid(m_rvalid), .m_rready(m_rready)
	);

	/* B-commit DDR4 MIG model (commits write data only on m_bvalid && m_bready) */
	localparam integer MEM_LINES = 512;
	reg [255:0] ddr_mem [0:MEM_LINES-1];
	reg [29:0]  wq_addr [0:7];
	reg [7:0]   wq_len  [0:7];
	reg [3:0]   wq_id   [0:7];
	reg         wq_fin  [0:7];
	integer     wq_lat  [0:7];
	reg [255:0] wq_dat  [0:7][0:3];
	reg [31:0]  wq_stb  [0:7][0:3];
	integer     wq_wptr = 0, wq_rptr = 0, wq_dptr = 0, wq_cnt = 0, wq_beat = 0;

	reg [29:0]  rq_addr [0:7];
	reg [7:0]   rq_len  [0:7];
	reg [3:0]   rq_id   [0:7];
	integer     rq_lat  [0:7];
	integer     rq_wptr = 0, rq_rptr = 0, rq_cnt = 0, rq_beat = 0;
	integer     mig_w_peak = 0, mig_r_peak = 0;
	integer     mi, mb, mj;

	always @(posedge per_clk) begin
		if (!rst_n) begin
			wq_wptr <= 0; wq_rptr <= 0; wq_dptr <= 0; wq_cnt <= 0; wq_beat <= 0;
			rq_wptr <= 0; rq_rptr <= 0; rq_cnt <= 0; rq_beat <= 0;
			m_bvalid <= 1'b0; m_rvalid <= 1'b0;
		end else begin
			for (mi = 0; mi < 8; mi = mi + 1) begin
				if (wq_fin[mi] && wq_lat[mi] > 0) wq_lat[mi] <= wq_lat[mi] - 1;
				if (rq_lat[mi] > 0) rq_lat[mi] <= rq_lat[mi] - 1;
			end
			if (m_awvalid && m_awready) begin
				wq_addr[wq_wptr] <= m_awaddr;
				wq_len[wq_wptr]  <= m_awlen;
				wq_id[wq_wptr]   <= m_awid;
				wq_fin[wq_wptr]  <= 1'b0;
				wq_lat[wq_wptr]  <= 12;
				wq_wptr          <= (wq_wptr + 1) % 8;
			end
			if (m_wvalid && m_wready) begin
				wq_dat[wq_dptr][wq_beat] <= m_wdata;
				wq_stb[wq_dptr][wq_beat] <= m_wstrb;
				if (m_wlast) begin
					wq_fin[wq_dptr] <= 1'b1;
					wq_dptr         <= (wq_dptr + 1) % 8;
					wq_beat         <= 0;
				end else begin
					wq_beat <= wq_beat + 1;
				end
			end
			if (m_bvalid && m_bready) begin
				for (mj = 0; mj <= wq_len[wq_rptr]; mj = mj + 1) begin
					for (mb = 0; mb < 32; mb = mb + 1) begin
						if (wq_stb[wq_rptr][mj][mb])
							ddr_mem[(wq_addr[wq_rptr] >> 5) + mj][mb*8 +: 8] <= wq_dat[wq_rptr][mj][mb*8 +: 8];
					end
				end
				wq_fin[wq_rptr] <= 1'b0;
				wq_rptr         <= (wq_rptr + 1) % 8;
				m_bvalid        <= 1'b0;
			end else if (!m_bvalid && wq_cnt > 0 && wq_fin[wq_rptr] && wq_lat[wq_rptr] == 0) begin
				m_bvalid <= 1'b1;
				m_bid    <= wq_id[wq_rptr];
				m_bresp  <= 2'b00;
			end
			wq_cnt <= wq_cnt + (m_awvalid && m_awready ? 1 : 0) - (m_bvalid && m_bready ? 1 : 0);
			if (wq_cnt > mig_w_peak) mig_w_peak <= wq_cnt;

			if (m_arvalid && m_arready) begin
				rq_addr[rq_wptr] <= m_araddr;
				rq_len[rq_wptr]  <= m_arlen;
				rq_id[rq_wptr]   <= m_arid;
				rq_lat[rq_wptr]  <= 8;
				rq_wptr          <= (rq_wptr + 1) % 8;
			end
			if (m_rvalid && m_rready) begin
				if (m_rlast) begin
					rq_rptr  <= (rq_rptr + 1) % 8;
					rq_beat  <= 0;
					m_rvalid <= 1'b0;
				end else begin
					rq_beat  <= rq_beat + 1;
					m_rdata  <= ddr_mem[(rq_addr[rq_rptr] >> 5) + rq_beat + 1];
					m_rlast  <= ((rq_beat + 1) == rq_len[rq_rptr]);
				end
			end else if (!m_rvalid && rq_cnt > 0 && rq_lat[rq_rptr] == 0) begin
				m_rvalid <= 1'b1;
				m_rid    <= rq_id[rq_rptr];
				m_rresp  <= 2'b00;
				m_rdata  <= ddr_mem[(rq_addr[rq_rptr] >> 5) + rq_beat];
				m_rlast  <= (rq_beat == rq_len[rq_rptr]);
			end
			rq_cnt <= rq_cnt + (m_arvalid && m_arready ? 1 : 0) - (m_rvalid && m_rready && m_rlast ? 1 : 0);
			if (rq_cnt > mig_r_peak) mig_r_peak <= rq_cnt;
		end
	end

	integer errors = 0;
	integer k, b, eth_done;
	reg [511:0] exp_line;

	initial begin
		for (k = 0; k < MEM_LINES; k = k + 1)
			ddr_mem[k] = {8{32'hA500_0000 | k[31:0]}};
		for (k = 0; k < 8; k = k + 1) begin
			wq_fin[k] = 1'b0; wq_lat[k] = 0; rq_lat[k] = 0;
		end
		rst_n = 1'b0;
		repeat (20) @(posedge per_clk);
		rst_n = 1'b1;
		repeat (10) @(posedge per_clk);

		/* Phase 1 (S15): GPU client 0 writes 16 lines via atg_mc+CDC while ETH writes concurrently;
		 * CPU reads each line immediately after atg_mc signals write response (rsp_valid[0]). */
		eth_done = 0;
		fork
			begin : eth_bg
				integer ek;
				for (ek = 0; ek < 16; ek = ek + 1) begin
					@(negedge per_clk);
					s2_awid = ek[3:0]; s2_awaddr = DDR_BASE + 36'h2000 + (ek * 8);
					s2_awlen = 8'd0; s2_awvalid = 1'b1;
					@(posedge per_clk); while (!s2_awready) @(posedge per_clk);
					@(negedge per_clk);
					s2_awvalid = 1'b0; s2_wdata = {32'hE740_0000, ek[31:0]};
					s2_wstrb = 8'hFF; s2_wlast = 1'b1; s2_wvalid = 1'b1;
					@(posedge per_clk); while (!s2_wready) @(posedge per_clk);
					@(negedge per_clk); s2_wvalid = 1'b0; s2_wlast = 1'b0;
					@(posedge per_clk); while (!s2_bvalid) @(posedge per_clk);
				end
				eth_done = 1;
			end
			begin : gpu_wr_cpu_rd
				for (k = 0; k < 16; k = k + 1) begin
					exp_line = {16{32'hC0DE_0000 | k[31:0]}};
					@(negedge gpu_clk);
					c_req_valid[0]              = 1'b1;
					c_req_write[0]              = 1'b1;
					c_req_line[0 +: LA_W]       = (DDR_BASE >> LINE_SHIFT) + k[LA_W-1:0];
					c_req_be[0 +: LINE_BYTES]   = {LINE_BYTES{1'b1}};
					c_req_wdata[0 +: DATA_W]    = exp_line;
					c_req_tag[0 +: 8]           = k[7:0];
					@(posedge gpu_clk); while (!c_req_ready[0]) @(posedge gpu_clk);
					@(negedge gpu_clk); c_req_valid[0] = 1'b0;

					/* Wait for atg_mc write completion (after BRESP) */
					@(posedge gpu_clk);
					while (!(rsp_valid[0] && rsp_write[0])) @(posedge gpu_clk);
					if (rsp_error[0] || rsp_tag[0 +: 8] !== k[7:0]) begin
						$display("FAIL[MC_WR]: k=%0d err=%b tag=%h", k, rsp_error[0], rsp_tag[0 +: 8]);
						errors = errors + 1;
					end

					/* CPU immediately reads the 64B line (4 x 128b beats) */
					@(negedge per_clk);
					s1_arid = k[7:0]; s1_araddr = DDR_BASE + (k * 36'd64);
					s1_arlen = 8'd3; s1_arvalid = 1'b1;
					@(posedge per_clk); while (!s1_arready) @(posedge per_clk);
					@(negedge per_clk); s1_arvalid = 1'b0;
					for (b = 0; b < 4; b = b + 1) begin
						@(posedge per_clk); while (!s1_rvalid) @(posedge per_clk);
						if (s1_rdata !== {4{32'hC0DE_0000 | k[31:0]}} || s1_rresp !== 2'b00 || s1_rlast !== (b == 3)) begin
							$display("FAIL[CPU_RD]: k=%0d b=%0d got=%h exp=%h", k, b, s1_rdata[31:0], 32'hC0DE_0000 | k[31:0]);
							errors = errors + 1;
						end
					end
				end
			end
		join

		/* Phase 2: Multi-outstanding GPU reads via atg_mc + CDC */
		begin : gpu_rd_mo
			integer iss, got;
			iss = 0; got = 0;
			fork
				begin
					while (iss < 16) begin
						@(negedge gpu_clk);
						c_req_valid[1]                 = 1'b1;
						c_req_write[1]                 = 1'b0;
						c_req_line[LA_W +: LA_W]       = (DDR_BASE >> LINE_SHIFT) + iss[LA_W-1:0];
						c_req_tag[8 +: 8]              = iss[7:0];
						@(posedge gpu_clk);
						if (c_req_ready[1]) iss = iss + 1;
					end
					@(negedge gpu_clk); c_req_valid[1] = 1'b0;
				end
				begin
					while (got < 16) begin
						@(posedge gpu_clk);
						if (rsp_valid[1]) begin
							if (rsp_error[1] || rsp_tag[8 +: 8] !== got[7:0] ||
							    rsp_rdata[DATA_W +: DATA_W] !== {16{32'hC0DE_0000 | got[31:0]}}) begin
								$display("FAIL[MC_RD]: got=%0d tag=%h data=%h", got, rsp_tag[8 +: 8], rsp_rdata[DATA_W +: 32]);
								errors = errors + 1;
							end
							got = got + 1;
						end
					end
				end
			join
		end

		if (errors == 0)
			$display("PASS mp_xbar_mc_cdc (S15 atg_mc+CDC+xbar+mux, mig_r_peak=%0d)", mig_r_peak);
		else
			$fatal(1, "FAIL mp_xbar_mc_cdc (errors=%0d)", errors);
		$finish;
	end

	initial begin
		#500000;
		$fatal(1, "FAIL[TIMEOUT] mp_xbar_mc_cdc");
	end
endmodule
`default_nettype wire
