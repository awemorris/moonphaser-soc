/*
 * Moonphaser SoC — Lightweight PCIe Gen3 x4 Root Port
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * mp_pcie_rp_state: what the SoC can tell of the root port while there is no
 * link.  The hard block holds user_reset for as long as the link is not up,
 * and with it the root port's own registers, so neither says whether the
 * reference clock runs or which training states it reached.  This block does not
 * depend on user_reset.
 *
 *   running_o:  user_clk, which is made from the reference clock, runs.  It
 *               falls within 0.7 ms of the clock's end.
 *   training_o: the highest cfg_ltssm_state since the last reset (PERST# or
 *               software).  0 and 1 look for a receiver; every later state
 *               has found one.
 *
 * user_clk divides itself to a slow square wave.  The training state is
 * stored on the wave's falling edge and read in clk after its rising edge,
 * half a period (131 us at 250 MHz) later, so its bits are stable when read.
 */

`timescale 1ns / 1ps
`default_nettype none

module mp_pcie_rp_state #(
	parameter integer DIV_W  = 16,	/* the wave's period is 2^DIV_W cycles of user_clk */
	parameter integer WAIT_W = 16	/* no edge for 2^WAIT_W cycles of clk: the clock stands */
) (
	input  wire       user_clk,
	input  wire       rst_async_ni,	/* PERST# and the software reset, without user_reset */
	input  wire [5:0] cfg_ltssm_state_i,

	input  wire       clk,
	input  wire       rst_n,
	output reg        running_o,
	output reg  [5:0] training_o
);

	(* ASYNC_REG = "TRUE" *) reg [1:0] user_rst_r;
	always @(posedge user_clk or negedge rst_async_ni) begin
		if (!rst_async_ni)
			user_rst_r <= 2'b00;
		else
			user_rst_r <= {user_rst_r[0], 1'b1};
	end

	reg [DIV_W-1:0] div_r;
	reg [5:0]       furthest_r;
	reg [5:0]       stored_r;
	always @(posedge user_clk or negedge user_rst_r[1]) begin
		if (!user_rst_r[1]) begin
			div_r      <= {DIV_W{1'b0}};
			furthest_r <= 6'd0;
			stored_r   <= 6'd0;
		end else begin
			div_r <= div_r + 1'b1;
			if (cfg_ltssm_state_i > furthest_r)
				furthest_r <= cfg_ltssm_state_i;
			if (div_r == {DIV_W{1'b0}})
				stored_r <= furthest_r;
		end
	end

	wire wave_s;
	am_sync sync_wave (.clk(clk), .rst_n(rst_n), .d(div_r[DIV_W-1]), .q(wave_s));

	reg              wave_q;
	reg [WAIT_W-1:0] still_r;
	always @(posedge clk or negedge rst_n) begin
		if (!rst_n) begin
			wave_q     <= 1'b0;
			still_r    <= {WAIT_W{1'b0}};
			running_o  <= 1'b0;
			training_o <= 6'd0;
		end else begin
			wave_q <= wave_s;
			if (wave_s != wave_q) begin
				still_r   <= {WAIT_W{1'b0}};
				running_o <= 1'b1;
				if (wave_s)
					training_o <= stored_r;
			end else if (&still_r) begin
				running_o  <= 1'b0;
				training_o <= 6'd0;
			end else begin
				still_r <= still_r + 1'b1;
			end
		end
	end
endmodule

`default_nettype wire
