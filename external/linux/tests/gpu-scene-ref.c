/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Procedural 64x64 RGBA8 face textures, analytical ray-cube reference
 * renderer, and framebuffer comparator for textured cube scenes.
 */

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu-scene-ref.h"

#define FACE_NONE		255U
#define RAY_EPSILON		1.0e-12f
#define BORDER_OUTER_PX		2U
#define BORDER_INNER_PX		3U
#define CORNER_MARK_END		12U
#define CORNER_OUTLINE_END	13U
#define DIGIT_COLS		5U
#define DIGIT_ROWS		7U
#define DIGIT_SCALE		5U
#define DIGIT_ORIGIN_X		19U
#define DIGIT_ORIGIN_Y		14U
#define DIGIT_WIDTH		(DIGIT_COLS * DIGIT_SCALE)
#define DIGIT_HEIGHT		(DIGIT_ROWS * DIGIT_SCALE)
#define DIGIT_OUTLINE_RADIUS	2
#define CHECKER_SHIFT		3U
#define GRADIENT_SPAN		76
#define BG_TOP_R		0.04f
#define BG_TOP_G		0.06f
#define BG_TOP_B		0.12f
#define BG_BOT_R		0.10f
#define BG_BOT_G		0.14f
#define BG_BOT_B		0.22f

/*
 * Per-frame camera, rotation, and lighting state shared across all pixels
 * evaluated during one analytical ray-cube reference pass.
 */
struct ref_frame_state {
	float rot[3][3];
	float inv_fx;
	float inv_fy;
	float cam_obj[3];
	float face_light[GPU_SCENE_TEX_FACES];
};

/*
 * Analytical hit record for one pixel on the scanline sliding window.
 *
 * Holds the intersected face index (or FACE_NONE for background), surface
 * coordinates (u, v) in [0, 1], and shaded reference RGB values.
 */
struct ref_pixel {
	uint8_t face;
	uint8_t rgb[3];
	float u;
	float v;
};

/*
 * Original 5x7 bitmaps for digits 1..6 (bit 4 is leftmost column, row 0 is
 * top).  Each digit is asymmetric in both axes so flips and rotations stand
 * out immediately on screen.
 */
static const uint8_t digit_bitmaps[GPU_SCENE_TEX_FACES][DIGIT_ROWS] = {
	/* 1 */
	{ 0x04U, 0x0CU, 0x04U, 0x04U, 0x04U, 0x04U, 0x1FU },
	/* 2 */
	{ 0x0EU, 0x11U, 0x01U, 0x06U, 0x08U, 0x10U, 0x1FU },
	/* 3 */
	{ 0x1FU, 0x02U, 0x04U, 0x0EU, 0x01U, 0x11U, 0x0EU },
	/* 4 */
	{ 0x02U, 0x06U, 0x0AU, 0x12U, 0x1FU, 0x02U, 0x02U },
	/* 5 */
	{ 0x1FU, 0x10U, 0x1EU, 0x01U, 0x01U, 0x11U, 0x0EU },
	/* 6 */
	{ 0x06U, 0x08U, 0x10U, 0x1EU, 0x11U, 0x11U, 0x0EU }
};

/*
 * Distinct light and dark checkerboard RGB pairs for faces 1..6, leaving
 * headroom for the U-to-R and V-to-G gradients.
 */
static const uint8_t face_checker_light[GPU_SCENE_TEX_FACES][3] = {
	{ 168U,  56U,  52U },
	{  36U, 144U, 168U },
	{  42U, 148U,  72U },
	{ 144U,  48U, 152U },
	{ 168U, 132U,  36U },
	{  44U,  84U, 172U }
};

/* Dark square base RGB values paired with face_checker_light for faces 1..6. */
static const uint8_t face_checker_dark[GPU_SCENE_TEX_FACES][3] = {
	{ 108U,  32U,  30U },
	{  20U,  92U, 114U },
	{  24U,  96U,  44U },
	{  92U,  28U, 102U },
	{ 112U,  86U,  20U },
	{  26U,  52U, 118U }
};

/* Outward unit normals of the six cube faces in face order (+Z, -Z, +X, -X, +Y, -Y). */
static const float face_normals[GPU_SCENE_TEX_FACES][3] = {
	{  0.0f,  0.0f,  1.0f },
	{  0.0f,  0.0f, -1.0f },
	{  1.0f,  0.0f,  0.0f },
	{ -1.0f,  0.0f,  0.0f },
	{  0.0f,  1.0f,  0.0f },
	{  0.0f, -1.0f,  0.0f }
};

static int clamp_int(int value, int low, int high);
static uint8_t clamp_u8_int(int value);
static uint8_t float_to_u8(float value);
static uint32_t abs_diff_u8(uint8_t a, uint8_t b);
static int digit_pixel_set(uint32_t face_index, int tx, int ty);
static int digit_outline_set(uint32_t face_index, int tx, int ty);
static void init_ref_frame_state(struct ref_frame_state *state, uint32_t width, uint32_t height, float angle_x, float angle_y);
static void sample_texture_nearest(const uint8_t *tex, float u, float v, float out_rgb[3]);
static void sample_texture_smooth(const uint8_t *tex, float u, float v, float out_rgb[3]);
static void trace_cube_pixel(const struct ref_frame_state *state, const uint8_t *textures, uint32_t width, uint32_t height, uint32_t x, uint32_t y, int smooth, struct ref_pixel *out);
static void eval_scanline(const struct ref_frame_state *state, const uint8_t *textures, uint32_t width, uint32_t height, uint32_t y, int smooth, struct ref_pixel *row);
static int is_near_texel_boundary(float u, float v);
static int has_uniform_3x3_face(const struct ref_pixel *prev_row, const struct ref_pixel *cur_row, const struct ref_pixel *next_row, uint32_t width, uint32_t x, uint8_t face);

