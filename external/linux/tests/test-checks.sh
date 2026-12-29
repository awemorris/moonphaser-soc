#!/bin/sh

# Moonphaser SoC
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Tries the checks of the build on small files made for the test, so that each
# of them is seen to fail: check-config.sh, check-objects.py and the --data
# option of fw/mp1-common/no-compressed.py.
#
#     test-checks.sh DIR CROSS FRAGMENT CONFIG
#
# DIR is where a new directory is made and left, CROSS the prefix of the cross
# tools, FRAGMENT the configuration of the kernel and CONFIG the .config that
# came of it.
set -u
here=$(cd "$(dirname -- "$0")" && pwd)
linux=$(cd "$here/.." && pwd)
top=$(cd "$here/../../.." && pwd)
PYTHON=${PYTHON:-/usr/bin/python3}

[ $# -eq 4 ] || { echo "usage: test-checks.sh DIR CROSS FRAGMENT CONFIG" >&2; exit 1; }
cross=$2
fragment=$3
config=$4
mkdir -p "$1" || exit 1
work=$(mktemp -d "$(cd "$1" && pwd -P)/checks.XXXXXX") || exit 1

checks=0
fail() {
	echo "test-checks: FAIL: $*" >&2
	echo "test-checks: the last output:" >&2
	cat "$work/log" >&2
	echo "test-checks: the files are in $work" >&2
	exit 1
}
ok() {
	checks=$((checks + 1))
}
# run NAME COMMAND...: the command must succeed.
run() {
	what=$1
	shift
	"$@" > "$work/log" 2>&1 || fail "$what"
	ok
}
# refuse NAME TEXT COMMAND...: the command must fail and print TEXT.
refuse() {
	what=$1
	text=$2
	shift 2
	if "$@" > "$work/log" 2>&1; then
		fail "$what: it succeeded"
	fi
	grep -qF -- "$text" "$work/log" || fail "$what: no '$text' in the output"
	ok
}
setup() {
	"$@" > "$work/log" 2>&1 || fail "setting up: $*"
}
: > "$work/log"

# check-config.sh: small files, with each of the lines that keep the
# compressed instructions out changed in turn.
cat > "$work/fragment" <<'LINES'
# A comment.

CONFIG_NONPORTABLE=y
# CONFIG_EFI is not set
# CONFIG_RISCV_ISA_C is not set
CONFIG_NR_CPUS=2
LINES
cat > "$work/good" <<'LINES'
CONFIG_NONPORTABLE=y
# CONFIG_EFI is not set
CONFIG_NR_CPUS=2
LINES
check_config() {
	"$linux/check-config.sh" "$work/fragment" "$1"
}
run "the settings are there" check_config "$work/good"
grep -v NONPORTABLE "$work/good" > "$work/bad"
refuse "NONPORTABLE missing" "no line CONFIG_NONPORTABLE=y" check_config "$work/bad"
sed 's/^# CONFIG_EFI is not set$/CONFIG_EFI=y/' "$work/good" > "$work/bad"
refuse "EFI=y" "CONFIG_EFI is y" check_config "$work/bad"
{ cat "$work/good"; echo CONFIG_RISCV_ISA_C=y; } > "$work/bad"
refuse "RISCV_ISA_C=y" "CONFIG_RISCV_ISA_C is y" check_config "$work/bad"
{ cat "$work/good"; echo CONFIG_RISCV_ISA_C=m; } > "$work/bad"
refuse "RISCV_ISA_C=m" "CONFIG_RISCV_ISA_C is m" check_config "$work/bad"
sed 's/^CONFIG_NR_CPUS=2$/CONFIG_NR_CPUS=8/' "$work/good" > "$work/bad"
refuse "another value" "no line CONFIG_NR_CPUS=2" check_config "$work/bad"
echo 'CONFIG_EFI=' > "$work/odd-fragment"
echo 'CONFIG_EFI n' >> "$work/odd-fragment"
refuse "an odd line of the fragment" "not a setting" "$linux/check-config.sh" "$work/odd-fragment" "$work/good"

# The configuration of this build, and the same with one value dropped.
run "the configuration of the build" "$linux/check-config.sh" "$fragment" "$config"
grep -v '^CONFIG_NR_CPUS=' "$config" > "$work/bad"
refuse "a value dropped" "no line CONFIG_NR_CPUS=2" "$linux/check-config.sh" "$fragment" "$work/bad"

# check-objects.py
cat > "$work/code.c" <<'CODE'
__attribute__((section(".head.text"))) int head(int a)
{
	return a + 1;
}
__attribute__((section(".init.pi.text"))) int early(int a, int b)
{
	return a * b + 1;
}
CODE
cat > "$work/half.S" <<'CODE'
	.section .init.pi.text, "ax"
	.insn 2, 0x0001
	.insn 2, 0x0001
CODE
check_tree() {
	"$PYTHON" "$linux/check-objects.py" --cross "$cross" --tree "$1" --section .head.text --section .init.pi
}
mkdir "$work/g" "$work/gc" "$work/half" "$work/none" || exit 1
setup "${cross}gcc" -march=rv64g -mabi=lp64d -O2 -c "$work/code.c" -o "$work/g/code.o"
run "no compressed instruction" check_tree "$work/g"
setup "${cross}gcc" -march=rv64gc -mabi=lp64d -O2 -c "$work/code.c" -o "$work/gc/code.o"
refuse "an object of rv64gc" "RVC" check_tree "$work/gc"
cp "$work/g/code.o" "$work/half/code.o" || exit 1
setup "${cross}gcc" -march=rv64g -mabi=lp64d -c "$work/half.S" -o "$work/half/half.o"
refuse "a halfword among the instructions" "a compressed instruction" check_tree "$work/half"
setup "${cross}gcc" -march=rv64g -mabi=lp64d -O2 -c -x c /dev/null -o "$work/none/empty.o"
refuse "no object with the sections" "no object has code in .head.text" check_tree "$work/none"
setup "${cross}ar" rcs "$work/code.a" "$work/g/code.o"
run "an archive" "$PYTHON" "$linux/check-objects.py" --cross "$cross" "$work/code.a"
setup "${cross}ar" rcs "$work/half.a" "$work/half/half.o" "$work/g/code.o"
refuse "an archive with a compressed instruction" "a compressed instruction" \
	"$PYTHON" "$linux/check-objects.py" --cross "$cross" "$work/half.a"

# no-compressed.py --data
cat > "$work/link.ld" <<'LINES'
SECTIONS
{
	. = 0x10000;
	.head.text : { *(.head.text) }
	.text : { *(.text) }
}
LINES
cat > "$work/data.S" <<'CODE'
	.section .head.text, "ax"
	.globl _start
_start:
	nop
	.word 0x00200000
	.text
	nop
CODE
{ cat "$work/data.S"; printf '\t.insn 2, 0x0001\n\t.insn 2, 0x0001\n'; } > "$work/short.S"
link() {
	setup "${cross}gcc" -march="$1" -mabi=lp64d -c "$work/$2.S" -o "$work/$2-$1.o"
	setup "${cross}ld" -m elf64lriscv -T "$work/link.ld" "$work/$2-$1.o" -o "$work/$2-$1.elf"
}
scan() {
	"$PYTHON" "$top/fw/mp1-common/no-compressed.py" "$@"
}
link rv64g data
link rv64g short
link rv64gc data
refuse "data among the code" "a compressed instruction" scan "$work/data-rv64g.elf"
run "data in a section of --data" scan --data .head.text "$work/data-rv64g.elf"
refuse "--data of another section" "a compressed instruction" scan --data .text "$work/data-rv64g.elf"
refuse "a halfword outside --data" "a compressed instruction" scan --data .head.text "$work/short-rv64g.elf"
refuse "RVC in e_flags" "RVC" scan --data .head.text "$work/data-rv64gc.elf"
refuse "--data with no file" "usage" scan --data .head.text

# gpu-scene packet editing and GHCI validator checks (when GPU=1).
if [ "${GPU:-0}" = 1 ]; then
	hostcc=${HOSTCC:-cc}
	ghci_src=${GHCI_SRC:-$top/external/lumiere-gpu}
	[ -f "$ghci_src/drivers/linux-dri/ghci_validate.h" ] ||
		fail "ghci_validate.h missing under $ghci_src/drivers/linux-dri"
	cat > "$work/test-gpu-scene-edit.c" <<'CODE'
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ghci_cmd.h"
#include "ghci_validate.h"
#include "gpu-scene-edit.h"
#include "gpu-scene-ref.h"
#include "gpu-scene-render.h"

#define TEST_WIDTH		640U
#define TEST_HEIGHT		480U
#define TEST_PITCH		2560U
#define TEST_COPY_BYTES		(TEST_PITCH * TEST_HEIGHT)
#define TEST_FB0_VA		0x00100000ULL
#define TEST_FB1_VA		0x00300000ULL
#define TEST_DEPTH_VA		0x00500000ULL
#define TEST_RES_VA		0x00700000ULL
#define TEST_BG_VA		0x00900000ULL
#define TEST_FB2_VA		0x00B00000ULL
#define TEST_HOST_LIMIT		0x40000000ULL

static uint64_t
fnv1a_u32(
	const uint32_t *dwords,
	uint32_t count)
{
	uint64_t h;
	uint32_t i;

	h = 14695981039346656037ULL;
	for (i = 0U; i < count; i++) {
		h ^= (uint64_t)dwords[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static uint32_t
build_scene(
	uint32_t scene_idx,
	uint32_t *out,
	const struct gpu_scene_layout *layout,
	uint32_t target,
	float ax,
	float ay)
{
	if (scene_idx == 0U)
		return gpu_scene_build_cube_cmds(out, GPU_SCENE_MAX_CMD_DWORDS, layout, target, ax, ay);
	if (scene_idx == 1U)
		return gpu_scene_build_torus_cmds(out, GPU_SCENE_MAX_CMD_DWORDS, layout, target, ax, ay);
	if (scene_idx == 2U)
		return gpu_scene_build_texcube_cmds(out, GPU_SCENE_MAX_CMD_DWORDS, layout, target, ax, ay);
	return gpu_scene_build_texcube_smooth_cmds(out, GPU_SCENE_MAX_CMD_DWORDS, layout, target, ax, ay);
}

static int
check_baseline_hashes(
	const struct gpu_scene_layout *layout)
{
	static const uint32_t expected_len[4] = { 103U, 108U, 160U, 160U };
	static const uint64_t expected_hash[4] = {
		0x849b792f9d71b77eULL,
		0x3d5ccd3ceb1b14b5ULL,
		0xbfb7f7ff34cca8acULL,
		0x91747b8d6c105aacULL
	};
	static const uint32_t targets[4] = { 0U, 1U, 0U, 1U };
	uint32_t cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t count;
	uint64_t got;
	uint32_t s;

	for (s = 0U; s < 4U; s++) {
		count = build_scene(s, cmds, layout, targets[s], 0.0f, 0.0f);
		got = fnv1a_u32(cmds, count);
		if (count != expected_len[s] || got != expected_hash[s]) {
			fprintf(stderr, "baseline scene %u mismatch: len=%u (exp %u) hash=0x%016llx (exp 0x%016llx)\n",
				s, count, expected_len[s],
				(unsigned long long)got,
				(unsigned long long)expected_hash[s]);
			return -1;
		}
	}
	return 0;
}

static int
check_existing_variant_hashes(
	const struct gpu_scene_layout *layout)
{
	static const uint32_t expected_len[4][7][2] = {
		{
			{ 103U, 123U }, {  93U, 113U }, {  98U, 118U }, {  98U, 118U },
			{ 103U, 123U }, { 103U, 123U }, { 110U, 130U }
		},
		{
			{ 108U, 128U }, {  97U, 117U }, { 102U, 122U }, { 103U, 123U },
			{ 108U, 128U }, { 108U, 128U }, { 115U, 135U }
		},
		{
			{ 160U, 180U }, { 125U, 145U }, { 130U, 150U }, { 155U, 175U },
			{ 160U, 180U }, { 160U, 180U }, { 167U, 187U }
		},
		{
			{ 160U, 180U }, { 125U, 145U }, { 130U, 150U }, { 155U, 175U },
			{ 160U, 180U }, { 160U, 180U }, { 167U, 187U }
		}
	};
	static const uint64_t expected_hash[4][7][2] = {
		{
			{ 0x272a80683ec2e03fULL, 0x982b294c05a862dcULL },
			{ 0x3b8da3980ac592edULL, 0xc22ac4578996c59cULL },
			{ 0x5561c380ec4a1cdfULL, 0x5f82fc44862afe52ULL },
			{ 0x030e1d422b779a95ULL, 0xde31f7fd03c76846ULL },
			{ 0x429de2a6c84b6db8ULL, 0x47e4935df49416bbULL },
			{ 0xa386f1a9202a0d3fULL, 0x7a943148ea7943dcULL },
			{ 0xfc64fbb54437ea35ULL, 0x03b4cc546b2b8876ULL }
		},
		{
			{ 0xa7fa32b0960904a2ULL, 0x7cc14541c3860843ULL },
			{ 0xfeb91f9ed648df13ULL, 0x10c023c19f46e89aULL },
			{ 0x94fcf48334420ec9ULL, 0x4a75f9cbe41db474ULL },
			{ 0x0aea579895360d1cULL, 0x933a5f7545fd5af9ULL },
			{ 0x2c6588cdeb04d8bbULL, 0xc427b86291f9252aULL },
			{ 0xd3c42dc47e1ddba2ULL, 0xe4f338f75de56b43ULL },
			{ 0x2dae505da6838c7cULL, 0x6f03369de23f9a89ULL }
		},
		{
			{ 0xa17750e20b783b67ULL, 0x306eb4a48eb2e422ULL },
			{ 0x8f84bef7084051bfULL, 0xd407d0c114e577eaULL },
			{ 0xb7bcfb9a3df23d17ULL, 0x97f59f36df2c2f02ULL },
			{ 0xe89970145d237adfULL, 0x0959e5c1a703ec9aULL },
			{ 0x9f1cc1382c5e5b4aULL, 0xe4166574ccdb8867ULL },
			{ 0xc507a0e314163e67ULL, 0x9489e2788a112f22ULL },
			{ 0x653c72c3ea356a73ULL, 0x6ae9cc62ea3a4ea6ULL }
		},
		{
			{ 0xfe8857c570382167ULL, 0x3df1e21825ecdc22ULL },
			{ 0xa55b2af6bd83a7bfULL, 0xf1d21036af182beaULL },
			{ 0x00b0726fa0afab17ULL, 0x1b8bb7791440a702ULL },
			{ 0xa854593b154a38dfULL, 0x2c039e736bf1709aULL },
			{ 0x673501106210a34aULL, 0xa2642f4d33e47067ULL },
			{ 0x65ff6823d7f24867ULL, 0x8ad4988b5a07df22ULL },
			{ 0x639e0c1a9cc1c273ULL, 0xc7f8f0a0e64408a6ULL }
		}
	};
	struct gpu_scene_edit_params params;
	uint32_t base_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t edit_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t base_n;
	uint32_t edit_n;
	uint32_t s;
	uint32_t v;
	uint32_t target;
	uint64_t got;
	int ts;

	for (s = 0U; s < 4U; s++) {
		target = s & 1U;
		base_n = build_scene(s, base_cmds, layout, target, 0.45f, -0.62f);
		for (v = 0U; v < 7U; v++) {
			for (ts = 0; ts <= 1; ts++) {
				memset(&params, 0, sizeof(params));
				params.variant = (enum gpu_scene_variant)v;
				params.bg_src_va = TEST_BG_VA;
				params.color_dst_va = layout->color_va[target];
				params.copy_bytes = TEST_COPY_BYTES;
				params.write_timestamps = ts;
				params.ts_base_va = layout->res_va + GPU_SCENE_OFF_TIMESTAMPS;
				params.ts_stride_bytes = GPU_SCENE_TIMESTAMP_STRIDE;

				edit_n = gpu_scene_edit_frame_cmds(edit_cmds,
								   GPU_SCENE_MAX_CMD_DWORDS,
								   base_cmds,
								   base_n,
								   &params);
				got = fnv1a_u32(edit_cmds, edit_n);
				if (edit_n != expected_len[s][v][ts] ||
				    got != expected_hash[s][v][ts]) {
					fprintf(stderr, "existing variant golden mismatch s=%u v=%u (%s) ts=%d: len=%u (exp %u) hash=0x%016llx (exp 0x%016llx)\n",
						s, v, gpu_scene_variant_name((enum gpu_scene_variant)v), ts,
						edit_n, expected_len[s][v][ts],
						(unsigned long long)got,
						(unsigned long long)expected_hash[s][v][ts]);
					return -1;
				}
			}
		}
	}
	return 0;
}

static int
check_stream_properties(
	const uint32_t *cmds,
	uint32_t count,
	uint32_t scene_idx,
	enum gpu_scene_variant variant,
	int with_ts,
	const struct gpu_scene_layout *layout,
	uint32_t target,
	const struct gpu_scene_rect *copy_rect,
	const struct gpu_scene_rect *render_rect)
{
	uint64_t ts_addrs[GPU_SCENE_TIMESTAMP_COUNT];
	uint32_t ts_pos[GPU_SCENE_TIMESTAMP_COUNT];
	uint32_t ts_count;
	uint32_t draw_count;
	uint32_t copy_buf_count;
	uint32_t copy_img_count;
	uint32_t begin_rp_pos;
	uint32_t end_rp_pos;
	uint32_t last_barrier_pos;
	uint32_t rp_flags;
	uint32_t rp_off;
	uint32_t rp_ext;
	uint32_t expected_draws;
	uint32_t obj_draws;
	uint32_t expected_rp_flags;
	uint32_t exp_xy;
	uint32_t exp_ext;
	uint32_t pos;
	uint32_t op;
	uint32_t len;
	uint32_t i;
	uint32_t j;
	uint64_t va;
	uint64_t dst;
	uint64_t min_ts_va;
	uint64_t max_ts_va;
	int is_copy_buf;
	int is_copy_img;
	int depth_off;
	int scissor_seen;
	int vp_seen;

	ts_count = 0U;
	draw_count = 0U;
	copy_buf_count = 0U;
	copy_img_count = 0U;
	begin_rp_pos = 0xFFFFFFFFU;
	end_rp_pos = 0xFFFFFFFFU;
	last_barrier_pos = 0xFFFFFFFFU;
	rp_flags = 0U;
	rp_off = 0U;
	rp_ext = 0U;
	scissor_seen = 0;
	vp_seen = 0;
	is_copy_buf = (variant == GPU_SCENE_VARIANT_COPY_BACKGROUND ||
		       variant == GPU_SCENE_VARIANT_COPY_NO_DEPTH) ? 1 : 0;
	is_copy_img = (variant == GPU_SCENE_VARIANT_COPY_OBJECT ||
		       variant == GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) ? 1 : 0;
	depth_off = (variant == GPU_SCENE_VARIANT_NO_DEPTH ||
		     variant == GPU_SCENE_VARIANT_COPY_NO_DEPTH ||
		     variant == GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) ? 1 : 0;
	pos = 0U;

	while (pos < count) {
		op = GHCI_HEADER_OPCODE(cmds[pos]);
		len = GHCI_HEADER_DWORDS(cmds[pos]);
		if (len == 0U || len > count - pos) {
			fprintf(stderr, "malformed packet at pos=%u\n", pos);
			return -1;
		}
		if (op == GHCI_CMD_DRAW || op == GHCI_CMD_DRAW_INDEXED) {
			draw_count++;
		} else if (op == GHCI_CMD_SET_VIEWPORT) {
			GhciCmdSetViewport vp;
			vp_seen++;
			memcpy(&vp, &cmds[pos], sizeof(vp));
			if (vp.x != 0.0f || vp.y != 0.0f ||
			    vp.width != (float)layout->width ||
			    vp.height != (float)layout->height) {
				fprintf(stderr, "viewport was altered from full screen\n");
				return -1;
			}
		} else if (op == GHCI_CMD_SET_SCISSOR) {
			GhciCmdSetScissor sc;
			scissor_seen++;
			memcpy(&sc, &cmds[pos], sizeof(sc));
			if (is_copy_img != 0) {
				if (sc.x != (int32_t)render_rect->x ||
				    sc.y != (int32_t)render_rect->y ||
				    sc.width != render_rect->width ||
				    sc.height != render_rect->height) {
					fprintf(stderr, "scissor rect mismatch for %s\n",
						gpu_scene_variant_name(variant));
					return -1;
				}
			} else {
				if (sc.x != 0 || sc.y != 0 ||
				    sc.width != layout->width ||
				    sc.height != layout->height) {
					fprintf(stderr, "non-object scissor altered for %s\n",
						gpu_scene_variant_name(variant));
					return -1;
				}
			}
		} else if (op == GHCI_CMD_BEGIN_RENDER_PASS) {
			begin_rp_pos = pos;
			rp_off = cmds[pos + 3U];
			rp_ext = cmds[pos + 4U];
			rp_flags = cmds[pos + 8U];
		} else if (op == GHCI_CMD_END_RENDER_PASS) {
			end_rp_pos = pos;
		} else if (op == GHCI_CMD_BARRIER && end_rp_pos != 0xFFFFFFFFU) {
			last_barrier_pos = pos;
		} else if (op == GHCI_CMD_COPY_BUFFER) {
			copy_buf_count++;
			if (begin_rp_pos != 0xFFFFFFFFU) {
				fprintf(stderr, "COPY_BUFFER appeared after BEGIN_RENDER_PASS\n");
				return -1;
			}
			va = ((uint64_t)cmds[pos + 2U] << 32) | cmds[pos + 1U];
			dst = ((uint64_t)cmds[pos + 4U] << 32) | cmds[pos + 3U];
			if (va != TEST_BG_VA || dst != layout->color_va[target] ||
			    cmds[pos + 5U] != TEST_COPY_BYTES || cmds[pos + 6U] != 0U) {
				fprintf(stderr, "unexpected COPY_BUFFER operands\n");
				return -1;
			}
			if (pos + len + 4U > count ||
			    GHCI_HEADER_OPCODE(cmds[pos + len]) != GHCI_CMD_BARRIER ||
			    cmds[pos + len + 1U] != GHCI_STAGE_BLT ||
			    cmds[pos + len + 2U] != (GHCI_STAGE_ROP | GHCI_STAGE_FS | GHCI_STAGE_VS | GHCI_STAGE_VF) ||
			    (cmds[pos + len + 3U] & (GHCI_BARRIER_FLAG_WAIT_IDLE | GHCI_BARRIER_FLAG_FLUSH_L1_DATA | GHCI_BARRIER_FLAG_INVAL_L1_DATA)) !=
			    (GHCI_BARRIER_FLAG_WAIT_IDLE | GHCI_BARRIER_FLAG_FLUSH_L1_DATA | GHCI_BARRIER_FLAG_INVAL_L1_DATA)) {
				fprintf(stderr, "COPY_BUFFER not followed by expected BLT barrier\n");
				return -1;
			}
		} else if (op == GHCI_CMD_COPY_IMAGE) {
			copy_img_count++;
			if (begin_rp_pos != 0xFFFFFFFFU) {
				fprintf(stderr, "COPY_IMAGE appeared after BEGIN_RENDER_PASS\n");
				return -1;
			}
			va = ((uint64_t)cmds[pos + 2U] << 32) | cmds[pos + 1U];
			dst = ((uint64_t)cmds[pos + 4U] << 32) | cmds[pos + 3U];
			exp_xy = (copy_rect->x & 0xFFFFU) | ((copy_rect->y & 0xFFFFU) << 16);
			exp_ext = (copy_rect->width & 0xFFFFU) | ((copy_rect->height & 0xFFFFU) << 16);
			if (va != TEST_BG_VA || dst != layout->color_va[target] ||
			    cmds[pos + 5U] != layout->color_pitch ||
			    cmds[pos + 6U] != layout->color_pitch ||
			    cmds[pos + 7U] != exp_xy ||
			    cmds[pos + 8U] != exp_xy ||
			    cmds[pos + 9U] != exp_ext ||
			    cmds[pos + 10U] != GHCI_FMT_B8G8R8A8_UNORM) {
				fprintf(stderr, "unexpected COPY_IMAGE operands for %s\n",
					gpu_scene_variant_name(variant));
				return -1;
			}
			if (pos + len + 4U > count ||
			    GHCI_HEADER_OPCODE(cmds[pos + len]) != GHCI_CMD_BARRIER ||
			    cmds[pos + len + 1U] != GHCI_STAGE_BLT ||
			    cmds[pos + len + 2U] != (GHCI_STAGE_ROP | GHCI_STAGE_FS | GHCI_STAGE_VS | GHCI_STAGE_VF) ||
			    (cmds[pos + len + 3U] & (GHCI_BARRIER_FLAG_WAIT_IDLE | GHCI_BARRIER_FLAG_FLUSH_L1_DATA | GHCI_BARRIER_FLAG_INVAL_L1_DATA)) !=
			    (GHCI_BARRIER_FLAG_WAIT_IDLE | GHCI_BARRIER_FLAG_FLUSH_L1_DATA | GHCI_BARRIER_FLAG_INVAL_L1_DATA)) {
				fprintf(stderr, "COPY_IMAGE not followed by expected BLT barrier\n");
				return -1;
			}
		} else if (op == GHCI_CMD_WRITE_TIMESTAMP) {
			if (GHCI_HEADER_FLAGS(cmds[pos]) != 0U || len != 4U ||
			    cmds[pos + 3U] != GHCI_TIMESTAMP_STAGE_BOTTOM) {
				fprintf(stderr, "bad WRITE_TIMESTAMP packet\n");
				return -1;
			}
			if (ts_count >= GPU_SCENE_TIMESTAMP_COUNT) {
				fprintf(stderr, "too many WRITE_TIMESTAMP packets\n");
				return -1;
			}
			ts_addrs[ts_count] = ((uint64_t)cmds[pos + 2U] << 32) | cmds[pos + 1U];
			ts_pos[ts_count] = pos;
			ts_count++;
		}
		pos += len;
	}

	if (vp_seen != 1 || scissor_seen != 1) {
		fprintf(stderr, "expected 1 viewport and 1 scissor, got %d and %d\n", vp_seen, scissor_seen);
		return -1;
	}

	obj_draws = scene_idx >= 2U ? 6U : 1U;
	if (variant == GPU_SCENE_VARIANT_CLEARS)
		expected_draws = 0U;
	else if (variant == GPU_SCENE_VARIANT_BACKGROUND)
		expected_draws = 1U;
	else if (variant == GPU_SCENE_VARIANT_OBJECT || is_copy_buf != 0 || is_copy_img != 0)
		expected_draws = obj_draws;
	else
		expected_draws = 1U + obj_draws;

	if (draw_count != expected_draws) {
		fprintf(stderr, "scene %u variant %s draws=%u expected %u\n",
			scene_idx, gpu_scene_variant_name(variant), draw_count, expected_draws);
		return -1;
	}

	if (copy_buf_count != (uint32_t)is_copy_buf || copy_img_count != (uint32_t)is_copy_img) {
		fprintf(stderr, "scene %u variant %s copy_buf=%u copy_img=%u\n",
			scene_idx, gpu_scene_variant_name(variant), copy_buf_count, copy_img_count);
		return -1;
	}

	if (is_copy_img != 0) {
		exp_xy = (render_rect->x & 0xFFFFU) | ((render_rect->y & 0xFFFFU) << 16);
		exp_ext = (render_rect->width & 0xFFFFU) | ((render_rect->height & 0xFFFFU) << 16);
	} else {
		exp_xy = 0U;
		exp_ext = (layout->width & 0xFFFFU) | ((layout->height & 0xFFFFU) << 16);
	}
	if (rp_off != exp_xy || rp_ext != exp_ext) {
		fprintf(stderr, "scene %u variant %s rp_area off=0x%x ext=0x%x expected 0x%x 0x%x\n",
			scene_idx, gpu_scene_variant_name(variant), rp_off, rp_ext, exp_xy, exp_ext);
		return -1;
	}

	expected_rp_flags = (1U << 0) | (1U << 8) | (1U << 9);
	if (variant == GPU_SCENE_VARIANT_NO_COLOR_CLEAR || is_copy_buf != 0 || is_copy_img != 0)
		expected_rp_flags &= ~(1U << 0);
	if (depth_off != 0)
		expected_rp_flags &= ~((1U << 8) | (1U << 9));
	if (rp_flags != expected_rp_flags) {
		fprintf(stderr, "scene %u variant %s rp_flags=0x%x expected 0x%x\n",
			scene_idx, gpu_scene_variant_name(variant), rp_flags, expected_rp_flags);
		return -1;
	}

	if (with_ts == 0) {
		if (ts_count != 0U) {
			fprintf(stderr, "unexpected timestamps when disabled\n");
			return -1;
		}
		return 0;
	}

	if (ts_count != GPU_SCENE_TIMESTAMP_COUNT) {
		fprintf(stderr, "expected %u timestamps, got %u\n", GPU_SCENE_TIMESTAMP_COUNT, ts_count);
		return -1;
	}

	min_ts_va = layout->res_va + GPU_SCENE_OFF_TEX_BASE + GPU_SCENE_TEX_ALL_BYTES;
	max_ts_va = layout->res_va + GPU_SCENE_RES_SIZE;
	for (i = 0U; i < ts_count; i++) {
		if ((ts_addrs[i] & 7ULL) != 0ULL ||
		    ts_addrs[i] < min_ts_va ||
		    ts_addrs[i] + 8ULL > max_ts_va) {
			fprintf(stderr, "timestamp %u address 0x%llx out of safe range\n",
				i, (unsigned long long)ts_addrs[i]);
			return -1;
		}
		for (j = i + 1U; j < ts_count; j++) {
			uint64_t diff = ts_addrs[i] > ts_addrs[j] ?
					ts_addrs[i] - ts_addrs[j] :
					ts_addrs[j] - ts_addrs[i];
			if (diff < 64ULL) {
				fprintf(stderr, "timestamps %u and %u overlap or too close\n", i, j);
				return -1;
			}
		}
	}

	if (ts_pos[0] != 0U ||
	    ts_pos[1] != begin_rp_pos + 10U ||
	    ts_pos[2] <= ts_pos[1] || ts_pos[2] >= ts_pos[3] ||
	    ts_pos[3] + 4U != end_rp_pos ||
	    ts_pos[4] != last_barrier_pos + 4U) {
		fprintf(stderr, "timestamp ordering mismatch for variant %s\n",
			gpu_scene_variant_name(variant));
		return -1;
	}

	return 0;
}

static int
check_resource_variant(
	uint8_t *res,
	const uint8_t *res_orig,
	enum gpu_scene_variant variant,
	int has_rp2)
{
	struct gpu_scene_res_saved saved;
	GhciRenderPassDesc rp0;
	GhciRenderPassDesc rp1;
	GhciRenderPassDesc rp2;
	GhciPipelineState pso_bg;
	GhciPipelineState pso_3d;
	GhciPipelineState pso_tex;
	GhciPipelineState pso_smooth;
	uint8_t exp_color_load;
	uint8_t exp_depth_load;
	uint32_t i;

	if (gpu_scene_apply_variant_resources(res, GPU_SCENE_RES_SIZE, variant, &saved) != 0)
		return -1;

	memcpy(&rp0, res + GPU_SCENE_OFF_RP0, sizeof(rp0));
	memcpy(&rp1, res + GPU_SCENE_OFF_RP1, sizeof(rp1));
	memcpy(&rp2, res + GPU_SCENE_OFF_RP2, sizeof(rp2));
	memcpy(&pso_bg, res + GPU_SCENE_OFF_PSO_BG, sizeof(pso_bg));
	memcpy(&pso_3d, res + GPU_SCENE_OFF_PSO_3D, sizeof(pso_3d));
	memcpy(&pso_tex, res + GPU_SCENE_OFF_PSO_TEX, sizeof(pso_tex));
	memcpy(&pso_smooth, res + GPU_SCENE_OFF_PSO_TEX_SMOOTH, sizeof(pso_smooth));

	exp_color_load = (variant == GPU_SCENE_VARIANT_NO_COLOR_CLEAR ||
			  variant == GPU_SCENE_VARIANT_COPY_BACKGROUND ||
			  variant == GPU_SCENE_VARIANT_COPY_NO_DEPTH ||
			  variant == GPU_SCENE_VARIANT_COPY_OBJECT ||
			  variant == GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) ? 0U : 1U;
	exp_depth_load = (variant == GPU_SCENE_VARIANT_NO_DEPTH ||
			  variant == GPU_SCENE_VARIANT_COPY_NO_DEPTH ||
			  variant == GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) ? 0U : 0x11U;

	if ((rp0.colors[0].ops & 0x03U) != exp_color_load ||
	    (rp1.colors[0].ops & 0x03U) != exp_color_load ||
	    (rp0.depth_stencil.ops & 0x33U) != exp_depth_load ||
	    (rp1.depth_stencil.ops & 0x33U) != exp_depth_load) {
		fprintf(stderr, "resource RP0/RP1 ops mismatch for variant %s\n",
			gpu_scene_variant_name(variant));
		return -1;
	}

	if (has_rp2 != 0) {
		if ((rp2.colors[0].ops & 0x03U) != exp_color_load ||
		    (rp2.depth_stencil.ops & 0x33U) != exp_depth_load) {
			fprintf(stderr, "resource RP2 ops mismatch for variant %s\n",
				gpu_scene_variant_name(variant));
			return -1;
		}
	} else {
		for (i = 0U; i < sizeof(rp2); i++) {
			if (res[GPU_SCENE_OFF_RP2 + i] != 0U) {
				fprintf(stderr, "2-buffer resource RP2 unexpectedly modified for %s\n",
					gpu_scene_variant_name(variant));
				return -1;
			}
		}
	}

	if (exp_depth_load == 0U) {
		if (pso_bg.depth_stencil_state != 0U ||
		    pso_3d.depth_stencil_state != 0U ||
		    pso_tex.depth_stencil_state != 0U ||
		    pso_smooth.depth_stencil_state != 0U) {
			fprintf(stderr, "PSO depth_stencil_state not cleared for %s\n",
				gpu_scene_variant_name(variant));
			return -1;
		}
	} else {
		if (pso_3d.depth_stencil_state == 0U ||
		    pso_tex.depth_stencil_state == 0U ||
		    pso_smooth.depth_stencil_state == 0U) {
			fprintf(stderr, "PSO depth_stencil_state unexpectedly zero for %s\n",
				gpu_scene_variant_name(variant));
			return -1;
		}
	}

	if (gpu_scene_restore_variant_resources(res, GPU_SCENE_RES_SIZE, &saved) != 0)
		return -1;

	if (memcmp(res, res_orig, GPU_SCENE_RES_SIZE) != 0) {
		fprintf(stderr, "resource restore did not match original bytes for %s\n",
			gpu_scene_variant_name(variant));
		return -1;
	}

	return 0;
}

static int
extract_object_mvp(
	const uint32_t *cmds,
	uint32_t count,
	float out_mvp[16])
{
	uint32_t pos;
	uint32_t op;
	uint32_t len;
	uint32_t seen;
	uint32_t i;

	pos = 0U;
	seen = 0U;
	while (pos < count) {
		op = GHCI_HEADER_OPCODE(cmds[pos]);
		len = GHCI_HEADER_DWORDS(cmds[pos]);
		if (len == 0U || len > count - pos)
			return -1;
		if (op == GHCI_CMD_LOAD_CONST) {
			seen++;
			if (seen == 2U) {
				if (len < 3U + 16U)
					return -1;
				for (i = 0U; i < 16U; i++)
					memcpy(&out_mvp[i], &cmds[pos + 3U + i], sizeof(out_mvp[i]));
				return 0;
			}
		}
		pos += len;
	}
	return -1;
}

static int
check_bounds_and_union(
	const uint8_t *res,
	const struct gpu_scene_layout *layout)
{
	struct gpu_scene_vertex cube_verts[GPU_SCENE_CUBE_VERTICES];
	struct gpu_scene_vertex torus_verts[GPU_SCENE_TORUS_VERTICES];
	struct gpu_scene_vertex bad_vert;
	const struct gpu_scene_vertex *gpu_vb;
	const struct gpu_scene_vertex *mesh_verts;
	struct gpu_scene_rect rect;
	struct gpu_scene_rect prev_rect;
	struct gpu_scene_rect copy_rect;
	uint32_t cmds[GPU_SCENE_MAX_CMD_DWORDS];
	float mvp[16];
	uint32_t cmd_n;
	uint32_t vcount;
	uint32_t s;
	uint32_t f;
	uint32_t v;
	float ax;
	float ay;

	if (gpu_scene_get_cube_vertices(cube_verts, GPU_SCENE_CUBE_VERTICES) != GPU_SCENE_CUBE_VERTICES ||
	    gpu_scene_get_torus_vertices(torus_verts, GPU_SCENE_TORUS_VERTICES) != GPU_SCENE_TORUS_VERTICES) {
		fprintf(stderr, "mesh vertex getters failed\n");
		return -1;
	}

	/* Check all 4 scenes across 360 frames against the actual GPU VB and CMD_LOAD_CONST MVP. */
	for (s = 0U; s < 4U; s++) {
		if (s == 1U) {
			gpu_vb = (const struct gpu_scene_vertex *)(const void *)(res + GPU_SCENE_OFF_VB_TORUS);
			mesh_verts = torus_verts;
			vcount = GPU_SCENE_TORUS_VERTICES;
		} else if (s >= 2U) {
			gpu_vb = (const struct gpu_scene_vertex *)(const void *)(res + GPU_SCENE_OFF_VB_TEXCUBE);
			mesh_verts = cube_verts;
			vcount = GPU_SCENE_CUBE_VERTICES;
		} else {
			gpu_vb = (const struct gpu_scene_vertex *)(const void *)(res + GPU_SCENE_OFF_VB_CUBE);
			mesh_verts = cube_verts;
			vcount = GPU_SCENE_CUBE_VERTICES;
		}

		prev_rect.x = 0U;
		prev_rect.y = 0U;
		prev_rect.width = layout->width;
		prev_rect.height = layout->height;

		for (f = 0U; f < 360U; f++) {
			if (s == 1U) {
				ax = 0.75f + (float)f * 0.019f;
				ay = 0.40f + (float)f * 0.023f;
			} else {
				ax = 0.45f + (float)f * 0.017f;
				ay = -0.62f + (float)f * 0.025f;
			}

			gpu_scene_compute_object_rect(mesh_verts, vcount, layout->width, layout->height, ax, ay, &rect);
			if (rect.width == 0U || rect.height == 0U ||
			    rect.x + rect.width > layout->width ||
			    rect.y + rect.height > layout->height ||
			    (rect.x & 15U) != 0U ||
			    (((rect.x + rect.width) & 15U) != 0U && rect.x + rect.width != layout->width)) {
				fprintf(stderr, "invalid rect geometry scene=%u frame=%u (%u,%u,%u,%u)\n",
					s, f, rect.x, rect.y, rect.width, rect.height);
				return -1;
			}

			cmd_n = build_scene(s, cmds, layout, 0U, ax, ay);
			if (cmd_n == 0U || extract_object_mvp(cmds, cmd_n, mvp) != 0) {
				fprintf(stderr, "failed extracting GPU MVP scene=%u frame=%u\n", s, f);
				return -1;
			}

			for (v = 0U; v < vcount; v++) {
				float px = gpu_vb[v].pos[0];
				float py = gpu_vb[v].pos[1];
				float pz = gpu_vb[v].pos[2];
				float pw = gpu_vb[v].pos[3];
				float cx = mvp[0] * px + mvp[1] * py + mvp[2] * pz + mvp[3] * pw;
				float cy = mvp[4] * px + mvp[5] * py + mvp[6] * pz + mvp[7] * pw;
				float cw = mvp[12] * px + mvp[13] * py + mvp[14] * pz + mvp[15] * pw;
				float sx;
				float sy;

				if (!(cw > 0.0f)) {
					fprintf(stderr, "unexpected non-positive w in scene=%u frame=%u\n", s, f);
					return -1;
				}
				sx = (cx / cw + 1.0f) * 0.5f * (float)layout->width;
				sy = (cy / cw + 1.0f) * 0.5f * (float)layout->height;
				if (sx < (float)rect.x || sx > (float)(rect.x + rect.width) ||
				    sy < (float)rect.y || sy > (float)(rect.y + rect.height)) {
					fprintf(stderr, "vertex outside rect scene=%u frame=%u v=%u (%.2f,%.2f) not in (%u,%u,%u,%u)\n",
						s, f, v, sx, sy, rect.x, rect.y, rect.width, rect.height);
					return -1;
				}
			}

			/* Verify copy rect encloses both previous and current rects. */
			gpu_scene_rect_union(&copy_rect, &prev_rect, &rect);
			if (copy_rect.x > prev_rect.x ||
			    copy_rect.y > prev_rect.y ||
			    copy_rect.x + copy_rect.width < prev_rect.x + prev_rect.width ||
			    copy_rect.y + copy_rect.height < prev_rect.y + prev_rect.height ||
			    copy_rect.x > rect.x ||
			    copy_rect.y > rect.y ||
			    copy_rect.x + copy_rect.width < rect.x + rect.width ||
			    copy_rect.y + copy_rect.height < rect.y + rect.height ||
			    (copy_rect.x & 15U) != 0U ||
			    copy_rect.x + copy_rect.width > layout->width ||
			    copy_rect.y + copy_rect.height > layout->height) {
				fprintf(stderr, "union rect failed containment scene=%u frame=%u\n", s, f);
				return -1;
			}
			prev_rect = rect;
		}
	}

	/* Verify w <= 0 vertices fall back to the full screen. */
	memset(&bad_vert, 0, sizeof(bad_vert));
	bad_vert.pos[2] = 4.5f;
	bad_vert.pos[3] = 1.0f;
	gpu_scene_compute_object_rect(&bad_vert, 1U, layout->width, layout->height, 0.0f, 0.0f, &rect);
	if (rect.x != 0U || rect.y != 0U || rect.width != layout->width || rect.height != layout->height) {
		fprintf(stderr, "w==0 vertex did not fall back to full screen\n");
		return -1;
	}
	bad_vert.pos[2] = 6.0f;
	gpu_scene_compute_object_rect(&bad_vert, 1U, layout->width, layout->height, 0.0f, 0.0f, &rect);
	if (rect.x != 0U || rect.y != 0U || rect.width != layout->width || rect.height != layout->height) {
		fprintf(stderr, "w<0 vertex did not fall back to full screen\n");
		return -1;
	}

	return 0;
}

static void
model_copy_rect(
	uint32_t *dst,
	const uint32_t *src,
	uint32_t w,
	const struct gpu_scene_rect *r)
{
	uint32_t y;

	for (y = r->y; y < r->y + r->height; y++) {
		memcpy(dst + (size_t)y * w + r->x,
		       src + (size_t)y * w + r->x,
		       (size_t)r->width * sizeof(uint32_t));
	}
}

static void
model_draw_object(
	uint32_t *dst,
	uint32_t w,
	uint32_t h,
	const struct gpu_scene_vertex *verts,
	uint32_t vcount,
	float ax,
	float ay,
	uint32_t color,
	const struct gpu_scene_rect *scissor)
{
	float mvp[16];
	uint32_t i;
	uint32_t min_x;
	uint32_t max_x;
	uint32_t min_y;
	uint32_t max_y;
	uint32_t y;
	uint32_t x;

	gpu_scene_get_3d_mvp(mvp, (float)w / (float)h, ax, ay);
	min_x = w;
	max_x = 0U;
	min_y = h;
	max_y = 0U;
	for (i = 0U; i < vcount; i++) {
		float cx = mvp[0] * verts[i].pos[0] + mvp[1] * verts[i].pos[1] + mvp[2] * verts[i].pos[2] + mvp[3] * verts[i].pos[3];
		float cy = mvp[4] * verts[i].pos[0] + mvp[5] * verts[i].pos[1] + mvp[6] * verts[i].pos[2] + mvp[7] * verts[i].pos[3];
		float cw = mvp[12] * verts[i].pos[0] + mvp[13] * verts[i].pos[1] + mvp[14] * verts[i].pos[2] + mvp[15] * verts[i].pos[3];
		int sx = (int)floorf((cx / cw + 1.0f) * 0.5f * (float)w);
		int sy = (int)floorf((cy / cw + 1.0f) * 0.5f * (float)h);
		if (sx < 0) sx = 0;
		if (sx >= (int)w) sx = (int)w - 1;
		if (sy < 0) sy = 0;
		if (sy >= (int)h) sy = (int)h - 1;
		if ((uint32_t)sx < min_x) min_x = (uint32_t)sx;
		if ((uint32_t)sx > max_x) max_x = (uint32_t)sx;
		if ((uint32_t)sy < min_y) min_y = (uint32_t)sy;
		if ((uint32_t)sy > max_y) max_y = (uint32_t)sy;
	}

	for (y = min_y; y <= max_y; y++) {
		if (y < scissor->y || y >= scissor->y + scissor->height)
			continue;
		for (x = min_x; x <= max_x; x++) {
			if (x < scissor->x || x >= scissor->x + scissor->width)
				continue;
			dst[(size_t)y * w + x] = color ^ (x + (y << 10));
		}
	}
}

static uint64_t
run_cpu_double_buffer_model(
	int forget_prev_rect)
{
	static const uint32_t mw = 160U;
	static const uint32_t mh = 120U;
	struct gpu_scene_vertex cube_verts[GPU_SCENE_CUBE_VERTICES];
	struct gpu_scene_rect full_rect;
	struct gpu_scene_rect prev_rect[2];
	struct gpu_scene_rect cur_rect;
	struct gpu_scene_rect copy_rect;
	uint32_t *bg;
	uint32_t *fb0;
	uint32_t *fb1;
	uint32_t *ref;
	uint32_t *target;
	uint64_t total_diffs;
	uint32_t f;
	uint32_t step;
	uint32_t front;
	uint32_t back;
	uint32_t i;
	uint32_t y;
	uint32_t x;
	float ax;
	float ay;

	gpu_scene_get_cube_vertices(cube_verts, GPU_SCENE_CUBE_VERTICES);
	bg = malloc((size_t)mw * mh * sizeof(uint32_t));
	fb0 = malloc((size_t)mw * mh * sizeof(uint32_t));
	fb1 = malloc((size_t)mw * mh * sizeof(uint32_t));
	ref = malloc((size_t)mw * mh * sizeof(uint32_t));
	if (bg == NULL || fb0 == NULL || fb1 == NULL || ref == NULL) {
		free(bg); free(fb0); free(fb1); free(ref);
		return 1ULL;
	}

	for (y = 0U; y < mh; y++) {
		for (x = 0U; x < mw; x++) {
			bg[(size_t)y * mw + x] = 0xFF102030U | ((y & 0xFFU) << 8) | (x & 0xFFU);
			fb0[(size_t)y * mw + x] = 0xDEADBEEFU;
			fb1[(size_t)y * mw + x] = 0xCAFEBABEU;
		}
	}

	full_rect.x = 0U;
	full_rect.y = 0U;
	full_rect.width = mw;
	full_rect.height = mh;
	prev_rect[0] = full_rect;
	prev_rect[1] = full_rect;

	front = 0U;
	step = 0U;
	total_diffs = 0ULL;
	for (f = 0U; f < 24U; f++) {
		if (f == 0U)
			step = 0U;
		else if (f < 12U)
			step += 1U;
		else
			step += 37U;

		ax = 0.45f + (float)step * 0.017f;
		ay = -0.62f + (float)step * 0.025f;
		back = 1U - front;
		target = (back == 0U) ? fb0 : fb1;

		gpu_scene_compute_object_rect(cube_verts, GPU_SCENE_CUBE_VERTICES, mw, mh, ax, ay, &cur_rect);
		if (forget_prev_rect != 0 && f >= 2U)
			copy_rect = cur_rect;
		else
			gpu_scene_rect_union(&copy_rect, &prev_rect[back], &cur_rect);

		model_copy_rect(target, bg, mw, &copy_rect);
		model_draw_object(target, mw, mh, cube_verts, GPU_SCENE_CUBE_VERTICES, ax, ay, 0xFF804020U + f, &cur_rect);
		prev_rect[back] = cur_rect;

		model_copy_rect(ref, bg, mw, &full_rect);
		model_draw_object(ref, mw, mh, cube_verts, GPU_SCENE_CUBE_VERTICES, ax, ay, 0xFF804020U + f, &full_rect);

		for (i = 0U; i < mw * mh; i++) {
			if (target[i] != ref[i])
				total_diffs++;
		}
		front = back;
	}

	free(bg);
	free(fb0);
	free(fb1);
	free(ref);
	return total_diffs;
}

static uint64_t
run_cpu_triple_buffer_model(
	int mutation_mode)
{
	static const uint32_t mw = 160U;
	static const uint32_t mh = 120U;
	struct gpu_scene_vertex cube_verts[GPU_SCENE_CUBE_VERTICES];
	struct gpu_scene_rect full_rect;
	struct gpu_scene_rect prev_rect[3];
	struct gpu_scene_rect cur_rect;
	struct gpu_scene_rect copy_rect;
	uint32_t *bg;
	uint32_t *fb[3];
	uint32_t *ref;
	uint32_t *target;
	uint64_t total_diffs;
	uint32_t f;
	uint32_t step;
	uint32_t front;
	uint32_t back;
	uint32_t i;
	uint32_t y;
	uint32_t x;
	float ax;
	float ay;

	gpu_scene_get_cube_vertices(cube_verts, GPU_SCENE_CUBE_VERTICES);
	bg = malloc((size_t)mw * mh * sizeof(uint32_t));
	fb[0] = malloc((size_t)mw * mh * sizeof(uint32_t));
	fb[1] = malloc((size_t)mw * mh * sizeof(uint32_t));
	fb[2] = malloc((size_t)mw * mh * sizeof(uint32_t));
	ref = malloc((size_t)mw * mh * sizeof(uint32_t));
	if (bg == NULL || fb[0] == NULL || fb[1] == NULL || fb[2] == NULL || ref == NULL) {
		free(bg); free(fb[0]); free(fb[1]); free(fb[2]); free(ref);
		return 1ULL;
	}

	for (y = 0U; y < mh; y++) {
		for (x = 0U; x < mw; x++) {
			bg[(size_t)y * mw + x] = 0xFF102030U | ((y & 0xFFU) << 8) | (x & 0xFFU);
			fb[0][(size_t)y * mw + x] = 0xDEADBEEFU;
			fb[1][(size_t)y * mw + x] = 0xCAFEBABEU;
			fb[2][(size_t)y * mw + x] = 0xFEEDFACEU;
		}
	}

	full_rect.x = 0U;
	full_rect.y = 0U;
	full_rect.width = mw;
	full_rect.height = mh;
	for (i = 0U; i < 3U; i++)
		prev_rect[i] = full_rect;

	front = 2U;
	step = 0U;
	total_diffs = 0ULL;
	for (f = 0U; f < 36U; f++) {
		if (f == 0U)
			step = 0U;
		else if (f < 18U)
			step += 1U;
		else
			step += 37U;

		ax = 0.45f + (float)step * 0.017f;
		ay = -0.62f + (float)step * 0.025f;
		back = (front + 1U) % 3U;
		target = fb[back];

		gpu_scene_compute_object_rect(cube_verts, GPU_SCENE_CUBE_VERTICES, mw, mh, ax, ay, &cur_rect);
		if (mutation_mode == 1 && f >= 3U) {
			copy_rect = cur_rect;
		} else if (mutation_mode == 2 && f >= 3U) {
			/* Use the rect drawn 2 frames ago instead of 3 frames ago. */
			gpu_scene_rect_union(&copy_rect, &prev_rect[(back + 1U) % 3U], &cur_rect);
		} else {
			gpu_scene_rect_union(&copy_rect, &prev_rect[back], &cur_rect);
		}

		model_copy_rect(target, bg, mw, &copy_rect);
		model_draw_object(target, mw, mh, cube_verts, GPU_SCENE_CUBE_VERTICES, ax, ay, 0xFF804020U + f, &cur_rect);
		prev_rect[back] = cur_rect;

		model_copy_rect(ref, bg, mw, &full_rect);
		model_draw_object(ref, mw, mh, cube_verts, GPU_SCENE_CUBE_VERTICES, ax, ay, 0xFF804020U + f, &full_rect);

		for (i = 0U; i < mw * mh; i++) {
			if (target[i] != ref[i])
				total_diffs++;
		}
		front = back;
	}

	free(bg);
	free(fb[0]);
	free(fb[1]);
	free(fb[2]);
	free(ref);
	return total_diffs;
}

static int
check_target2_diff_only(
	const uint32_t *cmds0,
	const uint32_t *cmds2,
	uint32_t count,
	const struct gpu_scene_layout *layout,
	int expect_copy_dst)
{
	uint32_t pos;
	uint32_t len0;
	uint32_t len2;
	uint32_t op0;
	uint32_t op2;
	uint32_t k;
	uint64_t va0;
	uint64_t va2;
	int rp_checked;
	int copy_checked;

	pos = 0U;
	rp_checked = 0;
	copy_checked = 0;
	while (pos < count) {
		op0 = GHCI_HEADER_OPCODE(cmds0[pos]);
		op2 = GHCI_HEADER_OPCODE(cmds2[pos]);
		len0 = GHCI_HEADER_DWORDS(cmds0[pos]);
		len2 = GHCI_HEADER_DWORDS(cmds2[pos]);
		if (op0 != op2 || len0 != len2 || len0 == 0U || len0 > count - pos) {
			fprintf(stderr, "target2 packet structure diverged at pos=%u\n", pos);
			return -1;
		}
		for (k = 0U; k < len0; k++) {
			if (op0 == GHCI_CMD_BEGIN_RENDER_PASS && (k == 1U || k == 2U))
				continue;
			if ((op0 == GHCI_CMD_COPY_BUFFER || op0 == GHCI_CMD_COPY_IMAGE) &&
			    (k == 3U || k == 4U))
				continue;
			if (cmds0[pos + k] != cmds2[pos + k]) {
				fprintf(stderr, "target2 unexpected dword diff at pos=%u+%u op=0x%x (0x%x vs 0x%x)\n",
					pos, k, op0, cmds0[pos + k], cmds2[pos + k]);
				return -1;
			}
		}
		if (op0 == GHCI_CMD_BEGIN_RENDER_PASS) {
			va0 = ((uint64_t)cmds0[pos + 2U] << 32) | cmds0[pos + 1U];
			va2 = ((uint64_t)cmds2[pos + 2U] << 32) | cmds2[pos + 1U];
			if (va0 != layout->res_va + GPU_SCENE_OFF_RP0 ||
			    va2 != layout->res_va + GPU_SCENE_OFF_RP2) {
				fprintf(stderr, "target2 RP descriptor VA mismatch (0x%llx vs 0x%llx)\n",
					(unsigned long long)va0, (unsigned long long)va2);
				return -1;
			}
			rp_checked++;
		} else if (op0 == GHCI_CMD_COPY_BUFFER || op0 == GHCI_CMD_COPY_IMAGE) {
			va0 = ((uint64_t)cmds0[pos + 4U] << 32) | cmds0[pos + 3U];
			va2 = ((uint64_t)cmds2[pos + 4U] << 32) | cmds2[pos + 3U];
			if (va0 != layout->color_va[0] || va2 != layout->color_va[2]) {
				fprintf(stderr, "target2 copy color VA mismatch (0x%llx vs 0x%llx)\n",
					(unsigned long long)va0, (unsigned long long)va2);
				return -1;
			}
			copy_checked++;
		}
		pos += len0;
	}

	if (rp_checked != 1 || copy_checked != expect_copy_dst) {
		fprintf(stderr, "target2 diff check counts wrong: rp=%d copy=%d (exp %d)\n",
			rp_checked, copy_checked, expect_copy_dst);
		return -1;
	}
	return 0;
}

static int
check_target2_resource_and_packets(
	const struct gpu_scene_layout *base_layout,
	const struct gpu_scene_rect *copy_rect,
	const struct gpu_scene_rect *render_rect)
{
	static uint8_t res3[GPU_SCENE_RES_SIZE];
	static uint8_t res3_orig[GPU_SCENE_RES_SIZE];
	struct gpu_scene_layout layout3;
	struct gpu_scene_edit_params p0;
	struct gpu_scene_edit_params p2;
	struct ghci_validate_ctx vctx;
	GhciRenderPassDesc rp0;
	GhciRenderPassDesc rp2;
	uint32_t base0[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t base2[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t edit0[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t edit2[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t n0;
	uint32_t n2;
	uint32_t e0;
	uint32_t e2;
	uint32_t s;
	uint32_t v;
	int l2_mode;
	int with_ts;
	int has_copy;
	int vret;

	/* Reject target 2 when color_va[2] is 0 (2-buffer layout). */
	for (s = 0U; s < 4U; s++) {
		if (build_scene(s, base2, base_layout, 2U, 0.45f, -0.62f) != 0U) {
			fprintf(stderr, "scene %u allowed target 2 with color_va[2]==0\n", s);
			return -1;
		}
	}

	layout3 = *base_layout;
	layout3.color_va[2] = TEST_FB2_VA;

	if (gpu_scene_fill_resources(res3, sizeof(res3), &layout3) != 0 ||
	    gpu_scene_fill_tex_resources(res3, sizeof(res3), &layout3) != 0) {
		fprintf(stderr, "3-buffer resource initialization failed\n");
		return -1;
	}
	memcpy(res3_orig, res3, sizeof(res3));

	/* Confirm RP2 differs from RP0 solely in color attachment 0 image_va. */
	memcpy(&rp0, res3 + GPU_SCENE_OFF_RP0, sizeof(rp0));
	memcpy(&rp2, res3 + GPU_SCENE_OFF_RP2, sizeof(rp2));
	if (rp0.colors[0].image_va != TEST_FB0_VA || rp2.colors[0].image_va != TEST_FB2_VA) {
		fprintf(stderr, "RP0/RP2 color_va mismatch\n");
		return -1;
	}
	rp2.colors[0].image_va = rp0.colors[0].image_va;
	if (memcmp(&rp0, &rp2, sizeof(rp0)) != 0) {
		fprintf(stderr, "RP2 differs from RP0 in fields other than color_va\n");
		return -1;
	}

	/* Verify variant resource editing patches and restores all 3 RP descriptors. */
	for (v = 0U; v < (uint32_t)GPU_SCENE_VARIANT_COUNT; v++) {
		if (check_resource_variant(res3, res3_orig, (enum gpu_scene_variant)v, 1) != 0)
			return -1;
	}

	/* Verify target 2 packets validate and differ from target 0 only in color/RP addresses. */
	for (l2_mode = 0; l2_mode <= 1; l2_mode++) {
		layout3.invalidate_l2 = l2_mode;
		memset(&vctx, 0, sizeof(vctx));
		vctx.is_v11 = (l2_mode != 0);
		vctx.dev_caps = GHCI_DEV_CAP_BLT;
		vctx.max_viewports = 1U;
		vctx.flat_addr_bits = 32U;
		vctx.host_limit = TEST_HOST_LIMIT;

		for (s = 0U; s < 4U; s++) {
			if (build_scene(s, base2, &layout3, 3U, 0.45f, -0.62f) != 0U) {
				fprintf(stderr, "scene %u allowed out-of-range target 3\n", s);
				return -1;
			}

			n0 = build_scene(s, base0, &layout3, 0U, 0.45f, -0.62f);
			n2 = build_scene(s, base2, &layout3, 2U, 0.45f, -0.62f);
			if (n0 == 0U || n2 != n0) {
				fprintf(stderr, "target2 base len mismatch scene %u (%u vs %u)\n", s, n2, n0);
				return -1;
			}
			vret = ghci_validate_packets_ctx(&vctx, base2, n2, true);
			if (vret != 0) {
				fprintf(stderr, "target2 base scene %u l2=%d failed validator: %d\n", s, l2_mode, vret);
				return -1;
			}
			if (check_target2_diff_only(base0, base2, n0, &layout3, 0) != 0)
				return -1;

			for (v = 0U; v < (uint32_t)GPU_SCENE_VARIANT_COUNT; v++) {
				has_copy = (v == (uint32_t)GPU_SCENE_VARIANT_COPY_BACKGROUND ||
					    v == (uint32_t)GPU_SCENE_VARIANT_COPY_NO_DEPTH ||
					    v == (uint32_t)GPU_SCENE_VARIANT_COPY_OBJECT ||
					    v == (uint32_t)GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) ? 1 : 0;
				for (with_ts = 0; with_ts <= 1; with_ts++) {
					memset(&p0, 0, sizeof(p0));
					p0.variant = (enum gpu_scene_variant)v;
					p0.bg_src_va = TEST_BG_VA;
					p0.color_dst_va = layout3.color_va[0];
					p0.copy_bytes = TEST_COPY_BYTES;
					p0.color_pitch = layout3.color_pitch;
					p0.copy_rect = *copy_rect;
					p0.render_rect = *render_rect;
					p0.write_timestamps = with_ts;
					p0.ts_base_va = layout3.res_va + GPU_SCENE_OFF_TIMESTAMPS;
					p0.ts_stride_bytes = GPU_SCENE_TIMESTAMP_STRIDE;

					p2 = p0;
					p2.color_dst_va = layout3.color_va[2];

					e0 = gpu_scene_edit_frame_cmds(edit0, GPU_SCENE_MAX_CMD_DWORDS, base0, n0, &p0);
					e2 = gpu_scene_edit_frame_cmds(edit2, GPU_SCENE_MAX_CMD_DWORDS, base2, n2, &p2);
					if (e0 == 0U || e2 != e0) {
						fprintf(stderr, "target2 edit len mismatch scene %u v=%u ts=%d\n",
							s, v, with_ts);
						return -1;
					}
					vret = ghci_validate_packets_ctx(&vctx, edit2, e2, true);
					if (vret != 0) {
						fprintf(stderr, "target2 edit scene %u v=%u ts=%d l2=%d failed validator: %d\n",
							s, v, with_ts, l2_mode, vret);
						return -1;
					}
					if (check_stream_properties(edit2, e2, s, (enum gpu_scene_variant)v,
								    with_ts, &layout3, 2U, copy_rect, render_rect) != 0)
						return -1;
					if (check_target2_diff_only(edit0, edit2, e0, &layout3, has_copy) != 0)
						return -1;
				}
			}
		}
	}

	return 0;
}

enum triple_sig_stage {
	SIG_NONE = 0,
	SIG_ON_SUBMIT,
	SIG_ON_WAIT,
	SIG_ON_FLIP
};

struct triple_loop_model {
	unsigned long max_frames;
	uint32_t on_screen;
	uint32_t pending_buf;
	unsigned long pending_frame;
	int flip_pending;
	int gpu_busy[3];
	unsigned long submit_count;
	unsigned long flip_count;
	unsigned long event_count;
	unsigned long finish_count;
	uint32_t vblank_seq;
	int have_prev_seq;
	uint32_t prev_seq;
	const uint32_t *delays;
	uint32_t delay_count;
	enum triple_sig_stage sig_stage;
	unsigned long sig_frame;
	int signaled;
	int violation;
	char violation_msg[128];
	struct gpu_scene_pace pace;
};

static int
model_should_stop(
	void *ctx,
	unsigned long submitted_frames)
{
	struct triple_loop_model *m;

	m = (struct triple_loop_model *)ctx;
	if (m->signaled != 0)
		return 1;
	if (m->max_frames > 0UL && submitted_frames >= m->max_frames)
		return 1;
	return 0;
}

static int
model_submit_frame(
	void *ctx,
	unsigned long frame_index,
	uint32_t target_index,
	int wait_gpu)
{
	struct triple_loop_model *m;

	m = (struct triple_loop_model *)ctx;
	if (target_index >= 3U) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg), "target %u out of range", target_index);
		return -1;
	}
	if (target_index == m->on_screen) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg),
			 "frame %lu submitted to on-screen buffer %u", frame_index, target_index);
		return -1;
	}
	if (m->flip_pending != 0 && target_index == m->pending_buf) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg),
			 "frame %lu submitted to pending-flip buffer %u", frame_index, target_index);
		return -1;
	}
	if (m->gpu_busy[target_index] != 0) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg),
			 "frame %lu submitted to GPU-busy buffer %u", frame_index, target_index);
		return -1;
	}
	if ((frame_index == 0UL && wait_gpu == 0) || (frame_index > 0UL && wait_gpu != 0)) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg),
			 "frame %lu unexpected wait_gpu=%d", frame_index, wait_gpu);
		return -1;
	}

	m->gpu_busy[target_index] = wait_gpu != 0 ? 0 : 1;
	m->submit_count++;
	if (m->sig_stage == SIG_ON_SUBMIT && frame_index == m->sig_frame)
		m->signaled = 1;
	return 0;
}

