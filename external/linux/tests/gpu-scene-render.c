/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DRM-independent GHCI 1.0 resource initialization and command stream builder
 * for the 3D scenes of gpu-scene.
 */

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ghci_cmd.h"
#include "gpu-scene-ref.h"
#include "gpu-scene-render.h"
#include "gpu-scene-shaders.h"

#define CUBE_HALF_SIZE		0.9f
#define TORUS_MAJOR_RADIUS	0.92f
#define TORUS_MINOR_RADIUS	0.36f
#define PI_FLOAT		3.14159265f
#define CAMERA_DISTANCE		4.5f
#define PROJ_NEAR		1.0f
#define PROJ_FAR		10.0f
#define PROJ_FOCAL		2.41421356f
#define LIGHT_AMBIENT		0.28f
#define LIGHT_DIFFUSE		0.72f
#define CONST_COUNT_DWORDS	21U
#define BG_DIFF_THRESHOLD	16
#define TEX_SWIZZLE_RGBA	((2U << 0) | (3U << 3) | (4U << 6) | (5U << 9))
#define SAMP_ADDR_CLAMP_EDGE	2U
#define TEX_DESC_STRIDE_BYTES	32U
#define TEX_DESC_TABLE_16B	2U
#define SAMP_DESC_TABLE_16B	1U
#define CUBE_FACE_VERTICES	6U

/*
 * Growable command-packet buffer writing into caller-owned storage.
 *
 * Tracks the current dword count and sets overflow if any packet would exceed
 * capacity so callers can detect truncation cleanly.
 */
struct cmd_writer {
	uint32_t *dwords;
	uint32_t capacity;
	uint32_t count;
	int overflow;
};

static uint32_t float_bits(float value);
static void cmd_append(struct cmd_writer *writer, const void *packet, uint32_t dwords);
static void cmd_emit_barrier(struct cmd_writer *writer, uint32_t src_stage, uint32_t dst_stage, uint32_t flags);
static void cmd_emit_viewport(struct cmd_writer *writer, uint32_t width, uint32_t height);
static void cmd_emit_scissor(struct cmd_writer *writer, uint32_t width, uint32_t height);
static void cmd_emit_bind_pipeline(struct cmd_writer *writer, uint64_t pso_va);
static void cmd_emit_bind_vb0(struct cmd_writer *writer, uint64_t vb_va, uint32_t size_bytes, uint32_t stride_bytes);
static void cmd_emit_bind_ib_u16(struct cmd_writer *writer, uint64_t ib_va);
static void cmd_emit_bind_desc_table(struct cmd_writer *writer, uint64_t table_va, uint16_t set_index, uint16_t table_size_16b, uint16_t flags);
static void cmd_emit_load_const(struct cmd_writer *writer, uint32_t offset_dwords, const uint32_t *data, uint32_t count_dwords);
static void cmd_emit_begin_rp(struct cmd_writer *writer, const struct gpu_scene_layout *layout, uint32_t target_index);
static void cmd_emit_draw(struct cmd_writer *writer, uint32_t vertex_count);
static void cmd_emit_draw_first(struct cmd_writer *writer, uint32_t vertex_count, uint32_t first_vertex);
static void cmd_emit_draw_indexed(struct cmd_writer *writer, uint32_t index_count);
static void cmd_emit_end_rp(struct cmd_writer *writer);
static void init_pipeline_state(GhciPipelineState *pso, const struct gpu_scene_layout *layout, int enable_depth, int enable_cull);
static void init_tex_pipeline_state(GhciPipelineState *pso, const struct gpu_scene_layout *layout, uint64_t fs_offset, uint32_t fs_regs);
static void init_tex_descriptors(GhciTextureDescriptor descs[GPU_SCENE_TEX_FACES], const struct gpu_scene_layout *layout);
static void init_sampler_descriptor(GhciSamplerDescriptor *samp);
static void init_render_pass_desc(GhciRenderPassDesc *rp, const struct gpu_scene_layout *layout, uint32_t target_index);
static void set_vertex(struct gpu_scene_vertex *vtx, float px, float py, float pz, float pw, float nx, float ny, float nz, float cr, float cg, float cb);
static void fill_background_vertices(struct gpu_scene_vertex *verts);
static void write_cube_face(struct gpu_scene_vertex *out, const float corners[4][3], const float normal[3], const float color[3]);
static void write_texcube_face(struct gpu_scene_vertex *out, const float corners[4][3], const float normal[3]);
static void fill_cube_vertices(struct gpu_scene_vertex *verts);
static void fill_texcube_vertices(struct gpu_scene_vertex *verts);
static void fill_torus_mesh(struct gpu_scene_vertex *verts, uint16_t *indices);
static uint32_t build_3d_frame_cmds(uint32_t *out_dwords, uint32_t max_dwords, const struct gpu_scene_layout *layout, uint32_t target_index, float angle_x, float angle_y, int use_torus);
static uint32_t build_texcube_frame_cmds(uint32_t *out_dwords, uint32_t max_dwords, const struct gpu_scene_layout *layout, uint32_t target_index, float angle_x, float angle_y, uint64_t pso_offset);
static void build_bg_constants(uint32_t out_const[CONST_COUNT_DWORDS]);
static void build_3d_constants(uint32_t out_const[CONST_COUNT_DWORDS], float aspect, float angle_x, float angle_y);
static void build_3d_constants_lit(uint32_t out_const[CONST_COUNT_DWORDS], float aspect, float angle_x, float angle_y, float ambient, float diffuse);
static int abs_diff_int(int a, int b);

/*
 * Populates the static resource buffer with GSI1 shaders, graphics pipeline
 * state objects, render pass descriptors, background quad vertices, cube mesh
 * vertices, and indexed torus mesh buffers.
 *
 * Returns 0 on success or -1 if the provided resource buffer is too small.
 */
int
gpu_scene_fill_resources(
	uint8_t *res_cpu,
	size_t res_bytes,
	const struct gpu_scene_layout *layout)
{
	GhciPipelineState pso_bg;
	GhciPipelineState pso_3d;
	GhciRenderPassDesc rp0;
	GhciRenderPassDesc rp1;
	GhciRenderPassDesc rp2;
	struct gpu_scene_vertex bg_verts[GPU_SCENE_BG_VERTICES];
	struct gpu_scene_vertex cube_verts[GPU_SCENE_CUBE_VERTICES];
	struct gpu_scene_vertex *torus_verts;
	uint16_t *torus_indices;

	/* Refuse an undersized resource buffer before touching memory. */
	if (res_cpu == NULL || layout == NULL || res_bytes < GPU_SCENE_RES_SIZE)
		return -1;

	/* Zero the entire resource area so all reserved fields stay 0. */
	memset(res_cpu, 0, GPU_SCENE_RES_SIZE);

	/* Copy pre-assembled vertex and fragment shader binaries. */
	memcpy(res_cpu + GPU_SCENE_OFF_VS, gpu_scene_vs_words, sizeof(gpu_scene_vs_words));
	memcpy(res_cpu + GPU_SCENE_OFF_FS, gpu_scene_fs_words, sizeof(gpu_scene_fs_words));

	/* Build pipeline state objects for the background quad and 3D geometry. */
	init_pipeline_state(&pso_bg, layout, 0, 0);
	init_pipeline_state(&pso_3d, layout, layout->depth_format != 0, layout->use_backface_cull);
	memcpy(res_cpu + GPU_SCENE_OFF_PSO_BG, &pso_bg, sizeof(pso_bg));
	memcpy(res_cpu + GPU_SCENE_OFF_PSO_3D, &pso_3d, sizeof(pso_3d));

	/* Build render pass descriptors for color targets 0, 1, and optional 2. */
	init_render_pass_desc(&rp0, layout, 0U);
	init_render_pass_desc(&rp1, layout, 1U);
	memcpy(res_cpu + GPU_SCENE_OFF_RP0, &rp0, sizeof(rp0));
	memcpy(res_cpu + GPU_SCENE_OFF_RP1, &rp1, sizeof(rp1));
	if (layout->color_va[2] != 0ULL) {
		init_render_pass_desc(&rp2, layout, 2U);
		memcpy(res_cpu + GPU_SCENE_OFF_RP2, &rp2, sizeof(rp2));
	}

	/* Build static vertex and index buffers for background, cube, and torus. */
	fill_background_vertices(bg_verts);
	memcpy(res_cpu + GPU_SCENE_OFF_VB_BG, bg_verts, sizeof(bg_verts));

	fill_cube_vertices(cube_verts);
	memcpy(res_cpu + GPU_SCENE_OFF_VB_CUBE, cube_verts, sizeof(cube_verts));

	torus_verts = (struct gpu_scene_vertex *)(void *)(res_cpu + GPU_SCENE_OFF_VB_TORUS);
	torus_indices = (uint16_t *)(void *)(res_cpu + GPU_SCENE_OFF_IB_TORUS);
	fill_torus_mesh(torus_verts, torus_indices);

	/* Succeeded: all static GPU resources are written into res_cpu. */
	return 0;
}