/*
 * Generates one 64x64 linear RGBA8 procedural face texture into dst_rgba.
 *
 * Each face contains a distinct base-color checkerboard, a U-to-R and V-to-G
 * directional gradient, a white outer frame with dark inner trim, four corner
 * markers (top-left red, top-right green, bottom-left blue, bottom-right
 * yellow), and a large scaled digit 1..6 with a dark outline.
 *
 * Returns 0 on success or -1 on invalid arguments.
 */
int
gpu_scene_fill_face_texture(
	uint8_t *dst_rgba,
	size_t dst_bytes,
	uint32_t face_index)
{
	uint32_t ty;
	uint32_t tx;
	uint32_t checker;
	uint8_t *pixel;
	int r;
	int g;
	int b;
	int on_digit;
	int on_outline;

	/* Validate output buffer capacity and face index. */
	if (dst_rgba == NULL || dst_bytes < GPU_SCENE_TEX_BYTES || face_index >= GPU_SCENE_TEX_FACES)
		return -1;

	/* Synthesize every texel in top-to-bottom, left-to-right row order. */
	for (ty = 0U; ty < GPU_SCENE_TEX_SIZE; ty++) {
		for (tx = 0U; tx < GPU_SCENE_TEX_SIZE; tx++) {
			pixel = dst_rgba + (size_t)ty * GPU_SCENE_TEX_PITCH + (size_t)tx * 4U;

			/* Base checkerboard pattern using per-face light and dark colors. */
			checker = ((tx >> CHECKER_SHIFT) ^ (ty >> CHECKER_SHIFT)) & 1U;
			if (checker == 0U) {
				r = (int)face_checker_light[face_index][0];
				g = (int)face_checker_light[face_index][1];
				b = (int)face_checker_light[face_index][2];
			} else {
				r = (int)face_checker_dark[face_index][0];
				g = (int)face_checker_dark[face_index][1];
				b = (int)face_checker_dark[face_index][2];
			}

			/* Add orthogonal channel gradients: +U raises red, +V raises green. */
			r += (int)((tx * (uint32_t)GRADIENT_SPAN) / (GPU_SCENE_TEX_SIZE - 1U));
			g += (int)((ty * (uint32_t)GRADIENT_SPAN) / (GPU_SCENE_TEX_SIZE - 1U));

			/* Overlay the outer border, corner orientation marks, and centered digit. */
			if (tx < BORDER_OUTER_PX || tx >= GPU_SCENE_TEX_SIZE - BORDER_OUTER_PX ||
			    ty < BORDER_OUTER_PX || ty >= GPU_SCENE_TEX_SIZE - BORDER_OUTER_PX) {
				r = 244;
				g = 244;
				b = 244;
			} else if (tx < CORNER_MARK_END && ty < CORNER_MARK_END) {
				/* Top-left marker: red. */
				r = 248;
				g = 28;
				b = 28;
			} else if (tx >= GPU_SCENE_TEX_SIZE - CORNER_MARK_END && ty < CORNER_MARK_END) {
				/* Top-right marker: green. */
				r = 28;
				g = 232;
				b = 48;
			} else if (tx < CORNER_MARK_END && ty >= GPU_SCENE_TEX_SIZE - CORNER_MARK_END) {
				/* Bottom-left marker: blue. */
				r = 32;
				g = 72;
				b = 248;
			} else if (tx >= GPU_SCENE_TEX_SIZE - CORNER_MARK_END &&
				   ty >= GPU_SCENE_TEX_SIZE - CORNER_MARK_END) {
				/* Bottom-right marker: yellow. */
				r = 248;
				g = 232;
				b = 28;
			} else if (tx < BORDER_INNER_PX || tx >= GPU_SCENE_TEX_SIZE - BORDER_INNER_PX ||
				   ty < BORDER_INNER_PX || ty >= GPU_SCENE_TEX_SIZE - BORDER_INNER_PX ||
				   (tx < CORNER_OUTLINE_END && ty < CORNER_OUTLINE_END) ||
				   (tx >= GPU_SCENE_TEX_SIZE - CORNER_OUTLINE_END && ty < CORNER_OUTLINE_END) ||
				   (tx < CORNER_OUTLINE_END && ty >= GPU_SCENE_TEX_SIZE - CORNER_OUTLINE_END) ||
				   (tx >= GPU_SCENE_TEX_SIZE - CORNER_OUTLINE_END &&
				    ty >= GPU_SCENE_TEX_SIZE - CORNER_OUTLINE_END)) {
				/* Dark inner frame separating borders and corner marks from the body. */
				r = 20;
				g = 20;
				b = 28;
			} else {
				/* Draw the large scaled face digit with a high-contrast dark outline. */
				on_digit = digit_pixel_set(face_index, (int)tx, (int)ty);
				if (on_digit != 0) {
					r = 252;
					g = 252;
					b = 252;
				} else {
					on_outline = digit_outline_set(face_index, (int)tx, (int)ty);
					if (on_outline != 0) {
						r = 18;
						g = 18;
						b = 24;
					}
				}
			}

			/* Store RGBA8 bytes in R, G, B, A order for GHCI_FMT_R8G8B8A8_UNORM. */
			pixel[0] = clamp_u8_int(r);
			pixel[1] = clamp_u8_int(g);
			pixel[2] = clamp_u8_int(b);
			pixel[3] = 255U;
		}
	}

	/* Succeeded: face_index texture has been generated into dst_rgba. */
	return 0;
}