static int
model_wait_flip(
	void *ctx,
	unsigned long frame_index,
	uint32_t target_index)
{
	struct triple_loop_model *m;
	uint32_t step;

	m = (struct triple_loop_model *)ctx;
	if (m->flip_pending == 0 || m->pending_frame != frame_index || m->pending_buf != target_index) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg),
			 "wait_flip mismatch frame=%lu target=%u pending=%d(%lu,%u)",
			 frame_index, target_index, m->flip_pending, m->pending_frame, m->pending_buf);
		return -1;
	}

	step = 1U;
	if (m->delays != NULL && m->delay_count > 0U)
		step = m->delays[frame_index % m->delay_count];
	m->vblank_seq += step;

	gpu_scene_pace_add_frame(&m->pace,
				 m->have_prev_seq,
				 m->prev_seq,
				 m->vblank_seq,
				 100000,
				 50000,
				 0,
				 30000,
				 (int64_t)step * 16800000LL);
	m->have_prev_seq = 1;
	m->prev_seq = m->vblank_seq;

	/* Kernel waited on the framebuffer's GPU write fence before scanning out. */
	m->gpu_busy[target_index] = 0;
	m->on_screen = target_index;
	m->flip_pending = 0;
	m->event_count++;
	if (m->sig_stage == SIG_ON_WAIT && frame_index == m->sig_frame)
		m->signaled = 1;
	return 0;
}