/*
 * Populates the textured-cube shaders, PSOs, texture and sampler descriptors,
 * UV vertex buffer, and six 64x64 RGBA8 face textures inside the upper half
 * of the resource buffer.
 *
 * Callers must call gpu_scene_fill_resources first so shared background and
 * render pass descriptors are initialized.  Returns 0 on success or -1 on
 * invalid arguments.
 */
int
gpu_scene_fill_tex_resources(
	uint8_t *res_cpu,
	size_t res_bytes,
	const struct gpu_scene_layout *layout)
{
	GhciPipelineState pso_tex;
	GhciPipelineState pso_tex_smooth;
	GhciTextureDescriptor tex_descs[GPU_SCENE_TEX_FACES];
	GhciSamplerDescriptor samp_desc;
	struct gpu_scene_vertex texcube_verts[GPU_SCENE_CUBE_VERTICES];
	int ret;

	/* Refuse an undersized resource buffer before touching memory. */
	if (res_cpu == NULL || layout == NULL || res_bytes < GPU_SCENE_RES_SIZE)
		return -1;

	/* Copy pre-assembled vertex and textured fragment shaders. */
	memcpy(res_cpu + GPU_SCENE_OFF_TEX_VS, gpu_scene_tex_vs_words, sizeof(gpu_scene_tex_vs_words));
	memcpy(res_cpu + GPU_SCENE_OFF_TEX_FS, gpu_scene_tex_fs_words, sizeof(gpu_scene_tex_fs_words));
	memcpy(res_cpu + GPU_SCENE_OFF_TEX_SMOOTH_FS,
	       gpu_scene_tex_smooth_fs_words,
	       sizeof(gpu_scene_tex_smooth_fs_words));

	/* Build pipeline state objects for nearest and 4-texel shader interpolation. */
	init_tex_pipeline_state(&pso_tex, layout, GPU_SCENE_OFF_TEX_FS, GPU_SCENE_TEX_FS_REGS);
	init_tex_pipeline_state(&pso_tex_smooth,
				layout,
				GPU_SCENE_OFF_TEX_SMOOTH_FS,
				GPU_SCENE_TEX_SMOOTH_FS_REGS);
	memcpy(res_cpu + GPU_SCENE_OFF_PSO_TEX, &pso_tex, sizeof(pso_tex));
	memcpy(res_cpu + GPU_SCENE_OFF_PSO_TEX_SMOOTH, &pso_tex_smooth, sizeof(pso_tex_smooth));

	/* Populate six 32-byte texture descriptors and one 16-byte sampler descriptor. */
	init_tex_descriptors(tex_descs, layout);
	memcpy(res_cpu + GPU_SCENE_OFF_TEX_DESC, tex_descs, sizeof(tex_descs));

	init_sampler_descriptor(&samp_desc);
	memcpy(res_cpu + GPU_SCENE_OFF_SAMP_DESC, &samp_desc, sizeof(samp_desc));

	/* Build the 36 cube vertices carrying face UVs in col.xy. */
	fill_texcube_vertices(texcube_verts);
	memcpy(res_cpu + GPU_SCENE_OFF_VB_TEXCUBE, texcube_verts, sizeof(texcube_verts));

	/* Generate all six 64x64 linear RGBA8 face textures in memory. */
	ret = gpu_scene_fill_all_textures(res_cpu + GPU_SCENE_OFF_TEX_BASE, GPU_SCENE_TEX_ALL_BYTES);
	if (ret != 0)
		return -1;

	/* Succeeded: all textured-cube GPU resources are populated. */
	return 0;
}

/*
 * Builds one frame's GHCI command stream for the rotating 3D cube scene.
 *
 * Returns the number of 32-bit command dwords written, or 0 on error or
 * insufficient output buffer capacity.
 */
uint32_t
gpu_scene_build_cube_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const struct gpu_scene_layout *layout,
	uint32_t target_index,
	float angle_x,
	float angle_y)
{
	uint32_t count;

	/* Emit the cube command stream using the shared 3D frame builder. */
	count = build_3d_frame_cmds(out_dwords, max_dwords, layout, target_index, angle_x, angle_y, 0);
	if (count == 0U)
		return 0U;

	/* Succeeded: return the emitted command dword count. */
	return count;
}

/*
 * Builds one frame's GHCI command stream for the indexed smooth-shaded torus.
 *
 * Returns the number of 32-bit command dwords written, or 0 on error or
 * insufficient output buffer capacity.
 */
uint32_t
gpu_scene_build_torus_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const struct gpu_scene_layout *layout,
	uint32_t target_index,
	float angle_x,
	float angle_y)
{
	uint32_t count;

	/* Emit the indexed torus command stream using the shared 3D frame builder. */
	count = build_3d_frame_cmds(out_dwords, max_dwords, layout, target_index, angle_x, angle_y, 1);
	if (count == 0U)
		return 0U;

	/* Succeeded: return the emitted command dword count. */
	return count;
}

/*
 * Builds one frame's GHCI command stream for the nearest-sampled textured
 * cube scene (texcube).
 *
 * Returns the number of 32-bit command dwords written, or 0 on error or
 * insufficient output buffer capacity.
 */
uint32_t
gpu_scene_build_texcube_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const struct gpu_scene_layout *layout,
	uint32_t target_index,
	float angle_x,
	float angle_y)
{
	uint32_t count;

	/* Emit the textured cube frame referencing the nearest-sampling PSO. */
	count = build_texcube_frame_cmds(out_dwords,
					 max_dwords,
					 layout,
					 target_index,
					 angle_x,
					 angle_y,
					 GPU_SCENE_OFF_PSO_TEX);
	if (count == 0U)
		return 0U;

	/* Succeeded: return the emitted command dword count. */
	return count;
}

/*
 * Builds one frame's GHCI command stream for texcube-smooth, which performs
 * interpolation of four texels in the shader.
 *
 * Returns the number of 32-bit command dwords written, or 0 on error or
 * insufficient output buffer capacity.
 */
uint32_t
gpu_scene_build_texcube_smooth_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const struct gpu_scene_layout *layout,
	uint32_t target_index,
	float angle_x,
	float angle_y)
{
	uint32_t count;

	/* Emit the textured cube frame referencing the 4-texel shader PSO. */
	count = build_texcube_frame_cmds(out_dwords,
					 max_dwords,
					 layout,
					 target_index,
					 angle_x,
					 angle_y,
					 GPU_SCENE_OFF_PSO_TEX_SMOOTH);
	if (count == 0U)
		return 0U;

	/* Succeeded: return the emitted command dword count. */
	return count;
}

/*
 * Extracts the 4x4 row-major MVP matrix for one 3D frame directly from
 * build_3d_constants so screen-space projection uses the exact GPU matrix.
 */
void
gpu_scene_get_3d_mvp(
	float out_mvp[16],
	float aspect,
	float angle_x,
	float angle_y)
{
	uint32_t consts[CONST_COUNT_DWORDS];
	uint32_t i;

	/* Guard against null output pointers. */
	if (out_mvp == NULL)
		return;

	/* Compute the exact constant bank dwords used by the GPU vertex shader. */
	build_3d_constants(consts, aspect, angle_x, angle_y);

	/* Unpack the leading 16 dwords as row-major IEEE-754 floats. */
	for (i = 0U; i < 16U; i++)
		memcpy(&out_mvp[i], &consts[i], sizeof(out_mvp[i]));
}

/*
 * Populates a caller-owned array with the 36 vertices of the cube mesh using
 * the same generator that fills the GPU vertex buffer.
 *
 * Returns the vertex count written, or 0 if the buffer is null or too small.
 */
uint32_t
gpu_scene_get_cube_vertices(
	struct gpu_scene_vertex *out_verts,
	uint32_t max_verts)
{
	/* Reject null pointers or undersized vertex buffers. */
	if (out_verts == NULL || max_verts < GPU_SCENE_CUBE_VERTICES)
		return 0U;

	/* Fill the caller's cached array with the cube vertex geometry. */
	fill_cube_vertices(out_verts);

	/* Succeeded: report the number of cube vertices written. */
	return GPU_SCENE_CUBE_VERTICES;
}

/*
 * Populates a caller-owned array with the 512 vertices of the parametric
 * torus mesh using the same generator that fills the GPU vertex buffer.
 *
 * Returns the vertex count written, or 0 if the buffer is null or too small.
 */
uint32_t
gpu_scene_get_torus_vertices(
	struct gpu_scene_vertex *out_verts,
	uint32_t max_verts)
{
	/* Reject null pointers or undersized vertex buffers. */
	if (out_verts == NULL || max_verts < GPU_SCENE_TORUS_VERTICES)
		return 0U;

	/* Fill only the vertex array, skipping index emission. */
	fill_torus_mesh(out_verts, NULL);

	/* Succeeded: report the number of torus vertices written. */
	return GPU_SCENE_TORUS_VERTICES;
}

