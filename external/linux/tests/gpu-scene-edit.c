/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DRM-independent GHCI command-stream editor and resource-descriptor patcher
 * for gpu-scene profiling variants, GPU timestamps, and background-buffer copy.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ghci_cmd.h"
#include "gpu-scene-edit.h"
#include "gpu-scene-render.h"

#define RP_BEGIN_DWORDS			10U
#define SCISSOR_DWORDS			5U
#define RP_CLEAR_COLOR0_BIT		(1U << 0)
#define RP_CLEAR_DEPTH_STENCIL_BITS	((1U << 8) | (1U << 9))
#define RP_COLOR_LOAD_OP_MASK		0x03U
#define RP_DEPTH_STENCIL_LOAD_OP_MASK	0x33U
#define INVALID_PACKET_POS		0xFFFFFFFFU
#define COPY_BG_BARRIER_DST_STAGES	(GHCI_STAGE_ROP | GHCI_STAGE_FS | GHCI_STAGE_VS | GHCI_STAGE_VF)
#define COPY_BG_BARRIER_FLAGS		(GHCI_BARRIER_FLAG_WAIT_IDLE | \
					 GHCI_BARRIER_FLAG_FLUSH_L1_DATA | \
					 GHCI_BARRIER_FLAG_INVAL_L1_DATA | \
					 GHCI_BARRIER_FLAG_FLUSH_L2)

/*
 * Bounded command-packet writer targeting a caller-provided dword array.
 *
 * Records overflow instead of writing past capacity so callers receive a clean
 * zero-dword error indication.
 */
struct edit_writer {
	uint32_t *dwords;
	uint32_t capacity;
	uint32_t count;
	int overflow;
};

/*
 * Structural offsets discovered by pre-scanning an input frame command stream.
 *
 * Locates the final post-render-pass flush barrier and validates that a
 * complete render pass with at least background and object draws is present.
 */
struct stream_scan {
	uint32_t begin_rp_count;
	uint32_t end_rp_count;
	uint32_t scissor_count;
	uint32_t draw_count;
	uint32_t flush_barrier_pos;
	uint32_t rp_width;
	uint32_t rp_height;
};

static void writer_append(struct edit_writer *writer, const void *packet, uint32_t dwords);
static void writer_emit_fill_buffer(struct edit_writer *writer, uint64_t dst_va, uint32_t size_bytes, uint32_t pattern_data);
static void writer_emit_copy_buffer(struct edit_writer *writer, uint64_t src_va, uint64_t dst_va, uint32_t size_bytes);
static void writer_emit_copy_image(struct edit_writer *writer, uint64_t src_va, uint64_t dst_va, uint32_t pitch_bytes, const struct gpu_scene_rect *rect);
static void writer_emit_barrier(struct edit_writer *writer, uint32_t src_stage, uint32_t dst_stage, uint32_t flags);
static void writer_emit_timestamp(struct edit_writer *writer, uint64_t dst_va);
static int is_draw_opcode(uint32_t opcode);
static int rect_fits_bounds(const struct gpu_scene_rect *rect, uint32_t max_w, uint32_t max_h);
static int scan_frame_stream(const uint32_t *in_dwords, uint32_t in_count, struct stream_scan *scan);
static uint8_t read_res_u8(const uint8_t *res_cpu, size_t offset);
static void write_res_u8(uint8_t *res_cpu, size_t offset, uint8_t value);
static uint32_t read_res_u32(const uint8_t *res_cpu, size_t offset);
static void write_res_u32(uint8_t *res_cpu, size_t offset, uint32_t value);

/*
 * Returns the canonical command-line and log name for one scene variant.
 *
 * Returns "unknown" when the enum value is outside the defined variants.
 */
const char *
gpu_scene_variant_name(
	enum gpu_scene_variant variant)
{
	/* Map each defined variant identifier to its fixed token name. */
	switch (variant) {
	case GPU_SCENE_VARIANT_FULL:
		return "full";
	case GPU_SCENE_VARIANT_CLEARS:
		return "clears";
	case GPU_SCENE_VARIANT_BACKGROUND:
		return "background";
	case GPU_SCENE_VARIANT_OBJECT:
		return "object";
	case GPU_SCENE_VARIANT_NO_COLOR_CLEAR:
		return "no-color-clear";
	case GPU_SCENE_VARIANT_NO_DEPTH:
		return "no-depth";
	case GPU_SCENE_VARIANT_COPY_BACKGROUND:
		return "copy-background";
	case GPU_SCENE_VARIANT_COPY_NO_DEPTH:
		return "copy-no-depth";
	case GPU_SCENE_VARIANT_COPY_OBJECT:
		return "copy-object";
	case GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH:
		return "copy-object-no-depth";
	default:
		return "unknown";
	}
}

/*
 * Returns the canonical log name for one --profile-mem operation.
 *
 * Returns "unknown" when the enum value is outside the defined operations.
 */
const char *
gpu_scene_mem_op_name(
	enum gpu_scene_mem_op op)
{
	/* Map each defined memory operation to its fixed token name. */
	switch (op) {
	case GPU_SCENE_MEM_OP_EMPTY:
		return "empty";
	case GPU_SCENE_MEM_OP_FILL:
		return "fill";
	case GPU_SCENE_MEM_OP_COPY:
		return "copy";
	case GPU_SCENE_MEM_OP_RECT:
		return "rect";
	default:
		return "unknown";
	}
}

/*
 * Edits one frame's GHCI command stream according to the requested variant
 * and optional GPU timestamp instrumentation.
 *
 * Returns the number of output dwords written, or 0 on invalid arguments,
 * malformed input packets, or output buffer overflow.
 */
