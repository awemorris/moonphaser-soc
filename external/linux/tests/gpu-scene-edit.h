/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DRM-independent GHCI packet and resource editor for gpu-scene variants,
 * background capture, and GPU timestamp instrumentation.
 *
 * Rewrites command streams produced by gpu-scene-render.c without altering
 * those builders, and saves/restores mutable render-pass and pipeline-state
 * fields in the static resource buffer while the GPU is idle.
 */

#ifndef GPU_SCENE_EDIT_H
#define GPU_SCENE_EDIT_H

#include <stddef.h>
#include <stdint.h>

#include "gpu-scene-render.h"

/* Profiling and rendering variants derived from a standard 3D frame stream. */
enum gpu_scene_variant {
	GPU_SCENE_VARIANT_FULL = 0,
	GPU_SCENE_VARIANT_CLEARS,
	GPU_SCENE_VARIANT_BACKGROUND,
	GPU_SCENE_VARIANT_OBJECT,
	GPU_SCENE_VARIANT_NO_COLOR_CLEAR,
	GPU_SCENE_VARIANT_NO_DEPTH,
	GPU_SCENE_VARIANT_COPY_BACKGROUND,
	GPU_SCENE_VARIANT_COPY_NO_DEPTH,
	GPU_SCENE_VARIANT_COPY_OBJECT,
	GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH,
	GPU_SCENE_VARIANT_COUNT
};

/* Ordered indices of the five BOTTOM timestamps emitted around one frame. */
enum gpu_scene_timestamp_slot {
	GPU_SCENE_TS_START = 0,
	GPU_SCENE_TS_CLEARS,
	GPU_SCENE_TS_BACKGROUND,
	GPU_SCENE_TS_OBJECT,
	GPU_SCENE_TS_FLUSH
};

/* Memory-path operations profiled by --profile-mem. */
enum gpu_scene_mem_op {
	GPU_SCENE_MEM_OP_EMPTY = 0,
	GPU_SCENE_MEM_OP_FILL,
	GPU_SCENE_MEM_OP_COPY,
	GPU_SCENE_MEM_OP_RECT,
	GPU_SCENE_MEM_OP_COUNT
};

/*
 * Parameters describing one timed BLT memory-path benchmark submission.
 *
 * Callers supply 8-byte aligned timestamp addresses for the start and end
 * BOTTOM stamps, plus buffer addresses and dimensions for the chosen op.
 */
struct gpu_scene_mem_params {
	enum gpu_scene_mem_op op;
	uint64_t src_va;
	uint64_t dst_va;
	uint32_t size_bytes;
	uint32_t fill_pattern;
	uint32_t rect_pitch;
	uint32_t rect_width;
	uint32_t rect_height;
	uint64_t ts0_va;
	uint64_t ts1_va;
	int invalidate_l2;
};

/*
 * Parameters controlling how one frame's command packets are edited.
 *
 * Callers set variant, populate full-buffer copy fields for COPY_BACKGROUND
 * and COPY_NO_DEPTH, populate color_pitch and copy/render rects for
 * COPY_OBJECT and COPY_OBJECT_NO_DEPTH, and supply an 8-byte aligned
 * timestamp base address and stride when write_timestamps is nonzero.
 */
struct gpu_scene_edit_params {
	enum gpu_scene_variant variant;
	uint64_t bg_src_va;
	uint64_t color_dst_va;
	uint32_t copy_bytes;
	int write_timestamps;
	uint64_t ts_base_va;
	uint32_t ts_stride_bytes;
	uint32_t color_pitch;
	struct gpu_scene_rect copy_rect;
	struct gpu_scene_rect render_rect;
};

/*
 * Saved copy of render-pass attachment ops and PSO depth-stencil words from
 * the static resource buffer.
 *
 * Captured before editing descriptors for a variant while the GPU is idle and
 * written back unchanged once the variant finishes.
 */