/*
 * Projects an object's vertices through the frame's GPU MVP matrix and
 * computes a screen-clipped bounding rectangle padded by 2 pixels on all
 * sides and rounded outward horizontally to 16-pixel (64-byte) boundaries.
 *
 * Falls back to the full screen if any vertex has clip w <= 0 or NaN.
 */
void
gpu_scene_compute_object_rect(
	const struct gpu_scene_vertex *verts,
	uint32_t vertex_count,
	uint32_t screen_width,
	uint32_t screen_height,
	float angle_x,
	float angle_y,
	struct gpu_scene_rect *out_rect)
{
	float mvp[16];
	float aspect;
	float px;
	float py;
	float pz;
	float pw;
	float clip_x;
	float clip_y;
	float clip_w;
	float sx;
	float sy;
	float min_sx;
	float max_sx;
	float min_sy;
	float max_sy;
	float min_x_pad;
	float max_x_pad;
	float min_y_pad;
	float max_y_pad;
	uint32_t x0;
	uint32_t x1;
	uint32_t y0;
	uint32_t y1;
	uint32_t i;

	/* Guard against null output storage. */
	if (out_rect == NULL)
		return;

	/* Default to the full screen so every early exit returns a valid area. */
	out_rect->x = 0U;
	out_rect->y = 0U;
	out_rect->width = screen_width;
	out_rect->height = screen_height;

	/* Refuse empty inputs or degenerate framebuffer dimensions. */
	if (verts == NULL || vertex_count == 0U || screen_width == 0U || screen_height == 0U)
		return;

	/* Obtain the exact MVP matrix used by the GPU vertex shader. */
	aspect = (float)screen_width / (float)screen_height;
	gpu_scene_get_3d_mvp(mvp, aspect, angle_x, angle_y);

	/* Project every vertex into screen coordinates and accumulate min/max bounds. */
	min_sx = 0.0f;
	max_sx = 0.0f;
	min_sy = 0.0f;
	max_sy = 0.0f;
	for (i = 0U; i < vertex_count; i++) {
		px = verts[i].pos[0];
		py = verts[i].pos[1];
		pz = verts[i].pos[2];
		pw = verts[i].pos[3];

		clip_x = mvp[0] * px + mvp[1] * py + mvp[2] * pz + mvp[3] * pw;
		clip_y = mvp[4] * px + mvp[5] * py + mvp[6] * pz + mvp[7] * pw;
		clip_w = mvp[12] * px + mvp[13] * py + mvp[14] * pz + mvp[15] * pw;

		/* Fall back to the full screen whenever a vertex is on or behind the camera plane. */
		if (!(clip_w > 0.0f))
			return;

		sx = (clip_x / clip_w + 1.0f) * 0.5f * (float)screen_width;
		sy = (clip_y / clip_w + 1.0f) * 0.5f * (float)screen_height;

		/* Fall back to the full screen if projection produced a NaN coordinate. */
		if (!(sx == sx) || !(sy == sy))
			return;

		if (i == 0U) {
			min_sx = sx;
			max_sx = sx;
			min_sy = sy;
			max_sy = sy;
		} else {
			if (sx < min_sx)
				min_sx = sx;
			if (sx > max_sx)
				max_sx = sx;
			if (sy < min_sy)
				min_sy = sy;
			if (sy > max_sy)
				max_sy = sy;
		}
	}

	/* Expand bounds outward by 2 pixels on every side before clamping to integers. */
	min_x_pad = floorf(min_sx) - (float)GPU_SCENE_RECT_PAD_PX;
	max_x_pad = ceilf(max_sx) + (float)GPU_SCENE_RECT_PAD_PX;
	min_y_pad = floorf(min_sy) - (float)GPU_SCENE_RECT_PAD_PX;
	max_y_pad = ceilf(max_sy) + (float)GPU_SCENE_RECT_PAD_PX;

	/* Clamp left edge into [0, screen_width]. */
	if (min_x_pad <= 0.0f) {
		x0 = 0U;
	} else if (min_x_pad >= (float)screen_width) {
		x0 = screen_width;
	} else {
		x0 = (uint32_t)min_x_pad;
	}

	/* Clamp right edge into [0, screen_width]. */
	if (max_x_pad <= 0.0f) {
		x1 = 0U;
	} else if (max_x_pad >= (float)screen_width) {
		x1 = screen_width;
	} else {
		x1 = (uint32_t)max_x_pad;
	}

	/* Clamp top edge into [0, screen_height]. */
	if (min_y_pad <= 0.0f) {
		y0 = 0U;
	} else if (min_y_pad >= (float)screen_height) {
		y0 = screen_height;
	} else {
		y0 = (uint32_t)min_y_pad;
	}

	/* Clamp bottom edge into [0, screen_height]. */
	if (max_y_pad <= 0.0f) {
		y1 = 0U;
	} else if (max_y_pad >= (float)screen_height) {
		y1 = screen_height;
	} else {
		y1 = (uint32_t)max_y_pad;
	}

	/* Round horizontal bounds outward to 16-pixel (64-byte) alignment, then clip to screen. */
	x0 &= ~(GPU_SCENE_RECT_ALIGN_X_PX - 1U);
	x1 = (x1 + GPU_SCENE_RECT_ALIGN_X_PX - 1U) & ~(GPU_SCENE_RECT_ALIGN_X_PX - 1U);
	if (x1 > screen_width)
		x1 = screen_width;

	/* Keep the full-screen fallback if the clamped rectangle would be empty. */
	if (x1 <= x0 || y1 <= y0)
		return;

	out_rect->x = x0;
	out_rect->y = y0;
	out_rect->width = x1 - x0;
	out_rect->height = y1 - y0;
}

/*
 * Computes the smallest screen-space rectangle enclosing both a and b.
 *
 * When either input rectangle is empty, copies the other rectangle unchanged.
 */
void
gpu_scene_rect_union(
	struct gpu_scene_rect *out_rect,
	const struct gpu_scene_rect *a,
	const struct gpu_scene_rect *b)
{
	uint32_t x0;
	uint32_t y0;
	uint32_t x1;
	uint32_t y1;
	uint32_t ax1;
	uint32_t ay1;
	uint32_t bx1;
	uint32_t by1;

	/* Guard against null arguments. */
	if (out_rect == NULL || a == NULL || b == NULL)
		return;

	/* Handle empty input rectangles cleanly. */
	if (a->width == 0U || a->height == 0U) {
		*out_rect = *b;
		return;
	}
	if (b->width == 0U || b->height == 0U) {
		*out_rect = *a;
		return;
	}

	/* Compute outer bounds spanning both rectangles. */
	x0 = a->x < b->x ? a->x : b->x;
	y0 = a->y < b->y ? a->y : b->y;
	ax1 = a->x + a->width;
	bx1 = b->x + b->width;
	ay1 = a->y + a->height;
	by1 = b->y + b->height;
	x1 = ax1 > bx1 ? ax1 : bx1;
	y1 = ay1 > by1 ? ay1 : by1;

	out_rect->x = x0;
	out_rect->y = y0;
	out_rect->width = x1 - x0;
	out_rect->height = y1 - y0;
}

/*
 * Counts pixels in an XRGB8888 / BGRA8 image whose RGB differs clearly from
 * the expected vertical background gradient.
 */
uint64_t
gpu_scene_count_3d_foreground(
	const uint8_t *pixels,
	uint32_t width,
	uint32_t height,
	uint32_t pitch)
{
	const uint32_t *row;
	uint64_t count;
	uint32_t y;
	uint32_t x;
	uint32_t px;
	float t;
	int exp_r;
	int exp_g;
	int exp_b;
	int got_r;
	int got_g;
	int got_b;
	int diff_r;
	int diff_g;
	int diff_b;

	count = 0;

	/* Refuse null pointers or empty dimensions cleanly. */
	if (pixels == NULL || width == 0 || height == 0)
		return 0;

	/* Compare each pixel against the background gradient for its row. */
	for (y = 0; y < height; y++) {
		t = ((float)y + 0.5f) / (float)height;
		exp_r = (int)((GPU_SCENE_BG_TOP_R + (GPU_SCENE_BG_BOT_R - GPU_SCENE_BG_TOP_R) * t) * 255.0f + 0.5f);
		exp_g = (int)((GPU_SCENE_BG_TOP_G + (GPU_SCENE_BG_BOT_G - GPU_SCENE_BG_TOP_G) * t) * 255.0f + 0.5f);
		exp_b = (int)((GPU_SCENE_BG_TOP_B + (GPU_SCENE_BG_BOT_B - GPU_SCENE_BG_TOP_B) * t) * 255.0f + 0.5f);
		row = (const uint32_t *)(const void *)(pixels + (size_t)y * pitch);

		/* Scan each pixel in the row and count clear deviations from background. */
		for (x = 0; x < width; x++) {
			px = row[x];
			got_r = (int)((px >> 16) & 0xFFU);
			got_g = (int)((px >> 8) & 0xFFU);
			got_b = (int)(px & 0xFFU);
			diff_r = abs_diff_int(got_r, exp_r);
			diff_g = abs_diff_int(got_g, exp_g);
			diff_b = abs_diff_int(got_b, exp_b);

			/* Count any pixel whose RGB differs beyond the gradient tolerance. */
			if (diff_r > BG_DIFF_THRESHOLD ||
			    diff_g > BG_DIFF_THRESHOLD ||
			    diff_b > BG_DIFF_THRESHOLD) {
				count++;
			}
		}
	}

	/* Return the count of foreground pixels deviating from the background. */
	return count;
}