uint32_t
gpu_scene_edit_frame_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const uint32_t *in_dwords,
	uint32_t in_count,
	const struct gpu_scene_edit_params *params)
{
	struct edit_writer writer;
	struct stream_scan scan;
	uint32_t rp_pkt[RP_BEGIN_DWORDS];
	GhciCmdSetScissor scissor_pkt;
	uint32_t pos;
	uint32_t len;
	uint32_t op;
	uint32_t draw_index;
	uint32_t ts_emitted;
	uint64_t ts_va;
	int omit_bg_draw;
	int omit_obj_draws;
	int clear_color_off;
	int clear_depth_off;
	int insert_copy_bg;
	int insert_copy_rect;
	int edit_render_rect;
	int scan_ret;
	int copy_ok;
	int render_ok;
	int is_draw;

	/* Reject null pointers, overlapping buffers, empty input, or invalid variant. */
	if (out_dwords == NULL || in_dwords == NULL || params == NULL)
		return 0U;
	if (out_dwords == in_dwords || in_count == 0U || max_dwords == 0U)
		return 0U;
	if ((uint32_t)params->variant >= (uint32_t)GPU_SCENE_VARIANT_COUNT)
		return 0U;

	/* Validate full-buffer copy parameters for whole-screen copy variants. */
	if (params->variant == GPU_SCENE_VARIANT_COPY_BACKGROUND ||
	    params->variant == GPU_SCENE_VARIANT_COPY_NO_DEPTH) {
		if (params->bg_src_va == 0ULL || params->color_dst_va == 0ULL)
			return 0U;
		if ((params->bg_src_va & 3ULL) != 0ULL || (params->color_dst_va & 3ULL) != 0ULL)
			return 0U;
		if (params->copy_bytes == 0U || (params->copy_bytes & 3U) != 0U)
			return 0U;
	}

	/* Validate image-copy addresses and pitch for bounded-rect copy variants. */
	if (params->variant == GPU_SCENE_VARIANT_COPY_OBJECT ||
	    params->variant == GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) {
		if (params->bg_src_va == 0ULL || params->color_dst_va == 0ULL)
			return 0U;
		if ((params->bg_src_va & 3ULL) != 0ULL || (params->color_dst_va & 3ULL) != 0ULL)
			return 0U;
		if (params->color_pitch == 0U || (params->color_pitch & 3U) != 0U)
			return 0U;
	}

	/* Validate timestamp target alignment and non-overlapping stride when active. */
	if (params->write_timestamps != 0) {
		if (params->ts_base_va == 0ULL || (params->ts_base_va & 7ULL) != 0ULL)
			return 0U;
		if (params->ts_stride_bytes < 8U || (params->ts_stride_bytes & 7U) != 0U)
			return 0U;
	}

	/* Verify packet framing and locate the trailing post-render-pass barrier. */
	scan_ret = scan_frame_stream(in_dwords, in_count, &scan);
	if (scan_ret != 0)
		return 0U;

	/* Translate the requested variant into per-packet editing actions. */
	omit_bg_draw = 0;
	omit_obj_draws = 0;
	clear_color_off = 0;
	clear_depth_off = 0;
	insert_copy_bg = 0;
	insert_copy_rect = 0;
	edit_render_rect = 0;
	if (params->variant == GPU_SCENE_VARIANT_CLEARS) {
		omit_bg_draw = 1;
		omit_obj_draws = 1;
	} else if (params->variant == GPU_SCENE_VARIANT_BACKGROUND) {
		omit_obj_draws = 1;
	} else if (params->variant == GPU_SCENE_VARIANT_OBJECT) {
		omit_bg_draw = 1;
	} else if (params->variant == GPU_SCENE_VARIANT_NO_COLOR_CLEAR) {
		clear_color_off = 1;
	} else if (params->variant == GPU_SCENE_VARIANT_NO_DEPTH) {
		clear_depth_off = 1;
	} else if (params->variant == GPU_SCENE_VARIANT_COPY_BACKGROUND) {
		omit_bg_draw = 1;
		clear_color_off = 1;
		insert_copy_bg = 1;
	} else if (params->variant == GPU_SCENE_VARIANT_COPY_NO_DEPTH) {
		omit_bg_draw = 1;
		clear_color_off = 1;
		clear_depth_off = 1;
		insert_copy_bg = 1;
	} else if (params->variant == GPU_SCENE_VARIANT_COPY_OBJECT) {
		omit_bg_draw = 1;
		clear_color_off = 1;
		insert_copy_rect = 1;
		edit_render_rect = 1;
	} else if (params->variant == GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) {
		omit_bg_draw = 1;
		clear_color_off = 1;
		clear_depth_off = 1;
		insert_copy_rect = 1;
		edit_render_rect = 1;
	}

	/* Verify scissor presence and rectangle bounds for bounded-rect variants. */
	if (edit_render_rect != 0) {
		if (scan.scissor_count != 1U)
			return 0U;

		copy_ok = rect_fits_bounds(&params->copy_rect, scan.rp_width, scan.rp_height);
		if (copy_ok == 0)
			return 0U;

		render_ok = rect_fits_bounds(&params->render_rect, scan.rp_width, scan.rp_height);
		if (render_ok == 0)
			return 0U;

		if (((uint64_t)params->copy_rect.x + (uint64_t)params->copy_rect.width) * 4ULL >
		    (uint64_t)params->color_pitch) {
			return 0U;
		}
	}

	/* Prepare the bounded output writer and packet traversal counters. */
	writer.dwords = out_dwords;
	writer.capacity = max_dwords;
	writer.count = 0U;
	writer.overflow = 0;
	draw_index = 0U;
	ts_emitted = 0U;

	/* Record the frame-start timestamp before any frame commands run. */
	if (params->write_timestamps != 0) {
		ts_va = params->ts_base_va + (uint64_t)GPU_SCENE_TS_START * (uint64_t)params->ts_stride_bytes;
		writer_emit_timestamp(&writer, ts_va);
		ts_emitted++;
	}

	/* Rewrite each input packet according to variant rules and timestamp points. */
	pos = 0U;
	while (pos < in_count) {
		op = GHCI_HEADER_OPCODE(in_dwords[pos]);
		len = GHCI_HEADER_DWORDS(in_dwords[pos]);

		if (op == GHCI_CMD_SET_SCISSOR && edit_render_rect != 0) {
			/* Reject malformed scissor packets with unexpected length. */
			if (len != SCISSOR_DWORDS)
				return 0U;

			/* Narrow the scissor rectangle to the current frame's object bounds. */
			memset(&scissor_pkt, 0, sizeof(scissor_pkt));
			scissor_pkt.header = in_dwords[pos];
			scissor_pkt.x = (int32_t)params->render_rect.x;
			scissor_pkt.y = (int32_t)params->render_rect.y;
			scissor_pkt.width = params->render_rect.width;
			scissor_pkt.height = params->render_rect.height;
			writer_append(&writer, &scissor_pkt, SCISSOR_DWORDS);
		} else if (op == GHCI_CMD_BEGIN_RENDER_PASS) {
			/* Reject malformed begin-render-pass packets with unexpected length. */
			if (len != RP_BEGIN_DWORDS)
				return 0U;

			/* Copy the pre-rendered background and synchronize before starting the pass. */
			if (insert_copy_bg != 0) {
				writer_emit_copy_buffer(&writer,
							params->bg_src_va,
							params->color_dst_va,
							params->copy_bytes);
				writer_emit_barrier(&writer,
						    GHCI_STAGE_BLT,
						    COPY_BG_BARRIER_DST_STAGES,
						    COPY_BG_BARRIER_FLAGS);
			} else if (insert_copy_rect != 0) {
				writer_emit_copy_image(&writer,
						       params->bg_src_va,
						       params->color_dst_va,
						       params->color_pitch,
						       &params->copy_rect);
				writer_emit_barrier(&writer,
						    GHCI_STAGE_BLT,
						    COPY_BG_BARRIER_DST_STAGES,
						    COPY_BG_BARRIER_FLAGS);
			}

			/* Copy the packet, update render_area when bounded, and patch clear flags. */
			memcpy(rp_pkt, &in_dwords[pos], sizeof(rp_pkt));
			if (edit_render_rect != 0) {
				rp_pkt[3] = (params->render_rect.x & 0xFFFFU) |
					    ((params->render_rect.y & 0xFFFFU) << 16);
				rp_pkt[4] = (params->render_rect.width & 0xFFFFU) |
					    ((params->render_rect.height & 0xFFFFU) << 16);
			}
			if (clear_color_off != 0)
				rp_pkt[8] &= ~RP_CLEAR_COLOR0_BIT;
			if (clear_depth_off != 0)
				rp_pkt[8] &= ~RP_CLEAR_DEPTH_STENCIL_BITS;

			writer_append(&writer, rp_pkt, RP_BEGIN_DWORDS);

			/* Record the post-clear timestamp immediately after BEGIN_RENDER_PASS. */
			if (params->write_timestamps != 0) {
				ts_va = params->ts_base_va + (uint64_t)GPU_SCENE_TS_CLEARS * (uint64_t)params->ts_stride_bytes;
				writer_emit_timestamp(&writer, ts_va);
				ts_emitted++;
			}
		} else {
			is_draw = is_draw_opcode(op);
			if (is_draw != 0) {
				draw_index++;

				/* First draw is the background quad; remaining draws are the 3D object. */
				if (draw_index == 1U) {
					if (omit_bg_draw == 0)
						writer_append(&writer, &in_dwords[pos], len);

					/* Record the post-background timestamp even when background draw is omitted. */
					if (params->write_timestamps != 0) {
						ts_va = params->ts_base_va + (uint64_t)GPU_SCENE_TS_BACKGROUND * (uint64_t)params->ts_stride_bytes;
						writer_emit_timestamp(&writer, ts_va);
						ts_emitted++;
					}
				} else if (omit_obj_draws == 0) {
					writer_append(&writer, &in_dwords[pos], len);
				}
			} else if (op == GHCI_CMD_END_RENDER_PASS) {
				/* Record the post-object timestamp immediately before END_RENDER_PASS. */
				if (params->write_timestamps != 0) {
					ts_va = params->ts_base_va + (uint64_t)GPU_SCENE_TS_OBJECT * (uint64_t)params->ts_stride_bytes;
					writer_emit_timestamp(&writer, ts_va);
					ts_emitted++;
				}

				writer_append(&writer, &in_dwords[pos], len);
			} else {
				writer_append(&writer, &in_dwords[pos], len);

				/* Record the final timestamp immediately after the trailing flush barrier. */
				if (params->write_timestamps != 0 && pos == scan.flush_barrier_pos) {
					ts_va = params->ts_base_va + (uint64_t)GPU_SCENE_TS_FLUSH * (uint64_t)params->ts_stride_bytes;
					writer_emit_timestamp(&writer, ts_va);
					ts_emitted++;
				}
			}
		}

		pos += len;
	}

	/* Fail cleanly if the output array overflowed or timestamp count is incomplete. */
	if (writer.overflow != 0)
		return 0U;
	if (params->write_timestamps != 0 && ts_emitted != GPU_SCENE_TIMESTAMP_COUNT)
		return 0U;

	/* Succeeded: return the edited command stream length in dwords. */
	return writer.count;
}