static int
model_issue_flip(
	void *ctx,
	unsigned long frame_index,
	uint32_t target_index)
{
	struct triple_loop_model *m;

	m = (struct triple_loop_model *)ctx;
	if (m->flip_pending != 0) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg),
			 "EBUSY: frame %lu flipped before flip %lu event arrived",
			 frame_index, m->pending_frame);
		return -EBUSY;
	}
	if (target_index >= 3U) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg), "flip target %u out of range", target_index);
		return -1;
	}

	m->flip_pending = 1;
	m->pending_frame = frame_index;
	m->pending_buf = target_index;
	m->flip_count++;
	if (m->sig_stage == SIG_ON_FLIP && frame_index == m->sig_frame)
		m->signaled = 1;
	return 0;
}

static int
model_finish_gpu(
	void *ctx,
	unsigned long frame_index,
	uint32_t target_index)
{
	struct triple_loop_model *m;

	(void)frame_index;
	m = (struct triple_loop_model *)ctx;
	if (m->flip_pending != 0) {
		m->violation = 1;
		snprintf(m->violation_msg, sizeof(m->violation_msg), "finish_gpu called with pending flip");
		return -1;
	}
	m->gpu_busy[target_index] = 0;
	m->finish_count++;
	return 0;
}

static int
run_triple_scenario(
	const char *label,
	unsigned long max_frames,
	const uint32_t *delays,
	uint32_t delay_count,
	enum triple_sig_stage sig_stage,
	unsigned long sig_frame,
	int start_signaled,
	unsigned long expect_frames)
{
	struct triple_loop_model m;
	struct gpu_scene_triple_ops ops;
	unsigned long completed;
	uint32_t last_target;
	int ret;

	memset(&m, 0, sizeof(m));
	m.max_frames = max_frames;
	m.on_screen = 2U;
	m.delays = delays;
	m.delay_count = delay_count;
	m.sig_stage = sig_stage;
	m.sig_frame = sig_frame;
	m.signaled = start_signaled;
	gpu_scene_pace_reset(&m.pace);

	ops.should_stop = model_should_stop;
	ops.submit_frame = model_submit_frame;
	ops.wait_flip = model_wait_flip;
	ops.issue_flip = model_issue_flip;
	ops.finish_gpu = model_finish_gpu;

	completed = 0UL;
	last_target = 99U;
	ret = gpu_scene_run_triple_loop(&ops, &m, &completed, &last_target);
	if (ret != 0 || m.violation != 0) {
		fprintf(stderr, "triple scenario %s failed: ret=%d violation=%d (%s)\n",
			label, ret, m.violation, m.violation_msg);
		return -1;
	}
	if (completed != expect_frames ||
	    m.submit_count != expect_frames ||
	    m.flip_count != expect_frames ||
	    m.event_count != expect_frames ||
	    m.flip_pending != 0 ||
	    m.gpu_busy[0] != 0 || m.gpu_busy[1] != 0 || m.gpu_busy[2] != 0) {
		fprintf(stderr, "triple scenario %s postcondition mismatch (completed=%lu exp=%lu pending=%d)\n",
			label, completed, expect_frames, m.flip_pending);
		return -1;
	}
	if (expect_frames > 0UL) {
		uint32_t exp_last = (uint32_t)((expect_frames - 1UL) % 3UL);
		if (last_target != exp_last || m.on_screen != exp_last || m.finish_count != 1UL) {
			fprintf(stderr, "triple scenario %s final target mismatch (%u vs %u, finish=%lu)\n",
				label, last_target, exp_last, m.finish_count);
			return -1;
		}
		if (m.pace.frames != expect_frames ||
		    m.pace.intervals_1 + m.pace.intervals_2 + m.pace.intervals_3p != expect_frames - 1UL) {
			fprintf(stderr, "triple scenario %s pace interval sum mismatch\n", label);
			return -1;
		}
	} else {
		if (m.finish_count != 0UL) {
			fprintf(stderr, "triple scenario %s unexpected finish_gpu on 0 frames\n", label);
			return -1;
		}
	}

	return 0;
}