/* Reinterprets an IEEE-754 float as its 32-bit bit pattern. */
static uint32_t
float_bits(
	float value)
{
	uint32_t bits;

	/* Copy raw bytes to avoid strict-aliasing violations. */
	memcpy(&bits, &value, sizeof(bits));

	/* Return the raw 32-bit IEEE-754 representation. */
	return bits;
}

/* Appends raw packet dwords to the command writer, flagging overflow if full. */
static void
cmd_append(
	struct cmd_writer *writer,
	const void *packet,
	uint32_t dwords)
{
	/* Record overflow rather than writing past the end of the buffer. */
	if (writer->overflow || dwords > writer->capacity - writer->count) {
		writer->overflow = 1;
		return;
	}

	memcpy(&writer->dwords[writer->count], packet, (size_t)dwords * sizeof(uint32_t));
	writer->count += dwords;
}

/* Emits a GHCI CMD_BARRIER packet. */
static void
cmd_emit_barrier(
	struct cmd_writer *writer,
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
	cmd_append(writer, &pkt, 4U);
}

/* Emits a GHCI CMD_SET_VIEWPORT packet spanning the full render target. */
static void
cmd_emit_viewport(
	struct cmd_writer *writer,
	uint32_t width,
	uint32_t height)
{
	GhciCmdSetViewport pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_SET_VIEWPORT, 7U, 0U);
	pkt.x = 0.0f;
	pkt.y = 0.0f;
	pkt.width = (float)width;
	pkt.height = (float)height;
	pkt.min_depth = 0.0f;
	pkt.max_depth = 1.0f;
	cmd_append(writer, &pkt, 7U);
}

/* Emits a GHCI CMD_SET_SCISSOR packet spanning the full render target. */
static void
cmd_emit_scissor(
	struct cmd_writer *writer,
	uint32_t width,
	uint32_t height)
{
	GhciCmdSetScissor pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_SET_SCISSOR, 5U, 0U);
	pkt.x = 0;
	pkt.y = 0;
	pkt.width = width;
	pkt.height = height;
	cmd_append(writer, &pkt, 5U);
}

/* Emits a GHCI CMD_BIND_PIPELINE packet referencing an in-memory PSO. */
static void
cmd_emit_bind_pipeline(
	struct cmd_writer *writer,
	uint64_t pso_va)
{
	GhciCmdBindPipeline pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_BIND_PIPELINE, 3U, 0U);
	pkt.pso_gpu_va_lo = (uint32_t)pso_va;
	pkt.pso_gpu_va_hi = (uint32_t)(pso_va >> 32);
	cmd_append(writer, &pkt, 3U);
}

/* Emits a GHCI CMD_BIND_VERTEX_BUFFERS packet for binding slot 0. */
static void
cmd_emit_bind_vb0(
	struct cmd_writer *writer,
	uint64_t vb_va,
	uint32_t size_bytes,
	uint32_t stride_bytes)
{
	uint32_t pkt[6];

	pkt[0] = GHCI_MAKE_HEADER(GHCI_CMD_BIND_VERTEX_BUFFERS, 6U, 0U);
	pkt[1] = (1U << 16) | 0U;
	pkt[2] = (uint32_t)vb_va;
	pkt[3] = (uint32_t)(vb_va >> 32);
	pkt[4] = size_bytes;
	pkt[5] = stride_bytes;
	cmd_append(writer, pkt, 6U);
}

/* Emits a GHCI CMD_BIND_INDEX_BUFFER packet for 16-bit indices. */
static void
cmd_emit_bind_ib_u16(
	struct cmd_writer *writer,
	uint64_t ib_va)
{
	GhciCmdBindIndexBuffer pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_BIND_INDEX_BUFFER, 4U, 0U);
	pkt.buffer_va_lo = (uint32_t)ib_va;
	pkt.buffer_va_hi = (uint32_t)(ib_va >> 32);
	pkt.index_type = 0U;
	pkt.reserved = 0U;
	cmd_append(writer, &pkt, 4U);
}

/* Emits a GHCI CMD_BIND_DESCRIPTOR_TABLE packet for texture or sampler tables. */
static void
cmd_emit_bind_desc_table(
	struct cmd_writer *writer,
	uint64_t table_va,
	uint16_t set_index,
	uint16_t table_size_16b,
	uint16_t flags)
{
	GhciCmdBindDescriptorTable pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_BIND_DESCRIPTOR_TABLE, 4U, flags);
	pkt.table_va_lo = (uint32_t)table_va;
	pkt.table_va_hi = (uint32_t)(table_va >> 32);
	pkt.set_index = set_index;
	pkt.table_size_16b = table_size_16b;
	cmd_append(writer, &pkt, 4U);
}

/* Emits a GHCI CMD_LOAD_CONST packet writing dwords into the constant bank. */
static void
cmd_emit_load_const(
	struct cmd_writer *writer,
	uint32_t offset_dwords,
	const uint32_t *data,
	uint32_t count_dwords)
{
	GhciCmdLoadConst hdr;

	memset(&hdr, 0, sizeof(hdr));
	hdr.header = GHCI_MAKE_HEADER(GHCI_CMD_LOAD_CONST, 3U + count_dwords, 0U);
	hdr.offset_dwords = offset_dwords;
	hdr.count_dwords = count_dwords;
	cmd_append(writer, &hdr, 3U);
	cmd_append(writer, data, count_dwords);
}

/* Emits a GHCI CMD_BEGIN_RENDER_PASS packet clearing color and depth. */
static void
cmd_emit_begin_rp(
	struct cmd_writer *writer,
	const struct gpu_scene_layout *layout,
	uint32_t target_index)
{
	GhciCmdBeginRenderPass pkt;
	uint64_t rp_off;
	uint64_t rp_va;
	uint32_t clear_flags;

	/* Select the target render pass descriptor and clear flags. */
	if (target_index == 0U)
		rp_off = GPU_SCENE_OFF_RP0;
	else if (target_index == 1U)
		rp_off = GPU_SCENE_OFF_RP1;
	else
		rp_off = GPU_SCENE_OFF_RP2;

	rp_va = layout->res_va + rp_off;
	clear_flags = (1U << 0);

	/* Clear depth and stencil as well whenever a depth format is active. */
	if (layout->depth_format != 0)
		clear_flags |= (1U << 8) | (1U << 9);

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_BEGIN_RENDER_PASS, 10U, 0U);
	pkt.render_pass_desc_va_lo = (uint32_t)rp_va;
	pkt.render_pass_desc_va_hi = (uint32_t)(rp_va >> 32);
	pkt.render_area_offset = 0U;
	pkt.render_area_extent = (layout->width & 0xFFFFU) | ((layout->height & 0xFFFFU) << 16);
	pkt.color_clear_rgba = GPU_SCENE_CLEAR_RGBA;
	pkt.depth_clear_value = float_bits(1.0f);
	pkt.stencil_clear_value = 0U;
	pkt.flags = clear_flags;
	pkt.reserved = 0U;
	cmd_append(writer, &pkt, 10U);
}

/* Emits a non-indexed GHCI CMD_DRAW packet starting at vertex 0. */
static void
cmd_emit_draw(
	struct cmd_writer *writer,
	uint32_t vertex_count)
{
	cmd_emit_draw_first(writer, vertex_count, 0U);
}

/* Emits a non-indexed GHCI CMD_DRAW packet starting at first_vertex. */
static void
cmd_emit_draw_first(
	struct cmd_writer *writer,
	uint32_t vertex_count,
	uint32_t first_vertex)
{
	GhciCmdDraw pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_DRAW, 5U, 0U);
	pkt.vertex_count = vertex_count;
	pkt.instance_count = 1U;
	pkt.first_vertex = first_vertex;
	pkt.first_instance = 0U;
	cmd_append(writer, &pkt, 5U);
}