/*
 * Builds a one-time background capture command stream from a target-0 frame
 * stream by rendering only the background into color_src_va and copying it to
 * bg_dst_va with a trailing BLT barrier.
 *
 * Returns the number of output dwords written, or 0 on error or overflow.
 */
uint32_t
gpu_scene_build_bg_capture_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const uint32_t *in_dwords,
	uint32_t in_count,
	uint64_t color_src_va,
	uint64_t bg_dst_va,
	uint32_t copy_bytes)
{
	struct gpu_scene_edit_params params;
	struct edit_writer writer;
	uint32_t bg_count;

	/* Validate copy addresses and byte length before building commands. */
	if (color_src_va == 0ULL || bg_dst_va == 0ULL || color_src_va == bg_dst_va)
		return 0U;
	if ((color_src_va & 3ULL) != 0ULL || (bg_dst_va & 3ULL) != 0ULL)
		return 0U;
	if (copy_bytes == 0U || (copy_bytes & 3U) != 0U)
		return 0U;

	/* Keep clears, the background draw, END_RENDER_PASS, and the ROP flush barrier. */
	memset(&params, 0, sizeof(params));
	params.variant = GPU_SCENE_VARIANT_BACKGROUND;
	bg_count = gpu_scene_edit_frame_cmds(out_dwords, max_dwords, in_dwords, in_count, &params);
	if (bg_count == 0U)
		return 0U;

	/* Append a GPU buffer copy into the dedicated background buffer and drain BLT. */
	writer.dwords = out_dwords;
	writer.capacity = max_dwords;
	writer.count = bg_count;
	writer.overflow = 0;

	writer_emit_copy_buffer(&writer, color_src_va, bg_dst_va, copy_bytes);
	writer_emit_barrier(&writer,
			    GHCI_STAGE_BLT,
			    COPY_BG_BARRIER_DST_STAGES | GHCI_STAGE_BLT,
			    COPY_BG_BARRIER_FLAGS);

	/* Fail cleanly if the trailing copy or barrier exceeded buffer capacity. */
	if (writer.overflow != 0)
		return 0U;

	/* Succeeded: return the full background-capture command stream length. */
	return writer.count;
}

/*
 * Builds a standalone GPU buffer-copy command stream followed by a BLT
 * drain barrier for priming a scanout buffer from the captured background.
 *
 * Returns the number of output dwords written, or 0 on error or overflow.
 */