static int
check_triple_loop_and_mutations(void)
{
	static const uint32_t delayed_vblanks[6] = { 1U, 2U, 3U, 5U, 1U, 2U };
	struct triple_loop_model m;
	struct gpu_scene_triple_ops ops;
	unsigned long completed;
	uint32_t last_target;
	unsigned long f;
	int ret;

	/* Positive scenarios on the production gpu_scene_run_triple_loop. */
	if (run_triple_scenario("steady-24", 24UL, NULL, 0U, SIG_NONE, 0UL, 0, 24UL) != 0)
		return -1;
	if (run_triple_scenario("delayed-18", 18UL, delayed_vblanks, 6U, SIG_NONE, 0UL, 0, 18UL) != 0)
		return -1;
	if (run_triple_scenario("one-frame", 1UL, NULL, 0U, SIG_NONE, 0UL, 0, 1UL) != 0)
		return -1;
	if (run_triple_scenario("two-frames", 2UL, NULL, 0U, SIG_NONE, 0UL, 0, 2UL) != 0)
		return -1;
	if (run_triple_scenario("signal-on-submit", 20UL, delayed_vblanks, 6U, SIG_ON_SUBMIT, 4UL, 0, 5UL) != 0)
		return -1;
	if (run_triple_scenario("signal-on-wait", 20UL, delayed_vblanks, 6U, SIG_ON_WAIT, 4UL, 0, 6UL) != 0)
		return -1;
	if (run_triple_scenario("signal-on-flip", 20UL, delayed_vblanks, 6U, SIG_ON_FLIP, 5UL, 0, 6UL) != 0)
		return -1;
	if (run_triple_scenario("signal-before-start", 20UL, NULL, 0U, SIG_NONE, 0UL, 1, 0UL) != 0)
		return -1;

	ops.should_stop = model_should_stop;
	ops.submit_frame = model_submit_frame;
	ops.wait_flip = model_wait_flip;
	ops.issue_flip = model_issue_flip;
	ops.finish_gpu = model_finish_gpu;

	/* Mutation 1: issue flip N before receiving flip N-1 event (must hit EBUSY). */
	memset(&m, 0, sizeof(m));
	m.on_screen = 2U;
	ret = model_submit_frame(&m, 0UL, 0U, 1);
	if (ret == 0)
		ret = model_issue_flip(&m, 0UL, 0U);
	if (ret == 0)
		ret = model_submit_frame(&m, 1UL, 1U, 0);
	if (ret == 0)
		ret = model_issue_flip(&m, 1UL, 1U);
	if (ret != -EBUSY || m.violation == 0) {
		fprintf(stderr, "mutation 1 (flip before previous event) was not caught\n");
		return -1;
	}

	/* Mutation 2: submit to on-screen buffer (wrong initial CRTC buffer 0). */
	memset(&m, 0, sizeof(m));
	m.max_frames = 4UL;
	m.on_screen = 0U;
	ret = gpu_scene_run_triple_loop(&ops, &m, &completed, &last_target);
	if (ret == 0 || m.violation == 0) {
		fprintf(stderr, "mutation 2 (submit to on-screen buffer) was not caught\n");
		return -1;
	}

	/* Mutation 3: submit to buffer currently pending flip. */
	memset(&m, 0, sizeof(m));
	m.on_screen = 2U;
	ret = model_submit_frame(&m, 0UL, 0U, 1);
	if (ret == 0)
		ret = model_issue_flip(&m, 0UL, 0U);
	if (ret == 0)
		ret = model_submit_frame(&m, 1UL, 0U, 0);
	if (ret == 0 || m.violation == 0) {
		fprintf(stderr, "mutation 3 (submit to pending-flip buffer) was not caught\n");
		return -1;
	}

	/* Mutation 4: 2-buffer target cycling (N % 2) inside 3-buffer pipelined order. */
	memset(&m, 0, sizeof(m));
	m.on_screen = 0U;
	ret = 0;
	for (f = 0UL; f < 4UL && ret == 0; f++) {
		uint32_t t = (uint32_t)((f + 1UL) % 2UL);
		ret = model_submit_frame(&m, f, t, f == 0UL ? 1 : 0);
		if (ret == 0 && f > 0UL)
			ret = model_wait_flip(&m, f - 1UL, (uint32_t)(f % 2UL));
		if (ret == 0)
			ret = model_issue_flip(&m, f, t);
	}
	if (ret == 0 || m.violation == 0) {
		fprintf(stderr, "mutation 4 (2-buffer modulo in pipelined loop) was not caught\n");
		return -1;
	}

	/* Mutation 5: stop without draining final pending flip and GPU completion. */
	memset(&m, 0, sizeof(m));
	m.on_screen = 2U;
	ret = model_submit_frame(&m, 0UL, 0U, 1);
	if (ret == 0)
		ret = model_issue_flip(&m, 0UL, 0U);
	if (ret == 0)
		ret = model_submit_frame(&m, 1UL, 1U, 0);
	if (ret == 0)
		ret = model_wait_flip(&m, 0UL, 0U);
	if (ret == 0)
		ret = model_issue_flip(&m, 1UL, 1U);
	if (ret != 0 || m.flip_pending == 0 || m.gpu_busy[1] == 0) {
		fprintf(stderr, "mutation 5 (undrained exit state) did not trigger pending/busy state\n");
		return -1;
	}

	return 0;
}

