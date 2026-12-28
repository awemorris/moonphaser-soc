#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Runs the SoC's testbenches, sim/tb/mp_NAME_tb.v and sukuna_NAME_tb.v.  A testbench prints "PASS
# NAME" at its end and "FAIL ..." on any mismatch; the run passes when PASS is
# printed and FAIL is not.
#   sim/run.sh [NAME[:+PLUSARG...]...]   (no NAME: every testbench)
# A testbench names what it needs besides itself in a comment line
# " * sim-sources: FILE..." (paths from the repository root; $LIB_RTL_DIR is
# the GPU's library directory) and runs under iverilog.  mp_noeth_top,
# mp_noeth_err_top and mp_sdio_soc take the whole board top and run under
# Verilator.  mp_disp_only_top is not run here: it needs a program and a GPU
# configuration of its own (make -C boards/soc-mp1-xcku5p test-disp-only).
# SEED=n is passed to an iverilog testbench as +seed=n.  SIM_TIMEOUT bounds
# each run in seconds (default 1500).  Output goes to build/sim/.
set -u
trap 'sync' EXIT
root=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$root" || exit 1
out=$root/build/sim
mkdir -p "$out"
command -v iverilog >/dev/null || { echo "sim: no iverilog" >&2; exit 1; }

GPU_RTL_DIR=${GPU_RTL_DIR:-external/lumiere-gpu/rtl/gpu/atg3-ultrascale+}
LIB_RTL_DIR=${LIB_RTL_DIR:-$GPU_RTL_DIR/lib}
GPU_INC_DIR=${GPU_INC_DIR:-external/lumiere-gpu/include}
mpu_dir=external/sukuna-risc/rtl/mpu-ultrascale+
mpu_top=external/sukuna-risc/rtl/sukuna_top.v
board=boards/soc-mp1-xcku5p