/*
 * Generates all six 64x64 RGBA8 face textures consecutively into dst_rgba.
 *
 * Returns 0 on success or -1 if the destination buffer is too small.
 */
int
gpu_scene_fill_all_textures(
	uint8_t *dst_rgba,
	size_t dst_bytes)
{
	uint32_t face;
	int ret;

	/* Validate capacity for all six contiguous face images. */
	if (dst_rgba == NULL || dst_bytes < GPU_SCENE_TEX_ALL_BYTES)
		return -1;

	/* Generate faces 0..5 consecutively at 16 KiB stride. */
	for (face = 0U; face < GPU_SCENE_TEX_FACES; face++) {
		ret = gpu_scene_fill_face_texture(dst_rgba + (size_t)face * GPU_SCENE_TEX_BYTES,
						  GPU_SCENE_TEX_BYTES,
						  face);
		if (ret != 0)
			return -1;
	}

	/* Succeeded: all six face textures are populated. */
	return 0;
}

/*
 * Renders one full XRGB8888 reference frame of the textured cube using
 * analytical ray-cube intersection rather than triangle rasterization.
 *
 * If textures_override is non-NULL it supplies 6 consecutive 64x64 RGBA8
 * textures; otherwise the standard procedural textures are generated.
 *
 * Returns 0 on success or -1 on invalid arguments or allocation failure.
 */
int
gpu_scene_render_texcube_ref(
	uint8_t *pixels,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	float angle_x,
	float angle_y,
	int smooth,
	const uint8_t *textures_override)
{
	struct ref_frame_state state;
	struct ref_pixel hit;
	uint8_t *generated;
	const uint8_t *textures;
	uint32_t *row;
	uint32_t y;
	uint32_t x;
	float t;
	uint8_t bg_r;
	uint8_t bg_g;
	uint8_t bg_b;
	int ret;

	/* Reject invalid output buffer or empty dimensions. */
	if (pixels == NULL || width == 0U || height == 0U || pitch < width * 4U)
		return -1;

	generated = NULL;
	textures = textures_override;

	/* Generate the procedural textures when the caller did not supply overrides. */
	if (textures == NULL) {
		generated = malloc(GPU_SCENE_TEX_ALL_BYTES);
		if (generated == NULL)
			return -1;

		ret = gpu_scene_fill_all_textures(generated, GPU_SCENE_TEX_ALL_BYTES);
		if (ret != 0) {
			free(generated);
			return -1;
		}
		textures = generated;
	}

	/* Precompute rotation, inverse projection scale, and per-face light. */
	init_ref_frame_state(&state, width, height, angle_x, angle_y);

	/* Evaluate every pixel independently with ray-cube intersection. */
	for (y = 0U; y < height; y++) {
		t = ((float)y + 0.5f) / (float)height;
		bg_r = float_to_u8(BG_TOP_R + (BG_BOT_R - BG_TOP_R) * t);
		bg_g = float_to_u8(BG_TOP_G + (BG_BOT_G - BG_TOP_G) * t);
		bg_b = float_to_u8(BG_TOP_B + (BG_BOT_B - BG_TOP_B) * t);
		row = (uint32_t *)(void *)(pixels + (size_t)y * pitch);

		/* Shade either the intersected cube face or the vertical gradient background. */
		for (x = 0U; x < width; x++) {
			trace_cube_pixel(&state, textures, width, height, x, y, smooth, &hit);
			if (hit.face == FACE_NONE) {
				row[x] = 0xFF000000U |
					 ((uint32_t)bg_r << 16) |
					 ((uint32_t)bg_g << 8) |
					 (uint32_t)bg_b;
			} else {
				row[x] = 0xFF000000U |
					 ((uint32_t)hit.rgb[0] << 16) |
					 ((uint32_t)hit.rgb[1] << 8) |
					 (uint32_t)hit.rgb[2];
			}
		}
	}

	free(generated);

	/* Succeeded: full reference frame written into pixels. */
	return 0;
}

/*
 * Compares a rendered XRGB8888 / BGRA8 framebuffer against the independent
 * analytical CPU reference for texcube (smooth == 0) or texcube-smooth
 * (smooth != 0).
 *
 * Excludes pixels within 1 pixel of the silhouette or face seams (non-uniform
 * 3x3 face neighborhood) and, for nearest sampling, pixels within 1/16 texel
 * of a texel boundary.  Marks passed when >= 99.9% of compared pixels stay
 * within tolerance, compared pixels cover >= 50% of cube pixels, and at least
 * two faces are visible.
 *
 * Returns 0 on completion (inspect result->passed for verdict) or -1 on error.
 */
