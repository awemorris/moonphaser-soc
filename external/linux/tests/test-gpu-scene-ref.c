/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for the procedural textures, analytical ray-cube reference
 * renderer, and framebuffer comparator in gpu-scene-ref.c.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu-scene-ref.h"

#define TEST_WIDTH		160U
#define TEST_HEIGHT		120U
#define TEST_PITCH		(((TEST_WIDTH * 4U) + 63U) & ~63U)
#define TEST_FB_BYTES		(TEST_PITCH * TEST_HEIGHT)
#define ANGLE_COUNT		2U

static int check_procedural_textures(void);
static void swap_fb_red_blue(uint8_t *fb, uint32_t width, uint32_t height, uint32_t pitch);
static void make_v_flipped_textures(const uint8_t *src, uint8_t *dst);
static void make_face_swapped_textures(const uint8_t *src, uint8_t *dst, uint32_t face_a, uint32_t face_b);
static void make_shifted_textures(const uint8_t *src, uint8_t *dst, uint32_t shift_u, uint32_t shift_v);
static int run_mode_suite(int smooth);

/*
 * Runs texture property checks, positive reference checks across all six
 * faces, and negative mutation checks for both nearest and smooth modes.
 */
int
main(void)
{
	int ret;

	/* Verify procedural texture corners, gradients, and per-face uniqueness. */
	ret = check_procedural_textures();
	if (ret != 0)
		return 1;

	/* Verify nearest (texcube) reference and comparator sensitivity. */
	ret = run_mode_suite(0);
	if (ret != 0)
		return 1;

	/* Verify 4-texel shader interpolation (texcube-smooth) reference and comparator. */
	ret = run_mode_suite(1);
	if (ret != 0)
		return 1;

	/* Succeeded: all host reference and comparator tests passed. */
	printf("test-gpu-scene-ref: PASS\n");
	return 0;
}

/* Verifies corner markers, outer frame, gradients, and distinct faces. */
static int
check_procedural_textures(void)
{
	static uint8_t tex_all[GPU_SCENE_TEX_ALL_BYTES];
	const uint8_t *face_a;
	const uint8_t *face_b;
	const uint8_t *tl;
	const uint8_t *tr;
	const uint8_t *bl;
	const uint8_t *br;
	const uint8_t *g_lo;
	const uint8_t *g_hi_u;
	const uint8_t *g_hi_v;
	uint32_t f;
	uint32_t g;
	int cmp;
	int ret;

	/* Generate all six procedural textures. */
	ret = gpu_scene_fill_all_textures(tex_all, sizeof(tex_all));
	if (ret != 0) {
		fprintf(stderr, "FAIL: gpu_scene_fill_all_textures failed\n");
		return -1;
	}

	/* Verify orientation markers and channel gradients on each face. */
	for (f = 0U; f < GPU_SCENE_TEX_FACES; f++) {
		face_a = tex_all + (size_t)f * GPU_SCENE_TEX_BYTES;

		/* Top-left (6,6) must be red; top-right (57,6) green; bottom-left (6,57) blue; bottom-right (57,57) yellow. */
		tl = face_a + 6U * GPU_SCENE_TEX_PITCH + 6U * 4U;
		tr = face_a + 6U * GPU_SCENE_TEX_PITCH + 57U * 4U;
		bl = face_a + 57U * GPU_SCENE_TEX_PITCH + 6U * 4U;
		br = face_a + 57U * GPU_SCENE_TEX_PITCH + 57U * 4U;

		if (!(tl[0] > 200U && tl[1] < 60U && tl[2] < 60U && tl[3] == 255U)) {
			fprintf(stderr, "FAIL: face %u top-left marker is not red\n", f + 1U);
			return -1;
		}

		if (!(tr[0] < 60U && tr[1] > 200U && tr[2] < 80U && tr[3] == 255U)) {
			fprintf(stderr, "FAIL: face %u top-right marker is not green\n", f + 1U);
			return -1;
		}

		if (!(bl[0] < 60U && bl[1] < 100U && bl[2] > 200U && bl[3] == 255U)) {
			fprintf(stderr, "FAIL: face %u bottom-left marker is not blue\n", f + 1U);
			return -1;
		}

		if (!(br[0] > 200U && br[1] > 200U && br[2] < 60U && br[3] == 255U)) {
			fprintf(stderr, "FAIL: face %u bottom-right marker is not yellow\n", f + 1U);
			return -1;
		}

		/* Compare matching checkerboard parity cells across U and V to verify distinct-channel gradients. */
		g_lo = face_a + 8U * GPU_SCENE_TEX_PITCH + 16U * 4U;
		g_hi_u = face_a + 8U * GPU_SCENE_TEX_PITCH + 48U * 4U;
		g_hi_v = face_a + 56U * GPU_SCENE_TEX_PITCH + 16U * 4U;
		if (!(g_hi_u[0] > g_lo[0] + 20U && g_hi_u[1] == g_lo[1])) {
			fprintf(stderr, "FAIL: face %u U gradient does not advance red channel\n", f + 1U);
			return -1;
		}

		if (!(g_hi_v[1] > g_lo[1] + 20U && g_hi_v[0] == g_lo[0])) {
			fprintf(stderr, "FAIL: face %u V gradient does not advance green channel\n", f + 1U);
			return -1;
		}
	}

	/* Verify every pair of faces is distinct. */
	for (f = 0U; f < GPU_SCENE_TEX_FACES; f++) {
		face_a = tex_all + (size_t)f * GPU_SCENE_TEX_BYTES;
		for (g = f + 1U; g < GPU_SCENE_TEX_FACES; g++) {
			face_b = tex_all + (size_t)g * GPU_SCENE_TEX_BYTES;
			cmp = memcmp(face_a, face_b, GPU_SCENE_TEX_BYTES);
			if (cmp == 0) {
				fprintf(stderr, "FAIL: faces %u and %u are identical\n", f + 1U, g + 1U);
				return -1;
			}
		}
	}

	/* Succeeded: all six textures satisfy orientation, gradient, and uniqueness checks. */
	return 0;
}

