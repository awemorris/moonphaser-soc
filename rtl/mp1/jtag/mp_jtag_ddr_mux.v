/*
 * Moonphaser SoC v1 — 2:1 256-bit AXI4 DDR4 Mux + Clean SoC Reset Gate
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * mp_jtag_ddr_mux:
 *   Transaction-boundary 2:1 256-bit AXI4 multiplexer between the SoC memory
 *   crossbar (S0) and the JTAG debug master (S1), driving DDR4 MIG (M).
 *   Supports up to MAX_OUT outstanding S0 read and write transactions.
 *   When soc_rst_req_i is asserted:
 *     1. Stops granting new S0 transactions immediately while holding any
 *        already-asserted AWVALID/ARVALID until handshake.
 *     2. Drains all in-flight S0 write/read bursts (padding stalled S0 writes
 *        per w_len_fifo with wstrb=0 after 64 idle cycles) and discards S0
 *        responses internally.
 *     3. Asserts soc_rst_n_o = 0 once all S0 counters and pending handshakes
 *        reach zero.
 */

`timescale 1ns / 1ps
`default_nettype none

module mp_jtag_ddr_mux #(
	parameter integer MAX_OUT = 4
) (
	input  wire         clk,
	input  wire         rst_n,

	/* Active-high reset request for SoC CPU+CDC+XBAR domain (from cpu_hold_rst) */
	input  wire         soc_rst_req_i,
	output reg          soc_rst_n_o,

	/* S0: SoC Memory Crossbar (u_xbar.m_ddr_*) */
	input  wire [3:0]   s0_awid,
	input  wire [29:0]  s0_awaddr,
	input  wire [7:0]   s0_awlen,
	input  wire [2:0]   s0_awsize,
	input  wire [1:0]   s0_awburst,
	input  wire [3:0]   s0_awcache,
	input  wire [2:0]   s0_awprot,
	input  wire         s0_awvalid,
	output wire         s0_awready,
	input  wire [255:0] s0_wdata,
	input  wire [31:0]  s0_wstrb,
	input  wire         s0_wlast,
	input  wire         s0_wvalid,
	output wire         s0_wready,
	output wire [3:0]   s0_bid,
	output wire [1:0]   s0_bresp,
	output wire         s0_bvalid,
	input  wire         s0_bready,
	input  wire [3:0]   s0_arid,
	input  wire [29:0]  s0_araddr,
	input  wire [7:0]   s0_arlen,
	input  wire [2:0]   s0_arsize,
	input  wire [1:0]   s0_arburst,
	input  wire [3:0]   s0_arcache,
	input  wire [2:0]   s0_arprot,
	input  wire         s0_arvalid,
	output wire         s0_arready,
	output wire [3:0]   s0_rid,
	output wire [255:0] s0_rdata,
	output wire [1:0]   s0_rresp,
	output wire         s0_rlast,
	output wire         s0_rvalid,
	input  wire         s0_rready,

	/* S1: JTAG Debug Master (u_jtag_dbg.m_ddr_*) */
	input  wire [3:0]   s1_awid,
	input  wire [29:0]  s1_awaddr,
	input  wire [7:0]   s1_awlen,
	input  wire [2:0]   s1_awsize,
	input  wire [1:0]   s1_awburst,
	input  wire [3:0]   s1_awcache,
	input  wire [2:0]   s1_awprot,
	input  wire         s1_awvalid,
	output wire         s1_awready,
	input  wire [255:0] s1_wdata,
	input  wire [31:0]  s1_wstrb,
	input  wire         s1_wlast,
	input  wire         s1_wvalid,
	output wire         s1_wready,
	output wire [3:0]   s1_bid,
	output wire [1:0]   s1_bresp,
	output wire         s1_bvalid,
	input  wire         s1_bready,
	input  wire [3:0]   s1_arid,
	input  wire [29:0]  s1_araddr,
	input  wire [7:0]   s1_arlen,
	input  wire [2:0]   s1_arsize,
	input  wire [1:0]   s1_arburst,
	input  wire [3:0]   s1_arcache,
	input  wire [2:0]   s1_arprot,
	input  wire         s1_arvalid,
	output wire         s1_arready,
	output wire [3:0]   s1_rid,
	output wire [255:0] s1_rdata,
	output wire [1:0]   s1_rresp,
	output wire         s1_rlast,
	output wire         s1_rvalid,
	input  wire         s1_rready,

	/* M: DDR4 MIG (u_mig.s_*) */
	output wire [3:0]   m_awid,
	output wire [29:0]  m_awaddr,
	output wire [7:0]   m_awlen,
	output wire [2:0]   m_awsize,
	output wire [1:0]   m_awburst,
	output wire [3:0]   m_awcache,
	output wire [2:0]   m_awprot,
	output wire         m_awvalid,
	input  wire         m_awready,
	output wire [255:0] m_wdata,
	output wire [31:0]  m_wstrb,
	output wire         m_wlast,
	output wire         m_wvalid,
	input  wire         m_wready,
	input  wire [3:0]   m_bid,
	input  wire [1:0]   m_bresp,
	input  wire         m_bvalid,
	output wire         m_bready,
	output wire [3:0]   m_arid,
	output wire [29:0]  m_araddr,
	output wire [7:0]   m_arlen,
	output wire [2:0]   m_arsize,
	output wire [1:0]   m_arburst,
	output wire [3:0]   m_arcache,
	output wire [2:0]   m_arprot,
	output wire         m_arvalid,
	input  wire         m_arready,
	input  wire [3:0]   m_rid,
	input  wire [255:0] m_rdata,
	input  wire [1:0]   m_rresp,
	input  wire         m_rlast,
	input  wire         m_rvalid,
	output wire         m_rready
);
	localparam integer CNT_W = $clog2(MAX_OUT + 1);
	localparam integer PTR_W = (MAX_OUT <= 1) ? 1 : $clog2(MAX_OUT);
	localparam [CNT_W-1:0] MAX_OUT_U = MAX_OUT[CNT_W-1:0];
	localparam [CNT_W-1:0] CNT_ZERO  = {CNT_W{1'b0}};
	localparam [CNT_W-1:0] CNT_ONE   = {{(CNT_W-1){1'b0}}, 1'b1};

	/* Latch halt request until soc_rst_n_o has asserted 0 for >= 4 cycles */
	reg       soc_rst_latched;
	reg [1:0] rst_min_cnt;
	wire      rst_pend = soc_rst_req_i || soc_rst_latched;

	/* Gate new S0 grants whenever reset is requested, latched, or active */
	wire s0_en = !rst_pend && soc_rst_n_o;

	/* --------------------------------------------------------------------
	 * Write Channel (S0 up to MAX_OUT outstanding; S1 exclusive 1-deep)
	 * -------------------------------------------------------------------- */
	reg                 w_jtag_active;
	reg                 s1_w_done;
	reg                 s0_aw_hold;
	reg                 s1_aw_hold;
	reg [CNT_W-1:0]     s0_wlast_cnt;
	reg [CNT_W-1:0]     s0_b_cnt;
	reg [7:0]           w_len_fifo [0:MAX_OUT-1];
	reg [PTR_W-1:0]     w_len_wptr;
	reg [PTR_W-1:0]     w_len_rptr;
	reg [6:0]           w_stall_cnt;
	reg                 w_pad_mode;

	wire s0_aw_can_new = s0_en && !s1_awvalid && !w_jtag_active && !s1_aw_hold &&
	                     (s0_b_cnt < MAX_OUT_U);
	wire s0_aw_drive   = s0_aw_hold || (s0_aw_can_new && s0_awvalid);
	wire s1_aw_can_new = !w_jtag_active && !s0_aw_hold && (s0_b_cnt == CNT_ZERO);
	wire s1_aw_drive   = s1_aw_hold || (s1_aw_can_new && s1_awvalid);

	wire s0_aw_hs    = s0_aw_drive && m_awready;
	wire s1_aw_hs    = s1_aw_drive && m_awready;
	wire s0_w_en     = !w_jtag_active && (s0_wlast_cnt != CNT_ZERO);
	wire s0_w_hs     = s0_w_en && m_wvalid && m_wready;
	wire s0_wlast_hs = s0_w_hs && m_wlast;
	wire s1_wlast_hs = w_jtag_active && !s1_w_done && s1_wvalid && m_wready && s1_wlast;
	wire s0_b_hs     = !w_jtag_active && (s0_b_cnt != CNT_ZERO) && m_bvalid && m_bready;
	wire s1_b_hs     =  w_jtag_active && m_bvalid && s1_bready;

	wire [PTR_W-1:0] w_len_wptr_next = (MAX_OUT <= 1) ? {PTR_W{1'b0}} :
		((w_len_wptr == MAX_OUT[PTR_W-1:0] - {{(PTR_W-1){1'b0}}, 1'b1}) ? {PTR_W{1'b0}} :
		 (w_len_wptr + {{(PTR_W-1){1'b0}}, 1'b1}));
	wire [PTR_W-1:0] w_len_rptr_next = (MAX_OUT <= 1) ? {PTR_W{1'b0}} :
		((w_len_rptr == MAX_OUT[PTR_W-1:0] - {{(PTR_W-1){1'b0}}, 1'b1}) ? {PTR_W{1'b0}} :
		 (w_len_rptr + {{(PTR_W-1){1'b0}}, 1'b1}));

	wire [7:0] w_head_rem = w_len_fifo[w_len_rptr];

	integer wi;
	always @(posedge clk or negedge rst_n) begin
		if (!rst_n) begin
			w_jtag_active <= 1'b0;
			s1_w_done     <= 1'b0;
			s0_aw_hold    <= 1'b0;
			s1_aw_hold    <= 1'b0;
			s0_wlast_cnt  <= CNT_ZERO;
			s0_b_cnt      <= CNT_ZERO;
			w_len_wptr    <= {PTR_W{1'b0}};
			w_len_rptr    <= {PTR_W{1'b0}};
			w_stall_cnt   <= 7'd0;
			w_pad_mode    <= 1'b0;
			for (wi = 0; wi < MAX_OUT; wi = wi + 1)
				w_len_fifo[wi] <= 8'd0;
		end else begin
			/* AW handshake hold latches (keep VALID stable until READY) */
			s0_aw_hold <= s0_aw_drive && !m_awready;
			s1_aw_hold <= s1_aw_drive && !m_awready;

			/* S1 (JTAG) active tracking */
			if (s1_aw_hs) begin
				w_jtag_active <= 1'b1;
				s1_w_done     <= 1'b0;
			end else if (s1_b_hs) begin
				w_jtag_active <= 1'b0;
				s1_w_done     <= 1'b0;
			end else if (s1_wlast_hs) begin
				s1_w_done     <= 1'b1;
			end

			/* S0 w_len_fifo push/pop and beat decrement */
			if (s0_aw_hs) begin
				w_len_fifo[w_len_wptr] <= s0_awlen;
				w_len_wptr             <= w_len_wptr_next;
			end
			if (s0_wlast_hs) begin
				w_len_rptr <= w_len_rptr_next;
			end else if (s0_w_hs) begin
				if (w_head_rem != 8'd0)
					w_len_fifo[w_len_rptr] <= w_head_rem - 8'd1;
			end

			/* S0 in-flight write counters (S0 transactions only) */
			case ({s0_aw_hs, s0_wlast_hs})
				2'b10:   s0_wlast_cnt <= s0_wlast_cnt + CNT_ONE;
				2'b01:   s0_wlast_cnt <= s0_wlast_cnt - CNT_ONE;
				default: ;
			endcase
			case ({s0_aw_hs, s0_b_hs})
				2'b10:   s0_b_cnt <= s0_b_cnt + CNT_ONE;
				2'b01:   s0_b_cnt <= s0_b_cnt - CNT_ONE;
				default: ;
			endcase

			/* S0 W stall timer & pad mode during reset drain */
			if (!s0_w_en) begin
				w_stall_cnt <= 7'd0;
				if (s0_b_cnt == CNT_ZERO)
					w_pad_mode <= 1'b0;
			end else if (s0_w_hs) begin
				w_stall_cnt <= 7'd0;
			end else if (!s0_wvalid && rst_pend && !w_pad_mode) begin
				if (w_stall_cnt == 7'd64)
					w_pad_mode <= 1'b1;
				else
					w_stall_cnt <= w_stall_cnt + 7'd1;
			end else if (s0_wvalid) begin
				w_stall_cnt <= 7'd0;
			end
		end
	end

	assign m_awid     = s1_aw_drive ? s1_awid    : s0_awid;
	assign m_awaddr   = s1_aw_drive ? s1_awaddr  : s0_awaddr;
	assign m_awlen    = s1_aw_drive ? s1_awlen   : s0_awlen;
	assign m_awsize   = s1_aw_drive ? s1_awsize  : s0_awsize;
	assign m_awburst  = s1_aw_drive ? s1_awburst : s0_awburst;
	assign m_awcache  = s1_aw_drive ? s1_awcache : s0_awcache;
	assign m_awprot   = s1_aw_drive ? s1_awprot  : s0_awprot;
	assign m_awvalid  = s1_aw_drive || s0_aw_drive;
	assign s0_awready = s0_aw_drive && m_awready;
	assign s1_awready = s1_aw_drive && m_awready;

	assign m_wdata    = w_jtag_active ? s1_wdata  : (w_pad_mode ? 256'd0 : s0_wdata);
	assign m_wstrb    = w_jtag_active ? s1_wstrb  : (w_pad_mode ? 32'd0  : s0_wstrb);
	assign m_wlast    = w_jtag_active ? s1_wlast  : (w_pad_mode ? (w_head_rem == 8'd0) : s0_wlast);
	assign m_wvalid   = w_jtag_active ? (!s1_w_done && s1_wvalid) :
	                    (s0_w_en && (w_pad_mode || s0_wvalid));
	assign s0_wready  = s0_w_en && !w_pad_mode && m_wready;
	assign s1_wready  = w_jtag_active && !s1_w_done && m_wready;

	assign s0_bid     = m_bid;
	assign s0_bresp   = m_bresp;
	assign s0_bvalid  = !w_jtag_active && (s0_b_cnt != CNT_ZERO) && !rst_pend && !w_pad_mode && m_bvalid;
	assign s1_bid     = m_bid;
	assign s1_bresp   = m_bresp;
	assign s1_bvalid  =  w_jtag_active && m_bvalid;
	assign m_bready   =  w_jtag_active ? s1_bready :
	                     ((s0_b_cnt != CNT_ZERO) && (rst_pend || w_pad_mode || s0_bready));

	/* --------------------------------------------------------------------
	 * Read Channel (S0 up to MAX_OUT outstanding; S1 exclusive 1-deep)
	 * -------------------------------------------------------------------- */
	reg             r_jtag_active;
	reg             s0_ar_hold;
	reg             s1_ar_hold;
	reg [CNT_W-1:0] s0_r_cnt;

	wire s0_ar_can_new = s0_en && !s1_arvalid && !r_jtag_active && !s1_ar_hold &&
	                     (s0_r_cnt < MAX_OUT_U);
	wire s0_ar_drive   = s0_ar_hold || (s0_ar_can_new && s0_arvalid);
	wire s1_ar_can_new = !r_jtag_active && !s0_ar_hold && (s0_r_cnt == CNT_ZERO);
	wire s1_ar_drive   = s1_ar_hold || (s1_ar_can_new && s1_arvalid);

	wire s0_ar_hs    = s0_ar_drive && m_arready;
	wire s1_ar_hs    = s1_ar_drive && m_arready;
	wire s0_rlast_hs = !r_jtag_active && (s0_r_cnt != CNT_ZERO) && m_rvalid && m_rready && m_rlast;
	wire s1_rlast_hs =  r_jtag_active && m_rvalid && s1_rready && m_rlast;

	always @(posedge clk or negedge rst_n) begin
		if (!rst_n) begin
			r_jtag_active <= 1'b0;
			s0_ar_hold    <= 1'b0;
			s1_ar_hold    <= 1'b0;
			s0_r_cnt      <= CNT_ZERO;
		end else begin
			s0_ar_hold <= s0_ar_drive && !m_arready;
			s1_ar_hold <= s1_ar_drive && !m_arready;

			if (s1_ar_hs)
				r_jtag_active <= 1'b1;
			else if (s1_rlast_hs)
				r_jtag_active <= 1'b0;

			case ({s0_ar_hs, s0_rlast_hs})
				2'b10:   s0_r_cnt <= s0_r_cnt + CNT_ONE;
				2'b01:   s0_r_cnt <= s0_r_cnt - CNT_ONE;
				default: ;
			endcase
		end
	end

	assign m_arid     = s1_ar_drive ? s1_arid    : s0_arid;
	assign m_araddr   = s1_ar_drive ? s1_araddr  : s0_araddr;
	assign m_arlen    = s1_ar_drive ? s1_arlen   : s0_arlen;
	assign m_arsize   = s1_ar_drive ? s1_arsize  : s0_arsize;
	assign m_arburst  = s1_ar_drive ? s1_arburst : s0_arburst;
	assign m_arcache  = s1_ar_drive ? s1_arcache : s0_arcache;
	assign m_arprot   = s1_ar_drive ? s1_arprot  : s0_arprot;
	assign m_arvalid  = s1_ar_drive || s0_ar_drive;
	assign s0_arready = s0_ar_drive && m_arready;
	assign s1_arready = s1_ar_drive && m_arready;

	assign s0_rid     = m_rid;
	assign s0_rdata   = m_rdata;
	assign s0_rresp   = m_rresp;
	assign s0_rlast   = m_rlast;
	assign s0_rvalid  = !r_jtag_active && (s0_r_cnt != CNT_ZERO) && !rst_pend && m_rvalid;
	assign s1_rid     = m_rid;
	assign s1_rdata   = m_rdata;
	assign s1_rresp   = m_rresp;
	assign s1_rlast   = m_rlast;
	assign s1_rvalid  =  r_jtag_active && m_rvalid;
	assign m_rready   =  r_jtag_active ? s1_rready :
	                     ((s0_r_cnt != CNT_ZERO) && (rst_pend || s0_rready));

	/* --------------------------------------------------------------------
	 * Clean SoC Reset Output (asserts soc_rst_n_o == 0 for >= 4 cycles once
	 * all S0 counters and pending handshakes reach zero)
	 * -------------------------------------------------------------------- */
	wire s0_any_active = (s0_wlast_cnt != CNT_ZERO) || (s0_b_cnt != CNT_ZERO) ||
	                     (s0_r_cnt != CNT_ZERO) || s0_aw_hold || s0_ar_hold;

	always @(posedge clk or negedge rst_n) begin
		if (!rst_n) begin
			soc_rst_n_o     <= 1'b0;
			soc_rst_latched <= 1'b0;
			rst_min_cnt     <= 2'd3;
		end else begin
			if (soc_rst_n_o) begin
				if (soc_rst_req_i)
					soc_rst_latched <= 1'b1;
				if (rst_pend && !s0_any_active) begin
					soc_rst_n_o     <= 1'b0;
					soc_rst_latched <= 1'b0;
					rst_min_cnt     <= 2'd3;
				end
			end else begin
				if (rst_min_cnt != 2'd0) begin
					rst_min_cnt <= rst_min_cnt - 2'd1;
				end else if (!soc_rst_req_i && !soc_rst_latched) begin
					soc_rst_n_o <= 1'b1;
				end
			end
		end
	end
endmodule

`default_nettype wire