if [ $# -eq 0 ]; then
	set -- $(ls sim/tb/mp_*_tb.v sim/tb/sukuna_*_tb.v | sed 's|.*/||; s|_tb\.v$||' | grep -vx mp_disp_only_top)
fi

have_config=0
fail=0
for ent in "$@"; do
	name=${ent%%:*}
	args=
	defines=
	log=$out/$name.log
	tag=
	if [ "$name" != "$ent" ]; then
		for a in $(echo "${ent#*:}" | tr ':' ' '); do
			case "$a" in
				-D*)
					defines="$defines $a"
					tag="${tag:+$tag.}$(echo "${a#-D}" | tr '[:upper:]' '[:lower:]')"
					;;
				*)
					args="${args:+$args }$a"
					tag="${tag:+$tag.}$(echo "${a#+}" | tr '[:upper:]' '[:lower:]')"
					;;
			esac
		done
		log=$out/$name.${tag:-quick}.log
	fi
	tb=sim/tb/${name}_tb.v
	[ -f "$tb" ] || { echo "sim: no $tb" >&2; fail=1; continue; }
	t0=$(date +%s)
	case "$name" in
		mp_noeth_top|mp_noeth_err_top|mp_sdio_soc)
			command -v verilator >/dev/null || { echo "sim: no verilator for $name" >&2; fail=1; continue; }
			# The board top reads the GPU's configuration header.
			if [ "$have_config" -eq 0 ]; then
				make -C "$root" gpu-config >"$out/gpu-config.log" 2>&1 || {
					cat "$out/gpu-config.log" >&2
					echo "FAIL $name (gpu-config)"
					fail=1
					continue
				}
				have_config=1
			fi
			vobj="$out/obj_${name}${tag:+_$tag}"
			srcs="$board/lib/moonphaser_clk.v $board/lib/moonphaser_mig.v $board/lib/moonphaser_jtag_dbg.v $board/moonphaser_xcku5p_top.v \
				rtl/mp1/sdio/mp_sdio_crc.v rtl/mp1/sdio/mp_sdio.v \
				rtl/mp1/uart/mp_uart16550.v rtl/mp1/sysregs/mp_sysregs.v rtl/mp1/sysregs/mp_ddr_err_rec.v rtl/mp1/sysregs/mp_fan_pwm_out.v \
				rtl/mp1/bootrom/mp_bootrom.v rtl/mp1/bootrom/mp_ocm.v rtl/mp1/axi/mp_soc_xbar.v \
				rtl/mp1/jtag/mp_jtag_debug.v rtl/mp1/jtag/mp_jtag_ddr_mux.v \
				$mpu_top \
				$(find "$mpu_dir" "$LIB_RTL_DIR" -mindepth 1 -type d -name lib -prune -o -type f -name '*.v' -print | sort)"
			if ! verilator --binary --timing -j 1 -O2 -Mdir "$vobj" \
				-DSYNTH_KINTEX_ULTRASCALE -DMP1_NO_PCIERP_PORTS -fno-dedup $defines $args \
				-Wno-DECLFILENAME -Wno-PINCONNECTEMPTY -Wno-PINMISSING -Wno-UNUSED \
				-Wno-UNDRIVEN -Wno-VARHIDDEN -Wno-WIDTHEXPAND -Wno-WIDTHTRUNC -Wno-SYNCASYNCNET \
				-Wno-UNOPTFLAT -Wno-TIMESCALEMOD -Wno-BLKSEQ -Wno-INITIALDLY -Wno-CASEINCOMPLETE \
				-I"$GPU_INC_DIR" -I"$mpu_dir/include" \
				--top-module "${name}_tb" "$tb" $srcs >"$out/$name${tag:+.$tag}.build" 2>&1; then
				sync
				cat "$out/$name${tag:+.$tag}.build" >&2
				echo "FAIL $name${tag:+ ($tag)} (verilator build)"
				fail=1
				continue
			fi
			rc=0
			timeout "${SIM_TIMEOUT:-1500}" "$vobj/V${name}_tb" >"$log" 2>&1 || rc=$?
			;;
		*)
			extra=$(sed -n 's/^ \* sim-sources: //p' "$tb" | sed "s|\$LIB_RTL_DIR|$LIB_RTL_DIR|g")
			vvp_bin="$out/$name${tag:+.$tag}.vvp"
			wflags=
			case "$name" in
				sukuna_*) wflags=-Wno-sensitivity-entire-array ;;
			esac
			if ! iverilog -g2005 -Wall -Wno-timescale $wflags -I"$GPU_RTL_DIR/rop" -I"$GPU_INC_DIR" -Isim/tb -I"$mpu_dir/include" \
				$defines -s "${name}_tb" -o "$vvp_bin" "$tb" $extra 2>"$out/$name.build"; then
				sync
				cat "$out/$name.build" >&2
				echo "FAIL $name (build)"
				fail=1
				continue
			fi
			sync
			if [ -s "$out/$name.build" ]; then
				cat "$out/$name.build" >&2
				echo "FAIL $name (iverilog warnings)"
				fail=1
				continue
			fi
			# $args is split on purpose: one word per plusarg.
			rc=0
			timeout "${SIM_TIMEOUT:-1500}" vvp -n "$vvp_bin" +seed="${SEED:-1}" $args >"$log" 2>&1 || rc=$?
			;;
	esac
	sync
	t=$(($(date +%s) - t0))
	if [ "$rc" -eq 0 ] && grep -Eq "^PASS ${name}(_tb)?($|[: ])" "$log" && ! grep -q 'FAIL\|ERROR' "$log"; then
		echo "PASS $name${tag:+ ($tag)} (${t} s)"
	else
		grep 'FAIL\|ERROR\|FATAL' "$log" | head -20
		if [ "$rc" -eq 124 ]; then
			echo "FAIL $name${tag:+ ($tag)} (TIMEOUT, rc=$rc, ${t} s, log $log)"
		else
			echo "FAIL $name${tag:+ ($tag)} (rc=$rc, ${t} s, log $log)"
		fi
		fail=1
	fi
done
exit $fail