/* Swaps red and blue channels in place across an XRGB8888 framebuffer. */
static void
swap_fb_red_blue(
	uint8_t *fb,
	uint32_t width,
	uint32_t height,
	uint32_t pitch)
{
	uint32_t *row;
	uint32_t y;
	uint32_t x;
	uint32_t px;
	uint32_t r;
	uint32_t g;
	uint32_t b;

	/* Rewrite every pixel with R and B exchanged. */
	for (y = 0U; y < height; y++) {
		row = (uint32_t *)(void *)(fb + (size_t)y * pitch);
		for (x = 0U; x < width; x++) {
			px = row[x];
			r = (px >> 16) & 0xFFU;
			g = (px >> 8) & 0xFFU;
			b = px & 0xFFU;
			row[x] = (px & 0xFF000000U) | (b << 16) | (g << 8) | r;
		}
	}
}

/* Reverses every face texture vertically (V flip). */
static void
make_v_flipped_textures(
	const uint8_t *src,
	uint8_t *dst)
{
	uint32_t face;
	uint32_t ty;
	const uint8_t *src_face;
	uint8_t *dst_face;

	/* Flip scanline order within each of the six face textures. */
	for (face = 0U; face < GPU_SCENE_TEX_FACES; face++) {
		src_face = src + (size_t)face * GPU_SCENE_TEX_BYTES;
		dst_face = dst + (size_t)face * GPU_SCENE_TEX_BYTES;
		for (ty = 0U; ty < GPU_SCENE_TEX_SIZE; ty++) {
			memcpy(dst_face + (size_t)ty * GPU_SCENE_TEX_PITCH,
			       src_face + (size_t)(GPU_SCENE_TEX_SIZE - 1U - ty) * GPU_SCENE_TEX_PITCH,
			       GPU_SCENE_TEX_PITCH);
		}
	}
}

/* Copies all six textures and swaps two face images. */
static void
make_face_swapped_textures(
	const uint8_t *src,
	uint8_t *dst,
	uint32_t face_a,
	uint32_t face_b)
{
	memcpy(dst, src, GPU_SCENE_TEX_ALL_BYTES);
	memcpy(dst + (size_t)face_a * GPU_SCENE_TEX_BYTES,
	       src + (size_t)face_b * GPU_SCENE_TEX_BYTES,
	       GPU_SCENE_TEX_BYTES);
	memcpy(dst + (size_t)face_b * GPU_SCENE_TEX_BYTES,
	       src + (size_t)face_a * GPU_SCENE_TEX_BYTES,
	       GPU_SCENE_TEX_BYTES);
}

