/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DRM-independent procedural texture generator, analytical CPU ray-cube
 * reference renderer, and framebuffer comparator for textured cube scenes.
 */

#ifndef GPU_SCENE_REF_H
#define GPU_SCENE_REF_H

#include <stddef.h>
#include <stdint.h>

/* Texture dimensions and byte layout for each of the six RGBA8 cube faces. */
#define GPU_SCENE_TEX_SIZE		64U
#define GPU_SCENE_TEX_PITCH		(GPU_SCENE_TEX_SIZE * 4U)
#define GPU_SCENE_TEX_BYTES		(GPU_SCENE_TEX_PITCH * GPU_SCENE_TEX_SIZE)
#define GPU_SCENE_TEX_FACES		6U
#define GPU_SCENE_TEX_ALL_BYTES		(GPU_SCENE_TEX_BYTES * GPU_SCENE_TEX_FACES)

/* Shared cube, camera, projection, and weak-lighting constants for textured scenes. */
#define GPU_SCENE_CUBE_HALF		0.9f
#define GPU_SCENE_CAM_DIST		4.5f
#define GPU_SCENE_PROJ_NEAR		1.0f
#define GPU_SCENE_PROJ_FAR		10.0f
#define GPU_SCENE_PROJ_FOCAL		2.41421356f
#define GPU_SCENE_LIGHT_WX		0.15f
#define GPU_SCENE_LIGHT_WY		0.45f
#define GPU_SCENE_LIGHT_WZ		0.88f
#define GPU_SCENE_TEX_AMBIENT		0.60f
#define GPU_SCENE_TEX_DIFFUSE		0.40f

/* Per-channel tolerance and texel-boundary exclusion parameters for comparison. */
#define GPU_SCENE_TOL_NEAREST		2
#define GPU_SCENE_TOL_SMOOTH		3
#define GPU_SCENE_TEXEL_MARGIN		0.0625f
#define GPU_SCENE_COMPARE_MAX_DIFFS	4U

/*
 * Single pixel mismatch captured during framebuffer comparison.
 *
 * Stores the screen coordinate, 1-based cube face number, expected reference
 * RGB values, and actual framebuffer RGB values for diagnostic output.
 */
struct gpu_scene_compare_diff {
	uint32_t x;
	uint32_t y;
	uint8_t face;
	uint8_t exp_rgb[3];
	uint8_t got_rgb[3];
};

/*
 * Aggregate statistics and pass/fail verdict from comparing a rendered
 * textured cube framebuffer against the independent CPU reference.
 */
struct gpu_scene_compare_result {
	uint64_t cube_pixels;
	uint64_t compared_pixels;
	uint64_t skipped_pixels;
	uint64_t bad_pixels;
	uint32_t max_diff;
	uint32_t face_mask;
	uint32_t visible_faces;
	uint32_t diff_count;
	struct gpu_scene_compare_diff diffs[GPU_SCENE_COMPARE_MAX_DIFFS];
	int tolerance;
	int passed;
};

int gpu_scene_fill_face_texture(uint8_t *dst_rgba, size_t dst_bytes, uint32_t face_index);
int gpu_scene_fill_all_textures(uint8_t *dst_rgba, size_t dst_bytes);
int gpu_scene_render_texcube_ref(uint8_t *pixels, uint32_t width, uint32_t height, uint32_t pitch, float angle_x, float angle_y, int smooth, const uint8_t *textures_override);
int gpu_scene_compare_texcube(const uint8_t *pixels, uint32_t width, uint32_t height, uint32_t pitch, float angle_x, float angle_y, int smooth, struct gpu_scene_compare_result *result);
void gpu_scene_format_face_list(uint32_t face_mask, char *out, size_t out_bytes);

#endif /* GPU_SCENE_REF_H */