uint32_t
gpu_scene_build_copy_buffer_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	uint64_t src_va,
	uint64_t dst_va,
	uint32_t copy_bytes)
{
	struct edit_writer writer;

	/* Validate output storage, addresses, and 4-byte aligned transfer length. */
	if (out_dwords == NULL || max_dwords == 0U)
		return 0U;
	if (src_va == 0ULL || dst_va == 0ULL || src_va == dst_va)
		return 0U;
	if ((src_va & 3ULL) != 0ULL || (dst_va & 3ULL) != 0ULL)
		return 0U;
	if (copy_bytes == 0U || (copy_bytes & 3U) != 0U)
		return 0U;

	/* Emit the buffer copy and a trailing BLT synchronization barrier. */
	writer.dwords = out_dwords;
	writer.capacity = max_dwords;
	writer.count = 0U;
	writer.overflow = 0;

	writer_emit_copy_buffer(&writer, src_va, dst_va, copy_bytes);
	writer_emit_barrier(&writer,
			    GHCI_STAGE_BLT,
			    COPY_BG_BARRIER_DST_STAGES | GHCI_STAGE_BLT,
			    COPY_BG_BARRIER_FLAGS);

	/* Fail cleanly if the output buffer could not hold both packets. */
	if (writer.overflow != 0)
		return 0U;

	/* Succeeded: return the emitted command dword count. */
	return writer.count;
}

/*
 * Builds a standalone GPU buffer-fill command stream followed by a BLT flush
 * barrier for initializing destination memory before timed copy checks.
 *
 * Returns the number of output dwords written, or 0 on error or overflow.
 */
uint32_t
gpu_scene_build_fill_buffer_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	uint64_t dst_va,
	uint32_t fill_bytes,
	uint32_t pattern_data)
{
	struct edit_writer writer;

	/* Validate output storage, destination alignment, and 4-byte aligned length. */
	if (out_dwords == NULL || max_dwords == 0U)
		return 0U;
	if (dst_va == 0ULL || (dst_va & 3ULL) != 0ULL)
		return 0U;
	if (fill_bytes == 0U || (fill_bytes & 3U) != 0U)
		return 0U;

	/* Emit the buffer fill and a trailing BLT drain and cache flush barrier. */
	writer.dwords = out_dwords;
	writer.capacity = max_dwords;
	writer.count = 0U;
	writer.overflow = 0;

	writer_emit_fill_buffer(&writer, dst_va, fill_bytes, pattern_data);
	writer_emit_barrier(&writer,
			    GHCI_STAGE_BLT,
			    GHCI_STAGE_BLT,
			    GHCI_BARRIER_FLAG_WAIT_IDLE |
			    GHCI_BARRIER_FLAG_FLUSH_L1_DATA |
			    GHCI_BARRIER_FLAG_FLUSH_L2);

	/* Fail cleanly if the output buffer could not hold both packets. */
	if (writer.overflow != 0)
		return 0U;

	/* Succeeded: return the emitted command dword count. */
	return writer.count;
}

/*
 * Builds one timed memory-path benchmark command stream bracketed by two
 * BOTTOM timestamps with a BLT WAIT_IDLE barrier between the op and ts1.
 *
 * Returns the number of output dwords written, or 0 on invalid arguments or
 * output buffer overflow.
 */
uint32_t
gpu_scene_build_mem_bench_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const struct gpu_scene_mem_params *params)
{
	struct edit_writer writer;
	struct gpu_scene_rect rect;

	/* Validate output storage, parameter block, and timestamp target addresses. */
	if (out_dwords == NULL || max_dwords == 0U || params == NULL)
		return 0U;
	if ((uint32_t)params->op >= (uint32_t)GPU_SCENE_MEM_OP_COUNT)
		return 0U;
	if (params->ts0_va == 0ULL || params->ts1_va == 0ULL || params->ts0_va == params->ts1_va)
		return 0U;
	if ((params->ts0_va & 7ULL) != 0ULL || (params->ts1_va & 7ULL) != 0ULL)
		return 0U;

	/* Validate operation-specific addresses, alignment, and dimensions. */
	if (params->op == GPU_SCENE_MEM_OP_FILL) {
		if (params->dst_va == 0ULL || (params->dst_va & 3ULL) != 0ULL)
			return 0U;
		if (params->size_bytes == 0U || (params->size_bytes & 3U) != 0U)
			return 0U;
	} else if (params->op == GPU_SCENE_MEM_OP_COPY) {
		if (params->src_va == 0ULL || params->dst_va == 0ULL)
			return 0U;
		if ((params->src_va & 3ULL) != 0ULL || (params->dst_va & 3ULL) != 0ULL)
			return 0U;
		if (params->size_bytes == 0U || (params->size_bytes & 3U) != 0U)
			return 0U;
	} else if (params->op == GPU_SCENE_MEM_OP_RECT) {
		if (params->src_va == 0ULL || params->dst_va == 0ULL)
			return 0U;
		if ((params->src_va & 3ULL) != 0ULL || (params->dst_va & 3ULL) != 0ULL)
			return 0U;
		if (params->rect_pitch == 0U || (params->rect_pitch & 3U) != 0U)
			return 0U;
		if (params->rect_width == 0U || params->rect_height == 0U)
			return 0U;
		if (params->rect_width > 0xFFFFU || params->rect_height > 0xFFFFU)
			return 0U;
		if ((uint64_t)params->rect_width * 4ULL > (uint64_t)params->rect_pitch)
			return 0U;
	}

	/* Prepare the bounded command writer over out_dwords. */
	writer.dwords = out_dwords;
	writer.capacity = max_dwords;
	writer.count = 0U;
	writer.overflow = 0;

	/* Invalidate L2 before the first timestamp when the GPU exposes an L2 cache. */
	if (params->invalidate_l2 != 0) {
		writer_emit_barrier(&writer,
				    GHCI_STAGE_BLT,
				    GHCI_STAGE_BLT,
				    GHCI_BARRIER_FLAG_WAIT_IDLE |
				    GHCI_BARRIER_FLAG_INVAL_L2);
	}

	/* Write the start timestamp immediately before the measured operation. */
	writer_emit_timestamp(&writer, params->ts0_va);

	/* Emit the measured BLT operation, or nothing for the empty baseline. */
	if (params->op == GPU_SCENE_MEM_OP_FILL) {
		writer_emit_fill_buffer(&writer,
					params->dst_va,
					params->size_bytes,
					params->fill_pattern);
	} else if (params->op == GPU_SCENE_MEM_OP_COPY) {
		writer_emit_copy_buffer(&writer,
					params->src_va,
					params->dst_va,
					params->size_bytes);
	} else if (params->op == GPU_SCENE_MEM_OP_RECT) {
		rect.x = 0U;
		rect.y = 0U;
		rect.width = params->rect_width;
		rect.height = params->rect_height;
		writer_emit_copy_image(&writer,
				       params->src_va,
				       params->dst_va,
				       params->rect_pitch,
				       &rect);
	}

	/* Wait for BLT idle before recording the closing timestamp. */
	writer_emit_barrier(&writer,
			    GHCI_STAGE_BLT,
			    GHCI_STAGE_BLT,
			    GHCI_BARRIER_FLAG_WAIT_IDLE);
	writer_emit_timestamp(&writer, params->ts1_va);

	/* Flush caches after ts1 so CPU checks observe written data without skewing timing. */
	writer_emit_barrier(&writer,
			    GHCI_STAGE_BLT,
			    GHCI_STAGE_BLT,
			    GHCI_BARRIER_FLAG_WAIT_IDLE |
			    GHCI_BARRIER_FLAG_FLUSH_L1_DATA |
			    GHCI_BARRIER_FLAG_FLUSH_L2);

	/* Fail cleanly if the output array overflowed. */
	if (writer.overflow != 0)
		return 0U;

	/* Succeeded: return the emitted command dword count. */
	return writer.count;
}

