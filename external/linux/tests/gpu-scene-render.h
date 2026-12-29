/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DRM-independent GHCI 1.0 command and resource builder for gpu-scene.
 *
 * This module writes shader binaries, pipeline state objects, render pass
 * descriptors, and mesh buffers into a caller-provided memory block and
 * builds per-frame GHCI command streams against caller-provided GPU addresses.
 * It compiles both for the target Linux binary and for host RTL simulations.
 */

#ifndef GPU_SCENE_RENDER_H
#define GPU_SCENE_RENDER_H

#include <stddef.h>
#include <stdint.h>

/* Total byte size of the static resource buffer holding shaders, PSOs, RPs, meshes, descriptors, and textures. */
#define GPU_SCENE_RES_SIZE		262144U

/* 256-byte aligned sub-object offsets inside the static resource buffer. */
#define GPU_SCENE_OFF_VS		0x00000U
#define GPU_SCENE_OFF_FS		0x01000U
#define GPU_SCENE_OFF_PSO_BG		0x02000U
#define GPU_SCENE_OFF_PSO_3D		0x02100U
#define GPU_SCENE_OFF_RP0		0x02200U
#define GPU_SCENE_OFF_RP1		0x02300U
#define GPU_SCENE_OFF_VB_BG		0x02400U
#define GPU_SCENE_OFF_VB_CUBE		0x02800U
#define GPU_SCENE_OFF_RP2		0x03000U
#define GPU_SCENE_OFF_VB_TORUS		0x04000U
#define GPU_SCENE_OFF_IB_TORUS		0x18000U
#define GPU_SCENE_OFF_TEX_VS		0x20000U
#define GPU_SCENE_OFF_TEX_FS		0x21000U
#define GPU_SCENE_OFF_TEX_SMOOTH_FS	0x22000U
#define GPU_SCENE_OFF_PSO_TEX		0x23000U
#define GPU_SCENE_OFF_PSO_TEX_SMOOTH	0x23100U
#define GPU_SCENE_OFF_TEX_DESC		0x23200U
#define GPU_SCENE_OFF_SAMP_DESC		0x23300U
#define GPU_SCENE_OFF_VB_TEXCUBE	0x23400U
#define GPU_SCENE_OFF_TEX_BASE		0x24000U
#define GPU_SCENE_OFF_TIMESTAMPS	0x3C000U

/* Timestamp scratch layout inside the unused tail of the static resource buffer. */
#define GPU_SCENE_TIMESTAMP_STRIDE	64U
#define GPU_SCENE_TIMESTAMP_COUNT	5U

/* Vertex stride in bytes: position vec4, normal vec4, color vec4. */
#define GPU_SCENE_VERTEX_BYTES		48U
#define GPU_SCENE_BG_VERTICES		6U
#define GPU_SCENE_CUBE_VERTICES		36U
#define GPU_SCENE_TORUS_MAJOR_SEG	32U
#define GPU_SCENE_TORUS_MINOR_SEG	16U
#define GPU_SCENE_TORUS_VERTICES	(GPU_SCENE_TORUS_MAJOR_SEG * GPU_SCENE_TORUS_MINOR_SEG)
#define GPU_SCENE_TORUS_INDICES		(GPU_SCENE_TORUS_MAJOR_SEG * GPU_SCENE_TORUS_MINOR_SEG * 6U)

/* Maximum command dwords emitted for a single 3D frame. */
#define GPU_SCENE_MAX_CMD_DWORDS	256U

/* Maximum number of scanout color targets supported in one resource layout. */
#define GPU_SCENE_MAX_COLOR_TARGETS	3U

/* Screen-space padding and horizontal alignment (16 px = 64 bytes) for object rects. */
#define GPU_SCENE_RECT_PAD_PX		2U
#define GPU_SCENE_RECT_ALIGN_X_PX	16U

/* Background vertical gradient endpoints in normalized [0, 1] RGB. */
#define GPU_SCENE_BG_TOP_R		0.04f
#define GPU_SCENE_BG_TOP_G		0.06f
#define GPU_SCENE_BG_TOP_B		0.12f
#define GPU_SCENE_BG_BOT_R		0.10f
#define GPU_SCENE_BG_BOT_G		0.14f
#define GPU_SCENE_BG_BOT_B		0.22f

/* Packed RGBA8 fallback clear color matching the top of the gradient. */
#define GPU_SCENE_CLEAR_RGBA		0xFF1F0F0AU

/*
 * GPU address and framebuffer layout shared between the DRM driver path and
 * host RTL simulation harnesses.
 */
struct gpu_scene_layout {
	uint64_t color_va[GPU_SCENE_MAX_COLOR_TARGETS];
	uint64_t depth_va;
	uint64_t res_va;
	uint32_t width;
	uint32_t height;
	uint32_t color_pitch;
	uint32_t depth_pitch;
	uint8_t color_format;
	uint8_t depth_format;
	int invalidate_l2;
	int use_backface_cull;
};

/*
 * Single vertex stored in GPU vertex buffers (48 bytes).
 *
 * Layout matches attributes 0..2 of the graphics pipeline state objects:
 * clip/object position, unit normal, and linear RGB base color.
 */
struct gpu_scene_vertex {
	float pos[4];
	float norm[4];
	float col[4];
};

/*
 * Screen-space pixel rectangle used for bounded background copies,
 * scissor clipping, and partial render-pass clears.
 */
struct gpu_scene_rect {
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
};

int gpu_scene_fill_resources(uint8_t *res_cpu, size_t res_bytes, const struct gpu_scene_layout *layout);
int gpu_scene_fill_tex_resources(uint8_t *res_cpu, size_t res_bytes, const struct gpu_scene_layout *layout);
uint32_t gpu_scene_build_cube_cmds(uint32_t *out_dwords, uint32_t max_dwords, const struct gpu_scene_layout *layout, uint32_t target_index, float angle_x, float angle_y);
uint32_t gpu_scene_build_torus_cmds(uint32_t *out_dwords, uint32_t max_dwords, const struct gpu_scene_layout *layout, uint32_t target_index, float angle_x, float angle_y);
uint32_t gpu_scene_build_texcube_cmds(uint32_t *out_dwords, uint32_t max_dwords, const struct gpu_scene_layout *layout, uint32_t target_index, float angle_x, float angle_y);
uint32_t gpu_scene_build_texcube_smooth_cmds(uint32_t *out_dwords, uint32_t max_dwords, const struct gpu_scene_layout *layout, uint32_t target_index, float angle_x, float angle_y);
void gpu_scene_get_3d_mvp(float out_mvp[16], float aspect, float angle_x, float angle_y);
uint32_t gpu_scene_get_cube_vertices(struct gpu_scene_vertex *out_verts, uint32_t max_verts);
uint32_t gpu_scene_get_torus_vertices(struct gpu_scene_vertex *out_verts, uint32_t max_verts);
void gpu_scene_compute_object_rect(const struct gpu_scene_vertex *verts, uint32_t vertex_count, uint32_t screen_width, uint32_t screen_height, float angle_x, float angle_y, struct gpu_scene_rect *out_rect);
void gpu_scene_rect_union(struct gpu_scene_rect *out_rect, const struct gpu_scene_rect *a, const struct gpu_scene_rect *b);
uint64_t gpu_scene_count_3d_foreground(const uint8_t *pixels, uint32_t width, uint32_t height, uint32_t pitch);

#endif /* GPU_SCENE_RENDER_H */