int
gpu_scene_compare_texcube(
	const uint8_t *pixels,
	uint32_t width,
	uint32_t height,
	uint32_t pitch,
	float angle_x,
	float angle_y,
	int smooth,
	struct gpu_scene_compare_result *result)
{
	struct ref_frame_state state;
	struct ref_pixel *rows[3];
	struct ref_pixel *prev_row;
	struct ref_pixel *cur_row;
	struct ref_pixel *next_row;
	uint8_t *textures;
	const uint32_t *fb_row;
	uint32_t y;
	uint32_t x;
	uint32_t px;
	uint32_t diff_r;
	uint32_t diff_g;
	uint32_t diff_b;
	uint32_t pix_diff;
	uint32_t tol;
	uint32_t face;
	uint8_t got_r;
	uint8_t got_g;
	uint8_t got_b;
	struct gpu_scene_compare_diff *entry;
	int ret;
	int uniform;
	int near_edge;

	/* Reject invalid arguments before allocating temporary buffers. */
	if (pixels == NULL || result == NULL || width == 0U || height == 0U || pitch < width * 4U)
		return -1;

	memset(result, 0, sizeof(*result));
	result->tolerance = smooth != 0 ? GPU_SCENE_TOL_SMOOTH : GPU_SCENE_TOL_NEAREST;
	tol = (uint32_t)result->tolerance;

	/* Generate the expected procedural textures independently of GPU memory. */
	textures = malloc(GPU_SCENE_TEX_ALL_BYTES);
	if (textures == NULL)
		return -1;

	ret = gpu_scene_fill_all_textures(textures, GPU_SCENE_TEX_ALL_BYTES);
	if (ret != 0) {
		free(textures);
		return -1;
	}

	/* Allocate a 3-row sliding buffer so every pixel is traced once. */
	rows[0] = calloc((size_t)width * 3U, sizeof(*rows[0]));
	if (rows[0] == NULL) {
		free(textures);
		return -1;
	}
	rows[1] = rows[0] + width;
	rows[2] = rows[1] + width;

	/* Precompute frame matrices and per-face light intensities. */
	init_ref_frame_state(&state, width, height, angle_x, angle_y);

	/* Prime row 0 before entering the scanline comparison loop. */
	eval_scanline(&state, textures, width, height, 0U, smooth, rows[0]);

	/* Walk every scanline, evaluating row y+1 on demand for the 3x3 check. */
	for (y = 0U; y < height; y++) {
		if (y + 1U < height) {
			eval_scanline(&state,
				      textures,
				      width,
				      height,
				      y + 1U,
				      smooth,
				      rows[(y + 1U) % 3U]);
		}

		prev_row = y > 0U ? rows[(y - 1U) % 3U] : NULL;
		cur_row = rows[y % 3U];
		next_row = (y + 1U < height) ? rows[(y + 1U) % 3U] : NULL;
		fb_row = (const uint32_t *)(const void *)(pixels + (size_t)y * pitch);

		/* Compare every cube pixel on this scanline against the CPU reference. */
		for (x = 0U; x < width; x++) {
			if (cur_row[x].face == FACE_NONE)
				continue;

			result->cube_pixels++;

			/* Skip pixels within 1 pixel of the cube silhouette or face seams. */
			uniform = has_uniform_3x3_face(prev_row, cur_row, next_row, width, x, cur_row[x].face);
			if (uniform == 0) {
				result->skipped_pixels++;
				continue;
			}

			/* Skip nearest-sampled pixels within 1/16 texel of a texel boundary. */
			if (smooth == 0) {
				near_edge = is_near_texel_boundary(cur_row[x].u, cur_row[x].v);
				if (near_edge != 0) {
					result->skipped_pixels++;
					continue;
				}
			}

			result->compared_pixels++;
			result->face_mask |= (1U << cur_row[x].face);

			/* Decode the rendered XRGB8888 pixel and measure per-channel error. */
			px = fb_row[x];
			got_r = (uint8_t)((px >> 16) & 0xFFU);
			got_g = (uint8_t)((px >> 8) & 0xFFU);
			got_b = (uint8_t)(px & 0xFFU);

			diff_r = abs_diff_u8(got_r, cur_row[x].rgb[0]);
			diff_g = abs_diff_u8(got_g, cur_row[x].rgb[1]);
			diff_b = abs_diff_u8(got_b, cur_row[x].rgb[2]);

			pix_diff = diff_r;
			if (diff_g > pix_diff)
				pix_diff = diff_g;
			if (diff_b > pix_diff)
				pix_diff = diff_b;

			if (pix_diff > result->max_diff)
				result->max_diff = pix_diff;

			/* Record out-of-tolerance pixels and capture the first four examples. */
			if (pix_diff > tol) {
				result->bad_pixels++;
				if (result->diff_count < GPU_SCENE_COMPARE_MAX_DIFFS) {
					entry = &result->diffs[result->diff_count];
					entry->x = x;
					entry->y = y;
					entry->face = (uint8_t)(cur_row[x].face + 1U);
					entry->exp_rgb[0] = cur_row[x].rgb[0];
					entry->exp_rgb[1] = cur_row[x].rgb[1];
					entry->exp_rgb[2] = cur_row[x].rgb[2];
					entry->got_rgb[0] = got_r;
					entry->got_rgb[1] = got_g;
					entry->got_rgb[2] = got_b;
					result->diff_count++;
				}
			}
		}
	}