/* Shifts every face texture by (shift_u, shift_v) texels with wrap-around. */
static void
make_shifted_textures(
	const uint8_t *src,
	uint8_t *dst,
	uint32_t shift_u,
	uint32_t shift_v)
{
	uint32_t face;
	uint32_t ty;
	uint32_t tx;
	uint32_t sy;
	uint32_t sx;
	const uint8_t *src_face;
	uint8_t *dst_face;

	/* Shift each texel coordinate by (shift_u, shift_v) modulo 64. */
	for (face = 0U; face < GPU_SCENE_TEX_FACES; face++) {
		src_face = src + (size_t)face * GPU_SCENE_TEX_BYTES;
		dst_face = dst + (size_t)face * GPU_SCENE_TEX_BYTES;
		for (ty = 0U; ty < GPU_SCENE_TEX_SIZE; ty++) {
			sy = (ty + shift_v) & (GPU_SCENE_TEX_SIZE - 1U);
			for (tx = 0U; tx < GPU_SCENE_TEX_SIZE; tx++) {
				sx = (tx + shift_u) & (GPU_SCENE_TEX_SIZE - 1U);
				memcpy(dst_face + (size_t)ty * GPU_SCENE_TEX_PITCH + (size_t)tx * 4U,
				       src_face + (size_t)sy * GPU_SCENE_TEX_PITCH + (size_t)sx * 4U,
				       4U);
			}
		}
	}
}