static int
check_pace_accounting(void)
{
	struct gpu_scene_pace pace;

	gpu_scene_pace_reset(&pace);
	/* First frame does not count toward interval buckets. */
	gpu_scene_pace_add_frame(&pace, 0, 0U, 0xFFFFFFFEU, 100, 200, 300, 400, 500);
	/* Wraparound delta = 1 (0xFFFFFFFE -> 0xFFFFFFFF). */
	gpu_scene_pace_add_frame(&pace, 1, 0xFFFFFFFEU, 0xFFFFFFFFU, 100, 200, 0, 400, 500);
	/* Wraparound delta = 2 (0xFFFFFFFF -> 1). */
	gpu_scene_pace_add_frame(&pace, 1, 0xFFFFFFFFU, 1U, 100, 200, 0, 400, 500);
	/* Delta = 4 (1 -> 5) -> 3+ bucket. */
	gpu_scene_pace_add_frame(&pace, 1, 1U, 5U, 100, 200, 0, 400, 500);

	if (pace.frames != 4UL ||
	    pace.intervals_1 != 1UL ||
	    pace.intervals_2 != 1UL ||
	    pace.intervals_3p != 1UL ||
	    pace.build_ns != 400 ||
	    pace.submit_ns != 800 ||
	    pace.gpu_wait_ns != 300 ||
	    pace.flip_ns != 1600 ||
	    pace.event_wait_ns != 2000) {
		fprintf(stderr, "pace accounting mismatch\n");
		return -1;
	}
	return 0;
}