	free(rows[0]);
	free(textures);

	/* Count how many distinct cube faces contributed compared pixels. */
	for (face = 0U; face < GPU_SCENE_TEX_FACES; face++) {
		if ((result->face_mask & (1U << face)) != 0U)
			result->visible_faces++;
	}

	/* Evaluate all three pass conditions using exact integer arithmetic. */
	result->passed = 0;
	if (result->compared_pixels > 0ULL &&
	    result->visible_faces >= 2U &&
	    result->compared_pixels * 2ULL >= result->cube_pixels &&
	    (result->compared_pixels - result->bad_pixels) * 1000ULL >= result->compared_pixels * 999ULL) {
		result->passed = 1;
	}

	/* Succeeded: comparison completed and verdict is stored in result->passed. */
	return 0;
}

/*
 * Formats a face bitmask into a comma-separated 1-based list such as "1,3,5",
 * or "none" when no bits are set.
 */
void
gpu_scene_format_face_list(
	uint32_t face_mask,
	char *out,
	size_t out_bytes)
{
	size_t pos;
	uint32_t face;
	int wrote;

	/* Refuse null or empty output buffers. */
	if (out == NULL || out_bytes == 0U)
		return;

	out[0] = '\0';
	pos = 0U;

	/* Append each visible 1-based face number in ascending order. */
	for (face = 0U; face < GPU_SCENE_TEX_FACES; face++) {
		if ((face_mask & (1U << face)) == 0U)
			continue;

		if (pos > 0U && pos + 1U < out_bytes) {
			out[pos++] = ',';
			out[pos] = '\0';
		}

		wrote = snprintf(out + pos, out_bytes - pos, "%u", face + 1U);
		if (wrote > 0 && (size_t)wrote < out_bytes - pos)
			pos += (size_t)wrote;
	}

	/* Report "none" when no face had compared pixels. */
	if (pos == 0U)
		snprintf(out, out_bytes, "none");
}

/* Clamps a signed integer to the inclusive interval [low, high]. */
static int
clamp_int(
	int value,
	int low,
	int high)
{
	/* Enforce the lower bound first. */
	if (value < low)
		return low;

	/* Enforce the upper bound next. */
	if (value > high)
		return high;

	/* Return the already in-range integer unchanged. */
	return value;
}

/* Clamps an integer channel value to [0, 255] and converts to uint8_t. */
static uint8_t
clamp_u8_int(
	int value)
{
	int clamped;

	clamped = clamp_int(value, 0, 255);

	/* Return the clamped 8-bit unsigned channel value. */
	return (uint8_t)clamped;
}

/* Converts a normalized [0, 1] float to 8-bit UNORM using round-to-nearest-even. */
static uint8_t
float_to_u8(
	float value)
{
	float scaled;
	float base;
	float frac;
	int rounded;

	/* Clamp values at or below zero (including NaN via !(value > 0)) to 0. */
	if (!(value > 0.0f))
		return 0U;

	/* Clamp values at or above one to 255. */
	if (value >= 1.0f)
		return 255U;

	/* Scale to [0, 255] and apply IEEE round-to-nearest-even. */
	scaled = value * 255.0f;
	base = floorf(scaled);
	frac = scaled - base;
	rounded = (int)base;
	if (frac > 0.5f || (frac == 0.5f && (rounded & 1) != 0))
		rounded++;

	/* Return the clamped 8-bit UNORM result. */
	return clamp_u8_int(rounded);
}

/* Returns the absolute difference between two 8-bit channel values. */
static uint32_t
abs_diff_u8(
	uint8_t a,
	uint8_t b)
{
	/* Subtract the smaller value from the larger without underflow. */
	if (a >= b)
		return (uint32_t)(a - b);

	/* Return the positive difference when b exceeds a. */
	return (uint32_t)(b - a);
}

/* Reports whether texel (tx, ty) lies inside the scaled 5x7 digit glyph. */
static int
digit_pixel_set(
	uint32_t face_index,
	int tx,
	int ty)
{
	int rx;
	int ry;
	uint32_t col;
	uint32_t row;
	uint8_t bits;
	uint8_t mask;

	/* Reject coordinates outside the scaled glyph bounding box. */
	rx = tx - (int)DIGIT_ORIGIN_X;
	ry = ty - (int)DIGIT_ORIGIN_Y;
	if (rx < 0 || rx >= (int)DIGIT_WIDTH || ry < 0 || ry >= (int)DIGIT_HEIGHT)
		return 0;

	/* Map texel offset back to the 5x7 bitmap cell and test its bit. */
	col = (uint32_t)rx / DIGIT_SCALE;
	row = (uint32_t)ry / DIGIT_SCALE;
	bits = digit_bitmaps[face_index][row];
	mask = (uint8_t)(1U << (DIGIT_COLS - 1U - col));
	if ((bits & mask) != 0U)
		return 1;

	/* Return 0 when the glyph bitmap cell is clear. */
	return 0;
}