/*
 * Saves mutable render-pass attachment ops and PSO depth-stencil words from
 * the resource buffer, then patches them for the requested variant.
 *
 * Must be called only while the GPU is idle.  Returns 0 on success or -1 on
 * invalid arguments.
 */
int
gpu_scene_apply_variant_resources(
	uint8_t *res_cpu,
	size_t res_bytes,
	enum gpu_scene_variant variant,
	struct gpu_scene_res_saved *saved)
{
	size_t color_ops_off;
	size_t depth_ops_off;
	size_t pso_ds_off;
	uint8_t patched_ops;
	int color_load_off;
	int depth_off;

	/* Reject null pointers, undersized resource buffers, or invalid variant values. */
	if (res_cpu == NULL || saved == NULL || res_bytes < GPU_SCENE_RES_SIZE)
		return -1;
	if ((uint32_t)variant >= (uint32_t)GPU_SCENE_VARIANT_COUNT)
		return -1;

	/* Compute structure field offsets inside render-pass descriptors and PSOs. */
	color_ops_off = offsetof(GhciRenderPassDesc, colors) + offsetof(GhciColorAttachmentDesc, ops);
	depth_ops_off = offsetof(GhciRenderPassDesc, depth_stencil) + offsetof(GhciDepthStencilAttachmentDesc, ops);
	pso_ds_off = offsetof(GhciPipelineState, depth_stencil_state);

	/* Capture the current resource fields so they can be restored identically. */
	saved->rp0_color_ops = read_res_u8(res_cpu, GPU_SCENE_OFF_RP0 + color_ops_off);
	saved->rp0_depth_ops = read_res_u8(res_cpu, GPU_SCENE_OFF_RP0 + depth_ops_off);
	saved->rp1_color_ops = read_res_u8(res_cpu, GPU_SCENE_OFF_RP1 + color_ops_off);
	saved->rp1_depth_ops = read_res_u8(res_cpu, GPU_SCENE_OFF_RP1 + depth_ops_off);
	saved->rp2_color_ops = read_res_u8(res_cpu, GPU_SCENE_OFF_RP2 + color_ops_off);
	saved->rp2_depth_ops = read_res_u8(res_cpu, GPU_SCENE_OFF_RP2 + depth_ops_off);
	saved->pso_bg_ds = read_res_u32(res_cpu, GPU_SCENE_OFF_PSO_BG + pso_ds_off);
	saved->pso_3d_ds = read_res_u32(res_cpu, GPU_SCENE_OFF_PSO_3D + pso_ds_off);
	saved->pso_tex_ds = read_res_u32(res_cpu, GPU_SCENE_OFF_PSO_TEX + pso_ds_off);
	saved->pso_tex_smooth_ds = read_res_u32(res_cpu, GPU_SCENE_OFF_PSO_TEX_SMOOTH + pso_ds_off);

	/* Classify whether color clear and/or depth-stencil state are disabled for this variant. */
	color_load_off = 0;
	if (variant == GPU_SCENE_VARIANT_NO_COLOR_CLEAR ||
	    variant == GPU_SCENE_VARIANT_COPY_BACKGROUND ||
	    variant == GPU_SCENE_VARIANT_COPY_NO_DEPTH ||
	    variant == GPU_SCENE_VARIANT_COPY_OBJECT ||
	    variant == GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) {
		color_load_off = 1;
	}

	depth_off = 0;
	if (variant == GPU_SCENE_VARIANT_NO_DEPTH ||
	    variant == GPU_SCENE_VARIANT_COPY_NO_DEPTH ||
	    variant == GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) {
		depth_off = 1;
	}

	/* Set color attachment 0 LoadOp [1:0] to LOAD (0) on all targets when requested. */
	if (color_load_off != 0) {
		patched_ops = (uint8_t)(saved->rp0_color_ops & (uint8_t)~RP_COLOR_LOAD_OP_MASK);
		write_res_u8(res_cpu, GPU_SCENE_OFF_RP0 + color_ops_off, patched_ops);
		patched_ops = (uint8_t)(saved->rp1_color_ops & (uint8_t)~RP_COLOR_LOAD_OP_MASK);
		write_res_u8(res_cpu, GPU_SCENE_OFF_RP1 + color_ops_off, patched_ops);
		patched_ops = (uint8_t)(saved->rp2_color_ops & (uint8_t)~RP_COLOR_LOAD_OP_MASK);
		write_res_u8(res_cpu, GPU_SCENE_OFF_RP2 + color_ops_off, patched_ops);
	}

