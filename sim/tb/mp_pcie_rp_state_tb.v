/*
 * Moonphaser SoC v1
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 * sim-sources: rtl/mp1/pcierp/mp_pcie_rp_state.v $LIB_RTL_DIR/bus/am_sync.v
 */

/* The reference clock and the furthest training state, told without a link. */

`timescale 1ns / 1ps

module mp_pcie_rp_state_tb;
	reg clk = 0, user_clk = 0, clock_on = 0;
	always #5 clk = ~clk;
	always #2 user_clk = clock_on ? ~user_clk : user_clk;
	reg rst_n = 0, perst_n = 0;
	reg [5:0] ltssm = 6'd0;
	wire running;
	wire [5:0] training;
	integer bad = 0;

	mp_pcie_rp_state #(.DIV_W(8), .WAIT_W(8)) dut (
		.user_clk(user_clk), .rst_async_ni(perst_n), .cfg_ltssm_state_i(ltssm),
		.clk(clk), .rst_n(rst_n), .running_o(running), .training_o(training)
	);

	task expect_state(input want_running, input [5:0] want_training, input [255:0] what);
		if (running !== want_running || training !== want_training) begin
			$display("FAIL %0s: running %b training %h", what, running, training);
			bad = bad + 1;
		end
	endtask

	initial begin
		#100 rst_n = 1;
		#6000 expect_state(1'b0, 6'h00, "no clock");
		perst_n = 1;
		#6000 expect_state(1'b0, 6'h00, "released, no clock");
		clock_on = 1;
		repeat (20) begin #500 ltssm = ltssm ^ 6'h01; end
		expect_state(1'b1, ltssm | 6'h01, "clock, no card");
		ltssm = 6'h02; #40 ltssm = 6'h04; #40 ltssm = 6'h00;
		#4000 expect_state(1'b1, 6'h04, "training stopped at 04");
		clock_on = 0;
		#6000 expect_state(1'b0, 6'h00, "clock stopped");
		clock_on = 1;
		#4000 expect_state(1'b1, 6'h04, "clock back");
		perst_n = 0;
		#6000 expect_state(1'b0, 6'h00, "PERST# low");
		perst_n = 1;
		#4000 expect_state(1'b1, 6'h00, "released again");
		if (bad == 0) $display("PASS mp_pcie_rp_state");
		$finish;
	end
endmodule