/* Reports whether texel (tx, ty) belongs to the dark outline around a digit. */
static int
digit_outline_set(
	uint32_t face_index,
	int tx,
	int ty)
{
	int dy;
	int dx;
	int hit;

	/* Check all neighbors within DIGIT_OUTLINE_RADIUS texels. */
	for (dy = -DIGIT_OUTLINE_RADIUS; dy <= DIGIT_OUTLINE_RADIUS; dy++) {
		for (dx = -DIGIT_OUTLINE_RADIUS; dx <= DIGIT_OUTLINE_RADIUS; dx++) {
			hit = digit_pixel_set(face_index, tx + dx, ty + dy);
			if (hit != 0)
				return 1;
		}
	}

	/* Return 0 when no nearby texel is part of the glyph. */
	return 0;
}

/* Precomputes rotation, inverse projection scale, and per-face light for one frame. */
static void
init_ref_frame_state(
	struct ref_frame_state *state,
	uint32_t width,
	uint32_t height,
	float angle_x,
	float angle_y)
{
	float cx;
	float sx;
	float cy;
	float sy;
	float aspect;
	float lw[3];
	float l_len;
	float lo[3];
	float ndotl;
	float light;
	uint32_t face;

	cx = cosf(angle_x);
	sx = sinf(angle_x);
	cy = cosf(angle_y);
	sy = sinf(angle_y);

	/* Compose model rotation R = Rx(angle_x) * Ry(angle_y). */
	state->rot[0][0] = cy;
	state->rot[0][1] = 0.0f;
	state->rot[0][2] = sy;
	state->rot[1][0] = sx * sy;
	state->rot[1][1] = cx;
	state->rot[1][2] = -sx * cy;
	state->rot[2][0] = -cx * sy;
	state->rot[2][1] = sx;
	state->rot[2][2] = cx * cy;

	/* Precompute inverse focal scales mapping NDC to view-space ray direction. */
	aspect = (float)width / (float)height;
	state->inv_fx = aspect / GPU_SCENE_PROJ_FOCAL;
	state->inv_fy = -1.0f / GPU_SCENE_PROJ_FOCAL;

	/* Transform camera origin (0, 0, CAM_DIST) into object space via R^T. */
	state->cam_obj[0] = GPU_SCENE_CAM_DIST * state->rot[2][0];
	state->cam_obj[1] = GPU_SCENE_CAM_DIST * state->rot[2][1];
	state->cam_obj[2] = GPU_SCENE_CAM_DIST * state->rot[2][2];

	/* Transform the unit world light vector into object space via R^T. */
	lw[0] = GPU_SCENE_LIGHT_WX;
	lw[1] = GPU_SCENE_LIGHT_WY;
	lw[2] = GPU_SCENE_LIGHT_WZ;
	l_len = sqrtf(lw[0] * lw[0] + lw[1] * lw[1] + lw[2] * lw[2]);
	lw[0] /= l_len;
	lw[1] /= l_len;
	lw[2] /= l_len;

	lo[0] = state->rot[0][0] * lw[0] + state->rot[1][0] * lw[1] + state->rot[2][0] * lw[2];
	lo[1] = state->rot[0][1] * lw[0] + state->rot[1][1] * lw[1] + state->rot[2][1] * lw[2];
	lo[2] = state->rot[0][2] * lw[0] + state->rot[1][2] * lw[1] + state->rot[2][2] * lw[2];

	/* Precompute the clamped Lambertian brightness factor for each cube face. */
	for (face = 0U; face < GPU_SCENE_TEX_FACES; face++) {
		ndotl = face_normals[face][0] * lo[0] +
			face_normals[face][1] * lo[1] +
			face_normals[face][2] * lo[2];
		if (ndotl < 0.0f)
			ndotl = 0.0f;

		light = GPU_SCENE_TEX_AMBIENT + GPU_SCENE_TEX_DIFFUSE * ndotl;
		if (light > 1.0f)
			light = 1.0f;
		state->face_light[face] = light;
	}
}

/* Samples one 64x64 RGBA8 texture using nearest-neighbor ClampToEdge addressing. */
static void
sample_texture_nearest(
	const uint8_t *tex,
	float u,
	float v,
	float out_rgb[3])
{
	int tx;
	int ty;
	const uint8_t *src;

	/* Convert normalized (u, v) to clamped integer texel indices in [0, 63]. */
	tx = clamp_int((int)floorf(u * (float)GPU_SCENE_TEX_SIZE), 0, (int)GPU_SCENE_TEX_SIZE - 1);
	ty = clamp_int((int)floorf(v * (float)GPU_SCENE_TEX_SIZE), 0, (int)GPU_SCENE_TEX_SIZE - 1);
	src = tex + (size_t)ty * GPU_SCENE_TEX_PITCH + (size_t)tx * 4U;

	/* Normalize the 8-bit RGB channels to [0, 1] floats. */
	out_rgb[0] = (float)src[0] / 255.0f;
	out_rgb[1] = (float)src[1] / 255.0f;
	out_rgb[2] = (float)src[2] / 255.0f;
}