	/* Disable depth/stencil clear and testing across all targets and PSOs when requested. */
	if (depth_off != 0) {
		patched_ops = (uint8_t)(saved->rp0_depth_ops & (uint8_t)~RP_DEPTH_STENCIL_LOAD_OP_MASK);
		write_res_u8(res_cpu, GPU_SCENE_OFF_RP0 + depth_ops_off, patched_ops);
		patched_ops = (uint8_t)(saved->rp1_depth_ops & (uint8_t)~RP_DEPTH_STENCIL_LOAD_OP_MASK);
		write_res_u8(res_cpu, GPU_SCENE_OFF_RP1 + depth_ops_off, patched_ops);
		patched_ops = (uint8_t)(saved->rp2_depth_ops & (uint8_t)~RP_DEPTH_STENCIL_LOAD_OP_MASK);
		write_res_u8(res_cpu, GPU_SCENE_OFF_RP2 + depth_ops_off, patched_ops);

		write_res_u32(res_cpu, GPU_SCENE_OFF_PSO_BG + pso_ds_off, 0U);
		write_res_u32(res_cpu, GPU_SCENE_OFF_PSO_3D + pso_ds_off, 0U);
		write_res_u32(res_cpu, GPU_SCENE_OFF_PSO_TEX + pso_ds_off, 0U);
		write_res_u32(res_cpu, GPU_SCENE_OFF_PSO_TEX_SMOOTH + pso_ds_off, 0U);
	}

	/* Succeeded: original values are saved and variant overrides are installed. */
	return 0;
}

/*
 * Restores render-pass attachment ops and PSO depth-stencil words previously
 * captured by gpu_scene_apply_variant_resources.
 *
 * Must be called only while the GPU is idle.  Returns 0 on success or -1 on
 * invalid arguments.
 */
int
gpu_scene_restore_variant_resources(
	uint8_t *res_cpu,
	size_t res_bytes,
	const struct gpu_scene_res_saved *saved)
{
	size_t color_ops_off;
	size_t depth_ops_off;
	size_t pso_ds_off;

	/* Reject null pointers or undersized resource buffers. */
	if (res_cpu == NULL || saved == NULL || res_bytes < GPU_SCENE_RES_SIZE)
		return -1;

	/* Compute structure field offsets inside render-pass descriptors and PSOs. */
	color_ops_off = offsetof(GhciRenderPassDesc, colors) + offsetof(GhciColorAttachmentDesc, ops);
	depth_ops_off = offsetof(GhciRenderPassDesc, depth_stencil) + offsetof(GhciDepthStencilAttachmentDesc, ops);
	pso_ds_off = offsetof(GhciPipelineState, depth_stencil_state);

	/* Write back every saved render-pass and PSO field unconditionally. */
	write_res_u8(res_cpu, GPU_SCENE_OFF_RP0 + color_ops_off, saved->rp0_color_ops);
	write_res_u8(res_cpu, GPU_SCENE_OFF_RP0 + depth_ops_off, saved->rp0_depth_ops);
	write_res_u8(res_cpu, GPU_SCENE_OFF_RP1 + color_ops_off, saved->rp1_color_ops);
	write_res_u8(res_cpu, GPU_SCENE_OFF_RP1 + depth_ops_off, saved->rp1_depth_ops);
	write_res_u8(res_cpu, GPU_SCENE_OFF_RP2 + color_ops_off, saved->rp2_color_ops);
	write_res_u8(res_cpu, GPU_SCENE_OFF_RP2 + depth_ops_off, saved->rp2_depth_ops);
	write_res_u32(res_cpu, GPU_SCENE_OFF_PSO_BG + pso_ds_off, saved->pso_bg_ds);
	write_res_u32(res_cpu, GPU_SCENE_OFF_PSO_3D + pso_ds_off, saved->pso_3d_ds);
	write_res_u32(res_cpu, GPU_SCENE_OFF_PSO_TEX + pso_ds_off, saved->pso_tex_ds);
	write_res_u32(res_cpu, GPU_SCENE_OFF_PSO_TEX_SMOOTH + pso_ds_off, saved->pso_tex_smooth_ds);

	/* Succeeded: all mutable resource fields match their pre-variant values. */
	return 0;
}

/*
 * Zeroes all five 64-bit timestamp slots in the static resource buffer prior
 * to submitting a timestamped frame so stale values cannot be mistaken for new
 * GPU writebacks.
 *
 * Returns 0 on success or -1 on invalid arguments.
 */
int
gpu_scene_clear_timestamps(
	uint8_t *res_cpu,
	size_t res_bytes)
{
	volatile uint32_t *slot;
	uint32_t i;
	size_t off;

	/* Reject null pointers or buffers too small to hold the timestamp region. */
	if (res_cpu == NULL || res_bytes < GPU_SCENE_RES_SIZE)
		return -1;

	/* Write zero to both 32-bit halves of each 64-byte-spaced timestamp slot. */
	for (i = 0U; i < GPU_SCENE_TIMESTAMP_COUNT; i++) {
		off = (size_t)GPU_SCENE_OFF_TIMESTAMPS + (size_t)i * (size_t)GPU_SCENE_TIMESTAMP_STRIDE;
		slot = (volatile uint32_t *)(void *)(res_cpu + off);
		slot[0] = 0U;
		slot[1] = 0U;
	}

	/* Succeeded: every timestamp slot holds zero before submission. */
	return 0;
}

/*
 * Reads all five 64-bit little-endian timestamps written by the GPU from the
 * static resource buffer after submission completes.
 *
 * Returns 0 on success or -1 on invalid arguments.
 */
int
gpu_scene_read_timestamps(
	const uint8_t *res_cpu,
	size_t res_bytes,
	uint64_t out_ts[GPU_SCENE_TIMESTAMP_COUNT])
{
	const volatile uint32_t *slot;
	uint32_t i;
	uint32_t lo;
	uint32_t hi;
	size_t off;

	/* Reject null pointers or buffers too small to hold the timestamp region. */
	if (res_cpu == NULL || out_ts == NULL || res_bytes < GPU_SCENE_RES_SIZE)
		return -1;

	/* Load both 32-bit halves of each 64-byte-spaced timestamp slot. */
	for (i = 0U; i < GPU_SCENE_TIMESTAMP_COUNT; i++) {
		off = (size_t)GPU_SCENE_OFF_TIMESTAMPS + (size_t)i * (size_t)GPU_SCENE_TIMESTAMP_STRIDE;
		slot = (const volatile uint32_t *)(const void *)(res_cpu + off);
		lo = slot[0];
		hi = slot[1];
		out_ts[i] = (uint64_t)lo | ((uint64_t)hi << 32);
	}

	/* Succeeded: all five GPU timestamps were loaded into out_ts. */
	return 0;
}

/*
 * Executes the pipelined three-buffer display loop using caller-supplied hooks.
 *
 * Frame N targets buffer N % 3: each iteration submits frame N (waiting on GPU
 * completion only for frame 0), waits for flip N - 1 to complete, and issues
 * flip N without waiting for frame N's GPU work.  When the stop hook triggers,
 * the final pending flip event and GPU completion are drained before returning.
 *
 * Returns 0 on success, -1 on missing callbacks, or the first non-zero hook
 * status code.
 */