/* Emits an indexed GHCI CMD_DRAW_INDEXED packet. */
static void
cmd_emit_draw_indexed(
	struct cmd_writer *writer,
	uint32_t index_count)
{
	GhciCmdDrawIndexed pkt;

	memset(&pkt, 0, sizeof(pkt));
	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_DRAW_INDEXED, 6U, 0U);
	pkt.index_count = index_count;
	pkt.instance_count = 1U;
	pkt.first_index = 0U;
	pkt.vertex_offset = 0;
	pkt.first_instance = 0U;
	cmd_append(writer, &pkt, 6U);
}

/* Emits a GHCI CMD_END_RENDER_PASS packet. */
static void
cmd_emit_end_rp(
	struct cmd_writer *writer)
{
	GhciCmdEndRenderPass pkt;

	pkt.header = GHCI_MAKE_HEADER(GHCI_CMD_END_RENDER_PASS, 1U, 0U);
	cmd_append(writer, &pkt, 1U);
}

/* Initializes one 128-byte GhciPipelineState for background or 3D geometry. */
static void
init_pipeline_state(
	GhciPipelineState *pso,
	const struct gpu_scene_layout *layout,
	int enable_depth,
	int enable_cull)
{
	uint32_t cull_mode;

	memset(pso, 0, sizeof(*pso));
	pso->vs_code_va = layout->res_va + GPU_SCENE_OFF_VS;
	pso->fs_code_va = layout->res_va + GPU_SCENE_OFF_FS;
	pso->flags = GHCI_TOPOLOGY_TRIANGLE | (0x0FU << 12);

	/* Select back-face culling with CCW front faces when requested. */
	cull_mode = enable_cull ? GHCI_CULL_BACK : GHCI_CULL_NONE;
	pso->raster_state = cull_mode |
			    (GHCI_FRONT_CCW << 2) |
			    (GHCI_POLYGON_FILL << 3) |
			    (16U << 6);

	/* Enable depth test and write with LESS comparison when depth is active. */
	if (enable_depth)
		pso->depth_stencil_state = 1U | (1U << 1) | (GHCI_COMPARE_LESS << 2);
	else
		pso->depth_stencil_state = 0U;

	/* Disable blending and enable writes to all four RGBA channels. */
	pso->blend_state = 0x0FU << 27;
	pso->vertex_strides = GPU_SCENE_VERTEX_BYTES;
	pso->shader_resource_limits = GPU_SCENE_VS_REGS |
				      (GPU_SCENE_FS_REGS << 8) |
				      (GPU_SCENE_VARYING_VEC4 << 24);
	pso->compute_local_size = 0U;
	pso->compute_lds_and_flags = 0U;

	/* Bind three vec4 attributes (position, normal, color) from slot 0. */
	pso->attributes[0] = GHCI_VERTEX_ATTR_PACK(GHCI_FMT_R32G32B32A32_SFLOAT,
						   0U,
						   GHCI_VERTEX_INPUT_RATE_VERTEX,
						   0U);
	pso->attributes[1] = GHCI_VERTEX_ATTR_PACK(GHCI_FMT_R32G32B32A32_SFLOAT,
						   0U,
						   GHCI_VERTEX_INPUT_RATE_VERTEX,
						   16U);
	pso->attributes[2] = GHCI_VERTEX_ATTR_PACK(GHCI_FMT_R32G32B32A32_SFLOAT,
						   0U,
						   GHCI_VERTEX_INPUT_RATE_VERTEX,
						   32U);
}

/* Initializes one 128-byte GhciPipelineState for textured-cube rendering. */
static void
init_tex_pipeline_state(
	GhciPipelineState *pso,
	const struct gpu_scene_layout *layout,
	uint64_t fs_offset,
	uint32_t fs_regs)
{
	init_pipeline_state(pso, layout, layout->depth_format != 0, layout->use_backface_cull);
	pso->vs_code_va = layout->res_va + GPU_SCENE_OFF_TEX_VS;
	pso->fs_code_va = layout->res_va + fs_offset;
	pso->shader_resource_limits = GPU_SCENE_TEX_VS_REGS |
				      (fs_regs << 8) |
				      (GPU_SCENE_TEX_VARYING_VEC4 << 24);
}

/* Initializes the six 32-byte linear RGBA8 64x64 texture descriptors. */
static void
init_tex_descriptors(
	GhciTextureDescriptor descs[GPU_SCENE_TEX_FACES],
	const struct gpu_scene_layout *layout)
{
	uint32_t face;

	memset(descs, 0, sizeof(GhciTextureDescriptor) * GPU_SCENE_TEX_FACES);

	/* Populate each 32-byte face descriptor with reserved fields left 0. */
	for (face = 0U; face < GPU_SCENE_TEX_FACES; face++) {
		descs[face].base_address = layout->res_va +
					   GPU_SCENE_OFF_TEX_BASE +
					   (uint64_t)face * GPU_SCENE_TEX_BYTES;
		descs[face].width = (uint16_t)GPU_SCENE_TEX_SIZE;
		descs[face].height = (uint16_t)GPU_SCENE_TEX_SIZE;
		descs[face].depth = 1U;
		descs[face].format = GHCI_FMT_R8G8B8A8_UNORM;
		descs[face].mip_levels = 1U;
		descs[face].row_pitch_bytes = GPU_SCENE_TEX_PITCH;
		descs[face].slice_pitch_bytes = 0U;
		descs[face].sample_count = 1U;
		descs[face].dimension = GHCI_TEX_DIM_2D;
		descs[face].flags = 0U;
		descs[face].component_swizzle = TEX_SWIZZLE_RGBA;
	}
}

/* Initializes one 16-byte nearest ClampToEdge sampler descriptor. */
static void
init_sampler_descriptor(
	GhciSamplerDescriptor *samp)
{
	memset(samp, 0, sizeof(*samp));
	samp->min_filter = 0U;
	samp->mag_filter = 0U;
	samp->mipmap_mode = 0U;
	samp->address_mode_u = SAMP_ADDR_CLAMP_EDGE;
	samp->address_mode_v = SAMP_ADDR_CLAMP_EDGE;
	samp->address_mode_w = SAMP_ADDR_CLAMP_EDGE;
	samp->compare_enable = 0U;
	samp->compare_op = 0U;
	samp->lod_bias_fx8 = 0;
	samp->min_lod_fx4 = 0U;
	samp->max_lod_fx4 = 0U;
	samp->max_anisotropy = 1U;
	samp->border_color_type = 0U;
	samp->border_color_idx = 0U;
	samp->unnormalized_coords = 0U;
}

/* Initializes one 192-byte GhciRenderPassDesc for color target 0, 1, or 2. */
static void
init_render_pass_desc(
	GhciRenderPassDesc *rp,
	const struct gpu_scene_layout *layout,
	uint32_t target_index)
{
	memset(rp, 0, sizeof(*rp));

	/* Configure color attachment 0 with LoadOp=Clear and StoreOp=Store. */
	rp->colors[0].image_va = layout->color_va[target_index];
	rp->colors[0].row_pitch_bytes = layout->color_pitch;
	rp->colors[0].format = layout->color_format;
	rp->colors[0].ops = 1U;

	/* Configure the depth attachment when the hardware supports depth formats. */
	if (layout->depth_format != 0 && layout->depth_va != 0) {
		rp->depth_stencil.depth_stencil_va = layout->depth_va;
		rp->depth_stencil.row_pitch_bytes = layout->depth_pitch;
		rp->depth_stencil.format = layout->depth_format;
		rp->depth_stencil.ops = 1U | (1U << 4);
	}

	rp->width = (uint16_t)layout->width;
	rp->height = (uint16_t)layout->height;
	rp->layers = 1U;
	rp->samples = 1U;
}

/* Populates a single 48-byte vertex record. */
static void
set_vertex(
	struct gpu_scene_vertex *vtx,
	float px,
	float py,
	float pz,
	float pw,
	float nx,
	float ny,
	float nz,
	float cr,
	float cg,
	float cb)
{
	vtx->pos[0] = px;
	vtx->pos[1] = py;
	vtx->pos[2] = pz;
	vtx->pos[3] = pw;
	vtx->norm[0] = nx;
	vtx->norm[1] = ny;
	vtx->norm[2] = nz;
	vtx->norm[3] = 0.0f;
	vtx->col[0] = cr;
	vtx->col[1] = cg;
	vtx->col[2] = cb;
	vtx->col[3] = 1.0f;
}

/* Builds a two-triangle clip-space quad giving a dark vertical gradient. */
static void
fill_background_vertices(
	struct gpu_scene_vertex *verts)
{
	/* Triangle 0: top-left, bottom-left, bottom-right. */
	set_vertex(&verts[0], -1.0f, -1.0f, 0.99f, 1.0f, 0.0f, 0.0f, 1.0f,
		   GPU_SCENE_BG_TOP_R, GPU_SCENE_BG_TOP_G, GPU_SCENE_BG_TOP_B);
	set_vertex(&verts[1], -1.0f,  1.0f, 0.99f, 1.0f, 0.0f, 0.0f, 1.0f,
		   GPU_SCENE_BG_BOT_R, GPU_SCENE_BG_BOT_G, GPU_SCENE_BG_BOT_B);
	set_vertex(&verts[2],  1.0f,  1.0f, 0.99f, 1.0f, 0.0f, 0.0f, 1.0f,
		   GPU_SCENE_BG_BOT_R, GPU_SCENE_BG_BOT_G, GPU_SCENE_BG_BOT_B);