struct gpu_scene_res_saved {
	uint8_t rp0_color_ops;
	uint8_t rp0_depth_ops;
	uint8_t rp1_color_ops;
	uint8_t rp1_depth_ops;
	uint8_t rp2_color_ops;
	uint8_t rp2_depth_ops;
	uint32_t pso_bg_ds;
	uint32_t pso_3d_ds;
	uint32_t pso_tex_ds;
	uint32_t pso_tex_smooth_ds;
};

/*
 * Callback table driving the pipelined three-buffer display loop.
 *
 * Separating loop sequencing from DRM ioctls lets both the target binary and
 * host tests exercise the exact same submit, event-wait, flip, and drain order.
 */
struct gpu_scene_triple_ops {
	int (*should_stop)(void *ctx, unsigned long submitted_frames);
	int (*submit_frame)(void *ctx, unsigned long frame_index, uint32_t target_index, int wait_gpu);
	int (*wait_flip)(void *ctx, unsigned long frame_index, uint32_t target_index);
	int (*issue_flip)(void *ctx, unsigned long frame_index, uint32_t target_index);
	int (*finish_gpu)(void *ctx, unsigned long frame_index, uint32_t target_index);
};

/*
 * Accumulated frame pacing counters and nanosecond phase totals for one
 * reporting window or an entire 3D run.
 */
struct gpu_scene_pace {
	unsigned long frames;
	unsigned long intervals_1;
	unsigned long intervals_2;
	unsigned long intervals_3p;
	int64_t build_ns;
	int64_t submit_ns;
	int64_t gpu_wait_ns;
	int64_t flip_ns;
	int64_t event_wait_ns;
};

const char *gpu_scene_variant_name(enum gpu_scene_variant variant);
const char *gpu_scene_mem_op_name(enum gpu_scene_mem_op op);
uint32_t gpu_scene_edit_frame_cmds(uint32_t *out_dwords, uint32_t max_dwords, const uint32_t *in_dwords, uint32_t in_count, const struct gpu_scene_edit_params *params);
uint32_t gpu_scene_build_bg_capture_cmds(uint32_t *out_dwords, uint32_t max_dwords, const uint32_t *in_dwords, uint32_t in_count, uint64_t color_src_va, uint64_t bg_dst_va, uint32_t copy_bytes);
uint32_t gpu_scene_build_copy_buffer_cmds(uint32_t *out_dwords, uint32_t max_dwords, uint64_t src_va, uint64_t dst_va, uint32_t copy_bytes);
uint32_t gpu_scene_build_fill_buffer_cmds(uint32_t *out_dwords, uint32_t max_dwords, uint64_t dst_va, uint32_t fill_bytes, uint32_t pattern_data);
uint32_t gpu_scene_build_mem_bench_cmds(uint32_t *out_dwords, uint32_t max_dwords, const struct gpu_scene_mem_params *params);
int gpu_scene_apply_variant_resources(uint8_t *res_cpu, size_t res_bytes, enum gpu_scene_variant variant, struct gpu_scene_res_saved *saved);
int gpu_scene_restore_variant_resources(uint8_t *res_cpu, size_t res_bytes, const struct gpu_scene_res_saved *saved);
int gpu_scene_clear_timestamps(uint8_t *res_cpu, size_t res_bytes);
int gpu_scene_read_timestamps(const uint8_t *res_cpu, size_t res_bytes, uint64_t out_ts[GPU_SCENE_TIMESTAMP_COUNT]);
int gpu_scene_run_triple_loop(const struct gpu_scene_triple_ops *ops, void *ctx, unsigned long *out_completed_frames, uint32_t *out_last_target);
void gpu_scene_pace_reset(struct gpu_scene_pace *pace);
void gpu_scene_pace_add_frame(struct gpu_scene_pace *pace, int has_prev_seq, uint32_t prev_seq, uint32_t seq, int64_t build_ns, int64_t submit_ns, int64_t gpu_wait_ns, int64_t flip_ns, int64_t event_wait_ns);

#endif /* GPU_SCENE_EDIT_H */