/* Exercises exact reference PASS and four corruption FAIL cases for one mode. */
static int
run_mode_suite(
	int smooth)
{
	static const float angles[ANGLE_COUNT][2] = {
		{  0.45f, -0.62f },
		{ -0.48f,  2.50f }
	};
	static uint8_t base_tex[GPU_SCENE_TEX_ALL_BYTES];
	static uint8_t mut_tex[GPU_SCENE_TEX_ALL_BYTES];
	static uint8_t fb[TEST_FB_BYTES];
	struct gpu_scene_compare_result res;
	char faces_str[32];
	const char *mode_name;
	uint32_t all_faces_seen;
	uint32_t idx;
	int ret;

	mode_name = smooth != 0 ? "texcube-smooth" : "texcube";

	/* Generate clean base textures for building mutated test cases. */
	ret = gpu_scene_fill_all_textures(base_tex, sizeof(base_tex));
	if (ret != 0)
		return -1;

	/* Verify clean self-comparison passes at both viewpoints covering all 6 faces. */
	all_faces_seen = 0U;
	for (idx = 0U; idx < ANGLE_COUNT; idx++) {
		ret = gpu_scene_render_texcube_ref(fb,
						   TEST_WIDTH,
						   TEST_HEIGHT,
						   TEST_PITCH,
						   angles[idx][0],
						   angles[idx][1],
						   smooth,
						   NULL);
		if (ret != 0) {
			fprintf(stderr, "FAIL: %s ref render %u failed\n", mode_name, idx);
			return -1;
		}

		ret = gpu_scene_compare_texcube(fb,
						TEST_WIDTH,
						TEST_HEIGHT,
						TEST_PITCH,
						angles[idx][0],
						angles[idx][1],
						smooth,
						&res);
		if (ret != 0 || res.passed == 0 || res.bad_pixels != 0ULL || res.max_diff != 0U) {
			fprintf(stderr,
				"FAIL: %s self-compare %u passed=%d bad=%llu max_diff=%u\n",
				mode_name,
				idx,
				res.passed,
				(unsigned long long)res.bad_pixels,
				res.max_diff);
			return -1;
		}

		gpu_scene_format_face_list(res.face_mask, faces_str, sizeof(faces_str));
		printf("test-gpu-scene-ref: %s self[%u] face %s pixels %llu skipped %llu bad %llu max-diff %u PASS\n",
		       mode_name,
		       idx,
		       faces_str,
		       (unsigned long long)res.compared_pixels,
		       (unsigned long long)res.skipped_pixels,
		       (unsigned long long)res.bad_pixels,
		       res.max_diff);
		all_faces_seen |= res.face_mask;
	}

	/* Ensure the two test viewpoints cover all six cube faces. */
	if (all_faces_seen != 0x3FU) {
		fprintf(stderr, "FAIL: %s viewpoints did not cover all 6 faces (mask=0x%x)\n",
			mode_name,
			all_faces_seen);
		return -1;
	}

	/* Mutation 1: swap R and B channels on the rendered frame -> must FAIL. */
	ret = gpu_scene_render_texcube_ref(fb,
					   TEST_WIDTH,
					   TEST_HEIGHT,
					   TEST_PITCH,
					   angles[0][0],
					   angles[0][1],
					   smooth,
					   base_tex);
	if (ret != 0)
		return -1;
	swap_fb_red_blue(fb, TEST_WIDTH, TEST_HEIGHT, TEST_PITCH);
	ret = gpu_scene_compare_texcube(fb,
					TEST_WIDTH,
					TEST_HEIGHT,
					TEST_PITCH,
					angles[0][0],
					angles[0][1],
					smooth,
					&res);
	if (ret != 0 || res.passed != 0) {
		fprintf(stderr, "FAIL: %s R/B swap was not rejected\n", mode_name);
		return -1;
	}
	printf("test-gpu-scene-ref: %s mut-rb-swap bad=%llu max-diff=%u FAIL (expected)\n",
	       mode_name,
	       (unsigned long long)res.bad_pixels,
	       res.max_diff);

	/* Mutation 2: flip V coordinate vertically -> must FAIL. */
	make_v_flipped_textures(base_tex, mut_tex);
	ret = gpu_scene_render_texcube_ref(fb,
					   TEST_WIDTH,
					   TEST_HEIGHT,
					   TEST_PITCH,
					   angles[0][0],
					   angles[0][1],
					   smooth,
					   mut_tex);
	if (ret != 0)
		return -1;
	ret = gpu_scene_compare_texcube(fb,
					TEST_WIDTH,
					TEST_HEIGHT,
					TEST_PITCH,
					angles[0][0],
					angles[0][1],
					smooth,
					&res);
	if (ret != 0 || res.passed != 0) {
		fprintf(stderr, "FAIL: %s V-flip was not rejected\n", mode_name);
		return -1;
	}
	printf("test-gpu-scene-ref: %s mut-v-flip bad=%llu max-diff=%u FAIL (expected)\n",
	       mode_name,
	       (unsigned long long)res.bad_pixels,
	       res.max_diff);

	/* Mutation 3: swap two visible faces (face 1 and face 3) -> must FAIL. */
	make_face_swapped_textures(base_tex, mut_tex, 0U, 2U);
	ret = gpu_scene_render_texcube_ref(fb,
					   TEST_WIDTH,
					   TEST_HEIGHT,
					   TEST_PITCH,
					   angles[0][0],
					   angles[0][1],
					   smooth,
					   mut_tex);
	if (ret != 0)
		return -1;
	ret = gpu_scene_compare_texcube(fb,
					TEST_WIDTH,
					TEST_HEIGHT,
					TEST_PITCH,
					angles[0][0],
					angles[0][1],
					smooth,
					&res);
	if (ret != 0 || res.passed != 0) {
		fprintf(stderr, "FAIL: %s face-swap was not rejected\n", mode_name);
		return -1;
	}
	printf("test-gpu-scene-ref: %s mut-face-swap bad=%llu max-diff=%u FAIL (expected)\n",
	       mode_name,
	       (unsigned long long)res.bad_pixels,
	       res.max_diff);

	/* Mutation 4: shift texture by 1 texel -> must FAIL. */
	make_shifted_textures(base_tex, mut_tex, 1U, 0U);
	ret = gpu_scene_render_texcube_ref(fb,
					   TEST_WIDTH,
					   TEST_HEIGHT,
					   TEST_PITCH,
					   angles[0][0],
					   angles[0][1],
					   smooth,
					   mut_tex);
	if (ret != 0)
		return -1;
	ret = gpu_scene_compare_texcube(fb,
					TEST_WIDTH,
					TEST_HEIGHT,
					TEST_PITCH,
					angles[0][0],
					angles[0][1],
					smooth,
					&res);
	if (ret != 0 || res.passed != 0) {
		fprintf(stderr, "FAIL: %s 1-texel U shift was not rejected\n", mode_name);
		return -1;
	}
	printf("test-gpu-scene-ref: %s mut-1texel-u bad=%llu max-diff=%u FAIL (expected)\n",
	       mode_name,
	       (unsigned long long)res.bad_pixels,
	       res.max_diff);

	/* Also verify 1-texel V shift -> must FAIL. */
	make_shifted_textures(base_tex, mut_tex, 0U, 1U);
	ret = gpu_scene_render_texcube_ref(fb,
					   TEST_WIDTH,
					   TEST_HEIGHT,
					   TEST_PITCH,
					   angles[0][0],
					   angles[0][1],
					   smooth,
					   mut_tex);
	if (ret != 0)
		return -1;
	ret = gpu_scene_compare_texcube(fb,
					TEST_WIDTH,
					TEST_HEIGHT,
					TEST_PITCH,
					angles[0][0],
					angles[0][1],
					smooth,
					&res);
	if (ret != 0 || res.passed != 0) {
		fprintf(stderr, "FAIL: %s 1-texel V shift was not rejected\n", mode_name);
		return -1;
	}
	printf("test-gpu-scene-ref: %s mut-1texel-v bad=%llu max-diff=%u FAIL (expected)\n",
	       mode_name,
	       (unsigned long long)res.bad_pixels,
	       res.max_diff);

	/* Succeeded: self-checks and all negative mutation checks behaved as required. */
	return 0;
}