/* Samples one 64x64 RGBA8 texture by interpolating four clamped neighbor texels. */
static void
sample_texture_smooth(
	const uint8_t *tex,
	float u,
	float v,
	float out_rgb[3])
{
	float su;
	float sv;
	float fu;
	float fv;
	float wu;
	float wv;
	float t00;
	float t10;
	float t01;
	float t11;
	float row0;
	float row1;
	int x0;
	int y0;
	int x1;
	int y1;
	const uint8_t *p00;
	const uint8_t *p10;
	const uint8_t *p01;
	const uint8_t *p11;
	uint32_t ch;

	/* Compute texel-center coordinates, floor indices, and fractional weights. */
	su = u * (float)GPU_SCENE_TEX_SIZE - 0.5f;
	sv = v * (float)GPU_SCENE_TEX_SIZE - 0.5f;
	fu = floorf(su);
	fv = floorf(sv);
	wu = su - fu;
	wv = sv - fv;

	/* Clamp all four integer coordinates to [0, 63] for ClampToEdge behavior. */
	x0 = clamp_int((int)fu, 0, (int)GPU_SCENE_TEX_SIZE - 1);
	y0 = clamp_int((int)fv, 0, (int)GPU_SCENE_TEX_SIZE - 1);
	x1 = clamp_int((int)fu + 1, 0, (int)GPU_SCENE_TEX_SIZE - 1);
	y1 = clamp_int((int)fv + 1, 0, (int)GPU_SCENE_TEX_SIZE - 1);

	p00 = tex + (size_t)y0 * GPU_SCENE_TEX_PITCH + (size_t)x0 * 4U;
	p10 = tex + (size_t)y0 * GPU_SCENE_TEX_PITCH + (size_t)x1 * 4U;
	p01 = tex + (size_t)y1 * GPU_SCENE_TEX_PITCH + (size_t)x0 * 4U;
	p11 = tex + (size_t)y1 * GPU_SCENE_TEX_PITCH + (size_t)x1 * 4U;

	/* Interpolate each RGB channel horizontally, then vertically. */
	for (ch = 0U; ch < 3U; ch++) {
		t00 = (float)p00[ch] / 255.0f;
		t10 = (float)p10[ch] / 255.0f;
		t01 = (float)p01[ch] / 255.0f;
		t11 = (float)p11[ch] / 255.0f;
		row0 = t00 + wu * (t10 - t00);
		row1 = t01 + wu * (t11 - t01);
		out_rgb[ch] = row0 + wv * (row1 - row0);
	}
}

/* Intersects the center ray of pixel (x, y) against the six faces of the cube. */
static void
trace_cube_pixel(
	const struct ref_frame_state *state,
	const uint8_t *textures,
	uint32_t width,
	uint32_t height,
	uint32_t x,
	uint32_t y,
	int smooth,
	struct ref_pixel *out)
{
	static const uint8_t axis_neg_face[3] = { 3U, 5U, 1U };
	static const uint8_t axis_pos_face[3] = { 2U, 4U, 0U };
	float x_ndc;
	float y_ndc;
	float dx_w;
	float dy_w;
	float dir[3];
	float t_enter;
	float t_exit;
	float inv_d;
	float t0;
	float t1;
	float hit_pos[3];
	float u;
	float v;
	float inv_span;
	float rgb[3];
	float light;
	uint8_t hit_face;
	uint8_t enter_face;
	uint32_t axis;
	const uint8_t *tex;

	out->face = FACE_NONE;
	out->rgb[0] = 0U;
	out->rgb[1] = 0U;
	out->rgb[2] = 0U;
	out->u = 0.0f;
	out->v = 0.0f;

	/* Compute pixel-center NDC and the corresponding object-space ray direction. */
	x_ndc = (((float)x + 0.5f) / (float)width) * 2.0f - 1.0f;
	y_ndc = (((float)y + 0.5f) / (float)height) * 2.0f - 1.0f;
	dx_w = x_ndc * state->inv_fx;
	dy_w = y_ndc * state->inv_fy;

	dir[0] = state->rot[0][0] * dx_w + state->rot[1][0] * dy_w - state->rot[2][0];
	dir[1] = state->rot[0][1] * dx_w + state->rot[1][1] * dy_w - state->rot[2][1];
	dir[2] = state->rot[0][2] * dx_w + state->rot[1][2] * dy_w - state->rot[2][2];

	/* Run exact slab intersection against [-CUBE_HALF, +CUBE_HALF]^3. */
	t_enter = -1.0e30f;
	t_exit = 1.0e30f;
	hit_face = FACE_NONE;
	for (axis = 0U; axis < 3U; axis++) {
		if (dir[axis] > -RAY_EPSILON && dir[axis] < RAY_EPSILON) {
			if (state->cam_obj[axis] < -GPU_SCENE_CUBE_HALF ||
			    state->cam_obj[axis] > GPU_SCENE_CUBE_HALF) {
				return;
			}
			continue;
		}

		inv_d = 1.0f / dir[axis];
		if (inv_d > 0.0f) {
			t0 = (-GPU_SCENE_CUBE_HALF - state->cam_obj[axis]) * inv_d;
			t1 = (GPU_SCENE_CUBE_HALF - state->cam_obj[axis]) * inv_d;
			enter_face = axis_neg_face[axis];
		} else {
			t0 = (GPU_SCENE_CUBE_HALF - state->cam_obj[axis]) * inv_d;
			t1 = (-GPU_SCENE_CUBE_HALF - state->cam_obj[axis]) * inv_d;
			enter_face = axis_pos_face[axis];
		}

		if (t0 > t_enter) {
			t_enter = t0;
			hit_face = enter_face;
		}

		if (t1 < t_exit)
			t_exit = t1;

		if (t_enter > t_exit)
			return;
	}

