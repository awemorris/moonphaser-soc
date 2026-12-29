/*
 * Moonphaser SoC v1 — mp_mem_xbar_256 + mp_jtag_ddr_mux Multi-Outstanding TB
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 * sim-sources: rtl/mp1/axi/mp_soc_xbar.v rtl/mp1/jtag/mp_jtag_ddr_mux.v
 */

`timescale 1ns / 1ps
`default_nettype none

module mp_xbar_outstanding_tb;
	parameter integer MAX_OUT = 4;
	localparam integer A_W = 36;
	localparam [35:0] DDR_BASE = 36'h0_8000_0000;
	localparam [35:0] BAD_BASE = 36'h0_4000_0000;

	reg clk = 1'b0;
	always #5 clk = ~clk;

	reg rst_n = 1'b0;
	reg soc_rst_req = 1'b0;
	wire soc_rst_n;
	reg s0_in_rst = 1'b0, s2_in_rst = 1'b0, s3_in_rst = 1'b0;

	/* S0: GPU 512b */
	reg         s0_awid = 1'b0, s0_awvalid = 1'b0, s0_wlast = 1'b0, s0_wvalid = 1'b0, s0_bready = 1'b1;
	reg  [35:0] s0_awaddr = 36'd0;
	reg  [7:0]  s0_awlen = 8'd0;
	reg  [511:0] s0_wdata = 512'd0;
	reg  [63:0] s0_wstrb = 64'd0;
	wire        s0_awready, s0_wready, s0_bid, s0_bvalid;
	wire [1:0]  s0_bresp;
	reg         s0_arid = 1'b0, s0_arvalid = 1'b0, s0_rready = 1'b1;
	reg  [35:0] s0_araddr = 36'd0;
	reg  [7:0]  s0_arlen = 8'd0;
	wire        s0_arready, s0_rid, s0_rlast, s0_rvalid;
	wire [511:0] s0_rdata;
	wire [1:0]  s0_rresp;

	/* S1: CPU 128b */
	reg  [7:0]  s1_awid = 8'd0, s1_awlen = 8'd0;
	reg  [35:0] s1_awaddr = 36'd0;
	reg         s1_awvalid = 1'b0, s1_wlast = 1'b0, s1_wvalid = 1'b0, s1_bready = 1'b1;
	reg  [127:0] s1_wdata = 128'd0;
	reg  [15:0] s1_wstrb = 16'd0;
	wire        s1_awready, s1_wready, s1_bvalid;
	wire [7:0]  s1_bid;
	wire [1:0]  s1_bresp;
	reg  [7:0]  s1_arid = 8'd0, s1_arlen = 8'd0;
	reg  [35:0] s1_araddr = 36'd0;
	reg         s1_arvalid = 1'b0, s1_rready = 1'b1;
	wire        s1_arready, s1_rlast, s1_rvalid;
	wire [7:0]  s1_rid;
	wire [127:0] s1_rdata;
	wire [1:0]  s1_rresp;

	/* S2: ETH 64b */
	reg  [3:0]  s2_awid = 4'd0;
	reg  [7:0]  s2_awlen = 8'd0;
	reg  [35:0] s2_awaddr = 36'd0;
	reg         s2_awvalid = 1'b0, s2_wlast = 1'b0, s2_wvalid = 1'b0, s2_bready = 1'b1;
	reg  [63:0] s2_wdata = 64'd0;
	reg  [7:0]  s2_wstrb = 8'd0;
	wire        s2_awready, s2_wready, s2_bvalid;
	wire [3:0]  s2_bid;
	wire [1:0]  s2_bresp;
	reg  [3:0]  s2_arid = 4'd0;
	reg  [7:0]  s2_arlen = 8'd0;
	reg  [35:0] s2_araddr = 36'd0;
	reg         s2_arvalid = 1'b0, s2_rready = 1'b1;
	wire        s2_arready, s2_rlast, s2_rvalid;
	wire [3:0]  s2_rid;
	wire [63:0] s2_rdata;
	wire [1:0]  s2_rresp;

	/* S3: PCIe 128b */
	reg  [3:0]  s3_awid = 4'd0;
	reg  [7:0]  s3_awlen = 8'd0;
	reg  [35:0] s3_awaddr = 36'd0;
	reg         s3_awvalid = 1'b0, s3_wlast = 1'b0, s3_wvalid = 1'b0, s3_bready = 1'b1;
	reg  [127:0] s3_wdata = 128'd0;
	reg  [15:0] s3_wstrb = 16'd0;
	wire        s3_awready, s3_wready, s3_bvalid;
	wire [3:0]  s3_bid;
	wire [1:0]  s3_bresp;
	reg  [3:0]  s3_arid = 4'd0;
	reg  [7:0]  s3_arlen = 8'd0;
	reg  [35:0] s3_araddr = 36'd0;
	reg         s3_arvalid = 1'b0, s3_rready = 1'b1;
	wire        s3_arready, s3_rlast, s3_rvalid;
	wire [3:0]  s3_rid;
	wire [127:0] s3_rdata;
	wire [1:0]  s3_rresp;

	/* JTAG S1 port on mux */
	reg  [3:0]  j_awid = 4'd0, j_arid = 4'd0;
	reg  [29:0] j_awaddr = 30'd0, j_araddr = 30'd0;
	reg  [7:0]  j_awlen = 8'd0, j_arlen = 8'd0;
	reg         j_awvalid = 1'b0, j_wlast = 1'b0, j_wvalid = 1'b0, j_bready = 1'b1;
	reg         j_arvalid = 1'b0, j_rready = 1'b1;
	reg  [255:0] j_wdata = 256'd0;
	reg  [31:0] j_wstrb = 32'd0;
	wire        j_awready, j_wready, j_bvalid, j_arready, j_rlast, j_rvalid;
	wire [3:0]  j_bid, j_rid;
	wire [1:0]  j_bresp, j_rresp;
	wire [255:0] j_rdata;

	/* Xbar -> Mux */
	wire [3:0]   xm_awid, xm_arid, xm_bid, xm_rid;
	wire [29:0]  xm_awaddr, xm_araddr;
	wire [7:0]   xm_awlen, xm_arlen;
	wire [2:0]   xm_awsize, xm_arsize, xm_awprot, xm_arprot;
	wire [1:0]   xm_awburst, xm_arburst, xm_bresp, xm_rresp;
	wire [3:0]   xm_awcache, xm_arcache;
	wire         xm_awvalid, xm_awready, xm_wlast, xm_wvalid, xm_wready;
	wire         xm_bvalid, xm_bready, xm_arvalid, xm_arready, xm_rlast, xm_rvalid, xm_rready;
	wire [255:0] xm_wdata, xm_rdata;
	wire [31:0]  xm_wstrb;

	/* Mux -> MIG */
	wire [3:0]   m_awid, m_arid;
	wire [29:0]  m_awaddr, m_araddr;
	wire [7:0]   m_awlen, m_arlen;
	wire [2:0]   m_awsize, m_arsize, m_awprot, m_arprot;
	wire [1:0]   m_awburst, m_arburst;
	wire [3:0]   m_awcache, m_arcache;
	wire         m_awvalid, m_wlast, m_wvalid, m_bready, m_arvalid, m_rready;
	wire [255:0] m_wdata;
	wire [31:0]  m_wstrb;
	reg          m_awready = 1'b1, m_wready = 1'b1, m_bvalid = 1'b0;
	reg  [3:0]   m_bid = 4'd0;
	reg  [1:0]   m_bresp = 2'b00;
	reg          m_arready = 1'b1, m_rvalid = 1'b0, m_rlast = 1'b0;
	reg  [3:0]   m_rid = 4'd0;
	reg  [1:0]   m_rresp = 2'b00;
	reg  [255:0] m_rdata = 256'd0;

	mp_mem_xbar_256 #(
		.A_W(A_W), .W_BEAT_TIMEOUT(16'd16), .HAS_SLAVE_RST_IN(1), .MAX_OUT(MAX_OUT)
	) u_xbar (
		.clk(clk), .rst_n(rst_n && soc_rst_n),
		.s0_in_rst_i(s0_in_rst), .s2_in_rst_i(s2_in_rst), .s3_in_rst_i(s3_in_rst),
		.s0_awid(s0_awid), .s0_awaddr(s0_awaddr), .s0_awlen(s0_awlen),
		.s0_awsize(3'd6), .s0_awburst(2'b01), .s0_awcache(4'd0), .s0_awprot(3'd0),
		.s0_awvalid(s0_awvalid), .s0_awready(s0_awready),
		.s0_wdata(s0_wdata), .s0_wstrb(s0_wstrb), .s0_wlast(s0_wlast),
		.s0_wvalid(s0_wvalid), .s0_wready(s0_wready),
		.s0_bid(s0_bid), .s0_bresp(s0_bresp), .s0_bvalid(s0_bvalid), .s0_bready(s0_bready),
		.s0_arid(s0_arid), .s0_araddr(s0_araddr), .s0_arlen(s0_arlen),
		.s0_arsize(3'd6), .s0_arburst(2'b01), .s0_arcache(4'd0), .s0_arprot(3'd0),
		.s0_arvalid(s0_arvalid), .s0_arready(s0_arready),
		.s0_rid(s0_rid), .s0_rdata(s0_rdata), .s0_rresp(s0_rresp),
		.s0_rlast(s0_rlast), .s0_rvalid(s0_rvalid), .s0_rready(s0_rready),
		.s1_awid(s1_awid), .s1_awaddr(s1_awaddr), .s1_awlen(s1_awlen),
		.s1_awsize(3'd4), .s1_awburst(2'b01), .s1_awcache(4'd0), .s1_awprot(3'd0),
		.s1_awvalid(s1_awvalid), .s1_awready(s1_awready),
		.s1_wdata(s1_wdata), .s1_wstrb(s1_wstrb), .s1_wlast(s1_wlast),
		.s1_wvalid(s1_wvalid), .s1_wready(s1_wready),
		.s1_bid(s1_bid), .s1_bresp(s1_bresp), .s1_bvalid(s1_bvalid), .s1_bready(s1_bready),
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
		.s2_arid(s2_arid), .s2_araddr(s2_araddr), .s2_arlen(s2_arlen),
		.s2_arsize(3'd3), .s2_arburst(2'b01), .s2_arcache(4'd0), .s2_arprot(3'd0),
		.s2_arvalid(s2_arvalid), .s2_arready(s2_arready),
		.s2_rid(s2_rid), .s2_rdata(s2_rdata), .s2_rresp(s2_rresp),
		.s2_rlast(s2_rlast), .s2_rvalid(s2_rvalid), .s2_rready(s2_rready),
		.s3_awid(s3_awid), .s3_awaddr(s3_awaddr), .s3_awlen(s3_awlen),
		.s3_awsize(3'd4), .s3_awburst(2'b01), .s3_awcache(4'd0), .s3_awprot(3'd0),
		.s3_awvalid(s3_awvalid), .s3_awready(s3_awready),
		.s3_wdata(s3_wdata), .s3_wstrb(s3_wstrb), .s3_wlast(s3_wlast),
		.s3_wvalid(s3_wvalid), .s3_wready(s3_wready),
		.s3_bid(s3_bid), .s3_bresp(s3_bresp), .s3_bvalid(s3_bvalid), .s3_bready(s3_bready),
		.s3_arid(s3_arid), .s3_araddr(s3_araddr), .s3_arlen(s3_arlen),
		.s3_arsize(3'd4), .s3_arburst(2'b01), .s3_arcache(4'd0), .s3_arprot(3'd0),
		.s3_arvalid(s3_arvalid), .s3_arready(s3_arready),
		.s3_rid(s3_rid), .s3_rdata(s3_rdata), .s3_rresp(s3_rresp),
		.s3_rlast(s3_rlast), .s3_rvalid(s3_rvalid), .s3_rready(s3_rready),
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
		.clk(clk), .rst_n(rst_n),
		.soc_rst_req_i(soc_rst_req), .soc_rst_n_o(soc_rst_n),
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
		.s1_awid(j_awid), .s1_awaddr(j_awaddr), .s1_awlen(j_awlen),
		.s1_awsize(3'b101), .s1_awburst(2'b01), .s1_awcache(4'd0), .s1_awprot(3'd0),
		.s1_awvalid(j_awvalid), .s1_awready(j_awready),
		.s1_wdata(j_wdata), .s1_wstrb(j_wstrb), .s1_wlast(j_wlast),
		.s1_wvalid(j_wvalid), .s1_wready(j_wready),
		.s1_bid(j_bid), .s1_bresp(j_bresp), .s1_bvalid(j_bvalid), .s1_bready(j_bready),
		.s1_arid(j_arid), .s1_araddr(j_araddr), .s1_arlen(j_arlen),
		.s1_arsize(3'b101), .s1_arburst(2'b01), .s1_arcache(4'd0), .s1_arprot(3'd0),
		.s1_arvalid(j_arvalid), .s1_arready(j_arready),
		.s1_rid(j_rid), .s1_rdata(j_rdata), .s1_rresp(j_rresp),
		.s1_rlast(j_rlast), .s1_rvalid(j_rvalid), .s1_rready(j_rready),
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

	/* ========================================================================
	 * Behavioral MIG Model:
	 *   - 4096 x 256-bit (128 KiB) memory
	 *   - Separate R and W latency queues (AR can overtake AW, RD_PRI_REG)
	 *   - Writes commit to mem[] ONLY when B handshakes (B-commit semantics)
	 *   - Strict AXI4 protocol assertions on M interface
	 * ======================================================================== */
	localparam integer MEM_LINES = 4096;
	localparam integer MQ_DEPTH  = 32;

	reg [255:0] ddr_mem [0:MEM_LINES-1];

	/* MIG AW/W staging queue */
	reg [29:0]  mwq_addr [0:MQ_DEPTH-1];
	reg [7:0]   mwq_len  [0:MQ_DEPTH-1];
	reg [3:0]   mwq_id   [0:MQ_DEPTH-1];
	reg [7:0]   mwq_wcnt [0:MQ_DEPTH-1];
	reg [255:0] mwq_data [0:MQ_DEPTH-1][0:15];
	reg [31:0]  mwq_strb [0:MQ_DEPTH-1][0:15];
	reg         mwq_wfin [0:MQ_DEPTH-1];
	integer     mwq_lat  [0:MQ_DEPTH-1];
	reg [1:0]   mwq_err  [0:MQ_DEPTH-1];
	integer     mwq_aw_wp = 0, mwq_w_rp = 0, mwq_b_rp = 0, mwq_cnt = 0;

	/* MIG AR/R queue */
	reg [29:0]  mrq_addr [0:MQ_DEPTH-1];
	reg [7:0]   mrq_len  [0:MQ_DEPTH-1];
	reg [3:0]   mrq_id   [0:MQ_DEPTH-1];
	reg [7:0]   mrq_rcnt [0:MQ_DEPTH-1];
	integer     mrq_lat  [0:MQ_DEPTH-1];
	reg [1:0]   mrq_err  [0:MQ_DEPTH-1];
	integer     mrq_wp = 0, mrq_rp = 0, mrq_cnt = 0;

	/* Model controls */
	integer     mig_r_lat_min = 4, mig_r_lat_max = 10;
	integer     mig_w_lat_min = 6, mig_w_lat_max = 12;
	reg         mig_rand_ready = 1'b0;
	reg         mig_hold_awready = 1'b0;
	reg         mig_hold_arready = 1'b0;
	reg         mig_hold_b = 1'b0;
	reg         mig_hold_r = 1'b0;
	integer     mig_inj_b_idx = -1, mig_inj_r_idx = -1;
	integer     mig_aw_total = 0, mig_ar_total = 0;
	integer     mig_w_inflight = 0, mig_r_inflight = 0;
	integer     mig_w_peak = 0, mig_r_peak = 0;
	integer     errors = 0;
	integer     seed = 12345;
	integer     cyc_cnt = 0;

	/* AXI VALID stability monitors on M interface */
	reg        prev_m_awvalid = 1'b0, prev_m_arvalid = 1'b0, prev_m_wvalid = 1'b0;
	reg [29:0] prev_m_awaddr = 30'd0, prev_m_araddr = 30'd0;
	reg [7:0]  prev_m_awlen = 8'd0, prev_m_arlen = 8'd0;

	integer mi, mb, mj;
	always @(posedge clk) begin
		if (!rst_n) begin
			mwq_aw_wp <= 0; mwq_w_rp <= 0; mwq_b_rp <= 0; mwq_cnt <= 0;
			mrq_wp <= 0; mrq_rp <= 0; mrq_cnt <= 0;
			m_awready <= 1'b1; m_wready <= 1'b1; m_bvalid <= 1'b0;
			m_arready <= 1'b1; m_rvalid <= 1'b0; m_rlast <= 1'b0;
			mig_w_inflight <= 0; mig_r_inflight <= 0;
			prev_m_awvalid <= 1'b0; prev_m_arvalid <= 1'b0; prev_m_wvalid <= 1'b0;
			cyc_cnt <= 0;
		end else begin
			cyc_cnt <= cyc_cnt + 1;

			/* Protocol stability checks */
			if (prev_m_awvalid && (!m_awvalid || m_awaddr !== prev_m_awaddr || m_awlen !== prev_m_awlen)) begin
				$display("FAIL[MIG]: m_awvalid/payload changed before m_awready cyc=%0d", cyc_cnt);
				errors = errors + 1;
			end
			if (prev_m_arvalid && (!m_arvalid || m_araddr !== prev_m_araddr || m_arlen !== prev_m_arlen)) begin
				$display("FAIL[MIG]: m_arvalid/payload changed before m_arready cyc=%0d", cyc_cnt);
				errors = errors + 1;
			end
			if (prev_m_wvalid && !m_wvalid) begin
				$display("FAIL[MIG]: m_wvalid dropped before m_wready cyc=%0d", cyc_cnt);
				errors = errors + 1;
			end
			prev_m_awvalid <= m_awvalid && !m_awready;
			prev_m_awaddr  <= m_awaddr;
			prev_m_awlen   <= m_awlen;
			prev_m_arvalid <= m_arvalid && !m_arready;
			prev_m_araddr  <= m_araddr;
			prev_m_arlen   <= m_arlen;
			prev_m_wvalid  <= m_wvalid && !m_wready;

			/* Peak tracking & overflow check */
			if (mig_w_inflight > MAX_OUT) begin
				$display("FAIL[MIG]: w_inflight %0d > MAX_OUT %0d", mig_w_inflight, MAX_OUT);
				errors = errors + 1;
			end
			if (mig_r_inflight > MAX_OUT) begin
				$display("FAIL[MIG]: r_inflight %0d > MAX_OUT %0d", mig_r_inflight, MAX_OUT);
				errors = errors + 1;
			end
			if (mig_w_inflight > mig_w_peak) mig_w_peak <= mig_w_inflight;
			if (mig_r_inflight > mig_r_peak) mig_r_peak <= mig_r_inflight;

			/* Random / controlled ready */
			if (mig_hold_awready) m_awready <= 1'b0;
			else if (mig_rand_ready) m_awready <= (($random(seed) & 3) != 0);
			else m_awready <= 1'b1;

			if (mig_hold_arready) m_arready <= 1'b0;
			else if (mig_rand_ready) m_arready <= (($random(seed) & 3) != 0);
			else m_arready <= 1'b1;

			if (mig_rand_ready) m_wready <= (($random(seed) & 3) != 0);
			else m_wready <= 1'b1;

			/* AW accept */
			if (m_awvalid && m_awready) begin
				mwq_addr[mwq_aw_wp] <= m_awaddr;
				mwq_len[mwq_aw_wp]  <= m_awlen;
				mwq_id[mwq_aw_wp]   <= m_awid;
				mwq_wcnt[mwq_aw_wp] <= 8'd0;
				mwq_wfin[mwq_aw_wp] <= 1'b0;
				mwq_lat[mwq_aw_wp]  <= mig_w_lat_min + (({$random(seed)} % (mig_w_lat_max - mig_w_lat_min + 1)));
				mwq_err[mwq_aw_wp]  <= (mig_aw_total == mig_inj_b_idx) ? 2'b10 : 2'b00;
				mwq_aw_wp           <= (mwq_aw_wp + 1) % MQ_DEPTH;
				mig_aw_total        <= mig_aw_total + 1;
			end
			mwq_cnt        <= mwq_cnt + ((m_awvalid && m_awready) ? 1 : 0) - ((m_bvalid && m_bready) ? 1 : 0);
			mig_w_inflight <= mig_w_inflight + ((m_awvalid && m_awready) ? 1 : 0) - ((m_bvalid && m_bready) ? 1 : 0);

			/* W accept */
			if (m_wvalid && m_wready) begin
				if (mwq_w_rp == mwq_aw_wp && !(m_awvalid && m_awready)) begin
					$display("FAIL[MIG]: W beat without matching AW cyc=%0d", cyc_cnt);
					errors = errors + 1;
				end else begin
					if (mwq_wcnt[mwq_w_rp] < 16) begin
						mwq_data[mwq_w_rp][mwq_wcnt[mwq_w_rp][3:0]] <= m_wdata;
						mwq_strb[mwq_w_rp][mwq_wcnt[mwq_w_rp][3:0]] <= m_wstrb;
					end
					if (m_wlast) begin
						if (mwq_wcnt[mwq_w_rp] !== mwq_len[mwq_w_rp]) begin
							$display("FAIL[MIG]: WLAST beat=%0d != AWLEN=%0d cyc=%0d",
							         mwq_wcnt[mwq_w_rp], mwq_len[mwq_w_rp], cyc_cnt);
							errors = errors + 1;
						end
						mwq_wfin[mwq_w_rp] <= 1'b1;
						mwq_w_rp           <= (mwq_w_rp + 1) % MQ_DEPTH;
					end else begin
						if (mwq_wcnt[mwq_w_rp] >= mwq_len[mwq_w_rp]) begin
							$display("FAIL[MIG]: W beat overflow without WLAST beat=%0d len=%0d",
							         mwq_wcnt[mwq_w_rp], mwq_len[mwq_w_rp]);
							errors = errors + 1;
						end
						mwq_wcnt[mwq_w_rp] <= mwq_wcnt[mwq_w_rp] + 8'd1;
					end
				end
			end

			/* Tick write latencies */
			for (mi = 0; mi < MQ_DEPTH; mi = mi + 1) begin
				if (mwq_wfin[mi] && mwq_lat[mi] > 0)
					mwq_lat[mi] <= mwq_lat[mi] - 1;
			end

			/* B channel (commit to ddr_mem on B handshake!) */
			if (m_bvalid && m_bready) begin
				for (mj = 0; mj <= mwq_len[mwq_b_rp] && mj < 16; mj = mj + 1) begin : b_commit
					integer lidx;
					reg [255:0] cur_l;
					lidx = ((mwq_addr[mwq_b_rp][16:5]) + mj) % MEM_LINES;
					cur_l = ddr_mem[lidx];
					for (mb = 0; mb < 32; mb = mb + 1)
						if (mwq_strb[mwq_b_rp][mj][mb])
							cur_l[mb*8 +: 8] = mwq_data[mwq_b_rp][mj][mb*8 +: 8];
					ddr_mem[lidx] = cur_l;
				end
				mwq_wfin[mwq_b_rp] <= 1'b0;
				mwq_b_rp           <= (mwq_b_rp + 1) % MQ_DEPTH;
				m_bvalid           <= 1'b0;
			end else if (!m_bvalid && !mig_hold_b && (mwq_cnt > 0) && mwq_wfin[mwq_b_rp] && (mwq_lat[mwq_b_rp] == 0)) begin
				m_bvalid <= 1'b1;
				m_bid    <= mwq_id[mwq_b_rp];
				m_bresp  <= mwq_err[mwq_b_rp];
			end

			/* AR accept */
			if (m_arvalid && m_arready) begin
				mrq_addr[mrq_wp] <= m_araddr;
				mrq_len[mrq_wp]  <= m_arlen;
				mrq_id[mrq_wp]   <= m_arid;
				mrq_rcnt[mrq_wp] <= 8'd0;
				mrq_lat[mrq_wp]  <= mig_r_lat_min + (({$random(seed)} % (mig_r_lat_max - mig_r_lat_min + 1)));
				mrq_err[mrq_wp]  <= (mig_ar_total == mig_inj_r_idx) ? 2'b10 : 2'b00;
				mrq_wp           <= (mrq_wp + 1) % MQ_DEPTH;
				mig_ar_total     <= mig_ar_total + 1;
			end
			mrq_cnt        <= mrq_cnt + ((m_arvalid && m_arready) ? 1 : 0) - ((m_rvalid && m_rready && m_rlast) ? 1 : 0);
			mig_r_inflight <= mig_r_inflight + ((m_arvalid && m_arready) ? 1 : 0) - ((m_rvalid && m_rready && m_rlast) ? 1 : 0);

			/* Tick read latencies */
			for (mi = 0; mi < MQ_DEPTH; mi = mi + 1) begin
				if (mrq_lat[mi] > 0)
					mrq_lat[mi] <= mrq_lat[mi] - 1;
			end

			/* R channel (0-cycle gap between beats and between transactions!) */
			if (m_rvalid && m_rready) begin
				if (m_rlast) begin
					mrq_rp         <= (mrq_rp + 1) % MQ_DEPTH;
					/* Immediately drive next read if ready (0-cycle spacing!) */
					if (!mig_hold_r && (mrq_cnt > 1) && (mrq_lat[(mrq_rp + 1) % MQ_DEPTH] == 0)) begin
						m_rvalid <= 1'b1;
						m_rid    <= mrq_id[(mrq_rp + 1) % MQ_DEPTH];
						m_rresp  <= mrq_err[(mrq_rp + 1) % MQ_DEPTH];
						m_rlast  <= (mrq_len[(mrq_rp + 1) % MQ_DEPTH] == 8'd0);
						m_rdata  <= ddr_mem[mrq_addr[(mrq_rp + 1) % MQ_DEPTH][16:5] % MEM_LINES];
					end else begin
						m_rvalid <= 1'b0;
						m_rlast  <= 1'b0;
					end
				end else begin
					mrq_rcnt[mrq_rp] <= mrq_rcnt[mrq_rp] + 8'd1;
					m_rvalid <= 1'b1;
					m_rid    <= mrq_id[mrq_rp];
					m_rresp  <= mrq_err[mrq_rp];
					m_rlast  <= ((mrq_rcnt[mrq_rp] + 8'd1) == mrq_len[mrq_rp]);
					m_rdata  <= ddr_mem[(mrq_addr[mrq_rp][16:5] + mrq_rcnt[mrq_rp] + 1) % MEM_LINES];
				end
			end else if (!m_rvalid && !mig_hold_r && (mrq_cnt > 0) && (mrq_lat[mrq_rp] == 0)) begin
				m_rvalid <= 1'b1;
				m_rid    <= mrq_id[mrq_rp];
				m_rresp  <= mrq_err[mrq_rp];
				m_rlast  <= (mrq_len[mrq_rp] == 8'd0);
				m_rdata  <= ddr_mem[mrq_addr[mrq_rp][16:5] % MEM_LINES];
			end
		end
	end

	/* Helper tasks */
	task reset_all;
		integer k;
		begin
			rst_n = 1'b0;
			soc_rst_req = 1'b0;
			s0_in_rst = 1'b0; s2_in_rst = 1'b0; s3_in_rst = 1'b0;
			s0_awvalid = 1'b0; s0_wvalid = 1'b0; s0_arvalid = 1'b0; s0_bready = 1'b1; s0_rready = 1'b1;
			s1_awvalid = 1'b0; s1_wvalid = 1'b0; s1_arvalid = 1'b0; s1_bready = 1'b1; s1_rready = 1'b1;
			s2_awvalid = 1'b0; s2_wvalid = 1'b0; s2_arvalid = 1'b0; s2_bready = 1'b1; s2_rready = 1'b1;
			s3_awvalid = 1'b0; s3_wvalid = 1'b0; s3_arvalid = 1'b0; s3_bready = 1'b1; s3_rready = 1'b1;
			j_awvalid = 1'b0; j_wvalid = 1'b0; j_arvalid = 1'b0; j_bready = 1'b1; j_rready = 1'b1;
			mig_rand_ready = 1'b0; mig_hold_awready = 1'b0; mig_hold_arready = 1'b0;
			mig_hold_b = 1'b0; mig_hold_r = 1'b0;
			mig_inj_b_idx = -1; mig_inj_r_idx = -1;
			mig_aw_total = 0; mig_ar_total = 0;
			mig_w_peak = 0; mig_r_peak = 0;
			for (k = 0; k < MEM_LINES; k = k + 1)
				ddr_mem[k] = {8{32'hA000_0000 | k[31:0]}};
			repeat (6) @(posedge clk);
			rst_n = 1'b1;
			repeat (8) @(posedge clk);
		end
	endtask

	task check_idle_counters;
		input [8*32-1:0] tag;
		begin
			if (u_xbar.w_fifo_cnt !== 0 || u_xbar.r_fifo_cnt !== 0 ||
			    u_mux.s0_wlast_cnt !== 0 || u_mux.s0_b_cnt !== 0 || u_mux.s0_r_cnt !== 0 ||
			    mig_w_inflight !== 0 || mig_r_inflight !== 0) begin
				$display("FAIL[%0s]: non-zero idle counters xbar(w=%0d r=%0d) mux(wl=%0d b=%0d r=%0d) mig(w=%0d r=%0d)",
				         tag, u_xbar.w_fifo_cnt, u_xbar.r_fifo_cnt,
				         u_mux.s0_wlast_cnt, u_mux.s0_b_cnt, u_mux.s0_r_cnt,
				         mig_w_inflight, mig_r_inflight);
				errors = errors + 1;
			end
		end
	endtask

	/* Single-transaction helpers */
	task s0_write_one;
		input        id;
		input [35:0] addr;
		input [7:0]  len;
		input [511:0] pat;
		integer b;
		begin
			@(negedge clk); s0_awid = id; s0_awaddr = addr; s0_awlen = len; s0_awvalid = 1'b1;
			@(posedge clk); while (!s0_awready) @(posedge clk);
			@(negedge clk); s0_awvalid = 1'b0;
			for (b = 0; b <= len; b = b + 1) begin
				@(negedge clk); s0_wdata = pat ^ {16{b[31:0]}}; s0_wstrb = 64'hFFFF_FFFF_FFFF_FFFF;
				s0_wlast = (b == len); s0_wvalid = 1'b1;
				@(posedge clk); while (!s0_wready) @(posedge clk);
			end
			@(negedge clk); s0_wvalid = 1'b0; s0_wlast = 1'b0;
		end
	endtask

	task s1_write_one;
		input [7:0]  id;
		input [35:0] addr;
		input [7:0]  len;
		input [127:0] pat;
		integer b;
		begin
			@(negedge clk); s1_awid = id; s1_awaddr = addr; s1_awlen = len; s1_awvalid = 1'b1;
			@(posedge clk); while (!s1_awready) @(posedge clk);
			@(negedge clk); s1_awvalid = 1'b0;
			for (b = 0; b <= len; b = b + 1) begin
				@(negedge clk); s1_wdata = pat ^ {4{b[31:0]}}; s1_wstrb = 16'hFFFF;
				s1_wlast = (b == len); s1_wvalid = 1'b1;
				@(posedge clk); while (!s1_wready) @(posedge clk);
			end
			@(negedge clk); s1_wvalid = 1'b0; s1_wlast = 1'b0;
		end
	endtask

	task s2_write_one;
		input [3:0]  id;
		input [35:0] addr;
		input [7:0]  len;
		input [63:0] pat;
		integer b;
		begin
			@(negedge clk); s2_awid = id; s2_awaddr = addr; s2_awlen = len; s2_awvalid = 1'b1;
			@(posedge clk); while (!s2_awready) @(posedge clk);
			@(negedge clk); s2_awvalid = 1'b0;
			for (b = 0; b <= len; b = b + 1) begin
				@(negedge clk); s2_wdata = pat ^ {2{b[31:0]}}; s2_wstrb = 8'hFF;
				s2_wlast = (b == len); s2_wvalid = 1'b1;
				@(posedge clk); while (!s2_wready) @(posedge clk);
			end
			@(negedge clk); s2_wvalid = 1'b0; s2_wlast = 1'b0;
		end
	endtask

	task s3_write_one;
		input [3:0]  id;
		input [35:0] addr;
		input [7:0]  len;
		input [127:0] pat;
		integer b;
		begin
			@(negedge clk); s3_awid = id; s3_awaddr = addr; s3_awlen = len; s3_awvalid = 1'b1;
			@(posedge clk); while (!s3_awready) @(posedge clk);
			@(negedge clk); s3_awvalid = 1'b0;
			for (b = 0; b <= len; b = b + 1) begin
				@(negedge clk); s3_wdata = pat ^ {4{b[31:0]}}; s3_wstrb = 16'hFFFF;
				s3_wlast = (b == len); s3_wvalid = 1'b1;
				@(posedge clk); while (!s3_wready) @(posedge clk);
			end
			@(negedge clk); s3_wvalid = 1'b0; s3_wlast = 1'b0;
		end
	endtask

	task wait_s0_b; input exp_id; input [1:0] exp_resp; input [8*24-1:0] lbl;
		integer t;
		begin
			t = 0;
			@(posedge clk);
			while (!s0_bvalid && t < 2000) begin @(posedge clk); t = t + 1; end
			if (!s0_bvalid || s0_bid !== exp_id || s0_bresp !== exp_resp) begin
				$display("FAIL[%0s]: s0 B valid=%b id=%b(exp %b) resp=%b(exp %b)", lbl, s0_bvalid, s0_bid, exp_id, s0_bresp, exp_resp);
				errors = errors + 1;
			end
		end
	endtask

	task wait_s1_b; input [7:0] exp_id; input [1:0] exp_resp; input [8*24-1:0] lbl;
		integer t;
		begin
			t = 0;
			@(posedge clk);
			while (!s1_bvalid && t < 2000) begin @(posedge clk); t = t + 1; end
			if (!s1_bvalid || s1_bid !== exp_id || s1_bresp !== exp_resp) begin
				$display("FAIL[%0s]: s1 B valid=%b id=%h(exp %h) resp=%b(exp %b)", lbl, s1_bvalid, s1_bid, exp_id, s1_bresp, exp_resp);
				errors = errors + 1;
			end
		end
	endtask

	task wait_s2_b; input [3:0] exp_id; input [1:0] exp_resp; input [8*24-1:0] lbl;
		integer t;
		begin
			t = 0;
			@(posedge clk);
			while (!s2_bvalid && t < 2000) begin @(posedge clk); t = t + 1; end
			if (!s2_bvalid || s2_bid !== exp_id || s2_bresp !== exp_resp) begin
				$display("FAIL[%0s]: s2 B valid=%b id=%h(exp %h) resp=%b(exp %b)", lbl, s2_bvalid, s2_bid, exp_id, s2_bresp, exp_resp);
				errors = errors + 1;
			end
		end
	endtask

	task wait_s3_b; input [3:0] exp_id; input [1:0] exp_resp; input [8*24-1:0] lbl;
		integer t;
		begin
			t = 0;
			@(posedge clk);
			while (!s3_bvalid && t < 2000) begin @(posedge clk); t = t + 1; end
			if (!s3_bvalid || s3_bid !== exp_id || s3_bresp !== exp_resp) begin
				$display("FAIL[%0s]: s3 B valid=%b id=%h(exp %h) resp=%b(exp %b)", lbl, s3_bvalid, s3_bid, exp_id, s3_bresp, exp_resp);
				errors = errors + 1;
			end
		end
	endtask

	integer e0, i, j, k, t0, t1, w_cycs, r_cycs, rw_cycs;
	integer s_pass = 0;

	initial begin
		#500000;
		$display("FAIL[TIMEOUT]: cyc=%0d s_pass=%0d/17 xbar(w=%0d r=%0d mr=%0d) mux(wl=%0d b=%0d r=%0d) mig(w=%0d r=%0d)",
		         cyc_cnt, s_pass, u_xbar.w_fifo_cnt, u_xbar.r_fifo_cnt, u_xbar.mr_q,
		         u_mux.s0_wlast_cnt, u_mux.s0_b_cnt, u_mux.s0_r_cnt,
		         mig_w_inflight, mig_r_inflight);
		$fatal(1);
	end

	initial begin
		/* ================================================================
		 * S1: 4-master random R/W across all start lanes & lengths 1..16
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_rand_ready = 1'b1; mig_r_lat_min = 0; mig_r_lat_max = 6; mig_w_lat_min = 0; mig_w_lat_max = 6;
		begin : blk_s1
			integer lane, len, beat;
			reg [35:0] addr;
			reg [511:0] p0; reg [127:0] p1; reg [63:0] p2;
			/* CPU (S1) lanes 0..1, len 0..7; ETH (S2) lanes 0..3, len 0..15; PCIe (S3) lanes 0..1, len 0..7; GPU (S0) len 0..3 */
			for (i = 0; i < 16; i = i + 1) begin
				/* GPU write & read */
				addr = DDR_BASE + (i * 36'h100);
				p0 = {16{32'h1000_0000 | i[31:0]}};
				s0_write_one(i[0], addr, i[1:0], p0);
				wait_s0_b(i[0], 2'b00, "S1_s0_w");

				/* CPU write (all lanes 0..1) */
				lane = i & 1; len = (i % 6);
				addr = DDR_BASE + 36'h4000 + (i * 36'h100) + (lane * 16);
				p1 = {4{32'h2000_0000 | i[31:0]}};
				s1_write_one(i[7:0], addr, len[7:0], p1);
				wait_s1_b(i[7:0], 2'b00, "S1_s1_w");

				/* ETH write (all lanes 0..3) */
				lane = i & 3; len = (i % 12);
				addr = DDR_BASE + 36'h8000 + (i * 36'h100) + (lane * 8);
				p2 = {2{32'h3000_0000 | i[31:0]}};
				s2_write_one(i[3:0], addr, len[7:0], p2);
				wait_s2_b(i[3:0], 2'b00, "S1_s2_w");

				/* PCIe write (all lanes 0..1) */
				lane = (i + 1) & 1; len = (i % 6);
				addr = DDR_BASE + 36'hC000 + (i * 36'h100) + (lane * 16);
				p1 = {4{32'h4000_0000 | i[31:0]}};
				s3_write_one(i[3:0], addr, len[7:0], p1);
				wait_s3_b(i[3:0], 2'b00, "S1_s3_w");
			end
			/* Issue concurrent multi-port reads back-to-back with s1_rready stalls */
			for (i = 0; i < 16; i = i + 1) begin
				fork
					begin : r_s0
						integer b0;
						@(negedge clk); s0_arid = i[0]; s0_araddr = DDR_BASE + (i * 36'h100); s0_arlen = i[1:0]; s0_arvalid = 1'b1;
						@(posedge clk); while (!s0_arready) @(posedge clk);
						@(negedge clk); s0_arvalid = 1'b0;
						for (b0 = 0; b0 <= (i & 3); b0 = b0 + 1) begin
							@(negedge clk); s0_rready = 1'b1;
							@(posedge clk); while (!s0_rvalid) @(posedge clk);
							if (s0_rid !== i[0] || s0_rdata !== ({16{32'h1000_0000 | i[31:0]}} ^ {16{b0[31:0]}}) || s0_rlast !== (b0 == (i & 3))) begin
								$display("FAIL[S1_s0_r]: i=%0d b=%0d got=%h", i, b0, s0_rdata[31:0]); errors = errors + 1;
							end
						end
					end
					begin : r_s1
						integer b1;
						@(negedge clk); s1_arid = i[7:0]; s1_araddr = DDR_BASE + 36'h4000 + (i * 36'h100) + ((i & 1) * 16); s1_arlen = (i % 6); s1_arvalid = 1'b1;
						@(posedge clk); while (!s1_arready) @(posedge clk);
						@(negedge clk); s1_arvalid = 1'b0;
						for (b1 = 0; b1 <= (i % 6); b1 = b1 + 1) begin
							@(negedge clk); s1_rready = 1'b0; @(posedge clk);
							@(negedge clk); s1_rready = 1'b1;
							@(posedge clk); while (!s1_rvalid) @(posedge clk);
							if (s1_rid !== i[7:0] || s1_rdata !== ({4{32'h2000_0000 | i[31:0]}} ^ {4{b1[31:0]}}) || s1_rlast !== (b1 == (i % 6))) begin
								$display("FAIL[S1_s1_r]: i=%0d b=%0d got=%h", i, b1, s1_rdata[31:0]); errors = errors + 1;
							end
						end
					end
					begin : r_s2
						integer b2;
						@(negedge clk); s2_arid = i[3:0]; s2_araddr = DDR_BASE + 36'h8000 + (i * 36'h100) + ((i & 3) * 8); s2_arlen = (i % 12); s2_arvalid = 1'b1;
						@(posedge clk); while (!s2_arready) @(posedge clk);
						@(negedge clk); s2_arvalid = 1'b0;
						for (b2 = 0; b2 <= (i % 12); b2 = b2 + 1) begin
							@(negedge clk); s2_rready = 1'b1;
							@(posedge clk); while (!s2_rvalid) @(posedge clk);
							if (s2_rid !== i[3:0] || s2_rdata !== ({2{32'h3000_0000 | i[31:0]}} ^ {2{b2[31:0]}}) || s2_rlast !== (b2 == (i % 12))) begin
								$display("FAIL[S1_s2_r]: i=%0d b=%0d got=%h", i, b2, s2_rdata[31:0]); errors = errors + 1;
							end
						end
					end
					begin : r_s3
						integer b3;
						@(negedge clk); s3_arid = i[3:0]; s3_araddr = DDR_BASE + 36'hC000 + (i * 36'h100) + (((i + 1) & 1) * 16); s3_arlen = (i % 6); s3_arvalid = 1'b1;
						@(posedge clk); while (!s3_arready) @(posedge clk);
						@(negedge clk); s3_arvalid = 1'b0;
						for (b3 = 0; b3 <= (i % 6); b3 = b3 + 1) begin
							@(negedge clk); s3_rready = 1'b1;
							@(posedge clk); while (!s3_rvalid) @(posedge clk);
							if (s3_rid !== i[3:0] || s3_rdata !== ({4{32'h4000_0000 | i[31:0]}} ^ {4{b3[31:0]}}) || s3_rlast !== (b3 == (i % 6))) begin
								$display("FAIL[S1_s3_r]: i=%0d b=%0d got=%h", i, b3, s3_rdata[31:0]); errors = errors + 1;
							end
						end
					end
				join
			end
		end
		repeat (4) @(posedge clk); check_idle_counters("S1");
		if (errors == e0) begin $display("PASS S1"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S2: GPU 256 writes, 256 reads, 256 mixed R+W (bandwidth + peak)
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 12; mig_r_lat_max = 12; mig_w_lat_min = 12; mig_w_lat_max = 12;
		/* 256 GPU 64B writes */
		t0 = cyc_cnt;
		fork
			begin : s2_w_iss
				integer wi;
				for (wi = 0; wi < 256; wi = wi + 1)
					s0_write_one(wi[0], DDR_BASE + (wi * 36'd64), 8'd0, {16{32'h5000_0000 | wi[31:0]}});
			end
			begin : s2_w_rsp
				integer wr;
				for (wr = 0; wr < 256; wr = wr + 1)
					wait_s0_b(wr[0], 2'b00, "S2_w");
			end
		join
		w_cycs = cyc_cnt - t0;
		if (mig_w_peak < MAX_OUT) begin
			$display("FAIL[S2]: mig_w_peak=%0d < MAX_OUT=%0d", mig_w_peak, MAX_OUT);
			errors = errors + 1;
		end
		/* 256 GPU 64B reads */
		t0 = cyc_cnt;
		fork
			begin : s2_r_iss
				integer ri;
				for (ri = 0; ri < 256; ri = ri + 1) begin
					@(negedge clk); s0_arid = ri[0]; s0_araddr = DDR_BASE + (ri * 36'd64); s0_arlen = 8'd0; s0_arvalid = 1'b1;
					@(posedge clk); while (!s0_arready) @(posedge clk);
					@(negedge clk); s0_arvalid = 1'b0;
				end
			end
			begin : s2_r_rsp
				integer rr;
				for (rr = 0; rr < 256; rr = rr + 1) begin
					@(posedge clk); while (!s0_rvalid) @(posedge clk);
					if (s0_rid !== rr[0] || s0_rdata !== {16{32'h5000_0000 | rr[31:0]}} || !s0_rlast) begin
						$display("FAIL[S2_r]: rr=%0d got=%h", rr, s0_rdata[31:0]); errors = errors + 1;
					end
				end
			end
		join
		r_cycs = cyc_cnt - t0;
		if (mig_r_peak < MAX_OUT) begin
			$display("FAIL[S2]: mig_r_peak=%0d < MAX_OUT=%0d", mig_r_peak, MAX_OUT);
			errors = errors + 1;
		end
		/* 256 GPU mixed R+W simultaneous */
		t0 = cyc_cnt;
		fork
			begin : s2_mw_iss
				integer mwi;
				for (mwi = 0; mwi < 256; mwi = mwi + 1)
					s0_write_one(mwi[0], DDR_BASE + 36'h4000 + (mwi * 36'd64), 8'd0, {16{32'h6000_0000 | mwi[31:0]}});
			end
			begin : s2_mw_rsp
				integer mwr;
				for (mwr = 0; mwr < 256; mwr = mwr + 1)
					wait_s0_b(mwr[0], 2'b00, "S2_mw");
			end
			begin : s2_mr_iss
				integer mri;
				for (mri = 0; mri < 256; mri = mri + 1) begin
					@(negedge clk); s0_arid = mri[0]; s0_araddr = DDR_BASE + (mri * 36'd64); s0_arlen = 8'd0; s0_arvalid = 1'b1;
					@(posedge clk); while (!s0_arready) @(posedge clk);
					@(negedge clk); s0_arvalid = 1'b0;
				end
			end
			begin : s2_mr_rsp
				integer mrr;
				for (mrr = 0; mrr < 256; mrr = mrr + 1) begin
					@(posedge clk); while (!s0_rvalid) @(posedge clk);
					if (s0_rid !== mrr[0] || !s0_rlast) begin
						$display("FAIL[S2_mr]: mrr=%0d", mrr); errors = errors + 1;
					end
				end
			end
		join
		rw_cycs = cyc_cnt - t0;
		$display("BW_RESULT MAX_OUT=%0d W_256_CYC=%0d R_256_CYC=%0d RW_256_CYC=%0d W_PEAK=%0d R_PEAK=%0d",
		         MAX_OUT, w_cycs, r_cycs, rw_cycs, mig_w_peak, mig_r_peak);
		repeat (4) @(posedge clk); check_idle_counters("S2");
		if (errors == e0) begin $display("PASS S2"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S3: GPU saturating AR; CPU/ETH/PCIe each accepted within <= 3 grants
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 4; mig_r_lat_max = 4;
		begin : blk_s3
			integer other_grants, s1_g, s2_g, s3_g, gpu_stop;
			gpu_stop = 0; s1_g = 0; s2_g = 0; s3_g = 0;
			fork
				begin : s3_gpu
					while (!gpu_stop) begin
						@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE; s0_arlen = 8'd0; s0_arvalid = 1'b1;
						@(posedge clk);
					end
					@(negedge clk); s0_arvalid = 1'b0;
				end
				begin : s3_others
					repeat (6) @(posedge clk);
					/* CPU */
					other_grants = 0;
					@(negedge clk); s1_arid = 8'h11; s1_araddr = DDR_BASE + 36'h100; s1_arlen = 8'd0; s1_arvalid = 1'b1;
					@(posedge clk);
					while (!s1_arready) begin
						if (s0_arvalid && s0_arready) other_grants = other_grants + 1;
						@(posedge clk);
					end
					@(negedge clk); s1_arvalid = 1'b0;
					if (other_grants > 3) begin $display("FAIL[S3_cpu]: waited %0d grants", other_grants); errors = errors + 1; end
					/* ETH */
					other_grants = 0;
					@(negedge clk); s2_arid = 4'h2; s2_araddr = DDR_BASE + 36'h200; s2_arlen = 8'd0; s2_arvalid = 1'b1;
					@(posedge clk);
					while (!s2_arready) begin
						if (s0_arvalid && s0_arready) other_grants = other_grants + 1;
						@(posedge clk);
					end
					@(negedge clk); s2_arvalid = 1'b0;
					if (other_grants > 3) begin $display("FAIL[S3_eth]: waited %0d grants", other_grants); errors = errors + 1; end
					/* PCIe */
					other_grants = 0;
					@(negedge clk); s3_arid = 4'h3; s3_araddr = DDR_BASE + 36'h300; s3_arlen = 8'd0; s3_arvalid = 1'b1;
					@(posedge clk);
					while (!s3_arready) begin
						if (s0_arvalid && s0_arready) other_grants = other_grants + 1;
						@(posedge clk);
					end
					@(negedge clk); s3_arvalid = 1'b0;
					if (other_grants > 3) begin $display("FAIL[S3_pcie]: waited %0d grants", other_grants); errors = errors + 1; end
					gpu_stop = 1;
				end
			join
			repeat (40) @(posedge clk);
		end
		check_idle_counters("S3");
		if (errors == e0) begin $display("PASS S3"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S4: DC stream (64B/640ns = 64 cyc) + all other masters full-rate
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 6; mig_r_lat_max = 8;
		begin : blk_s4
			integer dc_done, dc_i, dc_t0, dc_lat, dc_max_lat;
			dc_done = 0; dc_max_lat = 0;
			fork
				begin : s4_dc
					for (dc_i = 0; dc_i < 24; dc_i = dc_i + 1) begin
						dc_t0 = cyc_cnt;
						@(negedge clk); s0_arid = dc_i[0]; s0_araddr = DDR_BASE + (dc_i * 36'd64); s0_arlen = 8'd0; s0_arvalid = 1'b1;
						@(posedge clk); while (!s0_arready) @(posedge clk);
						@(negedge clk); s0_arvalid = 1'b0;
						@(posedge clk); while (!s0_rvalid) @(posedge clk);
						dc_lat = cyc_cnt - dc_t0;
						if (dc_lat > dc_max_lat) dc_max_lat = dc_lat;
						repeat (20) @(posedge clk);
					end
					dc_done = 1;
				end
				begin : s4_cpu
					while (!dc_done) begin
						@(negedge clk); s1_arid = 8'h1; s1_araddr = DDR_BASE + 36'h1000; s1_arlen = 8'd3; s1_arvalid = 1'b1;
						@(posedge clk); while (!s1_arready && !dc_done) @(posedge clk);
						@(negedge clk); s1_arvalid = 1'b0;
						repeat (2) @(posedge clk);
					end
				end
				begin : s4_eth
					while (!dc_done) begin
						@(negedge clk); s2_arid = 4'h2; s2_araddr = DDR_BASE + 36'h2000; s2_arlen = 8'd7; s2_arvalid = 1'b1;
						@(posedge clk); while (!s2_arready && !dc_done) @(posedge clk);
						@(negedge clk); s2_arvalid = 1'b0;
						repeat (2) @(posedge clk);
					end
				end
				begin : s4_pcie
					while (!dc_done) begin
						@(negedge clk); s3_arid = 4'h3; s3_araddr = DDR_BASE + 36'h3000; s3_arlen = 8'd3; s3_arvalid = 1'b1;
						@(posedge clk); while (!s3_arready && !dc_done) @(posedge clk);
						@(negedge clk); s3_arvalid = 1'b0;
						repeat (2) @(posedge clk);
					end
				end
			join
			repeat (80) @(posedge clk);
			if (dc_max_lat > 300) begin
				$display("FAIL[S4]: dc_max_lat=%0d cyc > 300 (3.0us)", dc_max_lat);
				errors = errors + 1;
			end
		end
		check_idle_counters("S4");
		if (errors == e0) begin $display("PASS S4"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S5: In-flight MAX_OUT (normal + DECERR R/W) + short reset (1..4 cyc)
		 *     released before any response returns, then immediate new reqs
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 12; mig_r_lat_max = 12; mig_w_lat_min = 12; mig_w_lat_max = 12;
		/* Hold MIG B and R so 0 responses return during reset pulse! */
		mig_hold_b = 1'b1; mig_hold_r = 1'b1;
		/* S0: 2 normal reads + 1 DECERR read (when MAX_OUT>=3) + S1: 1 normal read behind */
		@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE + 36'h100; s0_arlen = 8'd0; s0_arvalid = 1'b1;
		@(posedge clk); while (!s0_arready) @(posedge clk);
		@(negedge clk); s0_arvalid = 1'b0;
		if (MAX_OUT >= 2) begin
			@(negedge clk); s0_arid = 1'b1; s0_araddr = BAD_BASE; s0_arlen = 8'd0; s0_arvalid = 1'b1;
			@(posedge clk); while (!s0_arready) @(posedge clk);
			@(negedge clk); s0_arvalid = 1'b0;
		end
		if (MAX_OUT >= 4) begin
			@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE + 36'h140; s0_arlen = 8'd0; s0_arvalid = 1'b1;
			@(posedge clk); while (!s0_arready) @(posedge clk);
			@(negedge clk); s0_arvalid = 1'b0;
			@(negedge clk); s1_arid = 8'h5A; s1_araddr = DDR_BASE + 36'h200; s1_arlen = 8'd0; s1_arvalid = 1'b1;
			@(posedge clk); while (!s1_arready) @(posedge clk);
			@(negedge clk); s1_arvalid = 1'b0;
		end
		/* S0: normal write + DECERR write + S1 write behind */
		s0_write_one(1'b0, DDR_BASE + 36'h300, 8'd0, {16{32'hDEAD_0001}});
		if (MAX_OUT >= 2)
			s0_write_one(1'b1, BAD_BASE, 8'd0, {16{32'hDEAD_0002}});
		if (MAX_OUT >= 4) begin
			s0_write_one(1'b0, DDR_BASE + 36'h340, 8'd0, {16{32'hDEAD_0003}});
			s1_write_one(8'hA5, DDR_BASE + 36'h400, 8'd0, {4{32'hCAFE_BABE}});
		end
		/* 1-cycle short reset pulse on S0 while 0 responses have returned! */
		@(negedge clk); s0_in_rst = 1'b1;
		@(posedge clk);
		@(negedge clk); s0_in_rst = 1'b0;
		/* Release MIG B/R AND immediately issue fresh S0 read & write */
		mig_hold_b = 1'b0; mig_hold_r = 1'b0;
		begin : blk_s5_chk
			integer s0_b_seen, s0_r_seen, s1_b_seen, s1_r_seen, cyc_s5;
			s0_b_seen = 0; s0_r_seen = 0; s1_b_seen = 0; s1_r_seen = 0;
			fork
				begin
					/* Wait 2 cycles then issue fresh S0 read (id=1, addr=0x500) & write (id=1, addr=0x540) */
					repeat (2) @(posedge clk);
					@(negedge clk); s0_arid = 1'b1; s0_araddr = DDR_BASE + 36'h500; s0_arlen = 8'd0; s0_arvalid = 1'b1;
					@(posedge clk); while (!s0_arready) @(posedge clk);
					@(negedge clk); s0_arvalid = 1'b0;
					s0_write_one(1'b1, DDR_BASE + 36'h540, 8'd0, {16{32'h1234_5678}});
				end
				begin
					for (cyc_s5 = 0; cyc_s5 < 120; cyc_s5 = cyc_s5 + 1) begin
						@(posedge clk);
						if (s0_bvalid && s0_bready) begin
							s0_b_seen = s0_b_seen + 1;
							if (s0_bid !== 1'b1 || s0_bresp !== 2'b00) begin
								$display("FAIL[S5]: stale/bad s0 B id=%b resp=%b", s0_bid, s0_bresp); errors = errors + 1;
							end
						end
						if (s0_rvalid && s0_rready) begin
							s0_r_seen = s0_r_seen + 1;
							if (s0_rid !== 1'b1 || s0_rresp !== 2'b00 || s0_rdata[31:0] !== ddr_mem[36'h500 >> 5][31:0]) begin
								$display("FAIL[S5]: stale/bad s0 R id=%b resp=%b data=%h", s0_rid, s0_rresp, s0_rdata[31:0]); errors = errors + 1;
							end
						end
						if (s1_bvalid && s1_bready) begin
							s1_b_seen = s1_b_seen + 1;
							if (s1_bid !== 8'hA5 || s1_bresp !== 2'b00) begin
								$display("FAIL[S5]: bad s1 B id=%h resp=%b", s1_bid, s1_bresp); errors = errors + 1;
							end
						end
						if (s1_rvalid && s1_rready) begin
							s1_r_seen = s1_r_seen + 1;
							if (s1_rid !== 8'h5A || s1_rresp !== 2'b00 || s1_rdata[31:0] !== ddr_mem[36'h200 >> 5][31:0]) begin
								$display("FAIL[S5]: shifted/bad s1 R id=%h data=%h exp=%h", s1_rid, s1_rdata[31:0], ddr_mem[36'h200 >> 5][31:0]); errors = errors + 1;
							end
						end
					end
				end
			join
			if (s0_b_seen !== 1 || s0_r_seen !== 1) begin
				$display("FAIL[S5]: s0_b_seen=%0d s0_r_seen=%0d (want 1,1)", s0_b_seen, s0_r_seen); errors = errors + 1;
			end
			if (MAX_OUT >= 4 && (s1_b_seen !== 1 || s1_r_seen !== 1)) begin
				$display("FAIL[S5]: s1_b_seen=%0d s1_r_seen=%0d (want 1,1)", s1_b_seen, s1_r_seen); errors = errors + 1;
			end
		end
		check_idle_counters("S5");
		if (errors == e0) begin $display("PASS S5"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S6: Reset in MR_NARROW_SEND && r_pack_ddr_last_q==1 (V26),
		 *     previous CPU read leaving r_pack_ddr_last_q==1 then next read
		 *     hit by reset (V29), and aborted head with s*_rready=0 (V5)
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 4; mig_r_lat_max = 4;
		/* Case 6A (V26 + V5): S2 (64b, 4 beats = 1 DDR beat so r_pack_ddr_last_q=1)
		 * stalled with s2_rready=0 in MR_NARROW_SEND -> pulse s2_in_rst -> followed by S1 read */
		@(negedge clk); s2_rready = 1'b0;
		s2_arid = 4'h7; s2_araddr = DDR_BASE + 36'h600; s2_arlen = 8'd3; s2_arvalid = 1'b1;
		@(posedge clk); while (!s2_arready) @(posedge clk);
		@(negedge clk); s2_arvalid = 1'b0;
		if (MAX_OUT >= 2) begin
			@(negedge clk); s1_arid = 8'h66; s1_araddr = DDR_BASE + 36'h640; s1_arlen = 8'd0; s1_arvalid = 1'b1;
			@(posedge clk); while (!s1_arready) @(posedge clk);
			@(negedge clk); s1_arvalid = 1'b0;
		end
		/* Wait until S2 is in MR_NARROW_SEND (s2_rvalid==1 while s2_rready==0) */
		begin : blk_s6a
			integer t6;
			t6 = 0;
			while (!s2_rvalid && t6 < 100) begin @(posedge clk); t6 = t6 + 1; end
			@(negedge clk); s2_in_rst = 1'b1;
			@(posedge clk); @(posedge clk);
			@(negedge clk); s2_in_rst = 1'b0; s2_rready = 1'b1;
			if (MAX_OUT >= 2) begin
				t6 = 0;
				while (!s1_rvalid && t6 < 100) begin @(posedge clk); t6 = t6 + 1; end
				if (!s1_rvalid || s1_rid !== 8'h66 || s1_rdata[31:0] !== ddr_mem[36'h640 >> 5][31:0]) begin
					$display("FAIL[S6A]: s1 read failed/shifted after S2 MR_NARROW_SEND reset"); errors = errors + 1;
				end
			end
		end
		repeat (10) @(posedge clk); check_idle_counters("S6A");

		/* Case 6B (V29): Complete a CPU 128b read (sets r_pack_ddr_last_q=1 during MR_NARROW_SEND),
		 * then immediately issue S0 read (2 DDR beats) + S1 read behind, and pulse s0_in_rst BEFORE
		 * MIG returns S0's first R beat! If V29 pops S0 prematurely, S1 gets S0's data! */
		@(negedge clk); s1_arid = 8'h21; s1_araddr = DDR_BASE + 36'h700; s1_arlen = 8'd0; s1_arvalid = 1'b1;
		@(posedge clk); while (!s1_arready) @(posedge clk);
		@(negedge clk); s1_arvalid = 1'b0;
		@(posedge clk); while (!s1_rvalid) @(posedge clk);
		/* Now immediately issue S0 read (addr 0x740) + S1 read (addr 0x780) with MIG R delayed */
		mig_r_lat_min = 10; mig_r_lat_max = 10;
		@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE + 36'h740; s0_arlen = 8'd0; s0_arvalid = 1'b1;
		@(posedge clk); while (!s0_arready) @(posedge clk);
		@(negedge clk); s0_arvalid = 1'b0;
		if (MAX_OUT >= 2) begin
			@(negedge clk); s1_arid = 8'h22; s1_araddr = DDR_BASE + 36'h780; s1_arlen = 8'd0; s1_arvalid = 1'b1;
			@(posedge clk); while (!s1_arready) @(posedge clk);
			@(negedge clk); s1_arvalid = 1'b0;
		end
		/* Pulse s0_in_rst while S0 is in MR_HEAD waiting for MIG R! (Keep s0_rready=0 to also test V5) */
		@(negedge clk); s0_rready = 1'b0; s0_in_rst = 1'b1;
		@(posedge clk);
		@(negedge clk); s0_in_rst = 1'b0;
		if (MAX_OUT >= 2) begin : blk_s6b
			integer t6b;
			t6b = 0;
			while (!s1_rvalid && t6b < 100) begin @(posedge clk); t6b = t6b + 1; end
			if (!s1_rvalid || s1_rid !== 8'h22 || s1_rdata[31:0] !== ddr_mem[36'h780 >> 5][31:0]) begin
				$display("FAIL[S6B/V29]: s1 read got %h exp %h (premature pop!)", s1_rdata[31:0], ddr_mem[36'h780 >> 5][31:0]);
				errors = errors + 1;
			end
		end
		repeat (20) @(posedge clk); s0_rready = 1'b1;
		check_idle_counters("S6B");

		/* Case 6C: Mid-write resets (MW_AW waiting for m_awready, mid-W burst, post-WLAST) */
		/* 6C-1: Reset during MW_AW while m_awready=0, released before m_awready rises */
		mig_w_lat_min = 4; mig_w_lat_max = 4;
		mig_hold_awready = 1'b1;
		@(negedge clk); s0_awid = 1'b0; s0_awaddr = DDR_BASE + 36'h7C0; s0_awlen = 8'd0; s0_awvalid = 1'b1;
		@(posedge clk); while (!s0_awready) @(posedge clk);
		@(negedge clk); s0_awvalid = 1'b0;
		@(posedge clk); while (!m_awvalid) @(posedge clk);
		@(negedge clk); s0_in_rst = 1'b1;
		@(posedge clk);
		@(negedge clk); s0_in_rst = 1'b0;
		repeat (2) @(posedge clk);
		mig_hold_awready = 1'b0;
		begin : blk_s6c1
			integer c6;
			for (c6 = 0; c6 < 40; c6 = c6 + 1) begin
				@(posedge clk);
				if (s0_bvalid) begin
					$display("FAIL[S6C1]: stale s0 B leaked after MW_AW reset");
					errors = errors + 1;
				end
			end
		end
		check_idle_counters("S6C1");

		/* 6C-2: Reset mid-W burst (2-beat S0 write, reset after 1st beat) */
		@(negedge clk); s0_awid = 1'b1; s0_awaddr = DDR_BASE + 36'h7C0; s0_awlen = 8'd1; s0_awvalid = 1'b1;
		@(posedge clk); while (!s0_awready) @(posedge clk);
		@(negedge clk); s0_awvalid = 1'b0;
		s0_wdata = {16{32'h6C20_0001}}; s0_wstrb = 64'hFFFF_FFFF_FFFF_FFFF; s0_wlast = 1'b0; s0_wvalid = 1'b1;
		@(posedge clk); while (!s0_wready) @(posedge clk);
		@(negedge clk); s0_wvalid = 1'b0; s0_in_rst = 1'b1;
		repeat (2) @(posedge clk);
		@(negedge clk); s0_in_rst = 1'b0;
		s1_write_one(8'h6C, DDR_BASE + 36'h7E0, 8'd0, {4{32'h6C20_1111}});
		wait_s1_b(8'h6C, 2'b00, "S6C2_s1");
		repeat (10) @(posedge clk); check_idle_counters("S6C2");

		/* 6C-3: Reset right after WLAST while MIG B is delayed */
		mig_w_lat_min = 10; mig_w_lat_max = 10;
		s0_write_one(1'b0, DDR_BASE + 36'h7C0, 8'd0, {16{32'h6C30_0000}});
		@(negedge clk); s0_in_rst = 1'b1;
		@(posedge clk);
		@(negedge clk); s0_in_rst = 1'b0;
		begin : blk_s6c3
			integer c6;
			for (c6 = 0; c6 < 30; c6 = c6 + 1) begin
				@(posedge clk);
				if (s0_bvalid) begin
					$display("FAIL[S6C3]: stale s0 B leaked after post-WLAST reset");
					errors = errors + 1;
				end
			end
		end
		check_idle_counters("S6C3");
		if (errors == e0) begin $display("PASS S6"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S7: DECERR write (8 beat, slow W) after normal in-flight writes
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_w_lat_min = 10; mig_w_lat_max = 10;
		begin : blk_s7
			integer b_cnt, dec_wlast_done, bw;
			b_cnt = 0; dec_wlast_done = 0;
			fork
				begin
					s1_write_one(8'h01, DDR_BASE + 36'h800, 8'd0, 128'h1111);
					/* Slow 8-beat DECERR write on S1 */
					@(negedge clk); s1_awid = 8'h02; s1_awaddr = BAD_BASE; s1_awlen = 8'd7; s1_awvalid = 1'b1;
					@(posedge clk); while (!s1_awready) @(posedge clk);
					@(negedge clk); s1_awvalid = 1'b0;
					for (bw = 0; bw < 8; bw = bw + 1) begin
						repeat (4) @(posedge clk);
						@(negedge clk); s1_wdata = 128'hBAD; s1_wstrb = 16'hFFFF; s1_wlast = (bw == 7); s1_wvalid = 1'b1;
						@(posedge clk); while (!s1_wready) @(posedge clk);
						if (bw == 7) dec_wlast_done = 1;
						@(negedge clk); s1_wvalid = 1'b0; s1_wlast = 1'b0;
					end
				end
				begin
					while (b_cnt < 2) begin
						@(posedge clk);
						if (s1_bvalid && s1_bready) begin
							b_cnt = b_cnt + 1;
							if (b_cnt == 1) begin
								if (s1_bid !== 8'h01 || s1_bresp !== 2'b00) begin
									$display("FAIL[S7]: first B id=%h resp=%b", s1_bid, s1_bresp); errors = errors + 1;
								end
							end else begin
								if (!dec_wlast_done || s1_bid !== 8'h02 || s1_bresp !== 2'b11) begin
									$display("FAIL[S7]: DECERR B early or wrong (wlast=%0d id=%h resp=%b)", dec_wlast_done, s1_bid, s1_bresp);
									errors = errors + 1;
								end
							end
						end
					end
				end
			join
		end
		repeat (10) @(posedge clk); check_idle_counters("S7");
		if (errors == e0) begin $display("PASS S7"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S8: DECERR read interleaved between normal reads
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 6; mig_r_lat_max = 6;
		begin : blk_s8
			integer r_seq;
			r_seq = 0;
			fork
				begin
					@(negedge clk); s1_arid = 8'h31; s1_araddr = DDR_BASE + 36'h900; s1_arlen = 8'd0; s1_arvalid = 1'b1;
					@(posedge clk); while (!s1_arready) @(posedge clk);
					@(negedge clk); s1_arid = 8'h32; s1_araddr = BAD_BASE; s1_arlen = 8'd1; s1_arvalid = 1'b1;
					@(posedge clk); while (!s1_arready) @(posedge clk);
					@(negedge clk); s1_arid = 8'h33; s1_araddr = DDR_BASE + 36'h940; s1_arlen = 8'd0; s1_arvalid = 1'b1;
					@(posedge clk); while (!s1_arready) @(posedge clk);
					@(negedge clk); s1_arvalid = 1'b0;
				end
				begin
					while (r_seq < 4) begin
						@(posedge clk);
						if (s1_rvalid && s1_rready) begin
							r_seq = r_seq + 1;
							if (r_seq == 1 && (s1_rid !== 8'h31 || s1_rresp !== 2'b00 || !s1_rlast)) begin $display("FAIL[S8_1]"); errors = errors + 1; end
							if (r_seq == 2 && (s1_rid !== 8'h32 || s1_rresp !== 2'b11 ||  s1_rlast)) begin $display("FAIL[S8_2]"); errors = errors + 1; end
							if (r_seq == 3 && (s1_rid !== 8'h32 || s1_rresp !== 2'b11 || !s1_rlast)) begin $display("FAIL[S8_3]"); errors = errors + 1; end
							if (r_seq == 4 && (s1_rid !== 8'h33 || s1_rresp !== 2'b00 || !s1_rlast)) begin $display("FAIL[S8_4]"); errors = errors + 1; end
						end
					end
				end
			join
		end
		repeat (10) @(posedge clk); check_idle_counters("S8");
		if (errors == e0) begin $display("PASS S8"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S9: Prior writes + W timeout (remaining W sent later) + other port OK
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_w_lat_min = 60; mig_w_lat_max = 60;
		begin : blk_s9
			integer s1_bc, s2_bc;
			s1_bc = 0; s2_bc = 0;
			fork
				begin
					/* 2 normal writes on S1, then 3rd write stalls W -> timeout (16 cyc) -> late WLAST */
					s1_write_one(8'h41, DDR_BASE + 36'hA00, 8'd0, 128'hAAAA);
					if (MAX_OUT >= 2)
						s1_write_one(8'h42, DDR_BASE + 36'hA40, 8'd0, 128'hBBBB);
					@(negedge clk); s1_awid = 8'h43; s1_awaddr = DDR_BASE + 36'hA80; s1_awlen = 8'd1; s1_awvalid = 1'b1;
					@(posedge clk); while (!s1_awready) @(posedge clk);
					@(negedge clk); s1_awvalid = 1'b0;
					/* Wait > W_BEAT_TIMEOUT (16 cyc) so timeout fires & enters w_drain */
					repeat (22) @(posedge clk);
					/* Verify S1 AW is blocked while S1 is in w_drain (V11) */
					@(negedge clk); s1_awid = 8'h44; s1_awaddr = DDR_BASE + 36'hA90; s1_awlen = 8'd0; s1_awvalid = 1'b1;
					@(posedge clk);
					if (s1_awready) begin
						$display("FAIL[S9/V11]: s1_awready asserted during w_drain!");
						errors = errors + 1;
					end
					@(negedge clk); s1_awvalid = 1'b0;
					/* Other port S2 writes freely while S1 is in drain! */
					s2_write_one(4'h9, DDR_BASE + 36'hAC0, 8'd0, 64'h9999);
					/* Now S1 finishes its late W beats WHILE prior MIG Bs are still in flight (V8!) */
					@(negedge clk); s1_wdata = 128'h0; s1_wstrb = 16'hFFFF; s1_wlast = 1'b0; s1_wvalid = 1'b1;
					@(posedge clk); while (!s1_wready) @(posedge clk);
					@(negedge clk); s1_wlast = 1'b1;
					@(posedge clk); while (!s1_wready) @(posedge clk);
					@(negedge clk); s1_wvalid = 1'b0; s1_wlast = 1'b0;
				end
				begin : s9_mon
					integer c9;
					for (c9 = 0; c9 < 260; c9 = c9 + 1) begin
						@(posedge clk);
						if (s1_bvalid && s1_bready) begin
							s1_bc = s1_bc + 1;
							if (MAX_OUT >= 2) begin
								if (s1_bc == 1 && (s1_bid !== 8'h41 || s1_bresp !== 2'b00)) begin $display("FAIL[S9_b1]: id=%h resp=%b", s1_bid, s1_bresp); errors = errors + 1; end
								if (s1_bc == 2 && (s1_bid !== 8'h42 || s1_bresp !== 2'b00)) begin $display("FAIL[S9_b2]: id=%h resp=%b", s1_bid, s1_bresp); errors = errors + 1; end
								if (s1_bc == 3 && (s1_bid !== 8'h43 || s1_bresp !== 2'b10)) begin $display("FAIL[S9_b3]: id=%h resp=%b", s1_bid, s1_bresp); errors = errors + 1; end
							end else begin
								if (s1_bc == 1 && (s1_bid !== 8'h41 || s1_bresp !== 2'b00)) begin $display("FAIL[S9_1_b1]"); errors = errors + 1; end
								if (s1_bc == 2 && (s1_bid !== 8'h43 || s1_bresp !== 2'b10)) begin $display("FAIL[S9_1_b2]"); errors = errors + 1; end
							end
						end
						if (s2_bvalid && s2_bready) begin
							s2_bc = s2_bc + 1;
							if (s2_bid !== 4'h9 || s2_bresp !== 2'b00) begin $display("FAIL[S9_s2]"); errors = errors + 1; end
						end
					end
				end
			join
			if (s1_bc !== ((MAX_OUT >= 2) ? 3 : 2) || s2_bc !== 1) begin
				$display("FAIL[S9]: s1_bc=%0d s2_bc=%0d", s1_bc, s2_bc); errors = errors + 1;
			end
		end
		check_idle_counters("S9");
		if (errors == e0) begin $display("PASS S9"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S10: S9 where timed-out port NEVER sends W -> other ports continue,
		 *      port reset cleanly recovers timed-out port
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_w_lat_min = 4; mig_w_lat_max = 4;
		@(negedge clk); s2_awid = 4'h5; s2_awaddr = DDR_BASE + 36'hB00; s2_awlen = 8'd1; s2_awvalid = 1'b1;
		@(posedge clk); while (!s2_awready) @(posedge clk);
		@(negedge clk); s2_awvalid = 1'b0;
		repeat (25) @(posedge clk);
		/* S1 writes freely while S2 is permanently stuck in drain */
		s1_write_one(8'h77, DDR_BASE + 36'hB40, 8'd0, 128'h7777);
		wait_s1_b(8'h77, 2'b00, "S10_s1");
		/* Reset S2 -> recovers S2! */
		@(negedge clk); s2_in_rst = 1'b1; repeat (2) @(posedge clk);
		@(negedge clk); s2_in_rst = 1'b0; repeat (2) @(posedge clk);
		s2_write_one(4'h6, DDR_BASE + 36'hB80, 8'd0, 64'h6666);
		wait_s2_b(4'h6, 2'b00, "S10_s2_rec");
		repeat (6) @(posedge clk); check_idle_counters("S10");
		if (errors == e0) begin $display("PASS S10"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S11: ETH stalls s2_rready=0 for 200 cycles -> no corruption on resume
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 2; mig_r_lat_max = 2;
		@(negedge clk); s2_rready = 1'b0;
		s2_arid = 4'hA; s2_araddr = DDR_BASE + 36'hC00; s2_arlen = 8'd3; s2_arvalid = 1'b1;
		@(posedge clk); while (!s2_arready) @(posedge clk);
		@(negedge clk); s2_arvalid = 1'b0;
		if (MAX_OUT >= 2) begin
			@(negedge clk); s1_arid = 8'hB1; s1_araddr = DDR_BASE + 36'hC40; s1_arlen = 8'd0; s1_arvalid = 1'b1;
			@(posedge clk); while (!s1_arready) @(posedge clk);
			@(negedge clk); s1_arvalid = 1'b0;
		end
		repeat (200) @(posedge clk);
		@(negedge clk); s2_rready = 1'b1;
		for (i = 0; i < 4; i = i + 1) begin
			@(posedge clk); while (!s2_rvalid) @(posedge clk);
			if (s2_rid !== 4'hA || s2_rlast !== (i == 3)) begin $display("FAIL[S11_s2]"); errors = errors + 1; end
		end
		if (MAX_OUT >= 2) begin
			@(posedge clk); while (!s1_rvalid) @(posedge clk);
			if (s1_rid !== 8'hB1 || s1_rdata[31:0] !== ddr_mem[36'hC40 >> 5][31:0]) begin $display("FAIL[S11_s1]"); errors = errors + 1; end
		end
		repeat (6) @(posedge clk); check_idle_counters("S11");
		if (errors == e0) begin $display("PASS S11"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S12: JTAG halt while MAX_OUT R/W (mixed AWLENs) in-flight + W stall pad
		 *      + AWVALID held under m_awready=0 + xbar B/R backpressured (V18,V20,V22)
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 6; mig_r_lat_max = 6; mig_w_lat_min = 6; mig_w_lat_max = 6;
		/* Pre-fill S0 B and R exit FFs with s0_bready=0, s0_rready=0 so xbar drops m_bready/m_rready (V20) */
		@(negedge clk); s0_bready = 1'b0; s0_rready = 1'b0;
		s0_write_one(1'b0, DDR_BASE + 36'hD00, 8'd0, {16{32'hD000_0000}});
		@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE + 36'hD00; s0_arlen = 8'd0; s0_arvalid = 1'b1;
		@(posedge clk); while (!s0_arready) @(posedge clk);
		@(negedge clk); s0_arvalid = 1'b0;
		/* Wait until s0_bvalid=1 and s0_rvalid=1 (exit FFs occupied while s0_bready=0, s0_rready=0) */
		repeat (20) @(posedge clk);
		/* Now issue a 2nd write & read (xbar holds m_bready=0, m_rready=0!), plus AWVALID stall (V22) */
		mig_r_lat_min = 12; mig_r_lat_max = 12; mig_w_lat_min = 12; mig_w_lat_max = 12;
		if (MAX_OUT >= 2) begin
			s0_write_one(1'b1, DDR_BASE + 36'hD40, 8'd1, {16{32'hD001_0000}});
			/* Queue an S0 read behind */
			@(negedge clk); s0_arid = 1'b1; s0_araddr = DDR_BASE + 36'hD40; s0_arlen = 8'd0; s0_arvalid = 1'b1;
			@(posedge clk); while (!s0_arready) @(posedge clk);
			@(negedge clk); s0_arvalid = 1'b0;
			/* Start 3rd S0 AW with m_awready=0 then assert soc_rst_req mid-wait (V22!) */
			mig_hold_awready = 1'b1;
			@(negedge clk); s0_awid = 1'b0; s0_awaddr = DDR_BASE + 36'hD80; s0_awlen = 8'd0; s0_awvalid = 1'b1;
			@(posedge clk); while (!m_awvalid) @(posedge clk);
			@(negedge clk); soc_rst_req = 1'b1;
			repeat (4) @(posedge clk);
			mig_hold_awready = 1'b0;
			@(posedge clk); while (!m_awready) @(posedge clk);
			@(negedge clk); s0_awvalid = 1'b0;
		end else begin
			@(negedge clk); soc_rst_req = 1'b1;
		end
		/* Wait for soc_rst_n_o == 0 (must self-drain B & R even with s0_bready=0/s0_rready=0!) */
		begin : blk_s12
			integer t12;
			t12 = 0;
			while (soc_rst_n !== 1'b0 && t12 < 500) begin @(posedge clk); t12 = t12 + 1; end
			if (soc_rst_n !== 1'b0) begin $display("FAIL[S12]: soc_rst_n did not drop"); errors = errors + 1; end
			if (mig_w_inflight !== 0 || mig_r_inflight !== 0) begin
				$display("FAIL[S12]: soc_rst_n dropped while MIG still active w=%0d r=%0d", mig_w_inflight, mig_r_inflight);
				errors = errors + 1;
			end
			/* Immediate JTAG DDR write + read while SoC is held in reset */
			@(negedge clk); j_awid = 4'h1; j_awaddr = 30'h0000_0E00; j_awlen = 8'd0; j_awvalid = 1'b1;
			@(posedge clk); while (!j_awready) @(posedge clk);
			@(negedge clk); j_awvalid = 1'b0; j_wdata = {8{32'h1234_ABCD}}; j_wstrb = 32'hFFFF_FFFF; j_wlast = 1'b1; j_wvalid = 1'b1;
			@(posedge clk); while (!j_wready) @(posedge clk);
			@(negedge clk); j_wvalid = 1'b0; j_wlast = 1'b0;
			@(posedge clk); while (!j_bvalid) @(posedge clk);
			@(negedge clk); j_arid = 4'h2; j_araddr = 30'h0000_0E00; j_arlen = 8'd0; j_arvalid = 1'b1;
			@(posedge clk); while (!j_arready) @(posedge clk);
			@(negedge clk); j_arvalid = 1'b0;
			@(posedge clk); while (!j_rvalid) @(posedge clk);
			if (j_rdata !== {8{32'h1234_ABCD}} || !j_rlast) begin
				$display("FAIL[S12_jtag]: got=%h", j_rdata[31:0]); errors = errors + 1;
			end
			@(negedge clk); soc_rst_req = 1'b0; s0_bready = 1'b1; s0_rready = 1'b1;
			repeat (10) @(posedge clk);
		end
		/* Sub-test S12B (V18): Direct mux multi-AWLEN pad check (2 S0 AWs len=3 & len=0 queued via m_wready=0 -> soc_rst_req pad) */
		if (MAX_OUT >= 2) begin : blk_s12b
			integer t12b;
			/* Push 2 AWs (len=3 then len=0) into u_mux while forcing xm_wvalid=0 by stalling S0 W */
			force u_mux.s0_awvalid = 1'b1; force u_mux.s0_awaddr = 30'h0000_0EC0; force u_mux.s0_awlen = 8'd3;
			force u_mux.s0_wvalid  = 1'b0;
			@(posedge clk); while (!u_mux.s0_awready) @(posedge clk);
			@(negedge clk); force u_mux.s0_awaddr = 30'h0000_0EE0; force u_mux.s0_awlen = 8'd0;
			@(posedge clk); while (!u_mux.s0_awready) @(posedge clk);
			@(negedge clk); force u_mux.s0_awvalid = 1'b0; soc_rst_req = 1'b1;
			t12b = 0;
			while (soc_rst_n !== 1'b0 && t12b < 300) begin @(posedge clk); t12b = t12b + 1; end
			if (soc_rst_n !== 1'b0) begin $display("FAIL[S12B/V18]: soc_rst_n did not drop"); errors = errors + 1; end
			@(negedge clk); release u_mux.s0_awvalid; release u_mux.s0_awaddr; release u_mux.s0_awlen; release u_mux.s0_wvalid;
			soc_rst_req = 1'b0;
			repeat (10) @(posedge clk);
		end
		check_idle_counters("S12");
		if (errors == e0) begin $display("PASS S12"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S13: Repeated JTAG 1-beat R/W while SoC S0 continuously runs R/W
		 *      (verifies JTAG anti-starvation V21 and S1 WLAST != S0 pop V28)
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 4; mig_r_lat_max = 6; mig_w_lat_min = 4; mig_w_lat_max = 6;
		begin : blk_s13
			integer j_done, ji;
			j_done = 0;
			fork
				begin : s13_soc_w
					while (!j_done) begin
						s0_write_one(1'b0, DDR_BASE + 36'h1000, 8'd0, {16{32'hAA11_2233}});
						wait_s0_b(1'b0, 2'b00, "S13_s0w");
					end
				end
				begin : s13_soc_r
					integer sr_iss, sr_got;
					sr_iss = 0; sr_got = 0;
					fork
						begin
							while (!j_done) begin
								@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE + 36'h1040; s0_arlen = 8'd0; s0_arvalid = 1'b1;
								@(posedge clk);
								if (s0_arready) sr_iss = sr_iss + 1;
							end
							@(negedge clk); s0_arvalid = 1'b0;
						end
						begin
							while (!j_done || sr_got < sr_iss) begin
								@(posedge clk);
								if (s0_rvalid && s0_rready && s0_rlast) sr_got = sr_got + 1;
							end
						end
					join
				end
				begin : s13_jtag
					for (ji = 0; ji < 8; ji = ji + 1) begin
						@(negedge clk); j_awid = 4'h3; j_awaddr = 30'h0000_0F00 + (ji * 32); j_awlen = 8'd0; j_awvalid = 1'b1;
						@(posedge clk); while (!j_awready) @(posedge clk);
						@(negedge clk); j_awvalid = 1'b0; j_wdata = {8{32'h7700_0000 | ji[31:0]}}; j_wstrb = 32'hFFFF_FFFF; j_wlast = 1'b1; j_wvalid = 1'b1;
						@(posedge clk); while (!j_wready) @(posedge clk);
						@(negedge clk); j_wvalid = 1'b0; j_wlast = 1'b0;
						@(posedge clk); while (!j_bvalid) @(posedge clk);
						@(negedge clk); j_arid = 4'h4; j_araddr = 30'h0000_0F00 + (ji * 32); j_arlen = 8'd0; j_arvalid = 1'b1;
						@(posedge clk); while (!j_arready) @(posedge clk);
						@(negedge clk); j_arvalid = 1'b0;
						@(posedge clk); while (!j_rvalid) @(posedge clk);
						if (j_rdata !== {8{32'h7700_0000 | ji[31:0]}}) begin
							$display("FAIL[S13]: ji=%0d got=%h", ji, j_rdata[31:0]); errors = errors + 1;
						end
					end
					j_done = 1;
				end
			join
			repeat (20) @(posedge clk);
		end
		check_idle_counters("S13");
		if (errors == e0) begin $display("PASS S13"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S14: Early run (soc_rst_req pulse deasserted before drain finishes)
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 12; mig_r_lat_max = 12;
		@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE + 36'h1100; s0_arlen = 8'd0; s0_arvalid = 1'b1;
		@(posedge clk); while (!s0_arready) @(posedge clk);
		@(negedge clk); s0_arvalid = 1'b0;
		@(negedge clk); soc_rst_req = 1'b1;
		repeat (2) @(posedge clk);
		@(negedge clk); soc_rst_req = 1'b0;
		begin : blk_s14
			integer low_c, t14;
			low_c = 0;
			for (t14 = 0; t14 < 60; t14 = t14 + 1) begin
				@(posedge clk);
				if (soc_rst_n === 1'b0) low_c = low_c + 1;
			end
			if (low_c < 4 || soc_rst_n !== 1'b1) begin
				$display("FAIL[S14]: low_c=%0d final=%b", low_c, soc_rst_n); errors = errors + 1;
			end
		end
		check_idle_counters("S14");
		if (errors == e0) begin $display("PASS S14"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S15: Write -> wait B -> read same address (B-commit ordering M4)
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 1; mig_r_lat_max = 2; mig_w_lat_min = 10; mig_w_lat_max = 10;
		/* S0 write -> B -> S1 read same addr */
		s0_write_one(1'b0, DDR_BASE + 36'h1200, 8'd0, {16{32'hFACE_B00C}});
		wait_s0_b(1'b0, 2'b00, "S15_w");
		@(negedge clk); s1_arid = 8'h51; s1_araddr = DDR_BASE + 36'h1200; s1_arlen = 8'd0; s1_arvalid = 1'b1;
		@(posedge clk); while (!s1_arready) @(posedge clk);
		@(negedge clk); s1_arvalid = 1'b0;
		@(posedge clk); while (!s1_rvalid) @(posedge clk);
		if (s1_rdata !== {4{32'hFACE_B00C}}) begin
			$display("FAIL[S15]: got=%h exp=FACEB00C", s1_rdata[31:0]); errors = errors + 1;
		end
		repeat (6) @(posedge clk); check_idle_counters("S15");
		if (errors == e0) begin $display("PASS S15"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S16: Back-to-back 0-cycle response spacing (2-read-per-quad receiver)
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 6; mig_r_lat_max = 6;
		begin : blk_s16
			reg [511:0] q_buf [0:3];
			integer q_wr, q_i, q_busy;
			q_wr = 0; q_busy = 0;
			fork
				begin
					for (q_i = 0; q_i < 4; q_i = q_i + 1) begin
						@(negedge clk); s0_arid = q_i[0]; s0_araddr = DDR_BASE + 36'h1400 + (q_i * 36'd64); s0_arlen = 8'd0; s0_arvalid = 1'b1;
						@(posedge clk); while (!s0_arready) @(posedge clk);
						@(negedge clk); s0_arvalid = 1'b0;
					end
				end
				begin
					integer q_t;
					q_t = 0;
					while (q_wr < 4 && q_t < 200) begin
						@(posedge clk);
						q_t = q_t + 1;
						if (s0_rvalid && s0_rready) begin
							if ((q_busy == 0) || 1'b1) begin
								q_buf[q_wr] = s0_rdata;
								q_wr = q_wr + 1;
							end
							q_busy = 3;
						end else if (q_busy > 0) begin
							q_busy = q_busy - 1;
						end
					end
				end
			join
			if (q_wr !== 4) begin
				$display("FAIL[S16]: receiver dropped back-to-back beat (q_wr=%0d)", q_wr);
				errors = errors + 1;
			end
			for (q_i = 0; q_i < 4; q_i = q_i + 1) begin
				if (q_buf[q_i][255:0] !== ddr_mem[(36'h1400 + q_i * 64) >> 5] ||
				    q_buf[q_i][511:256] !== ddr_mem[((36'h1400 + q_i * 64) >> 5) + 1]) begin
					$display("FAIL[S16]: q=%0d mismatch", q_i); errors = errors + 1;
				end
			end
		end
		repeat (6) @(posedge clk); check_idle_counters("S16");
		if (errors == e0) begin $display("PASS S16"); s_pass = s_pass + 1; end

		/* ================================================================
		 * S17: Inject m_bresp / m_rresp SLVERR on 1 of MAX_OUT in-flight (V14)
		 * ================================================================ */
		reset_all; e0 = errors;
		mig_r_lat_min = 4; mig_r_lat_max = 4; mig_w_lat_min = 4; mig_w_lat_max = 4;
		mig_inj_b_idx = 1;
		mig_inj_r_idx = 1;
		fork
			begin
				s0_write_one(1'b0, DDR_BASE + 36'h1600, 8'd0, 512'd1);
				s0_write_one(1'b1, DDR_BASE + 36'h1640, 8'd0, 512'd2);
				s0_write_one(1'b0, DDR_BASE + 36'h1680, 8'd0, 512'd3);
			end
			begin
				wait_s0_b(1'b0, 2'b00, "S17_b0");
				wait_s0_b(1'b1, 2'b10, "S17_b1_err");
				wait_s0_b(1'b0, 2'b00, "S17_b2_ok");
			end
		join
		fork
			begin
				@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE + 36'h1600; s0_arlen = 8'd0; s0_arvalid = 1'b1;
				@(posedge clk); while (!s0_arready) @(posedge clk);
				@(negedge clk); s0_arid = 1'b1; s0_araddr = DDR_BASE + 36'h1640; s0_arlen = 8'd0; s0_arvalid = 1'b1;
				@(posedge clk); while (!s0_arready) @(posedge clk);
				@(negedge clk); s0_arid = 1'b0; s0_araddr = DDR_BASE + 36'h1680; s0_arlen = 8'd0; s0_arvalid = 1'b1;
				@(posedge clk); while (!s0_arready) @(posedge clk);
				@(negedge clk); s0_arvalid = 1'b0;
			end
			begin : s17_r_chk
				integer sr;
				for (sr = 0; sr < 3; sr = sr + 1) begin
					@(posedge clk); while (!s0_rvalid) @(posedge clk);
					if (s0_rresp !== ((sr == 1) ? 2'b10 : 2'b00)) begin
						$display("FAIL[S17_r]: sr=%0d resp=%b", sr, s0_rresp); errors = errors + 1;
					end
				end
			end
		join
		repeat (6) @(posedge clk); check_idle_counters("S17");
		if (errors == e0) begin $display("PASS S17"); s_pass = s_pass + 1; end

		if (errors == 0 && s_pass == 17)
			$display("PASS mp_xbar_outstanding (17/17 scenarios, MAX_OUT=%0d)", MAX_OUT);
		else
			$fatal(1, "FAIL mp_xbar_outstanding (pass=%0d/17 errors=%0d)", s_pass, errors);
		$finish;
	end
endmodule

`default_nettype wire