static int
check_mem_bench_streams(
	const struct ghci_validate_ctx *vctx,
	const struct gpu_scene_layout *layout,
	int l2_mode)
{
	static const uint32_t mem_sizes[5] = { 4096U, 16384U, 65536U, 262144U, 1228800U };
	static const uint32_t mem_offs[3] = { 0U, 64U, 4096U };
	struct gpu_scene_mem_params mp;
	uint32_t cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t op_i;
	uint32_t sz_i;
	uint32_t off_i;
	uint32_t rows;
	uint32_t edit_n;
	uint32_t expect_n;
	uint32_t ts_off;
	int vret;

	for (op_i = 0U; op_i < (uint32_t)GPU_SCENE_MEM_OP_COUNT; op_i++) {
		for (sz_i = 0U; sz_i < 5U; sz_i++) {
			for (off_i = 0U; off_i < 3U; off_i++) {
				if (op_i == (uint32_t)GPU_SCENE_MEM_OP_EMPTY && (sz_i != 0U || off_i != 0U))
					continue;
				if (op_i == (uint32_t)GPU_SCENE_MEM_OP_RECT && off_i != 0U)
					continue;
				if ((op_i == (uint32_t)GPU_SCENE_MEM_OP_FILL || op_i == (uint32_t)GPU_SCENE_MEM_OP_COPY) &&
				    sz_i != 4U && off_i != 0U)
					continue;

				rows = (mem_sizes[sz_i] + 1280U) / 2560U;
				if (rows == 0U)
					rows = 1U;

				memset(&mp, 0, sizeof(mp));
				mp.op = (enum gpu_scene_mem_op)op_i;
				mp.src_va = TEST_BG_VA;
				mp.dst_va = layout->color_va[0] + mem_offs[off_i];
				mp.size_bytes = mem_sizes[sz_i];
				mp.fill_pattern = 0x5A5A1234U;
				mp.rect_pitch = 2560U;
				mp.rect_width = 640U;
				mp.rect_height = rows;
				mp.ts0_va = layout->res_va + GPU_SCENE_OFF_TIMESTAMPS;
				mp.ts1_va = layout->res_va + GPU_SCENE_OFF_TIMESTAMPS + GPU_SCENE_TIMESTAMP_STRIDE;
				mp.invalidate_l2 = l2_mode;

				edit_n = gpu_scene_build_mem_bench_cmds(cmds, GPU_SCENE_MAX_CMD_DWORDS, &mp);
				expect_n = (l2_mode != 0 ? 4U : 0U) + 4U + 4U + 4U + 4U;
				if (op_i == (uint32_t)GPU_SCENE_MEM_OP_FILL)
					expect_n += 5U;
				else if (op_i == (uint32_t)GPU_SCENE_MEM_OP_COPY)
					expect_n += 8U;
				else if (op_i == (uint32_t)GPU_SCENE_MEM_OP_RECT)
					expect_n += 11U;
				if (edit_n != expect_n) {
					fprintf(stderr, "mem bench op=%s l2=%d got %u dwords, expected %u\n",
						gpu_scene_mem_op_name(mp.op), l2_mode, edit_n, expect_n);
					return -1;
				}

				/* Check ts0, WAIT_IDLE barrier (src BLT), and ts1 ordering. */
				ts_off = (l2_mode != 0) ? 4U : 0U;
				if (GHCI_HEADER_OPCODE(cmds[ts_off]) != GHCI_CMD_WRITE_TIMESTAMP ||
				    cmds[ts_off + 3U] != GHCI_TIMESTAMP_STAGE_BOTTOM) {
					fprintf(stderr, "mem bench missing leading BOTTOM ts0\n");
					return -1;
				}
				if (GHCI_HEADER_OPCODE(cmds[edit_n - 12U]) != GHCI_CMD_BARRIER ||
				    cmds[edit_n - 11U] != GHCI_STAGE_BLT ||
				    cmds[edit_n - 9U] != GHCI_BARRIER_FLAG_WAIT_IDLE) {
					fprintf(stderr, "mem bench missing BLT WAIT_IDLE barrier before ts1\n");
					return -1;
				}
				if (GHCI_HEADER_OPCODE(cmds[edit_n - 8U]) != GHCI_CMD_WRITE_TIMESTAMP ||
				    cmds[edit_n - 5U] != GHCI_TIMESTAMP_STAGE_BOTTOM) {
					fprintf(stderr, "mem bench missing trailing BOTTOM ts1\n");
					return -1;
				}

				vret = ghci_validate_packets_ctx(vctx, cmds, edit_n, true);
				if (vret != 0) {
					fprintf(stderr, "mem bench op=%s sz=%u off=%u l2=%d failed validator: %d\n",
						gpu_scene_mem_op_name(mp.op), mem_sizes[sz_i], mem_offs[off_i], l2_mode, vret);
					return -1;
				}
			}
		}
	}

	return 0;
}