	/* Triangle 1: top-left, bottom-right, top-right. */
	set_vertex(&verts[3], -1.0f, -1.0f, 0.99f, 1.0f, 0.0f, 0.0f, 1.0f,
		   GPU_SCENE_BG_TOP_R, GPU_SCENE_BG_TOP_G, GPU_SCENE_BG_TOP_B);
	set_vertex(&verts[4],  1.0f,  1.0f, 0.99f, 1.0f, 0.0f, 0.0f, 1.0f,
		   GPU_SCENE_BG_BOT_R, GPU_SCENE_BG_BOT_G, GPU_SCENE_BG_BOT_B);
	set_vertex(&verts[5],  1.0f, -1.0f, 0.99f, 1.0f, 0.0f, 0.0f, 1.0f,
		   GPU_SCENE_BG_TOP_R, GPU_SCENE_BG_TOP_G, GPU_SCENE_BG_TOP_B);
}

/* Emits two CCW triangles for one face of the cube. */
static void
write_cube_face(
	struct gpu_scene_vertex *out,
	const float corners[4][3],
	const float normal[3],
	const float color[3])
{
	/* Triangle 0: corners 0, 1, 2. */
	set_vertex(&out[0], corners[0][0], corners[0][1], corners[0][2], 1.0f,
		   normal[0], normal[1], normal[2], color[0], color[1], color[2]);
	set_vertex(&out[1], corners[1][0], corners[1][1], corners[1][2], 1.0f,
		   normal[0], normal[1], normal[2], color[0], color[1], color[2]);
	set_vertex(&out[2], corners[2][0], corners[2][1], corners[2][2], 1.0f,
		   normal[0], normal[1], normal[2], color[0], color[1], color[2]);

	/* Triangle 1: corners 0, 2, 3. */
	set_vertex(&out[3], corners[0][0], corners[0][1], corners[0][2], 1.0f,
		   normal[0], normal[1], normal[2], color[0], color[1], color[2]);
	set_vertex(&out[4], corners[2][0], corners[2][1], corners[2][2], 1.0f,
		   normal[0], normal[1], normal[2], color[0], color[1], color[2]);
	set_vertex(&out[5], corners[3][0], corners[3][1], corners[3][2], 1.0f,
		   normal[0], normal[1], normal[2], color[0], color[1], color[2]);
}

/* Emits two CCW triangles for one textured cube face with (0, 0) at top-left. */
static void
write_texcube_face(
	struct gpu_scene_vertex *out,
	const float corners[4][3],
	const float normal[3])
{
	/* Triangle 0: bottom-left (0,1), bottom-right (1,1), top-right (1,0). */
	set_vertex(&out[0], corners[0][0], corners[0][1], corners[0][2], 1.0f,
		   normal[0], normal[1], normal[2], 0.0f, 1.0f, 0.0f);
	set_vertex(&out[1], corners[1][0], corners[1][1], corners[1][2], 1.0f,
		   normal[0], normal[1], normal[2], 1.0f, 1.0f, 0.0f);
	set_vertex(&out[2], corners[2][0], corners[2][1], corners[2][2], 1.0f,
		   normal[0], normal[1], normal[2], 1.0f, 0.0f, 0.0f);

	/* Triangle 1: bottom-left (0,1), top-right (1,0), top-left (0,0). */
	set_vertex(&out[3], corners[0][0], corners[0][1], corners[0][2], 1.0f,
		   normal[0], normal[1], normal[2], 0.0f, 1.0f, 0.0f);
	set_vertex(&out[4], corners[2][0], corners[2][1], corners[2][2], 1.0f,
		   normal[0], normal[1], normal[2], 1.0f, 0.0f, 0.0f);
	set_vertex(&out[5], corners[3][0], corners[3][1], corners[3][2], 1.0f,
		   normal[0], normal[1], normal[2], 0.0f, 0.0f, 0.0f);
}

/* Builds the 36 vertices of a 6-color cube with outward normals and CCW winding. */
static void
fill_cube_vertices(
	struct gpu_scene_vertex *verts)
{
	static const float pos_z[4][3] = {
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE }
	};
	static const float neg_z[4][3] = {
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE }
	};
	static const float pos_x[4][3] = {
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE }
	};
	static const float neg_x[4][3] = {
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE }
	};
	static const float pos_y[4][3] = {
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE }
	};
	static const float neg_y[4][3] = {
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE }
	};
	static const float n_pz[3] = {  0.0f,  0.0f,  1.0f };
	static const float n_nz[3] = {  0.0f,  0.0f, -1.0f };
	static const float n_px[3] = {  1.0f,  0.0f,  0.0f };
	static const float n_nx[3] = { -1.0f,  0.0f,  0.0f };
	static const float n_py[3] = {  0.0f,  1.0f,  0.0f };
	static const float n_ny[3] = {  0.0f, -1.0f,  0.0f };
	static const float c_pz[3] = { 0.94f, 0.24f, 0.22f };
	static const float c_nz[3] = { 0.16f, 0.82f, 0.88f };
	static const float c_px[3] = { 0.20f, 0.84f, 0.36f };
	static const float c_nx[3] = { 0.86f, 0.28f, 0.80f };
	static const float c_py[3] = { 0.96f, 0.82f, 0.20f };
	static const float c_ny[3] = { 0.28f, 0.48f, 0.96f };

	/* Populate all six cube faces with distinct vivid colors. */
	write_cube_face(&verts[0],  pos_z, n_pz, c_pz);
	write_cube_face(&verts[6],  neg_z, n_nz, c_nz);
	write_cube_face(&verts[12], pos_x, n_px, c_px);
	write_cube_face(&verts[18], neg_x, n_nx, c_nx);
	write_cube_face(&verts[24], pos_y, n_py, c_py);
	write_cube_face(&verts[30], neg_y, n_ny, c_ny);
}

/* Builds the 36 vertices of a textured cube with outward UVs in col.xy. */
static void
fill_texcube_vertices(
	struct gpu_scene_vertex *verts)
{
	static const float pos_z[4][3] = {
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE }
	};
	static const float neg_z[4][3] = {
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE }
	};
	static const float pos_x[4][3] = {
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE }
	};
	static const float neg_x[4][3] = {
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE }
	};
	static const float pos_y[4][3] = {
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE,  CUBE_HALF_SIZE, -CUBE_HALF_SIZE }
	};
	static const float neg_y[4][3] = {
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE, -CUBE_HALF_SIZE },
		{  CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE },
		{ -CUBE_HALF_SIZE, -CUBE_HALF_SIZE,  CUBE_HALF_SIZE }
	};
	static const float n_pz[3] = {  0.0f,  0.0f,  1.0f };
	static const float n_nz[3] = {  0.0f,  0.0f, -1.0f };
	static const float n_px[3] = {  1.0f,  0.0f,  0.0f };
	static const float n_nx[3] = { -1.0f,  0.0f,  0.0f };
	static const float n_py[3] = {  0.0f,  1.0f,  0.0f };
	static const float n_ny[3] = {  0.0f, -1.0f,  0.0f };

	/* Populate all six cube faces matching face order 1..6. */
	write_texcube_face(&verts[0],  pos_z, n_pz);
	write_texcube_face(&verts[6],  neg_z, n_nz);
	write_texcube_face(&verts[12], pos_x, n_px);
	write_texcube_face(&verts[18], neg_x, n_nx);
	write_texcube_face(&verts[24], pos_y, n_py);
	write_texcube_face(&verts[30], neg_y, n_ny);
}