int
gpu_scene_run_triple_loop(
	const struct gpu_scene_triple_ops *ops,
	void *ctx,
	unsigned long *out_completed_frames,
	uint32_t *out_last_target)
{
	unsigned long frame_index;
	unsigned long pending_frame;
	uint32_t target;
	uint32_t pending_target;
	int has_pending;
	int wait_gpu;
	int stop;
	int ret;

	/* Reject a null hook table or any missing lifecycle callback. */
	if (ops == NULL ||
	    ops->should_stop == NULL ||
	    ops->submit_frame == NULL ||
	    ops->wait_flip == NULL ||
	    ops->issue_flip == NULL ||
	    ops->finish_gpu == NULL) {
		return -1;
	}

	frame_index = 0UL;
	pending_frame = 0UL;
	pending_target = 0U;
	has_pending = 0;

	/* Overlap GPU rendering on buffer N % 3 with vblank waiting for flip N - 1. */
	for (;;) {
		stop = ops->should_stop(ctx, frame_index);
		if (stop != 0)
			break;

		target = (uint32_t)(frame_index % GPU_SCENE_MAX_COLOR_TARGETS);
		wait_gpu = 0;
		if (frame_index == 0UL)
			wait_gpu = 1;

		/* Submit frame N to a buffer that is neither on screen nor pending flip. */
		ret = ops->submit_frame(ctx, frame_index, target, wait_gpu);
		if (ret != 0)
			return ret;

		/* Receive flip N - 1's completion event before scheduling flip N. */
		if (has_pending != 0) {
			ret = ops->wait_flip(ctx, pending_frame, pending_target);
			if (ret != 0)
				return ret;

			has_pending = 0;
		}

		/* Schedule flip N so the display commit waits on frame N's GPU fence. */
		ret = ops->issue_flip(ctx, frame_index, target);
		if (ret != 0)
			return ret;

		pending_frame = frame_index;
		pending_target = target;
		has_pending = 1;
		frame_index++;
	}

	/* Drain the final pending flip event and ensure the GPU finishes all work. */
	if (has_pending != 0) {
		ret = ops->wait_flip(ctx, pending_frame, pending_target);
		if (ret != 0)
			return ret;

		has_pending = 0;

		ret = ops->finish_gpu(ctx, pending_frame, pending_target);
		if (ret != 0)
			return ret;
	}

	if (out_completed_frames != NULL)
		*out_completed_frames = frame_index;
	if (out_last_target != NULL)
		*out_last_target = pending_target;

	/* Succeeded: every submitted frame flipped, completed, and drained cleanly. */
	return 0;
}

/*
 * Zeroes all counters and phase totals in a pacing accumulator.
 */
void
gpu_scene_pace_reset(
	struct gpu_scene_pace *pace)
{
	/* Ignore a null accumulator pointer safely. */
	if (pace == NULL)
		return;

	memset(pace, 0, sizeof(*pace));
}

/*
 * Records one completed frame's vblank interval and per-phase durations into a
 * pacing accumulator.
 *
 * Skips interval bucketing on the first completed frame (has_prev_seq == 0).
 */
void
gpu_scene_pace_add_frame(
	struct gpu_scene_pace *pace,
	int has_prev_seq,
	uint32_t prev_seq,
	uint32_t seq,
	int64_t build_ns,
	int64_t submit_ns,
	int64_t gpu_wait_ns,
	int64_t flip_ns,
	int64_t event_wait_ns)
{
	uint32_t delta;

	/* Ignore a null accumulator pointer safely. */
	if (pace == NULL)
		return;

	/* Bucket the unsigned vblank sequence delta after the first completed flip. */
	if (has_prev_seq != 0) {
		delta = seq - prev_seq;
		if (delta == 1U)
			pace->intervals_1++;
		else if (delta == 2U)
			pace->intervals_2++;
		else if (delta >= 3U)
			pace->intervals_3p++;
	}

	pace->frames++;
	pace->build_ns += build_ns;
	pace->submit_ns += submit_ns;
	pace->gpu_wait_ns += gpu_wait_ns;
	pace->flip_ns += flip_ns;
	pace->event_wait_ns += event_wait_ns;
}

/* Appends raw packet dwords to the bounded output buffer, flagging overflow. */
static void
writer_append(
	struct edit_writer *writer,
	const void *packet,
	uint32_t dwords)
{
	/* Record overflow rather than writing past the caller's array. */
	if (writer->overflow != 0 || dwords > writer->capacity - writer->count) {
		writer->overflow = 1;
		return;
	}

	memcpy(&writer->dwords[writer->count], packet, (size_t)dwords * sizeof(uint32_t));
	writer->count += dwords;
}

/* Emits a 5-dword GHCI CMD_FILL_BUFFER packet filling memory with one 32-bit pattern. */
static void
writer_emit_fill_buffer(
	struct edit_writer *writer,
	uint64_t dst_va,
	uint32_t size_bytes,
	uint32_t pattern_data)
{
	GhciCmdFillBuffer pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_FILL_BUFFER, 5U, 0U);
	pkt.dst_va_lo = (uint32_t)dst_va;
	pkt.dst_va_hi = (uint32_t)(dst_va >> 32);
	pkt.size_bytes = size_bytes;
	pkt.pattern_data = pattern_data;
	writer_append(writer, &pkt, 5U);
}

/* Emits an 8-dword GHCI CMD_COPY_BUFFER packet between two GPU addresses. */
static void
writer_emit_copy_buffer(
	struct edit_writer *writer,
	uint64_t src_va,
	uint64_t dst_va,
	uint32_t size_bytes)
{
	GhciCmdCopyBuffer pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_COPY_BUFFER, 8U, 0U);
	pkt.src_va_lo = (uint32_t)src_va;
	pkt.src_va_hi = (uint32_t)(src_va >> 32);
	pkt.dst_va_lo = (uint32_t)dst_va;
	pkt.dst_va_hi = (uint32_t)(dst_va >> 32);
	pkt.size_bytes = size_bytes;
	pkt.flags = 0U;
	pkt.fill_data = 0U;
	writer_append(writer, &pkt, 8U);
}