	/* Reject hits outside the projection frustum depth range [NEAR, FAR]. */
	if (hit_face == FACE_NONE || t_enter < GPU_SCENE_PROJ_NEAR || t_enter > GPU_SCENE_PROJ_FAR)
		return;

	/* Evaluate the object-space intersection point and map it to face (u, v). */
	hit_pos[0] = state->cam_obj[0] + t_enter * dir[0];
	hit_pos[1] = state->cam_obj[1] + t_enter * dir[1];
	hit_pos[2] = state->cam_obj[2] + t_enter * dir[2];
	inv_span = 1.0f / (2.0f * GPU_SCENE_CUBE_HALF);

	/* Compute (u, v) with (0, 0) at top-left as viewed from outside each face. */
	switch (hit_face) {
	case 0U:
		u = (hit_pos[0] + GPU_SCENE_CUBE_HALF) * inv_span;
		v = (GPU_SCENE_CUBE_HALF - hit_pos[1]) * inv_span;
		break;
	case 1U:
		u = (GPU_SCENE_CUBE_HALF - hit_pos[0]) * inv_span;
		v = (GPU_SCENE_CUBE_HALF - hit_pos[1]) * inv_span;
		break;
	case 2U:
		u = (GPU_SCENE_CUBE_HALF - hit_pos[2]) * inv_span;
		v = (GPU_SCENE_CUBE_HALF - hit_pos[1]) * inv_span;
		break;
	case 3U:
		u = (hit_pos[2] + GPU_SCENE_CUBE_HALF) * inv_span;
		v = (GPU_SCENE_CUBE_HALF - hit_pos[1]) * inv_span;
		break;
	case 4U:
		u = (hit_pos[0] + GPU_SCENE_CUBE_HALF) * inv_span;
		v = (hit_pos[2] + GPU_SCENE_CUBE_HALF) * inv_span;
		break;
	default:
		u = (hit_pos[0] + GPU_SCENE_CUBE_HALF) * inv_span;
		v = (GPU_SCENE_CUBE_HALF - hit_pos[2]) * inv_span;
		break;
	}

	/* Sample the intersected face texture with either nearest or 4-texel mode. */
	tex = textures + (size_t)hit_face * GPU_SCENE_TEX_BYTES;
	if (smooth != 0) {
		sample_texture_smooth(tex, u, v, rgb);
	} else {
		sample_texture_nearest(tex, u, v, rgb);
	}

	/* Modulate sampled RGB by per-face brightness and quantize to 8-bit UNORM. */
	light = state->face_light[hit_face];
	out->face = hit_face;
	out->u = u;
	out->v = v;
	out->rgb[0] = float_to_u8(rgb[0] * light);
	out->rgb[1] = float_to_u8(rgb[1] * light);
	out->rgb[2] = float_to_u8(rgb[2] * light);
}

/* Evaluates one full scanline of analytical ray-cube intersections. */
static void
eval_scanline(
	const struct ref_frame_state *state,
	const uint8_t *textures,
	uint32_t width,
	uint32_t height,
	uint32_t y,
	int smooth,
	struct ref_pixel *row)
{
	uint32_t x;

	/* Trace every pixel center along scanline y. */
	for (x = 0U; x < width; x++)
		trace_cube_pixel(state, textures, width, height, x, y, smooth, &row[x]);
}

/* Reports whether (u, v) falls within 1/16 texel of a texel edge. */
static int
is_near_texel_boundary(
	float u,
	float v)
{
	float su;
	float sv;
	float fu;
	float fv;

	su = u * (float)GPU_SCENE_TEX_SIZE;
	sv = v * (float)GPU_SCENE_TEX_SIZE;
	fu = su - floorf(su);
	fv = sv - floorf(sv);

	/* Flag fractional texel positions too close to an integer seam in U. */
	if (fu < GPU_SCENE_TEXEL_MARGIN || fu > 1.0f - GPU_SCENE_TEXEL_MARGIN)
		return 1;

	/* Flag fractional texel positions too close to an integer seam in V. */
	if (fv < GPU_SCENE_TEXEL_MARGIN || fv > 1.0f - GPU_SCENE_TEXEL_MARGIN)
		return 1;

	/* Return 0 when safely inside a single texel cell. */
	return 0;
}

/* Reports whether all 9 pixels in the 3x3 window around (x, y) share face. */
static int
has_uniform_3x3_face(
	const struct ref_pixel *prev_row,
	const struct ref_pixel *cur_row,
	const struct ref_pixel *next_row,
	uint32_t width,
	uint32_t x,
	uint8_t face)
{
	/* Treat image borders as silhouette boundaries lacking a full 3x3 window. */
	if (prev_row == NULL || next_row == NULL || x == 0U || x + 1U >= width)
		return 0;

	/* Verify the upper three neighbors belong to the same cube face. */
	if (prev_row[x - 1U].face != face ||
	    prev_row[x].face != face ||
	    prev_row[x + 1U].face != face) {
		return 0;
	}

	/* Verify the left and right neighbors belong to the same cube face. */
	if (cur_row[x - 1U].face != face || cur_row[x + 1U].face != face)
		return 0;

	/* Verify the lower three neighbors belong to the same cube face. */
	if (next_row[x - 1U].face != face ||
	    next_row[x].face != face ||
	    next_row[x + 1U].face != face) {
		return 0;
	}

	/* Succeeded: all 3x3 neighbors lie on the same cube face. */
	return 1;
}