/* Generates the smooth-normal parametric torus vertex and uint16 index buffers. */
static void
fill_torus_mesh(
	struct gpu_scene_vertex *verts,
	uint16_t *indices)
{
	uint32_t i;
	uint32_t j;
	uint32_t i1;
	uint32_t j1;
	uint32_t vidx;
	uint32_t iidx;
	uint16_t v00;
	uint16_t v10;
	uint16_t v11;
	uint16_t v01;
	float theta;
	float phi;
	float ct;
	float st;
	float cp;
	float sp;
	float radial;
	float px;
	float py;
	float pz;
	float nx;
	float ny;
	float nz;
	float cr;
	float cg;
	float cb;

	/* Compute 512 vertices with analytical outward unit normals and smooth hue. */
	vidx = 0U;
	for (i = 0; i < GPU_SCENE_TORUS_MAJOR_SEG; i++) {
		theta = (2.0f * PI_FLOAT * (float)i) / (float)GPU_SCENE_TORUS_MAJOR_SEG;
		ct = cosf(theta);
		st = sinf(theta);
		cr = 0.56f + 0.36f * cosf(theta);
		cg = 0.54f + 0.36f * cosf(theta - 2.0943951f);
		cb = 0.58f + 0.36f * cosf(theta - 4.1887902f);

		/* Populate every minor ring vertex at this major angle. */
		for (j = 0; j < GPU_SCENE_TORUS_MINOR_SEG; j++) {
			phi = (2.0f * PI_FLOAT * (float)j) / (float)GPU_SCENE_TORUS_MINOR_SEG;
			cp = cosf(phi);
			sp = sinf(phi);

			radial = TORUS_MAJOR_RADIUS + TORUS_MINOR_RADIUS * cp;
			px = radial * ct;
			py = radial * st;
			pz = TORUS_MINOR_RADIUS * sp;

			nx = cp * ct;
			ny = cp * st;
			nz = sp;

			set_vertex(&verts[vidx], px, py, pz, 1.0f, nx, ny, nz, cr, cg, cb);
			vidx++;
		}
	}

	/* Skip index emission when callers only request the vertex positions. */
	if (indices == NULL)
		return;

	/* Emit two outward-facing CCW triangles per (major, minor) surface quad. */
	iidx = 0U;
	for (i = 0; i < GPU_SCENE_TORUS_MAJOR_SEG; i++) {
		i1 = (i + 1U) % GPU_SCENE_TORUS_MAJOR_SEG;

		/* Emit two CCW triangles for each quad around the minor ring. */
		for (j = 0; j < GPU_SCENE_TORUS_MINOR_SEG; j++) {
			j1 = (j + 1U) % GPU_SCENE_TORUS_MINOR_SEG;
			v00 = (uint16_t)(i * GPU_SCENE_TORUS_MINOR_SEG + j);
			v10 = (uint16_t)(i1 * GPU_SCENE_TORUS_MINOR_SEG + j);
			v11 = (uint16_t)(i1 * GPU_SCENE_TORUS_MINOR_SEG + j1);
			v01 = (uint16_t)(i * GPU_SCENE_TORUS_MINOR_SEG + j1);

			indices[iidx + 0U] = v00;
			indices[iidx + 1U] = v10;
			indices[iidx + 2U] = v11;
			indices[iidx + 3U] = v00;
			indices[iidx + 4U] = v11;
			indices[iidx + 5U] = v01;
			iidx += 6U;
		}
	}
}

/* Emits one complete 3D frame (clear, gradient background, cube or torus, barrier). */
static uint32_t
build_3d_frame_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const struct gpu_scene_layout *layout,
	uint32_t target_index,
	float angle_x,
	float angle_y,
	int use_torus)
{
	struct cmd_writer writer;
	uint32_t bg_const[CONST_COUNT_DWORDS];
	uint32_t mesh_const[CONST_COUNT_DWORDS];
	float aspect;

	/* Reject invalid pointers, target indices, or unconfigured third targets. */
	if (out_dwords == NULL ||
	    layout == NULL ||
	    target_index >= GPU_SCENE_MAX_COLOR_TARGETS ||
	    layout->height == 0U) {
		return 0U;
	}

	if (target_index == 2U && layout->color_va[2] == 0ULL)
		return 0U;

	/* Initialize the command writer over the caller's packet array. */
	writer.dwords = out_dwords;
	writer.capacity = max_dwords;
	writer.count = 0U;
	writer.overflow = 0;

	/* Invalidate L2 if the hardware supports it after host memory writes. */
	if (layout->invalidate_l2) {
		cmd_emit_barrier(&writer,
				 GHCI_STAGE_BLT,
				 GHCI_STAGE_VF | GHCI_STAGE_VS | GHCI_STAGE_FS,
				 GHCI_BARRIER_FLAG_WAIT_IDLE | GHCI_BARRIER_FLAG_INVAL_L2);
	}

	/* Set viewport and scissor to the full target framebuffer. */
	cmd_emit_viewport(&writer, layout->width, layout->height);
	cmd_emit_scissor(&writer, layout->width, layout->height);

	/* Begin the render pass, clearing color and depth attachments. */
	cmd_emit_begin_rp(&writer, layout, target_index);

	/* Draw the dark vertical-gradient background quad without depth writes. */
	build_bg_constants(bg_const);
	cmd_emit_bind_pipeline(&writer, layout->res_va + GPU_SCENE_OFF_PSO_BG);
	cmd_emit_bind_vb0(&writer,
			  layout->res_va + GPU_SCENE_OFF_VB_BG,
			  GPU_SCENE_BG_VERTICES * GPU_SCENE_VERTEX_BYTES,
			  GPU_SCENE_VERTEX_BYTES);
	cmd_emit_load_const(&writer, 0U, bg_const, CONST_COUNT_DWORDS);
	cmd_emit_draw(&writer, GPU_SCENE_BG_VERTICES);

	/* Compute per-frame MVP and object-space light constants for the 3D mesh. */
	aspect = (float)layout->width / (float)layout->height;
	build_3d_constants(mesh_const, aspect, angle_x, angle_y);
	cmd_emit_bind_pipeline(&writer, layout->res_va + GPU_SCENE_OFF_PSO_3D);
	cmd_emit_load_const(&writer, 0U, mesh_const, CONST_COUNT_DWORDS);

	/* Bind either the indexed torus or non-indexed cube and issue the draw. */
	if (use_torus) {
		cmd_emit_bind_vb0(&writer,
				  layout->res_va + GPU_SCENE_OFF_VB_TORUS,
				  GPU_SCENE_TORUS_VERTICES * GPU_SCENE_VERTEX_BYTES,
				  GPU_SCENE_VERTEX_BYTES);
		cmd_emit_bind_ib_u16(&writer, layout->res_va + GPU_SCENE_OFF_IB_TORUS);
		cmd_emit_draw_indexed(&writer, GPU_SCENE_TORUS_INDICES);
	} else {
		cmd_emit_bind_vb0(&writer,
				  layout->res_va + GPU_SCENE_OFF_VB_CUBE,
				  GPU_SCENE_CUBE_VERTICES * GPU_SCENE_VERTEX_BYTES,
				  GPU_SCENE_VERTEX_BYTES);
		cmd_emit_draw(&writer, GPU_SCENE_CUBE_VERTICES);
	}

	/* Close the render pass and flush ROP writes out to memory. */
	cmd_emit_end_rp(&writer);
	cmd_emit_barrier(&writer,
			 GHCI_STAGE_ROP,
			 GHCI_STAGE_ROP | GHCI_STAGE_BLT,
			 GHCI_BARRIER_FLAG_WAIT_IDLE |
			 GHCI_BARRIER_FLAG_FLUSH_L1_DATA |
			 GHCI_BARRIER_FLAG_FLUSH_L2);

	/* Report overflow as zero dwords written. */
	if (writer.overflow)
		return 0U;

	/* Succeeded: return the number of emitted command dwords. */
	return writer.count;
}