/* Emits an 11-dword linear-to-linear B8G8R8A8 GHCI CMD_COPY_IMAGE packet. */
static void
writer_emit_copy_image(
	struct edit_writer *writer,
	uint64_t src_va,
	uint64_t dst_va,
	uint32_t pitch_bytes,
	const struct gpu_scene_rect *rect)
{
	GhciCmdCopyImage pkt;
	uint32_t xy;
	uint32_t extent;

	xy = (rect->x & 0xFFFFU) | ((rect->y & 0xFFFFU) << 16);
	extent = (rect->width & 0xFFFFU) | ((rect->height & 0xFFFFU) << 16);

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_COPY_IMAGE, 11U, 0U);
	pkt.src_va_lo = (uint32_t)src_va;
	pkt.src_va_hi = (uint32_t)(src_va >> 32);
	pkt.dst_va_lo = (uint32_t)dst_va;
	pkt.dst_va_hi = (uint32_t)(dst_va >> 32);
	pkt.src_pitch = pitch_bytes;
	pkt.dst_pitch = pitch_bytes;
	pkt.src_xy = xy;
	pkt.dst_xy = xy;
	pkt.extent = extent;
	pkt.format_and_flags = GHCI_FMT_B8G8R8A8_UNORM;
	writer_append(writer, &pkt, 11U);
}

/* Emits a 4-dword GHCI CMD_BARRIER packet. */
static void
writer_emit_barrier(
	struct edit_writer *writer,
	uint32_t src_stage,
	uint32_t dst_stage,
	uint32_t flags)
{
	GhciCmdBarrier pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_BARRIER, 4U, 0U);
	pkt.src_stage_mask = src_stage;
	pkt.dst_stage_mask = dst_stage;
	pkt.flags = flags;
	writer_append(writer, &pkt, 4U);
}

/* Emits a 4-dword GHCI CMD_WRITE_TIMESTAMP packet at pipeline stage BOTTOM. */
static void
writer_emit_timestamp(
	struct edit_writer *writer,
	uint64_t dst_va)
{
	GhciCmdWriteTimestamp pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_WRITE_TIMESTAMP, 4U, 0U);
	pkt.dst_addr_lo = (uint32_t)dst_va;
	pkt.dst_addr_hi = (uint32_t)(dst_va >> 32);
	pkt.pipeline_stage = GHCI_TIMESTAMP_STAGE_BOTTOM;
	writer_append(writer, &pkt, 4U);
}

/* Classifies whether an opcode is a graphics draw command. */
static int
is_draw_opcode(
	uint32_t opcode)
{
	/* Match non-indexed and indexed draw packets emitted by gpu-scene-render. */
	if (opcode == GHCI_CMD_DRAW)
		return 1;
	if (opcode == GHCI_CMD_DRAW_INDEXED)
		return 1;

	/* Not a draw packet. */
	return 0;
}

/* Checks whether a non-empty pixel rectangle fits inside [0, max_w] x [0, max_h]. */
static int
rect_fits_bounds(
	const struct gpu_scene_rect *rect,
	uint32_t max_w,
	uint32_t max_h)
{
	/* Reject empty rectangles or dimensions exceeding 16-bit packet fields. */
	if (rect->width == 0U || rect->height == 0U)
		return 0;
	if (rect->x > 0xFFFFU || rect->y > 0xFFFFU ||
	    rect->width > 0xFFFFU || rect->height > 0xFFFFU)
		return 0;
	if ((uint64_t)rect->x + (uint64_t)rect->width > (uint64_t)max_w)
		return 0;
	if ((uint64_t)rect->y + (uint64_t)rect->height > (uint64_t)max_h)
		return 0;

	/* Rectangle is non-empty and fits within the render-pass bounds. */
	return 1;
}

/* Validates packet framing and locates the post-render-pass flush barrier. */
static int
scan_frame_stream(
	const uint32_t *in_dwords,
	uint32_t in_count,
	struct stream_scan *scan)
{
	uint32_t pos;
	uint32_t len;
	uint32_t op;
	int is_draw;

	memset(scan, 0, sizeof(*scan));
	scan->flush_barrier_pos = INVALID_PACKET_POS;

	/* Walk every packet in the input stream checking lengths and key markers. */
	pos = 0U;
	while (pos < in_count) {
		op = GHCI_HEADER_OPCODE(in_dwords[pos]);
		len = GHCI_HEADER_DWORDS(in_dwords[pos]);
		if (len == 0U || len > in_count - pos)
			return -1;

		if (op == GHCI_CMD_SET_SCISSOR) {
			scan->scissor_count++;
		} else if (op == GHCI_CMD_BEGIN_RENDER_PASS) {
			scan->begin_rp_count++;
			if (len == RP_BEGIN_DWORDS) {
				scan->rp_width = in_dwords[pos + 4U] & 0xFFFFU;
				scan->rp_height = in_dwords[pos + 4U] >> 16;
			}
		} else if (op == GHCI_CMD_END_RENDER_PASS) {
			scan->end_rp_count++;
		} else if (op == GHCI_CMD_BARRIER && scan->end_rp_count > 0U) {
			scan->flush_barrier_pos = pos;
		} else {
			is_draw = is_draw_opcode(op);
			if (is_draw != 0)
				scan->draw_count++;
		}

		pos += len;
	}

	/* Require one complete render pass, background plus object draws, and a flush barrier. */
	if (scan->begin_rp_count != 1U || scan->end_rp_count != 1U)
		return -1;
	if (scan->draw_count < 2U || scan->flush_barrier_pos == INVALID_PACKET_POS)
		return -1;

	/* Succeeded: input stream has valid framing and expected frame structure. */
	return 0;
}

/* Reads one byte from the static resource buffer using memcpy for strict aliasing. */
static uint8_t
read_res_u8(
	const uint8_t *res_cpu,
	size_t offset)
{
	uint8_t value;

	memcpy(&value, res_cpu + offset, sizeof(value));

	/* Return the loaded byte value. */
	return value;
}

/* Writes one byte into the static resource buffer using memcpy for strict aliasing. */
static void
write_res_u8(
	uint8_t *res_cpu,
	size_t offset,
	uint8_t value)
{
	memcpy(res_cpu + offset, &value, sizeof(value));
}

/* Reads one 32-bit word from the static resource buffer using memcpy. */
static uint32_t
read_res_u32(
	const uint8_t *res_cpu,
	size_t offset)
{
	uint32_t value;

	memcpy(&value, res_cpu + offset, sizeof(value));

	/* Return the loaded 32-bit word. */
	return value;
}

/* Writes one 32-bit word into the static resource buffer using memcpy. */
static void
write_res_u32(
	uint8_t *res_cpu,
	size_t offset,
	uint32_t value)
{
	memcpy(res_cpu + offset, &value, sizeof(value));
}