int
main(void)
{
	static uint8_t res[GPU_SCENE_RES_SIZE];
	static uint8_t res_orig[GPU_SCENE_RES_SIZE];
	struct gpu_scene_layout layout;
	struct gpu_scene_edit_params params;
	struct gpu_scene_rect test_copy_rect;
	struct gpu_scene_rect test_render_rect;
	struct ghci_validate_ctx vctx;
	uint32_t base_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t edit_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint64_t ts_vals[GPU_SCENE_TIMESTAMP_COUNT];
	uint64_t model_diffs;
	uint32_t base_n;
	uint32_t edit_n;
	uint32_t s;
	uint32_t v;
	uint32_t target;
	uint32_t i;
	int l2_mode;
	int with_ts;
	int vret;

	memset(&layout, 0, sizeof(layout));
	layout.color_va[0] = TEST_FB0_VA;
	layout.color_va[1] = TEST_FB1_VA;
	layout.depth_va = TEST_DEPTH_VA;
	layout.res_va = TEST_RES_VA;
	layout.width = TEST_WIDTH;
	layout.height = TEST_HEIGHT;
	layout.color_pitch = TEST_PITCH;
	layout.depth_pitch = TEST_PITCH;
	layout.color_format = GHCI_FMT_B8G8R8A8_UNORM;
	layout.depth_format = GHCI_FMT_D24_UNORM_S8_UINT;
	layout.invalidate_l2 = 0;
	layout.use_backface_cull = 1;

	test_copy_rect.x = 128U;
	test_copy_rect.y = 60U;
	test_copy_rect.width = 384U;
	test_copy_rect.height = 360U;
	test_render_rect.x = 144U;
	test_render_rect.y = 72U;
	test_render_rect.width = 352U;
	test_render_rect.height = 336U;

	if (check_baseline_hashes(&layout) != 0)
		return 1;

	if (check_existing_variant_hashes(&layout) != 0)
		return 1;

	if (gpu_scene_fill_resources(res, sizeof(res), &layout) != 0 ||
	    gpu_scene_fill_tex_resources(res, sizeof(res), &layout) != 0) {
		fprintf(stderr, "resource initialization failed\n");
		return 1;
	}
	memcpy(res_orig, res, sizeof(res));

	if (check_bounds_and_union(res, &layout) != 0)
		return 1;

	model_diffs = run_cpu_double_buffer_model(0);
	if (model_diffs != 0ULL) {
		fprintf(stderr, "CPU double-buffer model had %llu stale diffs\n",
			(unsigned long long)model_diffs);
		return 1;
	}
	model_diffs = run_cpu_double_buffer_model(1);
	if (model_diffs == 0ULL) {
		fprintf(stderr, "CPU double-buffer mutation (forgetting prev_rect) failed to detect stale pixels\n");
		return 1;
	}

	model_diffs = run_cpu_triple_buffer_model(0);
	if (model_diffs != 0ULL) {
		fprintf(stderr, "CPU triple-buffer model had %llu stale diffs\n",
			(unsigned long long)model_diffs);
		return 1;
	}
	model_diffs = run_cpu_triple_buffer_model(1);
	if (model_diffs == 0ULL) {
		fprintf(stderr, "CPU triple-buffer mutation (forgetting prev_rect) failed to detect stale pixels\n");
		return 1;
	}
	model_diffs = run_cpu_triple_buffer_model(2);
	if (model_diffs == 0ULL) {
		fprintf(stderr, "CPU triple-buffer mutation (2-frames-ago rect) failed to detect stale pixels\n");
		return 1;
	}

	for (v = 0U; v < (uint32_t)GPU_SCENE_VARIANT_COUNT; v++) {
		if (check_resource_variant(res, res_orig, (enum gpu_scene_variant)v, 0) != 0)
			return 1;
	}

	if (check_target2_resource_and_packets(&layout, &test_copy_rect, &test_render_rect) != 0)
		return 1;

	if (check_triple_loop_and_mutations() != 0)
		return 1;

	if (check_pace_accounting() != 0)
		return 1;

	if (gpu_scene_clear_timestamps(res, sizeof(res)) != 0 ||
	    gpu_scene_read_timestamps(res, sizeof(res), ts_vals) != 0) {
		fprintf(stderr, "timestamp clear/read failed\n");
		return 1;
	}
	for (i = 0U; i < GPU_SCENE_TIMESTAMP_COUNT; i++) {
		if (ts_vals[i] != 0ULL) {
			fprintf(stderr, "cleared timestamp %u was nonzero\n", i);
			return 1;
		}
	}

	for (l2_mode = 0; l2_mode <= 1; l2_mode++) {
		layout.invalidate_l2 = l2_mode;
		memset(&vctx, 0, sizeof(vctx));
		vctx.is_v11 = (l2_mode != 0);
		vctx.dev_caps = GHCI_DEV_CAP_BLT;
		vctx.max_viewports = 1U;
		vctx.flat_addr_bits = 32U;
		vctx.host_limit = TEST_HOST_LIMIT;

		for (s = 0U; s < 4U; s++) {
			target = s & 1U;
			base_n = build_scene(s, base_cmds, &layout, target, 0.45f, -0.62f);
			if (base_n == 0U || base_n > GPU_SCENE_MAX_CMD_DWORDS) {
				fprintf(stderr, "build_scene %u failed\n", s);
				return 1;
			}
			vret = ghci_validate_packets_ctx(&vctx, base_cmds, base_n, true);
			if (vret != 0) {
				fprintf(stderr, "base scene %u failed validator: %d\n", s, vret);
				return 1;
			}

			for (v = 0U; v < (uint32_t)GPU_SCENE_VARIANT_COUNT; v++) {
				for (with_ts = 0; with_ts <= 1; with_ts++) {
					memset(&params, 0, sizeof(params));
					params.variant = (enum gpu_scene_variant)v;
					params.bg_src_va = TEST_BG_VA;
					params.color_dst_va = layout.color_va[target];
					params.copy_bytes = TEST_COPY_BYTES;
					params.color_pitch = layout.color_pitch;
					params.copy_rect = test_copy_rect;
					params.render_rect = test_render_rect;
					params.write_timestamps = with_ts;
					params.ts_base_va = layout.res_va + GPU_SCENE_OFF_TIMESTAMPS;
					params.ts_stride_bytes = GPU_SCENE_TIMESTAMP_STRIDE;

					edit_n = gpu_scene_edit_frame_cmds(edit_cmds,
									   GPU_SCENE_MAX_CMD_DWORDS,
									   base_cmds,
									   base_n,
									   &params);
					if (edit_n == 0U || edit_n > GPU_SCENE_MAX_CMD_DWORDS) {
						fprintf(stderr, "edit failed scene %u variant %u ts %d\n",
							s, v, with_ts);
						return 1;
					}

					if (v == (uint32_t)GPU_SCENE_VARIANT_FULL && with_ts == 0) {
						if (edit_n != base_n ||
						    memcmp(edit_cmds, base_cmds, (size_t)base_n * sizeof(uint32_t)) != 0) {
							fprintf(stderr, "full variant without timestamps altered packets\n");
							return 1;
						}
					}

					vret = ghci_validate_packets_ctx(&vctx, edit_cmds, edit_n, true);
					if (vret != 0) {
						fprintf(stderr, "validator rejected scene %u variant %s ts %d l2 %d: %d\n",
							s, gpu_scene_variant_name((enum gpu_scene_variant)v),
							with_ts, l2_mode, vret);
						return 1;
					}

					if (check_stream_properties(edit_cmds, edit_n, s,
								    (enum gpu_scene_variant)v,
								    with_ts, &layout, target,
								    &test_copy_rect, &test_render_rect) != 0)
						return 1;
				}
			}

			/* Validate the one-time background-capture stream too. */
			base_n = build_scene(s, base_cmds, &layout, 0U, 0.45f, -0.62f);
			edit_n = gpu_scene_build_bg_capture_cmds(edit_cmds,
								 GPU_SCENE_MAX_CMD_DWORDS,
								 base_cmds,
								 base_n,
								 layout.color_va[0],
								 TEST_BG_VA,
								 TEST_COPY_BYTES);
			if (edit_n == 0U || edit_n > GPU_SCENE_MAX_CMD_DWORDS) {
				fprintf(stderr, "bg capture build failed for scene %u\n", s);
				return 1;
			}
			vret = ghci_validate_packets_ctx(&vctx, edit_cmds, edit_n, true);
			if (vret != 0) {
				fprintf(stderr, "bg capture failed validator for scene %u: %d\n", s, vret);
				return 1;
			}
		}

		/* Validate the standalone background-prime buffer copy stream. */
		edit_n = gpu_scene_build_copy_buffer_cmds(edit_cmds,
							  GPU_SCENE_MAX_CMD_DWORDS,
							  TEST_BG_VA,
							  layout.color_va[0],
							  TEST_COPY_BYTES);
		if (edit_n != 12U) {
			fprintf(stderr, "prime copy buffer build returned %u dwords\n", edit_n);
			return 1;
		}
		vret = ghci_validate_packets_ctx(&vctx, edit_cmds, edit_n, true);
		if (vret != 0) {
			fprintf(stderr, "prime copy buffer failed validator (l2=%d): %d\n", l2_mode, vret);
			return 1;
		}

		/* Validate standalone fill-buffer poison stream and all --profile-mem streams. */
		edit_n = gpu_scene_build_fill_buffer_cmds(edit_cmds,
							  GPU_SCENE_MAX_CMD_DWORDS,
							  layout.color_va[0],
							  TEST_COPY_BYTES,
							  0xD00D1234U);
		if (edit_n != 9U) {
			fprintf(stderr, "fill buffer build returned %u dwords\n", edit_n);
			return 1;
		}
		vret = ghci_validate_packets_ctx(&vctx, edit_cmds, edit_n, true);
		if (vret != 0) {
			fprintf(stderr, "fill buffer failed validator (l2=%d): %d\n", l2_mode, vret);
			return 1;
		}

		if (check_mem_bench_streams(&vctx, &layout, l2_mode) != 0)
			return 1;
	}

	/* Negative flat-span check: an address past host_limit must fail with -ERANGE. */
	memset(&vctx, 0, sizeof(vctx));
	vctx.is_v11 = false;
	vctx.dev_caps = GHCI_DEV_CAP_BLT;
	vctx.max_viewports = 1U;
	vctx.flat_addr_bits = 32U;
	vctx.host_limit = TEST_HOST_LIMIT;
	layout.invalidate_l2 = 0;
	base_n = build_scene(0U, base_cmds, &layout, 0U, 0.45f, -0.62f);
	memset(&params, 0, sizeof(params));
	params.variant = GPU_SCENE_VARIANT_COPY_BACKGROUND;
	params.bg_src_va = TEST_HOST_LIMIT;
	params.color_dst_va = layout.color_va[0];
	params.copy_bytes = TEST_COPY_BYTES;
	edit_n = gpu_scene_edit_frame_cmds(edit_cmds, GPU_SCENE_MAX_CMD_DWORDS, base_cmds, base_n, &params);
	if (edit_n == 0U) {
		fprintf(stderr, "negative test edit unexpectedly failed\n");
		return 1;
	}
	vret = ghci_validate_packets_ctx(&vctx, edit_cmds, edit_n, true);
	if (vret != -ERANGE) {
		fprintf(stderr, "expected -ERANGE for out-of-limit COPY_BUFFER flat span, got %d\n", vret);
		return 1;
	}

	/* Negative flat-span check for CMD_COPY_IMAGE past host_limit. */
	memset(&params, 0, sizeof(params));
	params.variant = GPU_SCENE_VARIANT_COPY_OBJECT;
	params.bg_src_va = TEST_HOST_LIMIT;
	params.color_dst_va = layout.color_va[0];
	params.color_pitch = layout.color_pitch;
	params.copy_rect = test_copy_rect;
	params.render_rect = test_render_rect;
	edit_n = gpu_scene_edit_frame_cmds(edit_cmds, GPU_SCENE_MAX_CMD_DWORDS, base_cmds, base_n, &params);
	if (edit_n == 0U) {
		fprintf(stderr, "negative COPY_IMAGE edit unexpectedly failed\n");
		return 1;
	}
	vret = ghci_validate_packets_ctx(&vctx, edit_cmds, edit_n, true);
	if (vret != -ERANGE) {
		fprintf(stderr, "expected -ERANGE for out-of-limit COPY_IMAGE flat span, got %d\n", vret);
		return 1;
	}

	/* Negative flat-span check for CMD_FILL_BUFFER past host_limit. */
	edit_n = gpu_scene_build_fill_buffer_cmds(edit_cmds,
						  GPU_SCENE_MAX_CMD_DWORDS,
						  TEST_HOST_LIMIT,
						  4096U,
						  0x12345678U);
	if (edit_n == 0U) {
		fprintf(stderr, "negative FILL_BUFFER build unexpectedly failed\n");
		return 1;
	}
	vret = ghci_validate_packets_ctx(&vctx, edit_cmds, edit_n, true);
	if (vret != -ERANGE) {
		fprintf(stderr, "expected -ERANGE for out-of-limit FILL_BUFFER flat span, got %d\n", vret);
		return 1;
	}

	printf("test-gpu-scene-edit: PASS\n");
	return 0;
}
CODE
	setup "$hostcc" -O2 -Wall -Wextra -Werror \
		-I"$here" -I"$ghci_src/include" -I"$ghci_src/drivers/linux-dri" \
		"$work/test-gpu-scene-edit.c" \
		"$here/gpu-scene-render.c" "$here/gpu-scene-edit.c" "$here/gpu-scene-ref.c" \
		-lm -o "$work/test-gpu-scene-edit"
	run "gpu-scene packet edit and validator checks" "$work/test-gpu-scene-edit"
fi

echo "test-checks: OK ($checks checks)"