/* Emits one complete textured-cube frame binding each face descriptor per draw. */
static uint32_t
build_texcube_frame_cmds(
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const struct gpu_scene_layout *layout,
	uint32_t target_index,
	float angle_x,
	float angle_y,
	uint64_t pso_offset)
{
	struct cmd_writer writer;
	uint32_t bg_const[CONST_COUNT_DWORDS];
	uint32_t mesh_const[CONST_COUNT_DWORDS];
	uint32_t inval_flags;
	uint32_t face;
	uint64_t face_desc_va;
	float aspect;

	/* Reject invalid pointers, target indices, or unconfigured third targets. */
	if (out_dwords == NULL ||
	    layout == NULL ||
	    target_index >= GPU_SCENE_MAX_COLOR_TARGETS ||
	    layout->height == 0U) {
		return 0U;
	}

	if (target_index == 2U && layout->color_va[2] == 0ULL)
		return 0U;

	/* Initialize the command writer over the caller's packet array. */
	writer.dwords = out_dwords;
	writer.capacity = max_dwords;
	writer.count = 0U;
	writer.overflow = 0;

	/* Invalidate texture and descriptor caches (plus L2 when present) before sampling. */
	inval_flags = GHCI_BARRIER_FLAG_WAIT_IDLE |
		      GHCI_BARRIER_FLAG_INVAL_TEX |
		      GHCI_BARRIER_FLAG_INVAL_DESCRIPTOR;
	if (layout->invalidate_l2)
		inval_flags |= GHCI_BARRIER_FLAG_INVAL_L2;
	cmd_emit_barrier(&writer,
			 GHCI_STAGE_BLT,
			 GHCI_STAGE_VF | GHCI_STAGE_VS | GHCI_STAGE_FS,
			 inval_flags);

	/* Set viewport and scissor to the full target framebuffer. */
	cmd_emit_viewport(&writer, layout->width, layout->height);
	cmd_emit_scissor(&writer, layout->width, layout->height);

	/* Begin the render pass, clearing color and depth attachments. */
	cmd_emit_begin_rp(&writer, layout, target_index);

	/* Draw the dark vertical-gradient background quad without depth writes. */
	build_bg_constants(bg_const);
	cmd_emit_bind_pipeline(&writer, layout->res_va + GPU_SCENE_OFF_PSO_BG);
	cmd_emit_bind_vb0(&writer,
			  layout->res_va + GPU_SCENE_OFF_VB_BG,
			  GPU_SCENE_BG_VERTICES * GPU_SCENE_VERTEX_BYTES,
			  GPU_SCENE_VERTEX_BYTES);
	cmd_emit_load_const(&writer, 0U, bg_const, CONST_COUNT_DWORDS);
	cmd_emit_draw(&writer, GPU_SCENE_BG_VERTICES);

	/* Compute per-frame MVP and weak-lighting constants for the textured cube. */
	aspect = (float)layout->width / (float)layout->height;
	build_3d_constants_lit(mesh_const,
			       aspect,
			       angle_x,
			       angle_y,
			       GPU_SCENE_TEX_AMBIENT,
			       GPU_SCENE_TEX_DIFFUSE);
	cmd_emit_bind_pipeline(&writer, layout->res_va + pso_offset);
	cmd_emit_load_const(&writer, 0U, mesh_const, CONST_COUNT_DWORDS);
	cmd_emit_bind_vb0(&writer,
			  layout->res_va + GPU_SCENE_OFF_VB_TEXCUBE,
			  GPU_SCENE_CUBE_VERTICES * GPU_SCENE_VERTEX_BYTES,
			  GPU_SCENE_VERTEX_BYTES);

	/* Bind the shared nearest ClampToEdge sampler table to graphics set 0. */
	cmd_emit_bind_desc_table(&writer,
				 layout->res_va + GPU_SCENE_OFF_SAMP_DESC,
				 0U,
				 SAMP_DESC_TABLE_16B,
				 (uint16_t)(GHCI_BIND_DESC_FLAG_INVAL_CACHE |
					    GHCI_BIND_DESC_FLAG_TABLE_KIND));

	/* Rebind each face's 32-byte texture descriptor at slot 0 and draw its 6 vertices. */
	for (face = 0U; face < GPU_SCENE_TEX_FACES; face++) {
		face_desc_va = layout->res_va +
			       GPU_SCENE_OFF_TEX_DESC +
			       (uint64_t)face * TEX_DESC_STRIDE_BYTES;
		cmd_emit_bind_desc_table(&writer,
					 face_desc_va,
					 0U,
					 TEX_DESC_TABLE_16B,
					 (uint16_t)GHCI_BIND_DESC_FLAG_INVAL_CACHE);
		cmd_emit_draw_first(&writer, CUBE_FACE_VERTICES, face * CUBE_FACE_VERTICES);
	}

	/* Close the render pass and flush ROP writes out to memory. */
	cmd_emit_end_rp(&writer);
	cmd_emit_barrier(&writer,
			 GHCI_STAGE_ROP,
			 GHCI_STAGE_ROP | GHCI_STAGE_BLT,
			 GHCI_BARRIER_FLAG_WAIT_IDLE |
			 GHCI_BARRIER_FLAG_FLUSH_L1_DATA |
			 GHCI_BARRIER_FLAG_FLUSH_L2);

	/* Report overflow as zero dwords written. */
	if (writer.overflow)
		return 0U;

	/* Succeeded: return the number of emitted command dwords. */
	return writer.count;
}

/* Fills constant bank values for an unlit clip-space background quad draw. */
static void
build_bg_constants(
	uint32_t out_const[CONST_COUNT_DWORDS])
{
	float vals[CONST_COUNT_DWORDS];
	uint32_t i;

	memset(vals, 0, sizeof(vals));

	/* Identity 4x4 matrix in c0..c15 passes clip coordinates unchanged. */
	vals[0] = 1.0f;
	vals[5] = 1.0f;
	vals[10] = 1.0f;
	vals[15] = 1.0f;

	/* Ambient 1.0 with diffuse 0.0 outputs vertex gradient colors unmodified. */
	vals[19] = 1.0f;
	vals[20] = 0.0f;

	/* Convert floats to IEEE-754 dwords for CMD_LOAD_CONST. */
	for (i = 0; i < CONST_COUNT_DWORDS; i++)
		out_const[i] = float_bits(vals[i]);
}

/* Computes MVP matrix rows and default light constants for cube and torus. */
static void
build_3d_constants(
	uint32_t out_const[CONST_COUNT_DWORDS],
	float aspect,
	float angle_x,
	float angle_y)
{
	build_3d_constants_lit(out_const, aspect, angle_x, angle_y, LIGHT_AMBIENT, LIGHT_DIFFUSE);
}

/* Computes MVP matrix rows and object-space light constants with caller lighting. */
static void
build_3d_constants_lit(
	uint32_t out_const[CONST_COUNT_DWORDS],
	float aspect,
	float angle_x,
	float angle_y,
	float ambient,
	float diffuse)
{
	float vals[CONST_COUNT_DWORDS];
	float cx;
	float sx;
	float cy;
	float sy;
	float r[3][3];
	float fx;
	float fy;
	float a;
	float b;
	float lw[3];
	float l_len;
	float lo[3];
	uint32_t i;

	cx = cosf(angle_x);
	sx = sinf(angle_x);
	cy = cosf(angle_y);
	sy = sinf(angle_y);

	/* Compose model rotation R = Rx(angle_x) * Ry(angle_y). */
	r[0][0] = cy;
	r[0][1] = 0.0f;
	r[0][2] = sy;
	r[1][0] = sx * sy;
	r[1][1] = cx;
	r[1][2] = -sx * cy;
	r[2][0] = -cx * sy;
	r[2][1] = sx;
	r[2][2] = cx * cy;

	/*
	 * Perspective projection into GHCI/Vulkan clip space (X right, Y down,
	 * Z in [0, W]) with camera at (0, 0, CAMERA_DISTANCE) looking toward -Z.
	 */
	fx = PROJ_FOCAL / aspect;
	fy = -PROJ_FOCAL;
	a = PROJ_FAR / (PROJ_FAR - PROJ_NEAR);
	b = -(PROJ_FAR * PROJ_NEAR) / (PROJ_FAR - PROJ_NEAR);

	/* Row 0: X_clip = fx * (r00*x + r01*y + r02*z). */
	vals[0] = fx * r[0][0];
	vals[1] = fx * r[0][1];
	vals[2] = fx * r[0][2];
	vals[3] = 0.0f;

	/* Row 1: Y_clip = fy * (r10*x + r11*y + r12*z). */
	vals[4] = fy * r[1][0];
	vals[5] = fy * r[1][1];
	vals[6] = fy * r[1][2];
	vals[7] = 0.0f;

	/* Row 2: Z_clip = a * (CAMERA_DISTANCE - wz) + b. */
	vals[8] = -a * r[2][0];
	vals[9] = -a * r[2][1];
	vals[10] = -a * r[2][2];
	vals[11] = a * CAMERA_DISTANCE + b;

	/* Row 3: W_clip = CAMERA_DISTANCE - wz. */
	vals[12] = -r[2][0];
	vals[13] = -r[2][1];
	vals[14] = -r[2][2];
	vals[15] = CAMERA_DISTANCE;

	/* Rotate the single world-space directional light into object space via R^T. */
	lw[0] = 0.15f;
	lw[1] = 0.45f;
	lw[2] = 0.88f;
	l_len = sqrtf(lw[0] * lw[0] + lw[1] * lw[1] + lw[2] * lw[2]);
	lw[0] /= l_len;
	lw[1] /= l_len;
	lw[2] /= l_len;

	lo[0] = r[0][0] * lw[0] + r[1][0] * lw[1] + r[2][0] * lw[2];
	lo[1] = r[0][1] * lw[0] + r[1][1] * lw[1] + r[2][1] * lw[2];
	lo[2] = r[0][2] * lw[0] + r[1][2] * lw[1] + r[2][2] * lw[2];

	vals[16] = lo[0];
	vals[17] = lo[1];
	vals[18] = lo[2];
	vals[19] = ambient;
	vals[20] = diffuse;

	/* Convert all 21 constant floats to IEEE-754 dwords. */
	for (i = 0; i < CONST_COUNT_DWORDS; i++)
		out_const[i] = float_bits(vals[i]);
}

/* Returns the absolute integer difference between two channel values. */
static int
abs_diff_int(
	int a,
	int b)
{
	/* Compute positive distance without signed overflow. */
	if (a >= b)
		return a - b;

	/* Return the positive difference when b exceeds a. */
	return b - a;
}
