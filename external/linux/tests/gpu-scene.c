/*
 * Moonphaser SoC
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Display and 3D scene program for Linux KMS and the GHCI GPU driver, written
 * directly against the kernel DRM/KMS and GHCI ioctl headers without libdrm.
 *
 *     gpu-scene [options] <pattern|cube|torus|texcube|texcube-smooth>
 *     gpu-scene [-d DEVICE] --profile-mem
 *
 * Options:
 *     -d DEVICE       DRM card device (default /dev/dri/card0)
 *     -n FRAMES       number of frames to flip (0 runs until stopped; default 20 with --profile, 24 with --check-fast)
 *     -t SECONDS      stop after SECONDS of monotonic time
 *     --profile       profile packet variants with wall and GPU timestamps
 *     --check-fast    compare fast-path frames against full-render reference
 *     --profile-mem   measure GPU memory-path fill, copy, and rect cycles
 *     --gpu-mhz N     override GPU timestamp clock in MHz for --profile
 *     --background=M  background path for 3D scenes: copy (default) or draw
 *     --buffers=2|3   scanout buffer count for 3D scenes and --check-fast (default 3; 2 for --background=draw)
 *     --depth=M       depth test policy: auto (default), on, or off
 *     --region=M      background copy and render area: object (default) or full
 *     --save FILE     write the last displayed frame as a binary PPM
 *     --hold          keep the last frame displayed until stopped
 *
 * The pattern scene uses only standard KMS dumb buffers and page flips so that
 * it works on any KMS driver.  texcube-smooth performs interpolation of four
 * texels in the shader.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "drm.h"
#include "drm_fourcc.h"
#include "drm_mode.h"
#include "ghci_cmd.h"
#include "ghci_drm.h"
#include "gpu-scene-edit.h"
#include "gpu-scene-ref.h"
#include "gpu-scene-render.h"

#define DEVICE_DEFAULT		"/dev/dri/card0"
#define WAIT_SECONDS		10
#define REPORT_INTERVAL_NS	5000000000LL
#define CONNECTOR_CONNECTED	1U
#define CONNECTOR_DISCONNECTED	2U
#define BUFFER_COUNT		2U
#define MAX_BUFFER_COUNT	GPU_SCENE_MAX_COLOR_TARGETS
#define PATTERN_BG_COLOR	0xFF101820U
#define PATTERN_GRID_COLOR	0xFF485868U
#define PATTERN_AXIS_COLOR	0xFF8098B0U
#define PATTERN_BORDER_COLOR	0xFFFFFFFFU
#define PATTERN_SQUARE_FILL	0xFFFFB020U
#define PATTERN_SQUARE_EDGE	0xFFFFFFFFU
#define PATTERN_GRID_STEP	32U
#define EVENT_READ_BYTES	1024U
#define PROBE_RETRIES		4U
#define VERSION_MINOR_1_1	1U
#define GHCI_FMT_CAP_DS_BIT	(1U << 4)
#define CUBE_START_AX		0.45f
#define CUBE_START_AY		(-0.62f)
#define CUBE_STEP_AX		0.017f
#define CUBE_STEP_AY		0.025f
#define TORUS_START_AX		0.75f
#define TORUS_START_AY		0.40f
#define TORUS_STEP_AX		0.019f
#define TORUS_STEP_AY		0.023f
#define INITIAL_CLEAR_XRGB	0xFF0A0F1FU
#define PROFILE_DEFAULT_FRAMES	20UL
#define PROFILE_TS_FRAMES	3U
#define PROFILE_MAX_DIFFS	4U
#define CHECK_FAST_DEFAULT_FRAMES 24UL
#define CHECK_FAST_JUMP_STEP	37UL
#define MEM_BENCH_ITERS		5U
#define MEM_BENCH_BO_BYTES	(4U * 1024U * 1024U)
#define MEM_BENCH_TS_BYTES	4096U
#define MEM_BENCH_TS_STRIDE	64U
#define MEM_BENCH_RECT_WIDTH	640U
#define MEM_BENCH_RECT_PITCH	2560U
#define MEM_BENCH_DELTA_ALIGN	0x200000ULL
#define MEM_BENCH_MAX_BYTES	1228800U
#define MEM_BENCH_CHUNK_BYTES	4096U
#define MEM_BENCH_CMD_DWORDS	64U
#define GPU_SCENE_DEFAULT_CLOCK_MHZ 200.0
#define GPU_SCENE_DEFAULT_CLOCK_HZ  (GPU_SCENE_DEFAULT_CLOCK_MHZ * 1000000.0)

/* Scenes selectable on the command line. */
enum scene_kind {
	SCENE_NONE = 0,
	SCENE_PATTERN,
	SCENE_CUBE,
	SCENE_TORUS,
	SCENE_TEXCUBE,
	SCENE_TEXCUBE_SMOOTH
};

/* Background rendering strategy for normal 3D scene runs. */
enum background_mode {
	BG_MODE_COPY = 0,
	BG_MODE_DRAW
};

/* Depth buffer policy for 3D scene runs. */
enum depth_mode {
	DEPTH_MODE_AUTO = 0,
	DEPTH_MODE_ON,
	DEPTH_MODE_OFF
};

/* Background copy and render-area scope for 3D scene runs. */
enum region_mode {
	REGION_MODE_OBJECT = 0,
	REGION_MODE_FULL
};

/*
 * One scanout framebuffer mapped into CPU memory.
 *
 * Holds the GEM handle, scanout pitch, mapped size, DRM framebuffer identifier,
 * and CPU virtual address until cleanup unmaps and destroys them.
 */
struct scanout_buffer {
	uint32_t handle;
	uint32_t fb_id;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint64_t size;
	uint64_t gpu_addr;
	uint8_t *pixels;
	int is_dumb;
};

/*
 * Non-scanout GHCI buffer object mapped into CPU memory.
 *
 * Used for depth storage and the static resource buffer holding shaders,
 * pipeline state objects, render pass descriptors, and vertex data.
 */
struct ghci_buffer {
	uint32_t handle;
	uint64_t size;
	uint64_t gpu_addr;
	uint8_t *pixels;
};

/*
 * Queried GHCI device capabilities needed for 3D scene setup.
 *
 * Records whether L2 invalidation is supported, which depth attachment format
 * the hardware advertises, and the queried GPU clock rates in Hz.
 */
struct ghci_caps_info {
	int invalidate_l2;
	uint8_t depth_format;
	uint32_t gclk_hz;
	uint64_t timestamp_hz;
};

/*
 * One pixel mismatch recorded while checking a profiled variant against the
 * full-render baseline framebuffer.
 */
struct profile_pixel_diff {
	uint32_t x;
	uint32_t y;
	uint32_t exp_px;
	uint32_t got_px;
};

/*
 * Active KMS output selection and saved CRTC state.
 *
 * The saved CRTC state is taken before the first modeset and restored when
 * the program exits or receives a termination signal so the console returns.
 */
struct kms_state {
	uint32_t connector_id;
	uint32_t encoder_id;
	uint32_t crtc_id;
	struct drm_mode_modeinfo mode;
	struct drm_mode_crtc saved_crtc;
	int crtc_saved;
	int crtc_modified;
};

/*
 * Parsed command-line options for one run of gpu-scene.
 *
 * Defaults open /dev/dri/card0, use the pre-rendered background copy path
 * for 3D scenes, and flip frames until interrupted.
 */
struct run_options {
	const char *device_path;
	const char *save_path;
	enum scene_kind scene;
	enum background_mode bg_mode;
	enum depth_mode depth_mode;
	enum region_mode region_mode;
	unsigned long max_frames;
	double max_seconds;
	double gpu_mhz;
	uint32_t buffer_count;
	int hold_last;
	int profile;
	int check_fast;
	int profile_mem;
	int frames_set;
	int time_opt_set;
	int gpu_mhz_set;
	int bg_opt_set;
	int buffers_opt_set;
	int depth_opt_set;
	int region_opt_set;
};

/*
 * Per-run state shared across the triple-buffer display loop callbacks.
 *
 * Holds active GPU buffers, per-buffer dirty rectangles, pacing accumulators,
 * and pending flip metadata so each callback executes one pipeline step cleanly.
 */
struct triple_scene_ctx {
	const struct run_options *opts;
	const struct gpu_scene_layout *layout;
	struct scanout_buffer *color_bufs;
	const struct ghci_buffer *depth_buf;
	const struct ghci_buffer *res_buf;
	const struct ghci_buffer *bg_buf;
	const struct gpu_scene_vertex *mesh_verts;
	struct gpu_scene_rect *prev_rect;
	const char *name;
	const char *short_name;
	enum gpu_scene_variant copy_variant;
	uint32_t num_buffers;
	uint32_t width;
	uint32_t height;
	uint32_t mesh_vcount;
	uint32_t front;
	uint32_t prev_seq;
	uint64_t bg_bytes;
	uint64_t first_nonbg;
	unsigned long frames_done;
	unsigned long report_frames;
	int64_t start_ns;
	int64_t report_ns;
	int64_t cur_build_ns;
	int64_t cur_submit_ns;
	int64_t cur_gpu_wait_ns;
	int64_t pending_build_ns;
	int64_t pending_submit_ns;
	int64_t pending_gpu_wait_ns;
	int64_t pending_flip_ns;
	int64_t pending_report_now_ns;
	float cur_angle_x;
	float cur_angle_y;
	float pending_angle_x;
	float pending_angle_y;
	float last_angle_x;
	float last_angle_y;
	int use_bg_copy;
	int use_object_region;
	int have_prev_seq;
	int shown;
	int pending_show_print;
	int pending_report_print;
	struct gpu_scene_pace report_pace;
	struct gpu_scene_pace total_pace;
};

/* File descriptor of the opened DRM card device, or -1 before open. */
static int drm_fd = -1;

/* Active GHCI VM identifier, or 0 when no GHCI VM has been created. */
static uint32_t ghci_vm_id = 0;

/* Nonzero when a GHCI VM has been created and can be queried on failure. */
static int ghci_vm_active = 0;

/* Active KMS state used by cleanup and error exits to restore the console. */
static struct kms_state active_kms;

/* Description of the current step printed on any fatal failure line. */
static char current_stage[96] = "startup";

/* Set to 1 by the SIGINT and SIGTERM handler to request a clean exit. */
static volatile sig_atomic_t stop_requested = 0;

static void handle_stop_signal(int signum);
static void install_signal_handlers(void);
static const char *scene_name(enum scene_kind kind);
static const char *scene_short_name(enum scene_kind kind);
static void scene_initial_angles(enum scene_kind kind, float *out_ax, float *out_ay);
static void scene_frame_angles(enum scene_kind kind, unsigned long step_index, float *out_ax, float *out_ay);
static int resolve_use_depth(const struct run_options *opts, const struct ghci_caps_info *caps);
static enum gpu_scene_variant select_copy_variant(int use_depth, int use_object_region);
static struct gpu_scene_vertex *alloc_scene_mesh_vertices(enum scene_kind kind, uint32_t *out_count);
static uint32_t build_scene_frame_cmds(enum scene_kind kind, uint32_t *out_dwords, uint32_t max_dwords, const struct gpu_scene_layout *layout, uint32_t target_index, float angle_x, float angle_y);
static const char *query_vm_state_name(void);
static void restore_crtc(void);
static void fail_errno(int err_no, const char *format, ...);
static int drm_ioctl_retry(unsigned long request, void *argument);
static void must_drm_ioctl(const char *name, unsigned long request, void *argument);
static int64_t monotonic_ns(void);
static void open_drm_device(const char *path);
static int read_connector_info(uint32_t connector_id, struct drm_mode_get_connector *out_conn, struct drm_mode_modeinfo **out_modes, uint32_t **out_encoders);
static int find_crtc_for_connector(const struct drm_mode_get_connector *conn, const uint32_t *conn_encoders, const uint32_t *crtcs, uint32_t crtc_count, uint32_t *out_encoder_id, uint32_t *out_crtc_id);
static void setup_kms_output(void);
static void dumb_buffer_create(struct scanout_buffer *buf, uint32_t width, uint32_t height);
static void scanout_buffer_destroy(struct scanout_buffer *buf);
static uint32_t bounce_position(unsigned long step, uint32_t span);
static void draw_pattern_frame(struct scanout_buffer *buf, unsigned long frame_index);
static uint64_t count_non_background(const struct scanout_buffer *buf, uint32_t bg_color);
static void save_ppm_file(const char *path, const struct scanout_buffer *buf);
static uint32_t wait_flip_event_seq(uint64_t expected_user_data);
static void wait_flip_event(uint64_t expected_user_data);
static void hold_until_stopped(void);
static void query_ghci_device(struct ghci_caps_info *out_caps);
static void ghci_vm_setup(void);
static void ghci_vm_teardown(void);
static void ghci_buffer_create(struct ghci_buffer *buf, uint64_t bytes, uint32_t flags);
static void ghci_buffer_destroy(struct ghci_buffer *buf);
static void ghci_scanout_create(struct scanout_buffer *buf, uint32_t width, uint32_t height);
static void fill_buffer_solid(struct scanout_buffer *buf, uint32_t xrgb);
static void check_ghci_vm_usable(void);
static void submit_ghci(const uint32_t *dwords, uint32_t count, const struct drm_ghci_submit_bo *bos, uint32_t bo_count);
static void wait_ghci_bos(const struct drm_ghci_submit_bo *bos, uint32_t bo_count);
static double submit_and_wait_ghci(const uint32_t *dwords, uint32_t count, const struct drm_ghci_submit_bo *bos, uint32_t bo_count);
static void print_pace_line(const char *short_name, const char *tag, uint32_t num_buffers, const struct gpu_scene_pace *pace);
static void triple_flush_reports(struct triple_scene_ctx *tctx);
static int triple_should_stop(void *ctx, unsigned long submitted_frames);
static int triple_submit_frame(void *ctx, unsigned long frame_index, uint32_t target_index, int wait_gpu);
static int triple_wait_flip(void *ctx, unsigned long frame_index, uint32_t target_index);
static int triple_issue_flip(void *ctx, unsigned long frame_index, uint32_t target_index);
static int triple_finish_gpu(void *ctx, unsigned long frame_index, uint32_t target_index);
static void capture_background_buffer(enum scene_kind kind, const struct gpu_scene_layout *layout, const struct scanout_buffer *color0, const struct ghci_buffer *res_buf, const struct ghci_buffer *depth_buf, const struct ghci_buffer *bg_buf);
static void prime_scanout_from_bg(const struct scanout_buffer *dst_buf, const struct ghci_buffer *bg_buf, uint64_t copy_bytes);
static void copy_scanout_to_cpu(uint32_t *dst_pixels, const struct scanout_buffer *src);
static uint64_t compare_scanout_to_cpu(const struct scanout_buffer *src, const uint32_t *ref_pixels, uint32_t *row_buf, struct profile_pixel_diff diffs[PROFILE_MAX_DIFFS], uint32_t *out_diff_count);
static uint64_t compare_two_buffers_cached(const uint8_t *fast_pixels, uint32_t fast_pitch, const uint8_t *ref_pixels, uint32_t ref_pitch, uint32_t width, uint32_t height, uint32_t *fast_row, uint32_t *ref_row, struct profile_pixel_diff diffs[PROFILE_MAX_DIFFS], uint32_t *out_diff_count);
static double resolve_gpu_clock_hz(const struct run_options *opts, const struct ghci_caps_info *caps, const char **out_source);
static uint32_t mem_bench_src_word(uint32_t word_index);
static void mem_bench_pre_poison(const struct ghci_buffer *dst_bo, uint64_t dst_off, uint32_t bytes, uint32_t pattern);
static int mem_bench_verify_fill(const uint8_t *dst_pixels, uint32_t bytes, uint32_t expected_word, uint32_t *chunk_buf, uint32_t *out_bad_off, uint32_t *out_got_word);
static int mem_bench_verify_copy(const uint8_t *dst_pixels, const uint32_t *src_cached, uint32_t bytes, uint32_t *chunk_buf, uint32_t *out_bad_off, uint32_t *out_exp_word, uint32_t *out_got_word);
static int mem_bench_run_case(const char *disp_str, enum gpu_scene_mem_op op, uint32_t bytes, uint32_t rect_rows, uint64_t dst_off, const struct ghci_buffer *src_bo, const struct ghci_buffer *dst_bo, const struct ghci_buffer *ts_bo, const uint32_t *src_cached, uint32_t *chunk_buf, int invalidate_l2, int do_verify, uint32_t case_seq);
static void run_gpu_profile_mem(void);
static void run_gpu_profile(const struct run_options *opts);
static void run_gpu_check_fast(const struct run_options *opts);
static void run_gpu_3d_scene(const struct run_options *opts);
static void run_pattern_scene(const struct run_options *opts);
static void usage_exit(void);
static void parse_arguments(int argc, char **argv, struct run_options *opts);

/*
 * Opens the KMS card, runs the requested scene, restores the console, and
 * exits with status 0 on success or 1 on failure.
 */
int
main(
	int argc,
	char **argv)
{
	struct run_options opts;

	/* Flush each output line immediately so an observer sees progress. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Parse command-line options and the requested scene name. */
	parse_arguments(argc, argv, &opts);

	/* Install signal handlers so SIGINT and SIGTERM restore the CRTC. */
	install_signal_handlers();

	/* Open the DRM card and select the preferred KMS output mode. */
	snprintf(current_stage, sizeof(current_stage), "opening %s", opts.device_path);
	open_drm_device(opts.device_path);

	snprintf(current_stage, sizeof(current_stage), "discovering KMS output");
	setup_kms_output();

	/* Dispatch to the requested scene or benchmark implementation. */
	if (opts.profile_mem != 0) {
		run_gpu_profile_mem();
	} else if (opts.scene == SCENE_PATTERN) {
		run_pattern_scene(&opts);
	} else if (opts.profile != 0) {
		run_gpu_profile(&opts);
	} else if (opts.check_fast != 0) {
		run_gpu_check_fast(&opts);
	} else {
		run_gpu_3d_scene(&opts);
	}

	/* Restore the original CRTC configuration and close the DRM device. */
	restore_crtc();
	if (drm_fd >= 0) {
		close(drm_fd);
		drm_fd = -1;
	}

	/* Succeeded: the scene completed and the display has been restored. */
	return 0;
}

/* Records a termination signal so the main loop exits and restores the CRTC. */
static void
handle_stop_signal(
	int signum)
{
	(void)signum;

	/* Record the stop request for the main loop to observe safely. */
	stop_requested = 1;
}

/* Installs non-restarting SIGINT and SIGTERM handlers for clean CRTC restore. */
static void
install_signal_handlers(void)
{
	struct sigaction action;
	int ret;

	/* Prepare the signal action without SA_RESTART so waits wake promptly. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = handle_stop_signal;
	sigemptyset(&action.sa_mask);
	action.sa_flags = 0;

	/* Register the SIGINT handler. */
	ret = sigaction(SIGINT, &action, NULL);
	if (ret != 0)
		fail_errno(errno, "sigaction SIGINT failed");

	/* Register the SIGTERM handler. */
	ret = sigaction(SIGTERM, &action, NULL);
	if (ret != 0)
		fail_errno(errno, "sigaction SIGTERM failed");
}

/* Returns the printable name of a scene kind. */
static const char *
scene_name(
	enum scene_kind kind)
{
	/* Match each known scene kind to its command-line name. */
	if (kind == SCENE_PATTERN)
		return "pattern";
	if (kind == SCENE_CUBE)
		return "cube";
	if (kind == SCENE_TORUS)
		return "torus";
	if (kind == SCENE_TEXCUBE)
		return "texcube";
	if (kind == SCENE_TEXCUBE_SMOOTH)
		return "texcube-smooth (interpolation of four texels in the shader)";

	/* Return a placeholder for an unset scene kind. */
	return "unknown";
}

/* Returns the single-token command-line name of a scene kind. */
static const char *
scene_short_name(
	enum scene_kind kind)
{
	/* Match each known scene kind to its single-token identifier. */
	if (kind == SCENE_PATTERN)
		return "pattern";
	if (kind == SCENE_CUBE)
		return "cube";
	if (kind == SCENE_TORUS)
		return "torus";
	if (kind == SCENE_TEXCUBE)
		return "texcube";
	if (kind == SCENE_TEXCUBE_SMOOTH)
		return "texcube-smooth";

	/* Return a placeholder for an unset scene kind. */
	return "unknown";
}

/* Returns the initial rotation angles used for frame 0 of a 3D scene. */
static void
scene_initial_angles(
	enum scene_kind kind,
	float *out_ax,
	float *out_ay)
{
	/* Use the torus starting angles for torus and the cube angles for cube variants. */
	if (kind == SCENE_TORUS) {
		*out_ax = TORUS_START_AX;
		*out_ay = TORUS_START_AY;
	} else {
		*out_ax = CUBE_START_AX;
		*out_ay = CUBE_START_AY;
	}
}

/* Computes the rotation angles for a given frame step index of a 3D scene. */
static void
scene_frame_angles(
	enum scene_kind kind,
	unsigned long step_index,
	float *out_ax,
	float *out_ay)
{
	/* Advance angles linearly from each scene's starting orientation. */
	if (kind == SCENE_TORUS) {
		*out_ax = TORUS_START_AX + (float)step_index * TORUS_STEP_AX;
		*out_ay = TORUS_START_AY + (float)step_index * TORUS_STEP_AY;
	} else {
		*out_ax = CUBE_START_AX + (float)step_index * CUBE_STEP_AX;
		*out_ay = CUBE_START_AY + (float)step_index * CUBE_STEP_AY;
	}
}

/* Resolves whether depth testing and depth clears are enabled for a 3D run. */
static int
resolve_use_depth(
	const struct run_options *opts,
	const struct ghci_caps_info *caps)
{
	/* Disable depth whenever the GPU advertises no depth attachment format. */
	if (caps->depth_format == 0U)
		return 0;

	/* Preserve the unedited depth-enabled command stream under --background=draw. */
	if (opts->bg_mode == BG_MODE_DRAW)
		return 1;

	/* Honor explicit on/off choices from --depth. */
	if (opts->depth_mode == DEPTH_MODE_ON)
		return 1;
	if (opts->depth_mode == DEPTH_MODE_OFF)
		return 0;

	/* Under auto, torus requires depth while convex culled cube scenes skip it. */
	if (opts->scene == SCENE_TORUS)
		return 1;

	/* Succeeded: depth disabled for convex backface-culled scenes under auto. */
	return 0;
}

/* Maps depth and region flags to the matching background-copy packet variant. */
static enum gpu_scene_variant
select_copy_variant(
	int use_depth,
	int use_object_region)
{
	/* Select bounded-rect image copy variants when object region is active. */
	if (use_object_region != 0) {
		if (use_depth != 0)
			return GPU_SCENE_VARIANT_COPY_OBJECT;
		return GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH;
	}

	/* Select full-screen buffer copy variants when full region is active. */
	if (use_depth != 0)
		return GPU_SCENE_VARIANT_COPY_BACKGROUND;

	/* Return the full-screen no-depth copy variant. */
	return GPU_SCENE_VARIANT_COPY_NO_DEPTH;
}

/* Allocates a cached CPU copy of the active 3D scene's vertex array for projection. */
static struct gpu_scene_vertex *
alloc_scene_mesh_vertices(
	enum scene_kind kind,
	uint32_t *out_count)
{
	struct gpu_scene_vertex *verts;
	uint32_t capacity;
	uint32_t count;

	/* Choose vertex count matching the scene's GPU vertex buffer. */
	if (kind == SCENE_TORUS)
		capacity = GPU_SCENE_TORUS_VERTICES;
	else
		capacity = GPU_SCENE_CUBE_VERTICES;

	/* Allocate cached host storage for the mesh vertices. */
	verts = calloc(capacity, sizeof(*verts));
	if (verts == NULL)
		fail_errno(ENOMEM, "cannot allocate mesh vertex buffer for bounds");

	/* Populate vertices from the shared scene geometry generator. */
	if (kind == SCENE_TORUS)
		count = gpu_scene_get_torus_vertices(verts, capacity);
	else
		count = gpu_scene_get_cube_vertices(verts, capacity);

	if (count == 0U) {
		free(verts);
		fail_errno(EINVAL, "failed generating mesh vertices for bounds");
	}

	*out_count = count;

	/* Succeeded: caller owns the cached vertex array. */
	return verts;
}

/* Builds one unedited 3D frame command stream for the requested scene kind. */
static uint32_t
build_scene_frame_cmds(
	enum scene_kind kind,
	uint32_t *out_dwords,
	uint32_t max_dwords,
	const struct gpu_scene_layout *layout,
	uint32_t target_index,
	float angle_x,
	float angle_y)
{
	uint32_t count;

	/* Dispatch to the matching DRM-independent command builder. */
	if (kind == SCENE_TORUS) {
		count = gpu_scene_build_torus_cmds(out_dwords,
						   max_dwords,
						   layout,
						   target_index,
						   angle_x,
						   angle_y);
	} else if (kind == SCENE_TEXCUBE) {
		count = gpu_scene_build_texcube_cmds(out_dwords,
						     max_dwords,
						     layout,
						     target_index,
						     angle_x,
						     angle_y);
	} else if (kind == SCENE_TEXCUBE_SMOOTH) {
		count = gpu_scene_build_texcube_smooth_cmds(out_dwords,
							    max_dwords,
							    layout,
							    target_index,
							    angle_x,
							    angle_y);
	} else {
		count = gpu_scene_build_cube_cmds(out_dwords,
						  max_dwords,
						  layout,
						  target_index,
						  angle_x,
						  angle_y);
	}

	/* Propagate overflow or invalid-argument errors cleanly. */
	if (count == 0U)
		return 0U;

	/* Succeeded: return the emitted command dword count. */
	return count;
}

/* Queries the GHCI VM state for error reporting, or returns "none" if inactive. */
static const char *
query_vm_state_name(void)
{
	struct drm_ghci_vm_get_state state;
	int ret;

	/* Report no VM when running a pure KMS scene or before VM creation. */
	if (!ghci_vm_active || drm_fd < 0)
		return "none";

	/* Ask the GHCI driver whether the VM is still usable. */
	memset(&state, 0, sizeof(state));
	state.vm_id = ghci_vm_id;
	ret = drm_ioctl_retry(DRM_IOCTL_GHCI_VM_GET_STATE, &state);
	if (ret != 0)
		return "query-failed";

	/* Map the driver's numeric VM state to a readable label. */
	if (state.state == DRM_GHCI_VM_USABLE)
		return "usable";
	if (state.state == DRM_GHCI_VM_GUILTY)
		return "guilty";
	if (state.state == DRM_GHCI_VM_INNOCENT)
		return "innocent";

	/* Report any unexpected state value. */
	return "unknown";
}

/* Restores the CRTC configuration saved before the first modeset. */
static void
restore_crtc(void)
{
	struct drm_mode_crtc crtc;
	uint32_t conn_id;

	/* Skip restoration if the CRTC was never changed or the fd is closed. */
	if (!active_kms.crtc_modified || !active_kms.crtc_saved || drm_fd < 0)
		return;

	/* Rebuild the saved CRTC state, reattaching the connector when active. */
	crtc = active_kms.saved_crtc;
	conn_id = active_kms.connector_id;
	if (crtc.fb_id != 0 && crtc.mode_valid != 0) {
		crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&conn_id;
		crtc.count_connectors = 1;
	} else {
		crtc.set_connectors_ptr = 0;
		crtc.count_connectors = 0;
	}

	/* Restore the previous display mode so the console returns on exit. */
	(void)drm_ioctl_retry(DRM_IOCTL_MODE_SETCRTC, &crtc);
	active_kms.crtc_modified = 0;
}

/* Prints a single-line failure diagnostic, restores the CRTC, and exits 1. */
static void
fail_errno(
	int err_no,
	const char *format,
	...)
{
	va_list arguments;
	const char *vm_state;

	/* Query the VM state before tearing down the device. */
	vm_state = query_vm_state_name();

	/* Restore the original CRTC configuration before exiting. */
	restore_crtc();

	/* Emit a single flushed line with stage, detail, errno, and VM state. */
	printf("gpu-scene: FAIL: %s: ", current_stage);
	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
	printf(" (errno=%d %s, vm=%s)\n", err_no, strerror(err_no), vm_state);
	fflush(stdout);

	/* Close the DRM device before terminating. */
	if (drm_fd >= 0) {
		close(drm_fd);
		drm_fd = -1;
	}

	exit(1);
}

/* Runs a DRM ioctl, retrying automatically when interrupted by EINTR. */
static int
drm_ioctl_retry(
	unsigned long request,
	void *argument)
{
	int ret;

	/* Retry the ioctl while interrupted by signals. */
	do {
		ret = ioctl(drm_fd, request, argument);
	} while (ret != 0 && errno == EINTR);

	/* Report ioctl failure to the caller. */
	if (ret != 0)
		return -1;

	/* Succeeded: the kernel completed the ioctl. */
	return 0;
}

/* Runs a required DRM ioctl and fails the program on error. */
static void
must_drm_ioctl(
	const char *name,
	unsigned long request,
	void *argument)
{
	int ret;

	/* Invoke the ioctl and abort with errno context if it fails. */
	ret = drm_ioctl_retry(request, argument);
	if (ret != 0)
		fail_errno(errno, "%s failed", name);
}

/* Reads the monotonic clock in nanoseconds. */
static int64_t
monotonic_ns(void)
{
	struct timespec ts;
	int ret;

	/* Read CLOCK_MONOTONIC for timeouts and frame-rate measurements. */
	ret = clock_gettime(CLOCK_MONOTONIC, &ts);
	if (ret != 0)
		fail_errno(errno, "clock_gettime failed");

	/* Return the timestamp converted to nanoseconds. */
	return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

/* Opens the requested DRM card device node. */
static void
open_drm_device(
	const char *path)
{
	/* Open the DRM node read/write without inheriting across exec. */
	drm_fd = open(path, O_RDWR | O_CLOEXEC);
	if (drm_fd < 0)
		fail_errno(errno, "cannot open %s", path);
}

/* Fetches connector metadata, modes, and encoder IDs using GETCONNECTOR. */
static int
read_connector_info(
	uint32_t connector_id,
	struct drm_mode_get_connector *out_conn,
	struct drm_mode_modeinfo **out_modes,
	uint32_t **out_encoders)
{
	struct drm_mode_get_connector conn;
	struct drm_mode_modeinfo *modes;
	uint32_t *encoders;
	uint32_t *props;
	uint64_t *prop_vals;
	uint32_t want_modes;
	uint32_t want_encoders;
	uint32_t want_props;
	uint32_t attempt;
	int ret;

	modes = NULL;
	encoders = NULL;
	props = NULL;
	prop_vals = NULL;

	/* Probe the connector to learn how many modes, encoders, and props exist. */
	memset(&conn, 0, sizeof(conn));
	conn.connector_id = connector_id;
	ret = drm_ioctl_retry(DRM_IOCTL_MODE_GETCONNECTOR, &conn);
	if (ret != 0)
		return -1;

	/* Retry until the returned arrays fit the connector counts cleanly. */
	for (attempt = 0; attempt < PROBE_RETRIES; attempt++) {
		want_modes = conn.count_modes;
		want_encoders = conn.count_encoders;
		want_props = conn.count_props;

		free(modes);
		free(encoders);
		free(props);
		free(prop_vals);
		modes = NULL;
		encoders = NULL;
		props = NULL;
		prop_vals = NULL;

		/* Allocate storage for the mode list when present. */
		if (want_modes > 0) {
			modes = calloc(want_modes, sizeof(*modes));
			if (modes == NULL) {
				errno = ENOMEM;
				return -1;
			}
		}

		/* Allocate storage for the encoder ID list when present. */
		if (want_encoders > 0) {
			encoders = calloc(want_encoders, sizeof(*encoders));
			if (encoders == NULL) {
				free(modes);
				errno = ENOMEM;
				return -1;
			}
		}

		/* Allocate temporary storage for connector properties when present. */
		if (want_props > 0) {
			props = calloc(want_props, sizeof(*props));
			prop_vals = calloc(want_props, sizeof(*prop_vals));
			if (props == NULL || prop_vals == NULL) {
				free(modes);
				free(encoders);
				free(props);
				free(prop_vals);
				errno = ENOMEM;
				return -1;
			}
		}

		/* Request the full connector payload on the second GETCONNECTOR call. */
		memset(&conn, 0, sizeof(conn));
		conn.connector_id = connector_id;
		conn.count_modes = want_modes;
		conn.count_encoders = want_encoders;
		conn.count_props = want_props;
		conn.modes_ptr = (uint64_t)(uintptr_t)modes;
		conn.encoders_ptr = (uint64_t)(uintptr_t)encoders;
		conn.props_ptr = (uint64_t)(uintptr_t)props;
		conn.prop_values_ptr = (uint64_t)(uintptr_t)prop_vals;

		ret = drm_ioctl_retry(DRM_IOCTL_MODE_GETCONNECTOR, &conn);
		if (ret != 0) {
			free(modes);
			free(encoders);
			free(props);
			free(prop_vals);
			return -1;
		}

		/* Stop retrying once all returned counts fit our allocated buffers. */
		if (conn.count_modes <= want_modes &&
		    conn.count_encoders <= want_encoders &&
		    conn.count_props <= want_props) {
			free(props);
			free(prop_vals);
			*out_conn = conn;
			*out_modes = modes;
			*out_encoders = encoders;

			/* Succeeded: caller owns the mode and encoder arrays. */
			return 0;
		}
	}

	free(modes);
	free(encoders);
	free(props);
	free(prop_vals);
	errno = EAGAIN;

	/* Connector metadata changed repeatedly during probing. */
	return -1;
}

/* Chooses an encoder and CRTC compatible with the selected connector. */
static int
find_crtc_for_connector(
	const struct drm_mode_get_connector *conn,
	const uint32_t *conn_encoders,
	const uint32_t *crtcs,
	uint32_t crtc_count,
	uint32_t *out_encoder_id,
	uint32_t *out_crtc_id)
{
	struct drm_mode_get_encoder enc;
	uint32_t i;
	uint32_t j;
	int ret;

	/* Prefer the CRTC already attached to the connector's current encoder. */
	if (conn->encoder_id != 0) {
		memset(&enc, 0, sizeof(enc));
		enc.encoder_id = conn->encoder_id;
		ret = drm_ioctl_retry(DRM_IOCTL_MODE_GETENCODER, &enc);
		if (ret == 0 && enc.crtc_id != 0) {
			/* Verify the active CRTC is in the card's CRTC list. */
			for (j = 0; j < crtc_count; j++) {
				if (crtcs[j] == enc.crtc_id) {
					*out_encoder_id = enc.encoder_id;
					*out_crtc_id = enc.crtc_id;

					/* Succeeded: reusing the active encoder and CRTC. */
					return 0;
				}
			}
		}
	}

	/* Fall back to scanning every encoder advertised by the connector. */
	for (i = 0; i < conn->count_encoders; i++) {
		memset(&enc, 0, sizeof(enc));
		enc.encoder_id = conn_encoders[i];
		ret = drm_ioctl_retry(DRM_IOCTL_MODE_GETENCODER, &enc);
		if (ret != 0)
			continue;

		/* Pick the first CRTC permitted by this encoder's bitmask. */
		for (j = 0; j < crtc_count; j++) {
			if (j < 32U && (enc.possible_crtcs & (1U << j)) != 0) {
				*out_encoder_id = enc.encoder_id;
				*out_crtc_id = crtcs[j];

				/* Succeeded: matched a compatible encoder and CRTC. */
				return 0;
			}
		}
	}

	/* No compatible CRTC was found for this connector. */
	return -1;
}

/* Discovers the active connector, preferred mode, and CRTC, saving its state. */
static void
setup_kms_output(void)
{
	struct drm_mode_card_res res;
	struct drm_mode_get_connector conn;
	struct drm_mode_modeinfo *modes;
	uint32_t *fbs;
	uint32_t *crtcs;
	uint32_t *connectors;
	uint32_t *encoders;
	uint32_t *conn_encoders;
	uint32_t chosen_enc;
	uint32_t chosen_crtc;
	uint32_t pass;
	uint32_t i;
	uint32_t m;
	int found;
	int ret;

	fbs = NULL;
	crtcs = NULL;
	connectors = NULL;
	encoders = NULL;
	found = 0;

	/* Query KMS resource counts first. */
	memset(&res, 0, sizeof(res));
	must_drm_ioctl("DRM_IOCTL_MODE_GETRESOURCES (count)", DRM_IOCTL_MODE_GETRESOURCES, &res);
	if (res.count_connectors == 0 || res.count_crtcs == 0)
		fail_errno(ENODEV, "no KMS connectors or CRTCs available");

	/* Allocate arrays for all KMS resource IDs reported by the driver. */
	if (res.count_fbs > 0) {
		fbs = calloc(res.count_fbs, sizeof(*fbs));
		if (fbs == NULL)
			fail_errno(ENOMEM, "cannot allocate FB ID list");
	}

	crtcs = calloc(res.count_crtcs, sizeof(*crtcs));
	if (crtcs == NULL)
		fail_errno(ENOMEM, "cannot allocate CRTC ID list");

	connectors = calloc(res.count_connectors, sizeof(*connectors));
	if (connectors == NULL)
		fail_errno(ENOMEM, "cannot allocate connector ID list");

	if (res.count_encoders > 0) {
		encoders = calloc(res.count_encoders, sizeof(*encoders));
		if (encoders == NULL)
			fail_errno(ENOMEM, "cannot allocate encoder ID list");
	}

	/* Fetch the resource ID arrays from the DRM driver. */
	res.fb_id_ptr = (uint64_t)(uintptr_t)fbs;
	res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
	res.connector_id_ptr = (uint64_t)(uintptr_t)connectors;
	res.encoder_id_ptr = (uint64_t)(uintptr_t)encoders;
	must_drm_ioctl("DRM_IOCTL_MODE_GETRESOURCES", DRM_IOCTL_MODE_GETRESOURCES, &res);

	/* Pass 0 prefers a connected connector; pass 1 accepts unknown status. */
	for (pass = 0; pass < 2U && !found; pass++) {
		for (i = 0; i < res.count_connectors && !found; i++) {
			modes = NULL;
			conn_encoders = NULL;
			ret = read_connector_info(connectors[i], &conn, &modes, &conn_encoders);
			if (ret != 0)
				continue;

			/* Check connection status and presence of display modes. */
			if (conn.count_modes == 0 ||
			    (pass == 0 && conn.connection != CONNECTOR_CONNECTED) ||
			    (pass == 1 && conn.connection == CONNECTOR_DISCONNECTED)) {
				free(modes);
				free(conn_encoders);
				continue;
			}

			/* Match an encoder and CRTC for this connector. */
			chosen_enc = 0;
			chosen_crtc = 0;
			ret = find_crtc_for_connector(&conn,
						      conn_encoders,
						      crtcs,
						      res.count_crtcs,
						      &chosen_enc,
						      &chosen_crtc);
			if (ret != 0) {
				free(modes);
				free(conn_encoders);
				continue;
			}

			/* Pick the preferred mode, falling back to the first advertised mode. */
			active_kms.mode = modes[0];
			for (m = 0; m < conn.count_modes; m++) {
				if ((modes[m].type & DRM_MODE_TYPE_PREFERRED) != 0) {
					active_kms.mode = modes[m];
					break;
				}
			}

			active_kms.connector_id = conn.connector_id;
			active_kms.encoder_id = chosen_enc;
			active_kms.crtc_id = chosen_crtc;
			found = 1;

			free(modes);
			free(conn_encoders);
		}
	}

	free(fbs);
	free(crtcs);
	free(connectors);
	free(encoders);

	/* Abort if no usable connector, mode, and CRTC combination was found. */
	if (!found)
		fail_errno(ENODEV, "no connected display connector with modes found");

	/* Save the current CRTC state so the console can be restored on exit. */
	memset(&active_kms.saved_crtc, 0, sizeof(active_kms.saved_crtc));
	active_kms.saved_crtc.crtc_id = active_kms.crtc_id;
	must_drm_ioctl("DRM_IOCTL_MODE_GETCRTC", DRM_IOCTL_MODE_GETCRTC, &active_kms.saved_crtc);
	active_kms.crtc_saved = 1;
}

/* Allocates, maps, and registers one 32-bpp XRGB8888 KMS dumb framebuffer. */
static void
dumb_buffer_create(
	struct scanout_buffer *buf,
	uint32_t width,
	uint32_t height)
{
	struct drm_mode_create_dumb create;
	struct drm_mode_map_dumb map;
	struct drm_mode_fb_cmd2 fb;
	void *mapped;

	memset(buf, 0, sizeof(*buf));

	/* Allocate a 32-bpp dumb buffer from the KMS driver. */
	memset(&create, 0, sizeof(create));
	create.width = width;
	create.height = height;
	create.bpp = 32;
	must_drm_ioctl("DRM_IOCTL_MODE_CREATE_DUMB", DRM_IOCTL_MODE_CREATE_DUMB, &create);

	buf->handle = create.handle;
	buf->width = width;
	buf->height = height;
	buf->pitch = create.pitch;
	buf->size = create.size;
	buf->is_dumb = 1;

	/* Obtain the mmap offset for CPU drawing into the dumb buffer. */
	memset(&map, 0, sizeof(map));
	map.handle = buf->handle;
	must_drm_ioctl("DRM_IOCTL_MODE_MAP_DUMB", DRM_IOCTL_MODE_MAP_DUMB, &map);

	/* Map the dumb buffer into user virtual memory. */
	mapped = mmap(NULL, (size_t)buf->size, PROT_READ | PROT_WRITE, MAP_SHARED, drm_fd, (off_t)map.offset);
	if (mapped == MAP_FAILED)
		fail_errno(errno, "mmap of dumb buffer failed");

	buf->pixels = (uint8_t *)mapped;

	/* Register the dumb buffer as an XRGB8888 KMS framebuffer. */
	memset(&fb, 0, sizeof(fb));
	fb.width = width;
	fb.height = height;
	fb.pixel_format = DRM_FORMAT_XRGB8888;
	fb.handles[0] = buf->handle;
	fb.pitches[0] = buf->pitch;
	fb.offsets[0] = 0;
	must_drm_ioctl("DRM_IOCTL_MODE_ADDFB2", DRM_IOCTL_MODE_ADDFB2, &fb);

	buf->fb_id = fb.fb_id;
}

/* Removes a KMS framebuffer, unmaps its CPU mapping, and releases its handle. */
static void
scanout_buffer_destroy(
	struct scanout_buffer *buf)
{
	struct drm_mode_destroy_dumb destroy;
	struct drm_gem_close gem_close;

	/* Remove the framebuffer object from KMS first. */
	if (buf->fb_id != 0 && drm_fd >= 0) {
		(void)drm_ioctl_retry(DRM_IOCTL_MODE_RMFB, &buf->fb_id);
		buf->fb_id = 0;
	}

	/* Release the CPU mapping if present. */
	if (buf->pixels != NULL && buf->size > 0) {
		munmap(buf->pixels, (size_t)buf->size);
		buf->pixels = NULL;
	}

	/* Destroy the underlying dumb or GEM buffer handle. */
	if (buf->handle != 0 && drm_fd >= 0) {
		if (buf->is_dumb) {
			memset(&destroy, 0, sizeof(destroy));
			destroy.handle = buf->handle;
			(void)drm_ioctl_retry(DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
		} else {
			memset(&gem_close, 0, sizeof(gem_close));
			gem_close.handle = buf->handle;
			(void)drm_ioctl_retry(DRM_IOCTL_GEM_CLOSE, &gem_close);
		}
		buf->handle = 0;
	}
}

/* Computes a triangle-wave coordinate in [0, span] for smooth bouncing motion. */
static uint32_t
bounce_position(
	unsigned long step,
	uint32_t span)
{
	unsigned long period;
	unsigned long phase;

	/* Stay at zero when there is no travel room. */
	if (span == 0)
		return 0;

	/* Fold the monotonic step count into a back-and-forth range [0, span]. */
	period = (unsigned long)span * 2UL;
	phase = step % period;
	if (phase > span)
		return (uint32_t)(period - phase);

	/* Return the forward-leg position. */
	return (uint32_t)phase;
}

/* Draws the CPU test pattern (color bars, grid, moving square, 1px border). */
static void
draw_pattern_frame(
	struct scanout_buffer *buf,
	unsigned long frame_index)
{
	static const uint32_t bars[8] = {
		0xFFFFFFFFU,
		0xFFFFFF00U,
		0xFF00FFFFU,
		0xFF00FF00U,
		0xFFFF00FFU,
		0xFFFF0000U,
		0xFF0000FFU,
		0xFF404040U
	};
	uint32_t *row;
	uint32_t width;
	uint32_t height;
	uint32_t bar_height;
	uint32_t min_dim;
	uint32_t sq_size;
	uint32_t sq_min_x;
	uint32_t sq_min_y;
	uint32_t sq_span_x;
	uint32_t sq_span_y;
	uint32_t sq_x;
	uint32_t sq_y;
	uint32_t bar_index;
	uint32_t pixel;
	uint32_t y;
	uint32_t x;

	width = buf->width;
	height = buf->height;

	/* Place color bars across the upper third and the grid below them. */
	bar_height = height / 3U;
	if (bar_height < 8U && height > 8U)
		bar_height = 8U;

	/* Size the moving square proportionally to the display resolution. */
	min_dim = width < height ? width : height;
	sq_size = min_dim / 8U;
	if (sq_size < 16U)
		sq_size = 16U;
	if (sq_size > 80U)
		sq_size = 80U;
	if (sq_size + 4U >= width)
		sq_size = width > 4U ? width - 4U : 1U;
	if (sq_size + 4U >= height)
		sq_size = height > 4U ? height - 4U : 1U;

	/* Bounce the square inside the lower grid region when room allows. */
	sq_min_x = 4U;
	sq_min_y = bar_height + 4U;
	if (sq_min_y + sq_size + 4U > height)
		sq_min_y = 2U;

	sq_span_x = width > sq_min_x + sq_size + 4U ? width - sq_min_x - sq_size - 4U : 0U;
	sq_span_y = height > sq_min_y + sq_size + 4U ? height - sq_min_y - sq_size - 4U : 0U;
	sq_x = sq_min_x + bounce_position(frame_index * 4UL, sq_span_x);
	sq_y = sq_min_y + bounce_position(frame_index * 3UL, sq_span_y);

	/* Fill each scanline with bars, grid, moving square, and outer border. */
	for (y = 0; y < height; y++) {
		row = (uint32_t *)(void *)(buf->pixels + (size_t)y * buf->pitch);
		for (x = 0; x < width; x++) {
			if (x == 0 || x + 1U == width || y == 0 || y + 1U == height) {
				/* Draw a crisp 1-pixel white frame around the active image. */
				pixel = PATTERN_BORDER_COLOR;
			} else if (x >= sq_x && x < sq_x + sq_size &&
				   y >= sq_y && y < sq_y + sq_size) {
				/* Draw the moving square with a 2-pixel bright outline. */
				if (x < sq_x + 2U || x + 2U >= sq_x + sq_size ||
				    y < sq_y + 2U || y + 2U >= sq_y + sq_size) {
					pixel = PATTERN_SQUARE_EDGE;
				} else {
					pixel = PATTERN_SQUARE_FILL;
				}
			} else if (y < bar_height) {
				/* Draw eight vertical color bars in the top band. */
				bar_index = (uint32_t)(((uint64_t)x * 8ULL) / width);
				if (bar_index >= 8U)
					bar_index = 7U;
				pixel = bars[bar_index];
			} else if (x == width / 2U || y == (bar_height + height) / 2U) {
				/* Highlight the center crosshair of the grid region. */
				pixel = PATTERN_AXIS_COLOR;
			} else if ((x % PATTERN_GRID_STEP) == 0 || (y % PATTERN_GRID_STEP) == 0) {
				/* Draw regular grid lines across the background. */
				pixel = PATTERN_GRID_COLOR;
			} else {
				/* Leave remaining pixels at the dark slate background. */
				pixel = PATTERN_BG_COLOR;
			}

			row[x] = pixel;
		}
	}
}

/* Counts pixels whose RGB value differs from the background color. */
static uint64_t
count_non_background(
	const struct scanout_buffer *buf,
	uint32_t bg_color)
{
	const uint32_t *row;
	uint64_t count;
	uint32_t bg_rgb;
	uint32_t y;
	uint32_t x;

	count = 0;
	bg_rgb = bg_color & 0x00FFFFFFU;

	/* Scan every pixel using the buffer's scanout pitch. */
	for (y = 0; y < buf->height; y++) {
		row = (const uint32_t *)(const void *)(buf->pixels + (size_t)y * buf->pitch);
		for (x = 0; x < buf->width; x++) {
			if ((row[x] & 0x00FFFFFFU) != bg_rgb)
				count++;
		}
	}

	/* Return the total number of non-background pixels observed. */
	return count;
}

/* Writes an XRGB8888 scanout buffer to disk as a binary P6 PPM image. */
static void
save_ppm_file(
	const char *path,
	const struct scanout_buffer *buf)
{
	const uint32_t *row;
	FILE *fp;
	uint8_t *line;
	uint32_t pixel;
	uint32_t y;
	uint32_t x;
	size_t written;
	int header_ret;
	int close_ret;

	/* Open the destination PPM file for binary output. */
	fp = fopen(path, "wb");
	if (fp == NULL)
		fail_errno(errno, "cannot open %s for writing", path);

	/* Allocate one RGB scanline buffer to avoid per-pixel stdio overhead. */
	line = malloc((size_t)buf->width * 3U);
	if (line == NULL) {
		fclose(fp);
		fail_errno(ENOMEM, "cannot allocate PPM scanline buffer");
	}

	/* Write the P6 PPM header with image dimensions and max channel value. */
	header_ret = fprintf(fp, "P6\n%u %u\n255\n", buf->width, buf->height);
	if (header_ret < 0) {
		free(line);
		fclose(fp);
		fail_errno(errno, "failed writing PPM header to %s", path);
	}

	/* Convert each XRGB8888 scanline into packed RGB bytes. */
	for (y = 0; y < buf->height; y++) {
		row = (const uint32_t *)(const void *)(buf->pixels + (size_t)y * buf->pitch);
		for (x = 0; x < buf->width; x++) {
			pixel = row[x];
			line[x * 3U + 0U] = (uint8_t)((pixel >> 16) & 0xFFU);
			line[x * 3U + 1U] = (uint8_t)((pixel >> 8) & 0xFFU);
			line[x * 3U + 2U] = (uint8_t)(pixel & 0xFFU);
		}

		written = fwrite(line, 1U, (size_t)buf->width * 3U, fp);
		if (written != (size_t)buf->width * 3U) {
			free(line);
			fclose(fp);
			fail_errno(errno, "failed writing PPM pixel data to %s", path);
		}
	}

	free(line);

	/* Flush and close the output image file. */
	close_ret = fclose(fp);
	if (close_ret != 0)
		fail_errno(errno, "failed closing %s", path);
}

/* Waits up to WAIT_SECONDS for the matching flip event and returns its sequence. */
static uint32_t
wait_flip_event_seq(
	uint64_t expected_user_data)
{
	uint8_t raw[EVENT_READ_BYTES];
	struct pollfd pfd;
	struct drm_event ev;
	struct drm_event_vblank vbl;
	int64_t deadline;
	int64_t now;
	int64_t remain_ms;
	ssize_t bytes_read;
	size_t offset;
	int poll_ret;

	deadline = monotonic_ns() + (int64_t)WAIT_SECONDS * 1000000000LL;

	/* Poll and read DRM events until the requested flip completes. */
	for (;;) {
		now = monotonic_ns();
		if (now >= deadline)
			fail_errno(ETIMEDOUT, "timed out waiting %d s for flip event", WAIT_SECONDS);

		remain_ms = (deadline - now + 999999LL) / 1000000LL;
		if (remain_ms < 1LL)
			remain_ms = 1LL;
		if (remain_ms > 1000LL)
			remain_ms = 1000LL;

		pfd.fd = drm_fd;
		pfd.events = POLLIN;
		pfd.revents = 0;

		/* Wait for readable DRM events on the card descriptor. */
		poll_ret = poll(&pfd, 1, (int)remain_ms);
		if (poll_ret < 0) {
			if (errno == EINTR)
				continue;
			fail_errno(errno, "poll on DRM device failed");
		}
		if (poll_ret == 0)
			continue;

		/* Read one or more complete DRM event structs from the card fd. */
		bytes_read = read(drm_fd, raw, sizeof(raw));
		if (bytes_read < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			fail_errno(errno, "read of DRM flip event failed");
		}
		if (bytes_read == 0)
			fail_errno(EIO, "unexpected EOF reading DRM flip event");

		/* Walk all complete event headers returned by this read. */
		offset = 0;
		while (offset + sizeof(ev) <= (size_t)bytes_read) {
			memcpy(&ev, raw + offset, sizeof(ev));
			if (ev.length < sizeof(ev) ||
			    offset + ev.length > (size_t)bytes_read)
				fail_errno(EIO, "malformed DRM event length %u", ev.length);

			if (ev.type == DRM_EVENT_FLIP_COMPLETE &&
			    ev.length >= sizeof(vbl)) {
				memcpy(&vbl, raw + offset, sizeof(vbl));
				if (vbl.user_data == expected_user_data) {
					/* Succeeded: matching page-flip event arrived. */
					return vbl.sequence;
				}
			}

			offset += ev.length;
		}
	}
}

/* Waits up to WAIT_SECONDS for the matching DRM_EVENT_FLIP_COMPLETE event. */
static void
wait_flip_event(
	uint64_t expected_user_data)
{
	/* Ignore the returned vblank sequence for callers that do not track pacing. */
	(void)wait_flip_event_seq(expected_user_data);
}

/* Sleeps in short intervals keeping the last frame displayed until stopped. */
static void
hold_until_stopped(void)
{
	/* Wait until SIGINT or SIGTERM sets stop_requested. */
	while (!stop_requested)
		(void)poll(NULL, 0, 100);
}

/* Verifies the GHCI driver, checks flat inline mode, and selects depth format. */
static void
query_ghci_device(
	struct ghci_caps_info *out_caps)
{
	static uint32_t caps[GHCI_CAPS_MAX_DWORDS];
	struct drm_version version;
	struct drm_ghci_dev_info info;
	struct drm_ghci_dev_query query;
	char driver_name[32];
	uint32_t caps_dwords;
	uint32_t l2_kib;

	memset(out_caps, 0, sizeof(*out_caps));

	/* Confirm the opened card is driven by the GHCI DRM driver. */
	memset(&version, 0, sizeof(version));
	memset(driver_name, 0, sizeof(driver_name));
	version.name = driver_name;
	version.name_len = sizeof(driver_name) - 1U;
	must_drm_ioctl("DRM_IOCTL_VERSION", DRM_IOCTL_VERSION, &version);
	if (strcmp(driver_name, DRM_GHCI_DRIVER_NAME) != 0)
		fail_errno(ENODEV, "driver is \"%s\", expected \"%s\"", driver_name, DRM_GHCI_DRIVER_NAME);

	/* Query GHCI device information and verify flat inline-submit mode. */
	memset(&info, 0, sizeof(info));
	memset(&query, 0, sizeof(query));
	query.type = DRM_GHCI_DEV_QUERY_INFO;
	query.size = sizeof(info);
	query.pointer = (uint64_t)(uintptr_t)&info;
	must_drm_ioctl("DRM_IOCTL_GHCI_DEV_QUERY(INFO)", DRM_IOCTL_GHCI_DEV_QUERY, &query);

	if (info.address_mode != DRM_GHCI_ADDRESS_FLAT ||
	    info.protection == DRM_GHCI_PROTECTION_PROT ||
	    (info.flags & DRM_GHCI_DEV_INFO_INLINE_SUBMIT) == 0)
		fail_errno(ENOTSUP, "GHCI device does not support flat inline submit");

	/* Capture queried GPU clock frequencies when present in the returned info struct. */
	if (query.size >= offsetof(struct drm_ghci_dev_info, gclk_hz) + sizeof(info.gclk_hz))
		out_caps->gclk_hz = info.gclk_hz;
	if (query.size >= offsetof(struct drm_ghci_dev_info, timestamp_hz) + sizeof(info.timestamp_hz))
		out_caps->timestamp_hz = info.timestamp_hz;

	/* Query the GHCI capability block for cache and format feature flags. */
	memset(caps, 0, sizeof(caps));
	memset(&query, 0, sizeof(query));
	query.type = DRM_GHCI_DEV_QUERY_CAPS;
	query.size = sizeof(caps);
	query.pointer = (uint64_t)(uintptr_t)caps;
	must_drm_ioctl("DRM_IOCTL_GHCI_DEV_QUERY(CAPS)", DRM_IOCTL_GHCI_DEV_QUERY, &query);

	caps_dwords = query.size / 4U;
	if (caps_dwords > GHCI_CAPS_MAX_DWORDS)
		caps_dwords = GHCI_CAPS_MAX_DWORDS;

	/* Fill clock rates from raw capability words if info omitted them. */
	if (out_caps->gclk_hz == 0U && caps_dwords > GHCI_CAP_WORD_GCLK_HZ)
		out_caps->gclk_hz = caps[GHCI_CAP_WORD_GCLK_HZ];
	if (out_caps->timestamp_hz == 0ULL && caps_dwords > GHCI_CAP_WORD_TIMESTAMP_HZ)
		out_caps->timestamp_hz = (uint64_t)caps[GHCI_CAP_WORD_TIMESTAMP_HZ];

	l2_kib = caps[GHCI_CAP_WORD_MEM_CACHE_CFG] & 0xFFFFU;
	if (l2_kib != 0 && (info.ghci_version & 0xFFFFU) >= VERSION_MINOR_1_1)
		out_caps->invalidate_l2 = 1;

	/* Prefer D32F if advertised, then D24S8 / X8D24, else disable depth. */
	if (caps_dwords > GHCI_CAP_WORD_FMT_BASE + GHCI_FMT_D32_SFLOAT &&
	    (caps[GHCI_CAP_WORD_FMT_BASE + GHCI_FMT_D32_SFLOAT] & GHCI_FMT_CAP_DS_BIT) != 0) {
		out_caps->depth_format = GHCI_FMT_D32_SFLOAT;
	} else if (caps_dwords > GHCI_CAP_WORD_FMT_BASE + GHCI_FMT_D24_UNORM_S8_UINT &&
		   (caps[GHCI_CAP_WORD_FMT_BASE + GHCI_FMT_D24_UNORM_S8_UINT] & GHCI_FMT_CAP_DS_BIT) != 0) {
		out_caps->depth_format = GHCI_FMT_D24_UNORM_S8_UINT;
	} else if (caps_dwords > GHCI_CAP_WORD_FMT_BASE + GHCI_FMT_X8D24_UNORM_P32 &&
		   (caps[GHCI_CAP_WORD_FMT_BASE + GHCI_FMT_X8D24_UNORM_P32] & GHCI_FMT_CAP_DS_BIT) != 0) {
		out_caps->depth_format = GHCI_FMT_X8D24_UNORM_P32;
	} else {
		out_caps->depth_format = 0U;
	}
}

/* Creates the GHCI VM used to submit 3D rendering jobs. */
static void
ghci_vm_setup(void)
{
	struct drm_ghci_vm_create create;

	memset(&create, 0, sizeof(create));
	must_drm_ioctl("DRM_IOCTL_GHCI_VM_CREATE", DRM_IOCTL_GHCI_VM_CREATE, &create);
	ghci_vm_id = create.vm_id;
	ghci_vm_active = 1;
}

/* Destroys the active GHCI VM during cleanup. */
static void
ghci_vm_teardown(void)
{
	struct drm_ghci_vm_destroy destroy;

	if (!ghci_vm_active || drm_fd < 0)
		return;

	memset(&destroy, 0, sizeof(destroy));
	destroy.vm_id = ghci_vm_id;
	(void)drm_ioctl_retry(DRM_IOCTL_GHCI_VM_DESTROY, &destroy);
	ghci_vm_active = 0;
	ghci_vm_id = 0;
}

/* Allocates and CPU-maps a GHCI buffer object. */
static void
ghci_buffer_create(
	struct ghci_buffer *buf,
	uint64_t bytes,
	uint32_t flags)
{
	struct drm_ghci_bo_create create;
	struct drm_ghci_bo_mmap_offset map;
	void *mapped;

	memset(buf, 0, sizeof(*buf));

	/* Create the contiguous flat-mode GHCI BO. */
	memset(&create, 0, sizeof(create));
	create.size = bytes;
	create.flags = flags;
	must_drm_ioctl("DRM_IOCTL_GHCI_BO_CREATE", DRM_IOCTL_GHCI_BO_CREATE, &create);

	buf->handle = create.handle;
	buf->size = bytes;
	buf->gpu_addr = create.gpu_addr;

	/* Request its mmap offset and map it for CPU access. */
	memset(&map, 0, sizeof(map));
	map.handle = buf->handle;
	must_drm_ioctl("DRM_IOCTL_GHCI_BO_MMAP_OFFSET", DRM_IOCTL_GHCI_BO_MMAP_OFFSET, &map);

	mapped = mmap(NULL, (size_t)bytes, PROT_READ | PROT_WRITE, MAP_SHARED, drm_fd, (off_t)map.offset);
	if (mapped == MAP_FAILED)
		fail_errno(errno, "mmap of GHCI BO (%llu bytes) failed", (unsigned long long)bytes);

	buf->pixels = (uint8_t *)mapped;
}

/* Unmaps and closes a non-scanout GHCI buffer object. */
static void
ghci_buffer_destroy(
	struct ghci_buffer *buf)
{
	struct drm_gem_close gem_close;

	if (buf->pixels != NULL && buf->size > 0) {
		munmap(buf->pixels, (size_t)buf->size);
		buf->pixels = NULL;
	}

	if (buf->handle != 0 && drm_fd >= 0) {
		memset(&gem_close, 0, sizeof(gem_close));
		gem_close.handle = buf->handle;
		(void)drm_ioctl_retry(DRM_IOCTL_GEM_CLOSE, &gem_close);
		buf->handle = 0;
	}
}

/* Allocates a SCANOUT GHCI BO, maps it, and registers an XRGB8888 KMS FB. */
static void
ghci_scanout_create(
	struct scanout_buffer *buf,
	uint32_t width,
	uint32_t height)
{
	struct ghci_buffer bo;
	struct drm_mode_fb_cmd2 fb;
	uint32_t pitch;
	uint64_t bytes;

	memset(buf, 0, sizeof(*buf));

	/* Align row pitch to 64 bytes (2560 bytes for 640x480). */
	pitch = (width * 4U + 63U) & ~63U;
	bytes = (uint64_t)pitch * (uint64_t)height;

	/* Create a scanout-capable GHCI BO and map it for CPU verification/save. */
	ghci_buffer_create(&bo, bytes, DRM_GHCI_BO_SCANOUT);
	buf->handle = bo.handle;
	buf->width = width;
	buf->height = height;
	buf->pitch = pitch;
	buf->size = bytes;
	buf->gpu_addr = bo.gpu_addr;
	buf->pixels = bo.pixels;
	buf->is_dumb = 0;

	/* Register the scanout BO as an XRGB8888 KMS framebuffer via AddFB2. */
	memset(&fb, 0, sizeof(fb));
	fb.width = width;
	fb.height = height;
	fb.pixel_format = DRM_FORMAT_XRGB8888;
	fb.handles[0] = buf->handle;
	fb.pitches[0] = buf->pitch;
	fb.offsets[0] = 0U;
	must_drm_ioctl("DRM_IOCTL_MODE_ADDFB2", DRM_IOCTL_MODE_ADDFB2, &fb);

	buf->fb_id = fb.fb_id;
}

/* Fills a scanout buffer with one solid XRGB8888 pixel value. */
static void
fill_buffer_solid(
	struct scanout_buffer *buf,
	uint32_t xrgb)
{
	uint32_t *row;
	uint32_t y;
	uint32_t x;

	/* Fill each scanline using the buffer's scanout pitch. */
	for (y = 0; y < buf->height; y++) {
		row = (uint32_t *)(void *)(buf->pixels + (size_t)y * buf->pitch);
		for (x = 0; x < buf->width; x++)
			row[x] = xrgb;
	}
}

/* Verifies that the active GHCI VM has not taken a GPU fault. */
static void
check_ghci_vm_usable(void)
{
	struct drm_ghci_vm_get_state state;

	memset(&state, 0, sizeof(state));
	state.vm_id = ghci_vm_id;
	must_drm_ioctl("DRM_IOCTL_GHCI_VM_GET_STATE", DRM_IOCTL_GHCI_VM_GET_STATE, &state);
	if (state.state != DRM_GHCI_VM_USABLE)
		fail_errno(EIO, "GHCI VM entered faulted state %u", state.state);
}

/* Submits one inline command buffer to the GPU without waiting for completion. */
static void
submit_ghci(
	const uint32_t *dwords,
	uint32_t count,
	const struct drm_ghci_submit_bo *bos,
	uint32_t bo_count)
{
	struct drm_ghci_submit_chunk chunk;
	struct drm_ghci_submit submit;

	/* Prepare the single inline command chunk and submit structure. */
	memset(&chunk, 0, sizeof(chunk));
	chunk.addr = (uint64_t)(uintptr_t)dwords;
	chunk.dwords = count;

	memset(&submit, 0, sizeof(submit));
	submit.vm_id = ghci_vm_id;
	submit.chunks.stride = sizeof(chunk);
	submit.chunks.count = 1U;
	submit.chunks.array = (uint64_t)(uintptr_t)&chunk;
	submit.bos.stride = sizeof(*bos);
	submit.bos.count = bo_count;
	submit.bos.array = (uint64_t)(uintptr_t)bos;

	must_drm_ioctl("DRM_IOCTL_GHCI_SUBMIT", DRM_IOCTL_GHCI_SUBMIT, &submit);
}

/* Waits up to WAIT_SECONDS for every BO in bos to become idle on the GPU. */
static void
wait_ghci_bos(
	const struct drm_ghci_submit_bo *bos,
	uint32_t bo_count)
{
	struct drm_ghci_bo_wait wait;
	int64_t deadline;
	uint32_t i;
	int ret;

	deadline = monotonic_ns() + (int64_t)WAIT_SECONDS * 1000000000LL;

	/* Wait for every referenced buffer object before the shared deadline. */
	for (i = 0U; i < bo_count; i++) {
		memset(&wait, 0, sizeof(wait));
		wait.handle = bos[i].handle;
		wait.timeout_ns = deadline;
		ret = drm_ioctl_retry(DRM_IOCTL_GHCI_BO_WAIT, &wait);
		if (ret != 0) {
			if (errno == ETIMEDOUT)
				fail_errno(ETIMEDOUT, "GPU did not finish in %d s", WAIT_SECONDS);
			fail_errno(errno, "DRM_IOCTL_GHCI_BO_WAIT failed");
		}
	}
}

/* Submits one inline command buffer to the GPU, waits up to 10 s, and returns ms. */
static double
submit_and_wait_ghci(
	const uint32_t *dwords,
	uint32_t count,
	const struct drm_ghci_submit_bo *bos,
	uint32_t bo_count)
{
	int64_t t0;
	int64_t t1;

	/* Time the full GPU submit-to-completion interval. */
	t0 = monotonic_ns();
	submit_ghci(dwords, count, bos, bo_count);
	wait_ghci_bos(bos, bo_count);
	t1 = monotonic_ns();
	check_ghci_vm_usable();

	/* Return the observed GPU execution time in milliseconds. */
	return (double)(t1 - t0) / 1000000.0;
}

/* Renders only the background into color0 and copies it into bg_buf on the GPU. */
static void
capture_background_buffer(
	enum scene_kind kind,
	const struct gpu_scene_layout *layout,
	const struct scanout_buffer *color0,
	const struct ghci_buffer *res_buf,
	const struct ghci_buffer *depth_buf,
	const struct ghci_buffer *bg_buf)
{
	uint32_t base_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t cap_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	struct drm_ghci_submit_bo bos[4];
	uint32_t base_dwords;
	uint32_t cap_dwords;
	uint32_t bo_count;
	uint64_t copy_bytes_u64;
	float start_ax;
	float start_ay;

	/* Verify the copy byte length fits in a 32-bit CMD_COPY_BUFFER size field. */
	copy_bytes_u64 = (uint64_t)color0->pitch * (uint64_t)color0->height;
	if (copy_bytes_u64 == 0ULL || copy_bytes_u64 > 0xFFFFFFFFULL)
		fail_errno(EINVAL, "invalid background copy size %llu", (unsigned long long)copy_bytes_u64);

	/* Build a target-0 frame stream and edit it into background-render plus copy. */
	scene_initial_angles(kind, &start_ax, &start_ay);
	base_dwords = build_scene_frame_cmds(kind,
					     base_cmds,
					     GPU_SCENE_MAX_CMD_DWORDS,
					     layout,
					     0U,
					     start_ax,
					     start_ay);
	if (base_dwords == 0U)
		fail_errno(ENOMEM, "command buffer overflow building background base frame");

	cap_dwords = gpu_scene_build_bg_capture_cmds(cap_cmds,
						     GPU_SCENE_MAX_CMD_DWORDS,
						     base_cmds,
						     base_dwords,
						     color0->gpu_addr,
						     bg_buf->gpu_addr,
						     (uint32_t)copy_bytes_u64);
	if (cap_dwords == 0U)
		fail_errno(ENOMEM, "command buffer overflow building background capture stream");

	/* List color0, resource, background, and optional depth BOs for submission. */
	memset(bos, 0, sizeof(bos));
	bos[0].handle = color0->handle;
	bos[0].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
	bos[1].handle = res_buf->handle;
	bos[1].flags = DRM_GHCI_SUBMIT_BO_READ;
	bos[2].handle = bg_buf->handle;
	bos[2].flags = DRM_GHCI_SUBMIT_BO_WRITE;
	bo_count = 3U;
	if (depth_buf->handle != 0U) {
		bos[3].handle = depth_buf->handle;
		bos[3].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
		bo_count = 4U;
	}

	/* Execute the one-time background capture and wait until GPU is idle. */
	(void)submit_and_wait_ghci(cap_cmds, cap_dwords, bos, bo_count);
}

/* Copies the full captured background into one scanout buffer on the GPU. */
static void
prime_scanout_from_bg(
	const struct scanout_buffer *dst_buf,
	const struct ghci_buffer *bg_buf,
	uint64_t copy_bytes)
{
	uint32_t cmds[32];
	struct drm_ghci_submit_bo bos[2];
	uint32_t count;

	/* Verify the copy byte length fits in a 32-bit command field. */
	if (copy_bytes == 0ULL || copy_bytes > 0xFFFFFFFFULL)
		fail_errno(EINVAL, "invalid background prime size %llu", (unsigned long long)copy_bytes);

	/* Build the standalone GPU copy + barrier command stream. */
	count = gpu_scene_build_copy_buffer_cmds(cmds,
						 32U,
						 bg_buf->gpu_addr,
						 dst_buf->gpu_addr,
						 (uint32_t)copy_bytes);
	if (count == 0U)
		fail_errno(ENOMEM, "failed building background prime commands");

	/* Submit the copy and wait for GPU completion. */
	memset(bos, 0, sizeof(bos));
	bos[0].handle = dst_buf->handle;
	bos[0].flags = DRM_GHCI_SUBMIT_BO_WRITE;
	bos[1].handle = bg_buf->handle;
	bos[1].flags = DRM_GHCI_SUBMIT_BO_READ;
	(void)submit_and_wait_ghci(cmds, count, bos, 2U);
}

/* Copies an entire scanout buffer into cached CPU memory in a single linear pass. */
static void
copy_scanout_to_cpu(
	uint32_t *dst_pixels,
	const struct scanout_buffer *src)
{
	uint32_t y;
	size_t row_bytes;

	row_bytes = (size_t)src->width * sizeof(uint32_t);

	/* Read each uncached scanline once into contiguous cached host memory. */
	for (y = 0U; y < src->height; y++) {
		memcpy(dst_pixels + (size_t)y * (size_t)src->width,
		       src->pixels + (size_t)y * (size_t)src->pitch,
		       row_bytes);
	}
}

/* Compares a scanout buffer against a cached reference image with one uncached read. */
static uint64_t
compare_scanout_to_cpu(
	const struct scanout_buffer *src,
	const uint32_t *ref_pixels,
	uint32_t *row_buf,
	struct profile_pixel_diff diffs[PROFILE_MAX_DIFFS],
	uint32_t *out_diff_count)
{
	const uint32_t *ref_row;
	uint64_t total_diffs;
	uint32_t recorded;
	uint32_t y;
	uint32_t x;
	size_t row_bytes;

	total_diffs = 0ULL;
	recorded = 0U;
	row_bytes = (size_t)src->width * sizeof(uint32_t);

	/* Copy each scanline once from uncached memory, then compare in CPU cache. */
	for (y = 0U; y < src->height; y++) {
		memcpy(row_buf, src->pixels + (size_t)y * (size_t)src->pitch, row_bytes);
		ref_row = ref_pixels + (size_t)y * (size_t)src->width;

		/* Scan every pixel in the cached row and record the first mismatches. */
		for (x = 0U; x < src->width; x++) {
			if (row_buf[x] != ref_row[x]) {
				if (recorded < PROFILE_MAX_DIFFS) {
					diffs[recorded].x = x;
					diffs[recorded].y = y;
					diffs[recorded].exp_px = ref_row[x];
					diffs[recorded].got_px = row_buf[x];
					recorded++;
				}
				total_diffs++;
			}
		}
	}

	*out_diff_count = recorded;

	/* Return the total count of differing pixels across the whole frame. */
	return total_diffs;
}

/* Compares two GPU framebuffers row by row via cached host staging lines. */
static uint64_t
compare_two_buffers_cached(
	const uint8_t *fast_pixels,
	uint32_t fast_pitch,
	const uint8_t *ref_pixels,
	uint32_t ref_pitch,
	uint32_t width,
	uint32_t height,
	uint32_t *fast_row,
	uint32_t *ref_row,
	struct profile_pixel_diff diffs[PROFILE_MAX_DIFFS],
	uint32_t *out_diff_count)
{
	uint64_t total_diffs;
	uint32_t recorded;
	uint32_t y;
	uint32_t x;
	size_t row_bytes;

	total_diffs = 0ULL;
	recorded = 0U;
	row_bytes = (size_t)width * sizeof(uint32_t);

	/* Read each uncached scanline once into cached host RAM before comparing. */
	for (y = 0U; y < height; y++) {
		memcpy(fast_row, fast_pixels + (size_t)y * (size_t)fast_pitch, row_bytes);
		memcpy(ref_row, ref_pixels + (size_t)y * (size_t)ref_pitch, row_bytes);

		/* Compare all pixels of the cached scanline and record initial mismatches. */
		for (x = 0U; x < width; x++) {
			if (fast_row[x] != ref_row[x]) {
				if (recorded < PROFILE_MAX_DIFFS) {
					diffs[recorded].x = x;
					diffs[recorded].y = y;
					diffs[recorded].exp_px = ref_row[x];
					diffs[recorded].got_px = fast_row[x];
					recorded++;
				}
				total_diffs++;
			}
		}
	}

	*out_diff_count = recorded;

	/* Return the total count of differing pixels across the whole frame. */
	return total_diffs;
}

/* Resolves the GPU clock frequency in Hz used to convert timestamp cycles to ms. */
static double
resolve_gpu_clock_hz(
	const struct run_options *opts,
	const struct ghci_caps_info *caps,
	const char **out_source)
{
	/* Explicit --gpu-mhz override takes priority over device queries and default. */
	if (opts->gpu_mhz > 0.0) {
		*out_source = "--gpu-mhz";
		return opts->gpu_mhz * 1000000.0;
	}

	/* Prefer the constant-rate timestamp clock reported by GHCI device query. */
	if (caps->timestamp_hz != 0ULL) {
		*out_source = "query timestamp_hz";
		return (double)caps->timestamp_hz;
	}

	/* Fall back to queried GPU core clock if timestamp_hz is zero. */
	if (caps->gclk_hz != 0U) {
		*out_source = "query gclk_hz";
		return (double)caps->gclk_hz;
	}

	/* Fall back to the named default GPU clock constant when queries report 0. */
	*out_source = "default GPU_SCENE_DEFAULT_CLOCK_MHZ";
	return GPU_SCENE_DEFAULT_CLOCK_HZ;
}

/* Profiles all frame variants with wall-clock timing, GPU timestamps, and picture checks. */
static void
run_gpu_profile(
	const struct run_options *opts)
{
	struct ghci_caps_info caps_info;
	struct scanout_buffer color_bufs[BUFFER_COUNT];
	struct ghci_buffer depth_buf;
	struct ghci_buffer res_buf;
	struct ghci_buffer bg_buf;
	struct gpu_scene_layout layout;
	struct gpu_scene_edit_params edit_params;
	struct gpu_scene_res_saved res_saved;
	struct gpu_scene_rect obj_rect;
	struct gpu_scene_vertex *mesh_verts;
	struct drm_mode_crtc crtc;
	struct drm_mode_crtc_page_flip flip;
	struct drm_ghci_submit_bo submit_bos[4];
	struct profile_pixel_diff diffs[PROFILE_MAX_DIFFS];
	uint32_t base_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t edit_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint64_t ts[GPU_SCENE_TIMESTAMP_COUNT];
	uint32_t *full_pixels;
	uint32_t *row_buf;
	const char *short_name;
	const char *var_name;
	const char *clock_source;
	uint32_t width;
	uint32_t height;
	uint32_t depth_pitch;
	uint32_t mesh_vcount;
	uint32_t front;
	uint32_t back;
	uint32_t base_dwords;
	uint32_t edit_dwords;
	uint32_t bo_count;
	uint32_t conn_id;
	uint32_t v;
	uint32_t t;
	uint32_t i;
	uint32_t diff_rec;
	uint64_t bg_bytes;
	uint64_t flip_seq;
	uint64_t diff_pixels;
	unsigned long frames_per_variant;
	unsigned long f;
	double clock_hz;
	double cycles_to_ms;
	double wall_ms;
	double wall_sum_ms;
	double wall_min_ms;
	double wall_avg_ms;
	double gpu_total_ms;
	double clears_ms;
	double bg_ms;
	double obj_ms;
	double flush_ms;
	float angle_x;
	float angle_y;
	int is_tex;
	int uses_bg_bo;
	int uses_obj_rect;
	int compare_picture;
	int fill_ret;
	int res_ret;
	int res_applied;
	int picture_failed;

	short_name = scene_short_name(opts->scene);
	is_tex = 0;
	if (opts->scene == SCENE_TEXCUBE || opts->scene == SCENE_TEXCUBE_SMOOTH)
		is_tex = 1;
	width = active_kms.mode.hdisplay;
	height = active_kms.mode.vdisplay;
	frames_per_variant = opts->max_frames > 0UL ? opts->max_frames : PROFILE_DEFAULT_FRAMES;
	full_pixels = NULL;
	row_buf = NULL;
	mesh_verts = NULL;
	mesh_vcount = 0U;
	res_applied = 0;
	picture_failed = 0;
	flip_seq = 0ULL;

	memset(color_bufs, 0, sizeof(color_bufs));
	memset(&depth_buf, 0, sizeof(depth_buf));
	memset(&res_buf, 0, sizeof(res_buf));
	memset(&bg_buf, 0, sizeof(bg_buf));
	memset(&layout, 0, sizeof(layout));
	memset(&obj_rect, 0, sizeof(obj_rect));

	/* Verify GHCI driver capabilities and create a VM. */
	snprintf(current_stage, sizeof(current_stage), "querying GHCI device");
	query_ghci_device(&caps_info);

	clock_hz = resolve_gpu_clock_hz(opts, &caps_info, &clock_source);
	cycles_to_ms = 1000.0 / clock_hz;

	/* Prepare cached CPU vertices for computing the fixed-angle object bounding rect. */
	snprintf(current_stage, sizeof(current_stage), "building %s bounds vertices", short_name);
	mesh_verts = alloc_scene_mesh_vertices(opts->scene, &mesh_vcount);

	snprintf(current_stage, sizeof(current_stage), "creating GHCI VM");
	ghci_vm_setup();

	/* Allocate two scanout BOs, optional depth BO, static resource BO, and background BO. */
	snprintf(current_stage, sizeof(current_stage), "creating GHCI scanout buffers");
	for (i = 0U; i < BUFFER_COUNT; i++)
		ghci_scanout_create(&color_bufs[i], width, height);

	depth_pitch = (width * 4U + 63U) & ~63U;
	if (caps_info.depth_format != 0U) {
		snprintf(current_stage, sizeof(current_stage), "creating GHCI depth buffer");
		ghci_buffer_create(&depth_buf, (uint64_t)depth_pitch * (uint64_t)height, 0U);
	}

	snprintf(current_stage, sizeof(current_stage), "creating GHCI resource buffer");
	ghci_buffer_create(&res_buf, GPU_SCENE_RES_SIZE, 0U);

	bg_bytes = (uint64_t)color_bufs[0].pitch * (uint64_t)height;
	snprintf(current_stage, sizeof(current_stage), "creating GHCI background buffer");
	ghci_buffer_create(&bg_buf, bg_bytes, 0U);

	/* Allocate cached host buffers for storing full's picture and comparing scanlines. */
	full_pixels = malloc((size_t)width * (size_t)height * sizeof(uint32_t));
	if (full_pixels == NULL) {
		free(mesh_verts);
		fail_errno(ENOMEM, "cannot allocate reference picture buffer");
	}

	row_buf = malloc((size_t)width * sizeof(uint32_t));
	if (row_buf == NULL) {
		free(full_pixels);
		free(mesh_verts);
		fail_errno(ENOMEM, "cannot allocate scanline comparison buffer");
	}

	/* Populate shaders, PSOs, render pass descriptors, and mesh buffers. */
	layout.color_va[0] = color_bufs[0].gpu_addr;
	layout.color_va[1] = color_bufs[1].gpu_addr;
	layout.depth_va = depth_buf.gpu_addr;
	layout.res_va = res_buf.gpu_addr;
	layout.width = width;
	layout.height = height;
	layout.color_pitch = color_bufs[0].pitch;
	layout.depth_pitch = depth_pitch;
	layout.color_format = GHCI_FMT_B8G8R8A8_UNORM;
	layout.depth_format = caps_info.depth_format;
	layout.invalidate_l2 = caps_info.invalidate_l2;
	layout.use_backface_cull = 1;

	snprintf(current_stage, sizeof(current_stage), "initializing GPU scene resources");
	fill_ret = gpu_scene_fill_resources(res_buf.pixels, (size_t)res_buf.size, &layout);
	if (fill_ret != 0)
		fail_errno(EINVAL, "failed to populate GPU scene resources");

	if (is_tex != 0) {
		fill_ret = gpu_scene_fill_tex_resources(res_buf.pixels, (size_t)res_buf.size, &layout);
		if (fill_ret != 0)
			fail_errno(EINVAL, "failed to populate textured cube resources");
	}

	/* Pre-render the background once into color buffer 0 and copy it into bg_buf. */
	snprintf(current_stage, sizeof(current_stage), "capturing %s background buffer", short_name);
	capture_background_buffer(opts->scene, &layout, &color_bufs[0], &res_buf, &depth_buf, &bg_buf);

	/* Clear scanout buffer 0 and perform the initial CRTC modeset. */
	snprintf(current_stage, sizeof(current_stage), "setting initial CRTC mode");
	fill_buffer_solid(&color_bufs[0], INITIAL_CLEAR_XRGB);

	conn_id = active_kms.connector_id;
	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = active_kms.crtc_id;
	crtc.fb_id = color_bufs[0].fb_id;
	crtc.x = 0;
	crtc.y = 0;
	crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&conn_id;
	crtc.count_connectors = 1;
	crtc.mode = active_kms.mode;
	crtc.mode_valid = 1;
	must_drm_ioctl("DRM_IOCTL_MODE_SETCRTC", DRM_IOCTL_MODE_SETCRTC, &crtc);
	active_kms.crtc_modified = 1;

	/* Report the clock frequency used to convert GPU timestamp cycles to ms. */
	printf("gpu-scene: clock %.2f MHz (%s)\n", clock_hz / 1000000.0, clock_source);
	fflush(stdout);

	/* Keep rotation fixed at each scene's starting angle and compute its bounding rect. */
	scene_initial_angles(opts->scene, &angle_x, &angle_y);
	gpu_scene_compute_object_rect(mesh_verts, mesh_vcount, width, height, angle_x, angle_y, &obj_rect);
	front = 0U;

	/* Run the baseline seven variants in unchanged order, then the fast-path variants. */
	for (v = 0U; v < (uint32_t)GPU_SCENE_VARIANT_COUNT && !stop_requested; v++) {
		/* Omit depth-disabled copy variants on non-convex torus. */
		if (opts->scene == SCENE_TORUS &&
		    (v == (uint32_t)GPU_SCENE_VARIANT_COPY_NO_DEPTH ||
		     v == (uint32_t)GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH)) {
			continue;
		}

		uses_bg_bo = 0;
		if (v == (uint32_t)GPU_SCENE_VARIANT_COPY_BACKGROUND ||
		    v == (uint32_t)GPU_SCENE_VARIANT_COPY_NO_DEPTH ||
		    v == (uint32_t)GPU_SCENE_VARIANT_COPY_OBJECT ||
		    v == (uint32_t)GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) {
			uses_bg_bo = 1;
		}

		uses_obj_rect = 0;
		if (v == (uint32_t)GPU_SCENE_VARIANT_COPY_OBJECT ||
		    v == (uint32_t)GPU_SCENE_VARIANT_COPY_OBJECT_NO_DEPTH) {
			uses_obj_rect = 1;
		}

		var_name = gpu_scene_variant_name((enum gpu_scene_variant)v);
		snprintf(current_stage, sizeof(current_stage), "profile %s %s setup", short_name, var_name);

		/* Prime both scanout buffers with clean background before bounded-rect timing. */
		if (uses_obj_rect != 0) {
			for (i = 0U; i < BUFFER_COUNT; i++)
				prime_scanout_from_bg(&color_bufs[i], &bg_buf, bg_bytes);
		}

		res_ret = gpu_scene_apply_variant_resources(res_buf.pixels,
							    (size_t)res_buf.size,
							    (enum gpu_scene_variant)v,
							    &res_saved);
		if (res_ret != 0)
			fail_errno(EINVAL, "failed applying resource overrides for %s", var_name);
		res_applied = 1;

		/* Pass 1: measure submit-to-completion wall time without timestamps. */
		wall_sum_ms = 0.0;
		wall_min_ms = 0.0;
		for (f = 0UL; f < frames_per_variant && !stop_requested; f++) {
			back = 1U - front;
			snprintf(current_stage,
				 sizeof(current_stage),
				 "profile %s %s wall %lu",
				 short_name,
				 var_name,
				 f);

			base_dwords = build_scene_frame_cmds(opts->scene,
							     base_cmds,
							     GPU_SCENE_MAX_CMD_DWORDS,
							     &layout,
							     back,
							     angle_x,
							     angle_y);
			if (base_dwords == 0U)
				fail_errno(ENOMEM, "command buffer overflow building base frame");

			memset(&edit_params, 0, sizeof(edit_params));
			edit_params.variant = (enum gpu_scene_variant)v;
			edit_params.bg_src_va = bg_buf.gpu_addr;
			edit_params.color_dst_va = color_bufs[back].gpu_addr;
			edit_params.copy_bytes = (uint32_t)bg_bytes;
			edit_params.color_pitch = color_bufs[back].pitch;
			edit_params.copy_rect = obj_rect;
			edit_params.render_rect = obj_rect;
			edit_params.write_timestamps = 0;

			edit_dwords = gpu_scene_edit_frame_cmds(edit_cmds,
								GPU_SCENE_MAX_CMD_DWORDS,
								base_cmds,
								base_dwords,
								&edit_params);
			if (edit_dwords == 0U)
				fail_errno(ENOMEM, "command buffer overflow editing %s frame", var_name);

			/* Build BO submission list (res_buf is read-only without timestamps). */
			memset(submit_bos, 0, sizeof(submit_bos));
			submit_bos[0].handle = color_bufs[back].handle;
			submit_bos[0].flags = DRM_GHCI_SUBMIT_BO_WRITE;
			submit_bos[1].handle = res_buf.handle;
			submit_bos[1].flags = DRM_GHCI_SUBMIT_BO_READ;
			bo_count = 2U;
			if (depth_buf.handle != 0U) {
				submit_bos[bo_count].handle = depth_buf.handle;
				submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
				bo_count++;
			}
			if (uses_bg_bo != 0) {
				submit_bos[bo_count].handle = bg_buf.handle;
				submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ;
				bo_count++;
			}

			/* Time GPU execution excluding page-flip wait. */
			wall_ms = submit_and_wait_ghci(edit_cmds, edit_dwords, submit_bos, bo_count);
			wall_sum_ms += wall_ms;
			if (f == 0UL || wall_ms < wall_min_ms)
				wall_min_ms = wall_ms;

			/* Flip the completed frame to the display. */
			memset(&flip, 0, sizeof(flip));
			flip.crtc_id = active_kms.crtc_id;
			flip.fb_id = color_bufs[back].fb_id;
			flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
			flip.user_data = ++flip_seq;
			must_drm_ioctl("DRM_IOCTL_MODE_PAGE_FLIP", DRM_IOCTL_MODE_PAGE_FLIP, &flip);
			wait_flip_event(flip.user_data);

			front = back;
		}

		/* Pass 2: draw three timestamped frames and keep the final frame's intervals. */
		memset(ts, 0, sizeof(ts));
		for (t = 0U; t < PROFILE_TS_FRAMES && !stop_requested; t++) {
			back = 1U - front;
			snprintf(current_stage,
				 sizeof(current_stage),
				 "profile %s %s ts %u",
				 short_name,
				 var_name,
				 t);

			base_dwords = build_scene_frame_cmds(opts->scene,
							     base_cmds,
							     GPU_SCENE_MAX_CMD_DWORDS,
							     &layout,
							     back,
							     angle_x,
							     angle_y);
			if (base_dwords == 0U)
				fail_errno(ENOMEM, "command buffer overflow building timestamp base frame");

			memset(&edit_params, 0, sizeof(edit_params));
			edit_params.variant = (enum gpu_scene_variant)v;
			edit_params.bg_src_va = bg_buf.gpu_addr;
			edit_params.color_dst_va = color_bufs[back].gpu_addr;
			edit_params.copy_bytes = (uint32_t)bg_bytes;
			edit_params.color_pitch = color_bufs[back].pitch;
			edit_params.copy_rect = obj_rect;
			edit_params.render_rect = obj_rect;
			edit_params.write_timestamps = 1;
			edit_params.ts_base_va = layout.res_va + GPU_SCENE_OFF_TIMESTAMPS;
			edit_params.ts_stride_bytes = GPU_SCENE_TIMESTAMP_STRIDE;

			edit_dwords = gpu_scene_edit_frame_cmds(edit_cmds,
								GPU_SCENE_MAX_CMD_DWORDS,
								base_cmds,
								base_dwords,
								&edit_params);
			if (edit_dwords == 0U)
				fail_errno(ENOMEM, "command buffer overflow editing timestamped %s frame", var_name);

			/* Clear all timestamp slots before submission so stale values cannot appear. */
			res_ret = gpu_scene_clear_timestamps(res_buf.pixels, (size_t)res_buf.size);
			if (res_ret != 0)
				fail_errno(EINVAL, "failed clearing timestamp slots");

			/* Mark res_buf writable because the GPU writes timestamps into it. */
			memset(submit_bos, 0, sizeof(submit_bos));
			submit_bos[0].handle = color_bufs[back].handle;
			submit_bos[0].flags = DRM_GHCI_SUBMIT_BO_WRITE;
			submit_bos[1].handle = res_buf.handle;
			submit_bos[1].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
			bo_count = 2U;
			if (depth_buf.handle != 0U) {
				submit_bos[bo_count].handle = depth_buf.handle;
				submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
				bo_count++;
			}
			if (uses_bg_bo != 0) {
				submit_bos[bo_count].handle = bg_buf.handle;
				submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ;
				bo_count++;
			}

			(void)submit_and_wait_ghci(edit_cmds, edit_dwords, submit_bos, bo_count);

			/* Load and verify monotonic non-zero timestamps written by the GPU. */
			res_ret = gpu_scene_read_timestamps(res_buf.pixels, (size_t)res_buf.size, ts);
			if (res_ret != 0)
				fail_errno(EINVAL, "failed reading GPU timestamps");

			for (i = 0U; i < GPU_SCENE_TIMESTAMP_COUNT; i++) {
				if (ts[i] == 0ULL)
					fail_errno(EIO, "%s timestamp %u was not written by GPU", var_name, i);
				if (i > 0U && ts[i] < ts[i - 1U]) {
					fail_errno(EIO,
						   "%s timestamp %u went backwards (%llu < %llu)",
						   var_name,
						   i,
						   (unsigned long long)ts[i],
						   (unsigned long long)ts[i - 1U]);
				}
			}

			/* Flip the completed timestamped frame to the display. */
			memset(&flip, 0, sizeof(flip));
			flip.crtc_id = active_kms.crtc_id;
			flip.fb_id = color_bufs[back].fb_id;
			flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
			flip.user_data = ++flip_seq;
			must_drm_ioctl("DRM_IOCTL_MODE_PAGE_FLIP", DRM_IOCTL_MODE_PAGE_FLIP, &flip);
			wait_flip_event(flip.user_data);

			front = back;
		}

		/* Restore resource descriptors and PSOs while the GPU is idle. */
		res_ret = gpu_scene_restore_variant_resources(res_buf.pixels,
							      (size_t)res_buf.size,
							      &res_saved);
		if (res_ret != 0)
			fail_errno(EINVAL, "failed restoring resources after %s", var_name);
		res_applied = 0;

		if (stop_requested)
			break;

		/* Compute averages and interval breakdown from the final timestamped frame. */
		wall_avg_ms = wall_sum_ms / (double)frames_per_variant;
		gpu_total_ms = (double)(ts[GPU_SCENE_TS_FLUSH] - ts[GPU_SCENE_TS_START]) * cycles_to_ms;
		clears_ms = (double)(ts[GPU_SCENE_TS_CLEARS] - ts[GPU_SCENE_TS_START]) * cycles_to_ms;
		bg_ms = (double)(ts[GPU_SCENE_TS_BACKGROUND] - ts[GPU_SCENE_TS_CLEARS]) * cycles_to_ms;
		obj_ms = (double)(ts[GPU_SCENE_TS_OBJECT] - ts[GPU_SCENE_TS_BACKGROUND]) * cycles_to_ms;
		flush_ms = (double)(ts[GPU_SCENE_TS_FLUSH] - ts[GPU_SCENE_TS_OBJECT]) * cycles_to_ms;

		printf("gpu-scene: PROFILE %s %s frames %lu wall-avg %.2f ms wall-min %.2f ms gpu-total %.2f ms clears %.2f background %.2f object %.2f flush %.2f\n",
		       short_name,
		       var_name,
		       frames_per_variant,
		       wall_avg_ms,
		       wall_min_ms,
		       gpu_total_ms,
		       clears_ms,
		       bg_ms,
		       obj_ms,
		       flush_ms);
		fflush(stdout);

		compare_picture = 0;
		if (v == (uint32_t)GPU_SCENE_VARIANT_NO_COLOR_CLEAR || uses_bg_bo != 0)
			compare_picture = 1;

		/* Capture full's frame once in CPU memory; compare variants in a single read pass. */
		if (v == (uint32_t)GPU_SCENE_VARIANT_FULL) {
			snprintf(current_stage, sizeof(current_stage), "copying full %s picture", short_name);
			copy_scanout_to_cpu(full_pixels, &color_bufs[front]);
		} else if (compare_picture != 0) {
			snprintf(current_stage, sizeof(current_stage), "comparing %s %s picture", short_name, var_name);
			diff_rec = 0U;
			diff_pixels = compare_scanout_to_cpu(&color_bufs[front],
							     full_pixels,
							     row_buf,
							     diffs,
							     &diff_rec);
			printf("gpu-scene: PROFILE %s %s picture %s %llu\n",
			       short_name,
			       var_name,
			       diff_pixels == 0ULL ? "same" : "differs",
			       (unsigned long long)diff_pixels);
			if (diff_pixels != 0ULL) {
				picture_failed = 1;
				for (i = 0U; i < diff_rec; i++) {
					printf("gpu-scene: PROFILE %s %s diff %u (%u,%u) exp=0x%08x (%u,%u,%u) got=0x%08x (%u,%u,%u)\n",
					       short_name,
					       var_name,
					       i,
					       diffs[i].x,
					       diffs[i].y,
					       diffs[i].exp_px,
					       (diffs[i].exp_px >> 16) & 0xFFU,
					       (diffs[i].exp_px >> 8) & 0xFFU,
					       diffs[i].exp_px & 0xFFU,
					       diffs[i].got_px,
					       (diffs[i].got_px >> 16) & 0xFFU,
					       (diffs[i].got_px >> 8) & 0xFFU,
					       diffs[i].got_px & 0xFFU);
				}
			}
			fflush(stdout);
		}
	}

	/* Ensure resource descriptors are restored if interrupted early. */
	if (res_applied != 0)
		(void)gpu_scene_restore_variant_resources(res_buf.pixels, (size_t)res_buf.size, &res_saved);

	/* Save the final displayed frame as a PPM file if requested. */
	if (opts->save_path != NULL && !stop_requested) {
		snprintf(current_stage, sizeof(current_stage), "saving PPM %s", opts->save_path);
		save_ppm_file(opts->save_path, &color_bufs[front]);
	}

	/* Keep the final frame visible until interrupted when --hold is given. */
	if (opts->hold_last && !stop_requested) {
		snprintf(current_stage, sizeof(current_stage), "holding final frame");
		hold_until_stopped();
	}

	/* Restore the console CRTC and release all CPU and GPU buffers. */
	restore_crtc();
	free(row_buf);
	free(full_pixels);
	free(mesh_verts);
	for (i = 0U; i < BUFFER_COUNT; i++)
		scanout_buffer_destroy(&color_bufs[i]);
	ghci_buffer_destroy(&bg_buf);
	ghci_buffer_destroy(&depth_buf);
	ghci_buffer_destroy(&res_buf);
	ghci_vm_teardown();

	/* Exit with status 1 if interrupted early or any picture comparison differed. */
	if (stop_requested) {
		if (drm_fd >= 0) {
			close(drm_fd);
			drm_fd = -1;
		}
		exit(1);
	}
	if (picture_failed != 0) {
		if (drm_fd >= 0) {
			close(drm_fd);
			drm_fd = -1;
		}
		exit(1);
	}

	/* Report overall profiling success once all variants pass. */
	printf("gpu-scene: PASS profile %s\n", short_name);
	fflush(stdout);
}

/* Verifies every fast-path frame pixel-for-pixel against an isolated full-render frame. */
static void
run_gpu_check_fast(
	const struct run_options *opts)
{
	struct ghci_caps_info caps_info;
	struct scanout_buffer color_bufs[MAX_BUFFER_COUNT];
	struct ghci_buffer depth_buf;
	struct ghci_buffer res_buf;
	struct ghci_buffer bg_buf;
	struct ghci_buffer ref_color_buf;
	struct ghci_buffer ref_depth_buf;
	struct ghci_buffer ref_res_buf;
	struct gpu_scene_layout fast_layout;
	struct gpu_scene_layout ref_layout;
	struct gpu_scene_edit_params edit_params;
	struct gpu_scene_res_saved res_saved;
	struct gpu_scene_rect full_rect;
	struct gpu_scene_rect prev_rect[MAX_BUFFER_COUNT];
	struct gpu_scene_rect cur_rect;
	struct gpu_scene_rect copy_rect;
	struct gpu_scene_vertex *mesh_verts;
	struct drm_mode_crtc crtc;
	struct drm_mode_crtc_page_flip flip;
	struct drm_ghci_submit_bo submit_bos[4];
	struct profile_pixel_diff diffs[PROFILE_MAX_DIFFS];
	uint32_t base_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t edit_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t ref_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t *fast_row;
	uint32_t *ref_row;
	const char *short_name;
	enum gpu_scene_variant fast_variant;
	uint32_t width;
	uint32_t height;
	uint32_t depth_pitch;
	uint32_t mesh_vcount;
	uint32_t num_buffers;
	uint32_t init_buf;
	uint32_t front;
	uint32_t back;
	uint32_t base_dwords;
	uint32_t edit_dwords;
	uint32_t ref_dwords;
	uint32_t bo_count;
	uint32_t conn_id;
	uint32_t i;
	uint32_t diff_rec;
	uint64_t bg_bytes;
	uint64_t diff_pixels;
	unsigned long total_frames;
	unsigned long half_frames;
	unsigned long step_idx;
	unsigned long f;
	float angle_x;
	float angle_y;
	int is_tex;
	int use_depth;
	int use_object_region;
	int fill_ret;
	int res_ret;
	int any_failed;

	short_name = scene_short_name(opts->scene);
	num_buffers = opts->buffer_count;
	is_tex = 0;
	if (opts->scene == SCENE_TEXCUBE || opts->scene == SCENE_TEXCUBE_SMOOTH)
		is_tex = 1;
	use_object_region = 0;
	if (opts->region_mode == REGION_MODE_OBJECT)
		use_object_region = 1;
	width = active_kms.mode.hdisplay;
	height = active_kms.mode.vdisplay;
	total_frames = opts->max_frames > 0UL ? opts->max_frames : CHECK_FAST_DEFAULT_FRAMES;
	half_frames = total_frames / 2UL;
	mesh_verts = NULL;
	mesh_vcount = 0U;
	fast_row = NULL;
	ref_row = NULL;
	any_failed = 0;

	memset(color_bufs, 0, sizeof(color_bufs));
	memset(&depth_buf, 0, sizeof(depth_buf));
	memset(&res_buf, 0, sizeof(res_buf));
	memset(&bg_buf, 0, sizeof(bg_buf));
	memset(&ref_color_buf, 0, sizeof(ref_color_buf));
	memset(&ref_depth_buf, 0, sizeof(ref_depth_buf));
	memset(&ref_res_buf, 0, sizeof(ref_res_buf));
	memset(&fast_layout, 0, sizeof(fast_layout));
	memset(&ref_layout, 0, sizeof(ref_layout));

	/* Verify GHCI driver capabilities and resolve fast-path settings. */
	snprintf(current_stage, sizeof(current_stage), "querying GHCI device");
	query_ghci_device(&caps_info);

	use_depth = resolve_use_depth(opts, &caps_info);
	fast_variant = select_copy_variant(use_depth, use_object_region);

	if (use_object_region != 0) {
		snprintf(current_stage, sizeof(current_stage), "building %s bounds vertices", short_name);
		mesh_verts = alloc_scene_mesh_vertices(opts->scene, &mesh_vcount);
	}

	snprintf(current_stage, sizeof(current_stage), "creating GHCI VM");
	ghci_vm_setup();

	/* Allocate fast-path scanout, depth, resource, and background BOs. */
	snprintf(current_stage, sizeof(current_stage), "creating fast-path scanout buffers");
	for (i = 0U; i < num_buffers; i++)
		ghci_scanout_create(&color_bufs[i], width, height);

	depth_pitch = (width * 4U + 63U) & ~63U;
	if (caps_info.depth_format != 0U) {
		snprintf(current_stage, sizeof(current_stage), "creating fast-path depth buffer");
		ghci_buffer_create(&depth_buf, (uint64_t)depth_pitch * (uint64_t)height, 0U);
	}

	snprintf(current_stage, sizeof(current_stage), "creating fast-path resource buffer");
	ghci_buffer_create(&res_buf, GPU_SCENE_RES_SIZE, 0U);

	bg_bytes = (uint64_t)color_bufs[0].pitch * (uint64_t)height;
	snprintf(current_stage, sizeof(current_stage), "creating fast-path background buffer");
	ghci_buffer_create(&bg_buf, bg_bytes, 0U);

	/* Allocate isolated color, depth, and resource BOs for full-render reference frames. */
	snprintf(current_stage, sizeof(current_stage), "creating reference color buffer");
	ghci_buffer_create(&ref_color_buf, bg_bytes, 0U);

	if (caps_info.depth_format != 0U) {
		snprintf(current_stage, sizeof(current_stage), "creating reference depth buffer");
		ghci_buffer_create(&ref_depth_buf, (uint64_t)depth_pitch * (uint64_t)height, 0U);
	}

	snprintf(current_stage, sizeof(current_stage), "creating reference resource buffer");
	ghci_buffer_create(&ref_res_buf, GPU_SCENE_RES_SIZE, 0U);

	/* Allocate cached single-scanline buffers so each GPU buffer is read once per frame. */
	fast_row = malloc((size_t)width * sizeof(uint32_t));
	if (fast_row == NULL) {
		free(mesh_verts);
		fail_errno(ENOMEM, "cannot allocate fast scanline buffer");
	}

	ref_row = malloc((size_t)width * sizeof(uint32_t));
	if (ref_row == NULL) {
		free(fast_row);
		free(mesh_verts);
		fail_errno(ENOMEM, "cannot allocate reference scanline buffer");
	}

	/* Populate fast-path GPU resources, capture background, and apply fast-path overrides. */
	fast_layout.color_va[0] = color_bufs[0].gpu_addr;
	fast_layout.color_va[1] = color_bufs[1].gpu_addr;
	fast_layout.color_va[2] = num_buffers >= 3U ? color_bufs[2].gpu_addr : 0ULL;
	fast_layout.depth_va = depth_buf.gpu_addr;
	fast_layout.res_va = res_buf.gpu_addr;
	fast_layout.width = width;
	fast_layout.height = height;
	fast_layout.color_pitch = color_bufs[0].pitch;
	fast_layout.depth_pitch = depth_pitch;
	fast_layout.color_format = GHCI_FMT_B8G8R8A8_UNORM;
	fast_layout.depth_format = caps_info.depth_format;
	fast_layout.invalidate_l2 = caps_info.invalidate_l2;
	fast_layout.use_backface_cull = 1;

	snprintf(current_stage, sizeof(current_stage), "initializing fast-path GPU resources");
	fill_ret = gpu_scene_fill_resources(res_buf.pixels, (size_t)res_buf.size, &fast_layout);
	if (fill_ret != 0)
		fail_errno(EINVAL, "failed to populate fast-path GPU resources");
	if (is_tex != 0) {
		fill_ret = gpu_scene_fill_tex_resources(res_buf.pixels, (size_t)res_buf.size, &fast_layout);
		if (fill_ret != 0)
			fail_errno(EINVAL, "failed to populate fast-path textured resources");
	}

	snprintf(current_stage, sizeof(current_stage), "capturing %s background buffer", short_name);
	capture_background_buffer(opts->scene, &fast_layout, &color_bufs[0], &res_buf, &depth_buf, &bg_buf);

	res_ret = gpu_scene_apply_variant_resources(res_buf.pixels,
						    (size_t)res_buf.size,
						    fast_variant,
						    &res_saved);
	if (res_ret != 0)
		fail_errno(EINVAL, "failed applying fast-path resource overrides");

	/* Populate unedited full-render GPU resources targeting the isolated reference BO. */
	ref_layout = fast_layout;
	ref_layout.color_va[0] = ref_color_buf.gpu_addr;
	ref_layout.color_va[1] = ref_color_buf.gpu_addr;
	ref_layout.color_va[2] = 0ULL;
	ref_layout.depth_va = ref_depth_buf.gpu_addr;
	ref_layout.res_va = ref_res_buf.gpu_addr;

	snprintf(current_stage, sizeof(current_stage), "initializing reference GPU resources");
	fill_ret = gpu_scene_fill_resources(ref_res_buf.pixels, (size_t)ref_res_buf.size, &ref_layout);
	if (fill_ret != 0)
		fail_errno(EINVAL, "failed to populate reference GPU resources");
	if (is_tex != 0) {
		fill_ret = gpu_scene_fill_tex_resources(ref_res_buf.pixels, (size_t)ref_res_buf.size, &ref_layout);
		if (fill_ret != 0)
			fail_errno(EINVAL, "failed to populate reference textured resources");
	}

	/* Clear the initial scanout buffer and perform the initial CRTC modeset. */
	init_buf = num_buffers == 3U ? 2U : 0U;
	snprintf(current_stage, sizeof(current_stage), "setting initial CRTC mode");
	fill_buffer_solid(&color_bufs[init_buf], INITIAL_CLEAR_XRGB);

	conn_id = active_kms.connector_id;
	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = active_kms.crtc_id;
	crtc.fb_id = color_bufs[init_buf].fb_id;
	crtc.x = 0;
	crtc.y = 0;
	crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&conn_id;
	crtc.count_connectors = 1;
	crtc.mode = active_kms.mode;
	crtc.mode_valid = 1;
	must_drm_ioctl("DRM_IOCTL_MODE_SETCRTC", DRM_IOCTL_MODE_SETCRTC, &crtc);
	active_kms.crtc_modified = 1;

	/* Announce whether depth is active on the fast path. */
	printf("gpu-scene: %s depth %s\n", short_name, use_depth != 0 ? "on" : "off");
	fflush(stdout);

	/* Mark every scanout buffer as needing a full-screen background copy on first use. */
	full_rect.x = 0U;
	full_rect.y = 0U;
	full_rect.width = width;
	full_rect.height = height;
	for (i = 0U; i < num_buffers; i++)
		prev_rect[i] = full_rect;

	front = init_buf;
	step_idx = 0UL;

	/* Render and verify every frame: smooth steps first half, 37-frame jumps second half. */
	for (f = 0UL; f < total_frames && !stop_requested; f++) {
		if (f == 0UL) {
			step_idx = 0UL;
		} else if (f < half_frames) {
			step_idx += 1UL;
		} else {
			step_idx += CHECK_FAST_JUMP_STEP;
		}

		scene_frame_angles(opts->scene, step_idx, &angle_x, &angle_y);
		back = (front + 1U) % num_buffers;

		/* Build and submit the fast-path frame on the alternating back buffer. */
		snprintf(current_stage, sizeof(current_stage), "check-fast %s frame %lu fast", short_name, f);
		base_dwords = build_scene_frame_cmds(opts->scene,
						     base_cmds,
						     GPU_SCENE_MAX_CMD_DWORDS,
						     &fast_layout,
						     back,
						     angle_x,
						     angle_y);
		if (base_dwords == 0U)
			fail_errno(ENOMEM, "command buffer overflow building fast frame");

		if (use_object_region != 0) {
			gpu_scene_compute_object_rect(mesh_verts,
						      mesh_vcount,
						      width,
						      height,
						      angle_x,
						      angle_y,
						      &cur_rect);
			gpu_scene_rect_union(&copy_rect, &prev_rect[back], &cur_rect);
		} else {
			cur_rect = full_rect;
			copy_rect = full_rect;
		}

		memset(&edit_params, 0, sizeof(edit_params));
		edit_params.variant = fast_variant;
		edit_params.bg_src_va = bg_buf.gpu_addr;
		edit_params.color_dst_va = color_bufs[back].gpu_addr;
		edit_params.copy_bytes = (uint32_t)bg_bytes;
		edit_params.color_pitch = color_bufs[back].pitch;
		edit_params.copy_rect = copy_rect;
		edit_params.render_rect = cur_rect;
		edit_params.write_timestamps = 0;

		edit_dwords = gpu_scene_edit_frame_cmds(edit_cmds,
							GPU_SCENE_MAX_CMD_DWORDS,
							base_cmds,
							base_dwords,
							&edit_params);
		if (edit_dwords == 0U)
			fail_errno(ENOMEM, "command buffer overflow editing fast frame");

		memset(submit_bos, 0, sizeof(submit_bos));
		submit_bos[0].handle = color_bufs[back].handle;
		submit_bos[0].flags = DRM_GHCI_SUBMIT_BO_WRITE;
		submit_bos[1].handle = res_buf.handle;
		submit_bos[1].flags = DRM_GHCI_SUBMIT_BO_READ;
		bo_count = 2U;
		if (depth_buf.handle != 0U) {
			submit_bos[bo_count].handle = depth_buf.handle;
			submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
			bo_count++;
		}
		submit_bos[bo_count].handle = bg_buf.handle;
		submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ;
		bo_count++;

		(void)submit_and_wait_ghci(edit_cmds, edit_dwords, submit_bos, bo_count);

		if (use_object_region != 0)
			prev_rect[back] = cur_rect;

		/* Page-flip the completed fast-path frame just like normal display runs. */
		snprintf(current_stage, sizeof(current_stage), "check-fast %s frame %lu flip", short_name, f);
		memset(&flip, 0, sizeof(flip));
		flip.crtc_id = active_kms.crtc_id;
		flip.fb_id = color_bufs[back].fb_id;
		flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
		flip.user_data = (uint64_t)(f + 1UL);
		must_drm_ioctl("DRM_IOCTL_MODE_PAGE_FLIP", DRM_IOCTL_MODE_PAGE_FLIP, &flip);
		wait_flip_event(flip.user_data);

		front = back;

		/* Render the exact same angle via unedited full packets into ref_color_buf. */
		snprintf(current_stage, sizeof(current_stage), "check-fast %s frame %lu full", short_name, f);
		ref_dwords = build_scene_frame_cmds(opts->scene,
						    ref_cmds,
						    GPU_SCENE_MAX_CMD_DWORDS,
						    &ref_layout,
						    0U,
						    angle_x,
						    angle_y);
		if (ref_dwords == 0U)
			fail_errno(ENOMEM, "command buffer overflow building reference frame");

		memset(submit_bos, 0, sizeof(submit_bos));
		submit_bos[0].handle = ref_color_buf.handle;
		submit_bos[0].flags = DRM_GHCI_SUBMIT_BO_WRITE;
		submit_bos[1].handle = ref_res_buf.handle;
		submit_bos[1].flags = DRM_GHCI_SUBMIT_BO_READ;
		bo_count = 2U;
		if (ref_depth_buf.handle != 0U) {
			submit_bos[bo_count].handle = ref_depth_buf.handle;
			submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
			bo_count++;
		}

		(void)submit_and_wait_ghci(ref_cmds, ref_dwords, submit_bos, bo_count);

		/* Compare every pixel in a single row-by-row cached read pass per buffer. */
		snprintf(current_stage, sizeof(current_stage), "check-fast %s frame %lu compare", short_name, f);
		diff_rec = 0U;
		diff_pixels = compare_two_buffers_cached(color_bufs[front].pixels,
							 color_bufs[front].pitch,
							 ref_color_buf.pixels,
							 ref_layout.color_pitch,
							 width,
							 height,
							 fast_row,
							 ref_row,
							 diffs,
							 &diff_rec);

		printf("gpu-scene: CHECK %s frame %lu rect %u %u %u %u picture %s %llu\n",
		       short_name,
		       f,
		       copy_rect.x,
		       copy_rect.y,
		       copy_rect.width,
		       copy_rect.height,
		       diff_pixels == 0ULL ? "same" : "differs",
		       (unsigned long long)diff_pixels);

		if (diff_pixels != 0ULL) {
			any_failed = 1;
			for (i = 0U; i < diff_rec; i++) {
				printf("gpu-scene: CHECK %s frame %lu diff %u (%u,%u) exp=0x%08x (%u,%u,%u) got=0x%08x (%u,%u,%u)\n",
				       short_name,
				       f,
				       i,
				       diffs[i].x,
				       diffs[i].y,
				       diffs[i].exp_px,
				       (diffs[i].exp_px >> 16) & 0xFFU,
				       (diffs[i].exp_px >> 8) & 0xFFU,
				       diffs[i].exp_px & 0xFFU,
				       diffs[i].got_px,
				       (diffs[i].got_px >> 16) & 0xFFU,
				       (diffs[i].got_px >> 8) & 0xFFU,
				       diffs[i].got_px & 0xFFU);
			}
		}
		fflush(stdout);
	}

	/* Save the final displayed frame as a PPM file if requested. */
	if (opts->save_path != NULL && !stop_requested) {
		snprintf(current_stage, sizeof(current_stage), "saving PPM %s", opts->save_path);
		save_ppm_file(opts->save_path, &color_bufs[front]);
	}

	/* Keep the final frame visible until interrupted when --hold is given. */
	if (opts->hold_last && !stop_requested) {
		snprintf(current_stage, sizeof(current_stage), "holding final frame");
		hold_until_stopped();
	}

	/* Restore the console CRTC and release all CPU and GPU buffers. */
	restore_crtc();
	free(ref_row);
	free(fast_row);
	free(mesh_verts);
	for (i = 0U; i < num_buffers; i++)
		scanout_buffer_destroy(&color_bufs[i]);
	ghci_buffer_destroy(&ref_color_buf);
	ghci_buffer_destroy(&ref_depth_buf);
	ghci_buffer_destroy(&ref_res_buf);
	ghci_buffer_destroy(&bg_buf);
	ghci_buffer_destroy(&depth_buf);
	ghci_buffer_destroy(&res_buf);
	ghci_vm_teardown();

	/* Exit with status 1 if interrupted early or any frame differed. */
	if (stop_requested || any_failed != 0) {
		if (drm_fd >= 0) {
			close(drm_fd);
			drm_fd = -1;
		}
		exit(1);
	}

	/* Report check-fast success once every frame matched full pixel-for-pixel. */
	printf("gpu-scene: PASS check-fast %s\n", short_name);
	fflush(stdout);
}

/* Generates a deterministic non-constant 32-bit pattern word for memory tests. */
static uint32_t
mem_bench_src_word(
	uint32_t word_index)
{
	uint32_t value;

	/* Mix the index so every 4-byte word in the source buffer is distinct. */
	value = 0x13579BDFU ^ (word_index * 0x9E3779B9U);
	value ^= value >> 15;
	value *= 0x2C1B3C6DU;
	value ^= value >> 12;

	/* Return the scrambled 32-bit word. */
	return value;
}

/* Pre-fills a destination region on the GPU so subsequent copy checks detect misses. */
static void
mem_bench_pre_poison(
	const struct ghci_buffer *dst_bo,
	uint64_t dst_off,
	uint32_t bytes,
	uint32_t pattern)
{
	uint32_t cmds[32];
	struct drm_ghci_submit_bo bo;
	uint32_t count;

	/* Build the standalone GPU fill + flush command stream. */
	count = gpu_scene_build_fill_buffer_cmds(cmds,
						 32U,
						 dst_bo->gpu_addr + dst_off,
						 bytes,
						 pattern);
	if (count == 0U)
		fail_errno(EINVAL, "failed building memory benchmark pre-poison fill");

	/* Submit the poison fill and wait for GPU completion. */
	memset(&bo, 0, sizeof(bo));
	bo.handle = dst_bo->handle;
	bo.flags = DRM_GHCI_SUBMIT_BO_WRITE;
	(void)submit_and_wait_ghci(cmds, count, &bo, 1U);
}

/* Verifies via cached chunk reads that every 32-bit word matches expected_word. */
static int
mem_bench_verify_fill(
	const uint8_t *dst_pixels,
	uint32_t bytes,
	uint32_t expected_word,
	uint32_t *chunk_buf,
	uint32_t *out_bad_off,
	uint32_t *out_got_word)
{
	uint32_t off;
	uint32_t chunk;
	uint32_t words;
	uint32_t i;

	/* Copy sequential 4 KiB slices into cached host memory before checking words. */
	off = 0U;
	while (off < bytes) {
		chunk = bytes - off;
		if (chunk > MEM_BENCH_CHUNK_BYTES)
			chunk = MEM_BENCH_CHUNK_BYTES;

		memcpy(chunk_buf, dst_pixels + off, chunk);
		words = chunk / 4U;

		/* Inspect every word in the cached chunk for mismatch against expected_word. */
		for (i = 0U; i < words; i++) {
			if (chunk_buf[i] != expected_word) {
				*out_bad_off = off + i * 4U;
				*out_got_word = chunk_buf[i];
				return -1;
			}
		}

		off += chunk;
	}

	/* Succeeded: every word in the filled range matched expected_word. */
	return 0;
}

/* Verifies via cached chunk reads that every 32-bit word matches src_cached. */
static int
mem_bench_verify_copy(
	const uint8_t *dst_pixels,
	const uint32_t *src_cached,
	uint32_t bytes,
	uint32_t *chunk_buf,
	uint32_t *out_bad_off,
	uint32_t *out_exp_word,
	uint32_t *out_got_word)
{
	uint32_t off;
	uint32_t chunk;
	uint32_t words;
	uint32_t base_word;
	uint32_t i;

	/* Copy sequential 4 KiB slices into cached host memory before comparing words. */
	off = 0U;
	while (off < bytes) {
		chunk = bytes - off;
		if (chunk > MEM_BENCH_CHUNK_BYTES)
			chunk = MEM_BENCH_CHUNK_BYTES;

		memcpy(chunk_buf, dst_pixels + off, chunk);
		words = chunk / 4U;
		base_word = off / 4U;

		/* Compare every word in the cached chunk against the reference source array. */
		for (i = 0U; i < words; i++) {
			if (chunk_buf[i] != src_cached[base_word + i]) {
				*out_bad_off = off + i * 4U;
				*out_exp_word = src_cached[base_word + i];
				*out_got_word = chunk_buf[i];
				return -1;
			}
		}

		off += chunk;
	}

	/* Succeeded: every copied word matched src_cached identically. */
	return 0;
}

/* Times one --profile-mem case over 5 runs, prints its MEM line, and optionally verifies data. */
static int
mem_bench_run_case(
	const char *disp_str,
	enum gpu_scene_mem_op op,
	uint32_t bytes,
	uint32_t rect_rows,
	uint64_t dst_off,
	const struct ghci_buffer *src_bo,
	const struct ghci_buffer *dst_bo,
	const struct ghci_buffer *ts_bo,
	const uint32_t *src_cached,
	uint32_t *chunk_buf,
	int invalidate_l2,
	int do_verify,
	uint32_t case_seq)
{
	struct gpu_scene_mem_params params;
	struct drm_ghci_submit_bo submit_bos[3];
	uint32_t cmds[MEM_BENCH_CMD_DWORDS];
	volatile uint32_t *ts0_slot;
	volatile uint32_t *ts1_slot;
	const char *op_name;
	uint64_t src_dst_delta;
	uint64_t ts0;
	uint64_t ts1;
	uint64_t delta_cyc;
	uint64_t min_cyc;
	uint64_t max_cyc;
	uint32_t cmd_count;
	uint32_t bo_count;
	uint32_t iter;
	uint32_t fill_word;
	uint32_t poison_word;
	uint32_t bad_off;
	uint32_t exp_word;
	uint32_t got_word;
	double per64;
	int verify_ret;

	op_name = gpu_scene_mem_op_name(op);
	src_dst_delta = 0ULL;
	if (op == GPU_SCENE_MEM_OP_COPY || op == GPU_SCENE_MEM_OP_RECT)
		src_dst_delta = (dst_bo->gpu_addr + dst_off) - src_bo->gpu_addr;

	/* Poison the destination region before timed copy/rect runs when verifying. */
	if (do_verify != 0 && (op == GPU_SCENE_MEM_OP_COPY || op == GPU_SCENE_MEM_OP_RECT)) {
		snprintf(current_stage, sizeof(current_stage), "profile-mem %s %s %u poison", disp_str, op_name, bytes);
		poison_word = 0xD00D0000U ^ (case_seq * 0x0101U);
		mem_bench_pre_poison(dst_bo, dst_off, bytes, poison_word);
	}

	ts0_slot = (volatile uint32_t *)(void *)(ts_bo->pixels + 0U);
	ts1_slot = (volatile uint32_t *)(void *)(ts_bo->pixels + MEM_BENCH_TS_STRIDE);
	min_cyc = 0ULL;
	max_cyc = 0ULL;
	fill_word = 0x5A000000U ^ (case_seq * 0x00010101U);

	/* Execute five timed GPU submissions and track min/max cycle counts. */
	for (iter = 0U; iter < MEM_BENCH_ITERS && !stop_requested; iter++) {
		/* Use a distinct fill word on the final iteration so verification confirms fresh writes. */
		if (iter + 1U == MEM_BENCH_ITERS)
			fill_word = (0x5A000000U ^ (case_seq * 0x00010101U)) ^ 0x00FF00FFU;
		else
			fill_word = 0x5A000000U ^ (case_seq * 0x00010101U);

		/* Zero both 64-byte-spaced timestamp slots before submission. */
		ts0_slot[0] = 0U;
		ts0_slot[1] = 0U;
		ts1_slot[0] = 0U;
		ts1_slot[1] = 0U;

		memset(&params, 0, sizeof(params));
		params.op = op;
		params.src_va = src_bo->gpu_addr;
		params.dst_va = dst_bo->gpu_addr + dst_off;
		params.size_bytes = bytes;
		params.fill_pattern = fill_word;
		params.rect_pitch = MEM_BENCH_RECT_PITCH;
		params.rect_width = MEM_BENCH_RECT_WIDTH;
		params.rect_height = rect_rows;
		params.ts0_va = ts_bo->gpu_addr + 0ULL;
		params.ts1_va = ts_bo->gpu_addr + (uint64_t)MEM_BENCH_TS_STRIDE;
		params.invalidate_l2 = invalidate_l2;

		snprintf(current_stage, sizeof(current_stage), "profile-mem %s %s %u iter %u", disp_str, op_name, bytes, iter);
		cmd_count = gpu_scene_build_mem_bench_cmds(cmds, MEM_BENCH_CMD_DWORDS, &params);
		if (cmd_count == 0U)
			fail_errno(EINVAL, "failed building memory benchmark commands for %s", op_name);

		/* Register timestamp and data BOs required for this submission. */
		memset(submit_bos, 0, sizeof(submit_bos));
		submit_bos[0].handle = ts_bo->handle;
		submit_bos[0].flags = DRM_GHCI_SUBMIT_BO_WRITE;
		bo_count = 1U;
		if (op == GPU_SCENE_MEM_OP_FILL || op == GPU_SCENE_MEM_OP_COPY || op == GPU_SCENE_MEM_OP_RECT) {
			submit_bos[bo_count].handle = dst_bo->handle;
			submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_WRITE;
			bo_count++;
		}
		if (op == GPU_SCENE_MEM_OP_COPY || op == GPU_SCENE_MEM_OP_RECT) {
			submit_bos[bo_count].handle = src_bo->handle;
			submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ;
			bo_count++;
		}

		(void)submit_and_wait_ghci(cmds, cmd_count, submit_bos, bo_count);

		/* Load both 64-bit timestamps and compute elapsed cycles. */
		ts0 = (uint64_t)ts0_slot[0] | ((uint64_t)ts0_slot[1] << 32);
		ts1 = (uint64_t)ts1_slot[0] | ((uint64_t)ts1_slot[1] << 32);
		if (ts0 == 0ULL || ts1 < ts0) {
			fail_errno(EIO,
				   "invalid GPU memory benchmark timestamps (%llu -> %llu)",
				   (unsigned long long)ts0,
				   (unsigned long long)ts1);
		}

		delta_cyc = ts1 - ts0;
		if (iter == 0U || delta_cyc < min_cyc)
			min_cyc = delta_cyc;
		if (iter == 0U || delta_cyc > max_cyc)
			max_cyc = delta_cyc;
	}

	/* Stop early without reporting incomplete stats if interrupted by a signal. */
	if (stop_requested)
		return -1;

	/* Format cycles per 64 bytes from the minimum cycle count. */
	per64 = 0.0;
	if (bytes > 0U)
		per64 = (double)min_cyc / ((double)bytes / 64.0);

	printf("gpu-scene: MEM display %s op %s bytes %u dst-offset %llu src-dst-delta 0x%llx min %llu max %llu cycles per64 %.1f\n",
	       disp_str,
	       op_name,
	       bytes,
	       (unsigned long long)dst_off,
	       (unsigned long long)src_dst_delta,
	       (unsigned long long)min_cyc,
	       (unsigned long long)max_cyc,
	       per64);
	fflush(stdout);

	/* Verify transferred bytes or fill words once on the CPU when requested. */
	if (do_verify != 0) {
		bad_off = 0U;
		exp_word = 0U;
		got_word = 0U;
		verify_ret = 0;

		if (op == GPU_SCENE_MEM_OP_FILL) {
			snprintf(current_stage, sizeof(current_stage), "profile-mem %s fill %u verify", disp_str, bytes);
			exp_word = fill_word;
			verify_ret = mem_bench_verify_fill(dst_bo->pixels + dst_off,
							   bytes,
							   exp_word,
							   chunk_buf,
							   &bad_off,
							   &got_word);
		} else if (op == GPU_SCENE_MEM_OP_COPY || op == GPU_SCENE_MEM_OP_RECT) {
			snprintf(current_stage, sizeof(current_stage), "profile-mem %s %s %u verify", disp_str, op_name, bytes);
			verify_ret = mem_bench_verify_copy(dst_bo->pixels + dst_off,
							   src_cached,
							   bytes,
							   chunk_buf,
							   &bad_off,
							   &exp_word,
							   &got_word);
		}

		if (verify_ret != 0) {
			printf("gpu-scene: MEM FAIL display %s op %s bytes %u dst-offset %llu offset 0x%x exp=0x%08x got=0x%08x\n",
			       disp_str,
			       op_name,
			       bytes,
			       (unsigned long long)dst_off,
			       bad_off,
			       exp_word,
			       got_word);
			fflush(stdout);
			return -1;
		}
	}

	/* Succeeded: all 5 iterations and optional CPU verification passed. */
	return 0;
}

/* Measures GPU memory-path fill, copy, and rect cycles with display on and off. */
static void
run_gpu_profile_mem(void)
{
	static const uint32_t bench_sizes[5] = {
		4096U,
		16384U,
		65536U,
		262144U,
		1228800U
	};
	static const uint64_t extra_dst_offsets[2] = {
		64ULL,
		4096ULL
	};
	static const uint64_t delta_shifts[3] = {
		0ULL,
		8192ULL,
		65536ULL
	};
	struct ghci_caps_info caps_info;
	struct scanout_buffer disp_buf;
	struct ghci_buffer bo_a;
	struct ghci_buffer bo_b;
	struct ghci_buffer ts_buf;
	struct ghci_buffer *src_bo;
	struct ghci_buffer *dst_bo;
	struct drm_mode_crtc crtc;
	uint32_t *src_cached;
	uint32_t *chunk_buf;
	const char *disp_str;
	uint64_t base_delta;
	uint64_t rem;
	uint64_t align_off;
	uint32_t width;
	uint32_t height;
	uint32_t conn_id;
	uint32_t word_count;
	uint32_t case_seq;
	uint32_t rows;
	uint32_t rect_bytes;
	uint32_t s;
	uint32_t i;
	int disp_pass;
	int case_ret;
	int any_failed;

	width = active_kms.mode.hdisplay;
	height = active_kms.mode.vdisplay;
	src_cached = NULL;
	chunk_buf = NULL;
	any_failed = 0;
	case_seq = 1U;

	memset(&disp_buf, 0, sizeof(disp_buf));
	memset(&bo_a, 0, sizeof(bo_a));
	memset(&bo_b, 0, sizeof(bo_b));
	memset(&ts_buf, 0, sizeof(ts_buf));

	/* Verify GHCI driver capabilities and create a VM. */
	snprintf(current_stage, sizeof(current_stage), "querying GHCI device");
	query_ghci_device(&caps_info);

	snprintf(current_stage, sizeof(current_stage), "creating GHCI VM");
	ghci_vm_setup();

	/* Allocate a scanout buffer for the display-on pass plus two 4 MiB data BOs and timestamp BO. */
	snprintf(current_stage, sizeof(current_stage), "creating display scanout buffer");
	ghci_scanout_create(&disp_buf, width, height);
	fill_buffer_solid(&disp_buf, INITIAL_CLEAR_XRGB);

	snprintf(current_stage, sizeof(current_stage), "creating memory benchmark buffers");
	ghci_buffer_create(&bo_a, MEM_BENCH_BO_BYTES, 0U);
	ghci_buffer_create(&bo_b, MEM_BENCH_BO_BYTES, 0U);
	ghci_buffer_create(&ts_buf, MEM_BENCH_TS_BYTES, 0U);

	/* Order src_bo below dst_bo so GPU address deltas are positive and non-overlapping. */
	if (bo_a.gpu_addr <= bo_b.gpu_addr) {
		src_bo = &bo_a;
		dst_bo = &bo_b;
	} else {
		src_bo = &bo_b;
		dst_bo = &bo_a;
	}

	/* Compute the dst_bo offset whose GPU address minus src_bo is a 2 MiB multiple. */
	base_delta = dst_bo->gpu_addr - src_bo->gpu_addr;
	rem = base_delta & (MEM_BENCH_DELTA_ALIGN - 1ULL);
	align_off = (MEM_BENCH_DELTA_ALIGN - rem) & (MEM_BENCH_DELTA_ALIGN - 1ULL);
	if ((align_off & 3ULL) != 0ULL ||
	    align_off + delta_shifts[2] + (uint64_t)MEM_BENCH_MAX_BYTES > (uint64_t)MEM_BENCH_BO_BYTES) {
		fail_errno(EINVAL, "cannot align memory benchmark buffer delta within 4 MiB BO");
	}

	/* Allocate cached host source and verification staging buffers. */
	src_cached = malloc(MEM_BENCH_MAX_BYTES);
	if (src_cached == NULL)
		fail_errno(ENOMEM, "cannot allocate cached source reference buffer");

	chunk_buf = malloc(MEM_BENCH_CHUNK_BYTES);
	if (chunk_buf == NULL) {
		free(src_cached);
		fail_errno(ENOMEM, "cannot allocate cached verify chunk buffer");
	}

	/* Populate the source pattern once in cached memory and copy it linearly to src_bo. */
	snprintf(current_stage, sizeof(current_stage), "initializing source pattern buffer");
	word_count = MEM_BENCH_MAX_BYTES / 4U;
	for (i = 0U; i < word_count; i++)
		src_cached[i] = mem_bench_src_word(i);
	memcpy(src_bo->pixels, src_cached, MEM_BENCH_MAX_BYTES);

	/* Run the entire measurement suite with display scanout enabled, then with CRTC disabled. */
	for (disp_pass = 0; disp_pass < 2 && !stop_requested; disp_pass++) {
		conn_id = active_kms.connector_id;
		memset(&crtc, 0, sizeof(crtc));
		crtc.crtc_id = active_kms.crtc_id;

		if (disp_pass == 0) {
			disp_str = "on";
			snprintf(current_stage, sizeof(current_stage), "enabling CRTC for display-on pass");
			crtc.fb_id = disp_buf.fb_id;
			crtc.x = 0U;
			crtc.y = 0U;
			crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&conn_id;
			crtc.count_connectors = 1U;
			crtc.mode = active_kms.mode;
			crtc.mode_valid = 1U;
			must_drm_ioctl("DRM_IOCTL_MODE_SETCRTC(on)", DRM_IOCTL_MODE_SETCRTC, &crtc);
		} else {
			disp_str = "off";
			snprintf(current_stage, sizeof(current_stage), "disabling CRTC for display-off pass");
			crtc.fb_id = 0U;
			crtc.set_connectors_ptr = 0ULL;
			crtc.count_connectors = 0U;
			crtc.mode_valid = 0U;
			must_drm_ioctl("DRM_IOCTL_MODE_SETCRTC(off)", DRM_IOCTL_MODE_SETCRTC, &crtc);
		}
		active_kms.crtc_modified = 1;

		/* Measure the barrier-only empty baseline first without subtracting it from later rows. */
		case_ret = mem_bench_run_case(disp_str,
					      GPU_SCENE_MEM_OP_EMPTY,
					      0U,
					      0U,
					      0ULL,
					      src_bo,
					      dst_bo,
					      &ts_buf,
					      src_cached,
					      chunk_buf,
					      caps_info.invalidate_l2,
					      0,
					      case_seq++);
		if (case_ret != 0)
			any_failed = 1;

		/* Measure fill across all five transfer sizes at dst-offset 0, verifying once per size. */
		for (s = 0U; s < 5U && !stop_requested; s++) {
			case_ret = mem_bench_run_case(disp_str,
						      GPU_SCENE_MEM_OP_FILL,
						      bench_sizes[s],
						      0U,
						      0ULL,
						      src_bo,
						      dst_bo,
						      &ts_buf,
						      src_cached,
						      chunk_buf,
						      caps_info.invalidate_l2,
						      disp_pass == 0 ? 1 : 0,
						      case_seq++);
			if (case_ret != 0)
				any_failed = 1;
		}

		/* Measure 1228800-byte fill at dst-offset 64 and 4096 bytes. */
		for (i = 0U; i < 2U && !stop_requested; i++) {
			case_ret = mem_bench_run_case(disp_str,
						      GPU_SCENE_MEM_OP_FILL,
						      MEM_BENCH_MAX_BYTES,
						      0U,
						      extra_dst_offsets[i],
						      src_bo,
						      dst_bo,
						      &ts_buf,
						      src_cached,
						      chunk_buf,
						      caps_info.invalidate_l2,
						      disp_pass == 0 ? 1 : 0,
						      case_seq++);
			if (case_ret != 0)
				any_failed = 1;
		}

		/* Measure copy across all five transfer sizes at dst-offset 0, verifying once per size. */
		for (s = 0U; s < 5U && !stop_requested; s++) {
			case_ret = mem_bench_run_case(disp_str,
						      GPU_SCENE_MEM_OP_COPY,
						      bench_sizes[s],
						      0U,
						      0ULL,
						      src_bo,
						      dst_bo,
						      &ts_buf,
						      src_cached,
						      chunk_buf,
						      caps_info.invalidate_l2,
						      disp_pass == 0 ? 1 : 0,
						      case_seq++);
			if (case_ret != 0)
				any_failed = 1;
		}

		/* Measure 1228800-byte copy at dst-offset 64 and 4096 bytes. */
		for (i = 0U; i < 2U && !stop_requested; i++) {
			case_ret = mem_bench_run_case(disp_str,
						      GPU_SCENE_MEM_OP_COPY,
						      MEM_BENCH_MAX_BYTES,
						      0U,
						      extra_dst_offsets[i],
						      src_bo,
						      dst_bo,
						      &ts_buf,
						      src_cached,
						      chunk_buf,
						      caps_info.invalidate_l2,
						      disp_pass == 0 ? 1 : 0,
						      case_seq++);
			if (case_ret != 0)
				any_failed = 1;
		}

		/* Measure 1228800-byte copy with src-dst GPU delta aligned to 2 MiB, +8192, and +65536. */
		for (i = 0U; i < 3U && !stop_requested; i++) {
			case_ret = mem_bench_run_case(disp_str,
						      GPU_SCENE_MEM_OP_COPY,
						      MEM_BENCH_MAX_BYTES,
						      0U,
						      align_off + delta_shifts[i],
						      src_bo,
						      dst_bo,
						      &ts_buf,
						      src_cached,
						      chunk_buf,
						      caps_info.invalidate_l2,
						      disp_pass == 0 ? 1 : 0,
						      case_seq++);
			if (case_ret != 0)
				any_failed = 1;
		}

		/* Measure rect (CMD_COPY_IMAGE, 640 px wide, pitch 2560) across the five target sizes. */
		for (s = 0U; s < 5U && !stop_requested; s++) {
			rows = (bench_sizes[s] + (MEM_BENCH_RECT_PITCH / 2U)) / MEM_BENCH_RECT_PITCH;
			if (rows == 0U)
				rows = 1U;
			rect_bytes = rows * MEM_BENCH_RECT_PITCH;

			case_ret = mem_bench_run_case(disp_str,
						      GPU_SCENE_MEM_OP_RECT,
						      rect_bytes,
						      rows,
						      0ULL,
						      src_bo,
						      dst_bo,
						      &ts_buf,
						      src_cached,
						      chunk_buf,
						      caps_info.invalidate_l2,
						      disp_pass == 0 ? 1 : 0,
						      case_seq++);
			if (case_ret != 0)
				any_failed = 1;
		}
	}

	/* Restore the console CRTC before freeing the scanout and benchmark buffers. */
	restore_crtc();
	free(chunk_buf);
	free(src_cached);
	scanout_buffer_destroy(&disp_buf);
	ghci_buffer_destroy(&ts_buf);
	ghci_buffer_destroy(&bo_b);
	ghci_buffer_destroy(&bo_a);
	ghci_vm_teardown();

	/* Exit with status 1 if interrupted or any CPU data verification failed. */
	if (stop_requested || any_failed != 0) {
		if (drm_fd >= 0) {
			close(drm_fd);
			drm_fd = -1;
		}
		exit(1);
	}

	/* Report overall memory profiling success. */
	printf("gpu-scene: PASS profile-mem\n");
	fflush(stdout);
}

/* Formats and prints one pace or pace-total timing breakdown line. */
static void
print_pace_line(
	const char *short_name,
	const char *tag,
	uint32_t num_buffers,
	const struct gpu_scene_pace *pace)
{
	double denom;
	double build_ms;
	double submit_ms;
	double gpu_wait_ms;
	double flip_ms;
	double event_wait_ms;

	/* Convert accumulated nanosecond phase totals into per-frame ms averages. */
	denom = pace->frames > 0UL ? (double)pace->frames * 1000000.0 : 1.0;
	build_ms = (double)pace->build_ns / denom;
	submit_ms = (double)pace->submit_ns / denom;
	gpu_wait_ms = (double)pace->gpu_wait_ns / denom;
	flip_ms = (double)pace->flip_ns / denom;
	event_wait_ms = (double)pace->event_wait_ns / denom;

	printf("gpu-scene: %s %s buffers %u frames %lu intervals 1:%lu 2:%lu 3+:%lu build %.2f submit %.2f gpu-wait %.2f flip %.2f event-wait %.2f ms\n",
	       short_name,
	       tag,
	       num_buffers,
	       pace->frames,
	       pace->intervals_1,
	       pace->intervals_2,
	       pace->intervals_3p,
	       build_ms,
	       submit_ms,
	       gpu_wait_ms,
	       flip_ms,
	       event_wait_ms);
	fflush(stdout);
}

/* Flushes deferred SHOWING and 5-second fps/pace reports outside flip scheduling. */
static void
triple_flush_reports(
	struct triple_scene_ctx *tctx)
{
	double dt;
	double fps;

	/* Announce display readiness after the first flip event arrives. */
	if (tctx->pending_show_print != 0) {
		printf("gpu-scene: SHOWING %s %ux%u\n", tctx->name, tctx->width, tctx->height);
		fflush(stdout);
		tctx->shown = 1;
		tctx->pending_show_print = 0;
	}

	/* Print periodic frame rate and pacing breakdown once per 5-second window. */
	if (tctx->pending_report_print != 0) {
		dt = (double)(tctx->pending_report_now_ns - tctx->report_ns) / 1000000000.0;
		fps = dt > 0.0 ? (double)tctx->report_frames / dt : 0.0;
		printf("gpu-scene: %s frame %lu, %.1f fps\n",
		       tctx->name,
		       tctx->frames_done,
		       fps);
		print_pace_line(tctx->short_name, "pace", tctx->num_buffers, &tctx->report_pace);
		tctx->report_ns = tctx->pending_report_now_ns;
		tctx->report_frames = 0UL;
		gpu_scene_pace_reset(&tctx->report_pace);
		tctx->pending_report_print = 0;
	}
}

/* Decides whether the triple-buffer display loop should stop before the next frame. */
static int
triple_should_stop(
	void *ctx,
	unsigned long submitted_frames)
{
	struct triple_scene_ctx *tctx;
	double elapsed_sec;

	tctx = (struct triple_scene_ctx *)ctx;

	/* Stop promptly after any termination signal. */
	if (stop_requested != 0)
		return 1;

	/* Stop once the requested frame count has been submitted. */
	if (tctx->opts->max_frames > 0UL && submitted_frames >= tctx->opts->max_frames)
		return 1;

	/* Stop once monotonic elapsed time reaches -t SECONDS after at least one frame. */
	if (tctx->opts->max_seconds > 0.0 && submitted_frames > 0UL) {
		elapsed_sec = (double)(monotonic_ns() - tctx->start_ns) / 1000000000.0;
		if (elapsed_sec >= tctx->opts->max_seconds)
			return 1;
	}

	/* Continue submitting frames. */
	return 0;
}

/* Builds and submits one 3D frame onto target_index in triple-buffered mode. */
static int
triple_submit_frame(
	void *ctx,
	unsigned long frame_index,
	uint32_t target_index,
	int wait_gpu)
{
	struct triple_scene_ctx *tctx;
	struct gpu_scene_edit_params edit_params;
	struct gpu_scene_rect cur_rect;
	struct gpu_scene_rect copy_rect;
	struct drm_ghci_submit_bo submit_bos[4];
	uint32_t cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t edit_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	const uint32_t *submit_cmds;
	uint32_t cmd_dwords;
	uint32_t submit_dwords;
	uint32_t bo_count;
	int64_t t_build0;
	int64_t t_build1;
	int64_t t_sub0;
	int64_t t_sub1;
	int64_t t_wait1;
	int64_t gpu_wait_ns;
	float angle_x;
	float angle_y;

	tctx = (struct triple_scene_ctx *)ctx;
	memset(&cur_rect, 0, sizeof(cur_rect));

	/* Record the active stage before building the per-frame command stream. */
	snprintf(current_stage, sizeof(current_stage), "%s frame %lu build", tctx->name, frame_index);

	/* Measure angle computation, dirty-rect projection, packet editing, and BO listing. */
	t_build0 = monotonic_ns();
	scene_frame_angles(tctx->opts->scene, frame_index, &angle_x, &angle_y);

	cmd_dwords = build_scene_frame_cmds(tctx->opts->scene,
					    cmds,
					    GPU_SCENE_MAX_CMD_DWORDS,
					    tctx->layout,
					    target_index,
					    angle_x,
					    angle_y);
	if (cmd_dwords == 0U)
		fail_errno(ENOMEM, "command buffer overflow building frame");

	/* Rewrite packets for the active copy variant, or keep draw packets verbatim. */
	if (tctx->use_bg_copy != 0) {
		memset(&edit_params, 0, sizeof(edit_params));
		edit_params.variant = tctx->copy_variant;
		edit_params.bg_src_va = tctx->bg_buf->gpu_addr;
		edit_params.color_dst_va = tctx->color_bufs[target_index].gpu_addr;
		edit_params.write_timestamps = 0;
		if (tctx->use_object_region != 0) {
			gpu_scene_compute_object_rect(tctx->mesh_verts,
						      tctx->mesh_vcount,
						      tctx->width,
						      tctx->height,
						      angle_x,
						      angle_y,
						      &cur_rect);
			gpu_scene_rect_union(&copy_rect, &tctx->prev_rect[target_index], &cur_rect);
			edit_params.color_pitch = tctx->color_bufs[target_index].pitch;
			edit_params.copy_rect = copy_rect;
			edit_params.render_rect = cur_rect;
		} else {
			edit_params.copy_bytes = (uint32_t)tctx->bg_bytes;
		}
		submit_dwords = gpu_scene_edit_frame_cmds(edit_cmds,
							  GPU_SCENE_MAX_CMD_DWORDS,
							  cmds,
							  cmd_dwords,
							  &edit_params);
		if (submit_dwords == 0U)
			fail_errno(ENOMEM, "command buffer overflow editing copy frame");
		submit_cmds = edit_cmds;
	} else {
		submit_cmds = cmds;
		submit_dwords = cmd_dwords;
	}

	/* List all BOs referenced by the command stream for flat-mode submission. */
	memset(submit_bos, 0, sizeof(submit_bos));
	submit_bos[0].handle = tctx->color_bufs[target_index].handle;
	submit_bos[0].flags = DRM_GHCI_SUBMIT_BO_WRITE;
	submit_bos[1].handle = tctx->res_buf->handle;
	submit_bos[1].flags = DRM_GHCI_SUBMIT_BO_READ;
	bo_count = 2U;
	if (tctx->depth_buf->handle != 0U) {
		submit_bos[bo_count].handle = tctx->depth_buf->handle;
		submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
		bo_count++;
	}
	if (tctx->use_bg_copy != 0) {
		submit_bos[bo_count].handle = tctx->bg_buf->handle;
		submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ;
		bo_count++;
	}
	t_build1 = monotonic_ns();

	/* Submit to the GPU without waiting except on frame 0 for foreground verification. */
	snprintf(current_stage, sizeof(current_stage), "%s frame %lu gpu", tctx->name, frame_index);
	t_sub0 = monotonic_ns();
	submit_ghci(submit_cmds, submit_dwords, submit_bos, bo_count);
	t_sub1 = monotonic_ns();

	gpu_wait_ns = 0;
	if (wait_gpu != 0) {
		wait_ghci_bos(submit_bos, bo_count);
		t_wait1 = monotonic_ns();
		gpu_wait_ns = t_wait1 - t_sub1;
		check_ghci_vm_usable();

		/* Confirm non-background pixels appeared on the first rendered frame. */
		tctx->first_nonbg = gpu_scene_count_3d_foreground(tctx->color_bufs[target_index].pixels,
								  tctx->color_bufs[target_index].width,
								  tctx->color_bufs[target_index].height,
								  tctx->color_bufs[target_index].pitch);
		if (tctx->first_nonbg == 0ULL)
			fail_errno(EIO, "first %s frame has no non-background pixels", tctx->name);
	}

	/* Record the region dirtied in this buffer for its next reuse three frames later. */
	if (tctx->use_object_region != 0)
		tctx->prev_rect[target_index] = cur_rect;

	/* Hold frame N's build/submit timings until its own flip event completes. */
	tctx->cur_build_ns = t_build1 - t_build0;
	tctx->cur_submit_ns = t_sub1 - t_sub0;
	tctx->cur_gpu_wait_ns = gpu_wait_ns;
	tctx->cur_angle_x = angle_x;
	tctx->cur_angle_y = angle_y;

	/* Succeeded: frame N was submitted to target_index. */
	return 0;
}

/* Waits for the pending flip event, checks GPU VM health, and records pacing stats. */
static int
triple_wait_flip(
	void *ctx,
	unsigned long frame_index,
	uint32_t target_index)
{
	struct triple_scene_ctx *tctx;
	uint32_t seq;
	int64_t t_ev0;
	int64_t t_ev1;
	int64_t now_ns;

	tctx = (struct triple_scene_ctx *)ctx;

	/* Block until the kernel delivers the pending page-flip completion event. */
	snprintf(current_stage, sizeof(current_stage), "%s frame %lu wait", tctx->name, frame_index);
	t_ev0 = monotonic_ns();
	seq = wait_flip_event_seq((uint64_t)(frame_index + 1UL));
	t_ev1 = monotonic_ns();

	/* Check per-frame GPU health after the completed frame's fence has signaled. */
	check_ghci_vm_usable();

	/* Account all five phase timings and the vblank interval to the completed frame. */
	gpu_scene_pace_add_frame(&tctx->report_pace,
				 tctx->have_prev_seq,
				 tctx->prev_seq,
				 seq,
				 tctx->pending_build_ns,
				 tctx->pending_submit_ns,
				 tctx->pending_gpu_wait_ns,
				 tctx->pending_flip_ns,
				 t_ev1 - t_ev0);
	gpu_scene_pace_add_frame(&tctx->total_pace,
				 tctx->have_prev_seq,
				 tctx->prev_seq,
				 seq,
				 tctx->pending_build_ns,
				 tctx->pending_submit_ns,
				 tctx->pending_gpu_wait_ns,
				 tctx->pending_flip_ns,
				 t_ev1 - t_ev0);
	tctx->have_prev_seq = 1;
	tctx->prev_seq = seq;

	tctx->front = target_index;
	tctx->last_angle_x = tctx->pending_angle_x;
	tctx->last_angle_y = tctx->pending_angle_y;
	tctx->frames_done++;
	tctx->report_frames++;

	/* Defer stdout writes until after the next flip ioctl is queued. */
	if (tctx->shown == 0)
		tctx->pending_show_print = 1;

	now_ns = monotonic_ns();
	if (now_ns - tctx->report_ns >= REPORT_INTERVAL_NS) {
		tctx->pending_report_print = 1;
		tctx->pending_report_now_ns = now_ns;
	}

	/* Succeeded: flip event arrived and pacing stats were recorded. */
	return 0;
}

/* Schedules an asynchronous page flip onto target_index without waiting for GPU. */
static int
triple_issue_flip(
	void *ctx,
	unsigned long frame_index,
	uint32_t target_index)
{
	struct triple_scene_ctx *tctx;
	struct drm_mode_crtc_page_flip flip;
	int64_t t_flip0;
	int64_t t_flip1;

	tctx = (struct triple_scene_ctx *)ctx;

	/* Submit the page flip ioctl immediately; EBUSY is never hidden. */
	snprintf(current_stage, sizeof(current_stage), "%s frame %lu flip", tctx->name, frame_index);
	memset(&flip, 0, sizeof(flip));
	flip.crtc_id = active_kms.crtc_id;
	flip.fb_id = tctx->color_bufs[target_index].fb_id;
	flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
	flip.user_data = (uint64_t)(frame_index + 1UL);

	t_flip0 = monotonic_ns();
	must_drm_ioctl("DRM_IOCTL_MODE_PAGE_FLIP", DRM_IOCTL_MODE_PAGE_FLIP, &flip);
	t_flip1 = monotonic_ns();

	/* Save this pending frame's timings until its completion event is received. */
	tctx->pending_build_ns = tctx->cur_build_ns;
	tctx->pending_submit_ns = tctx->cur_submit_ns;
	tctx->pending_gpu_wait_ns = tctx->cur_gpu_wait_ns;
	tctx->pending_flip_ns = t_flip1 - t_flip0;
	tctx->pending_angle_x = tctx->cur_angle_x;
	tctx->pending_angle_y = tctx->cur_angle_y;

	/* Flush deferred SHOWING and 5-second progress lines now that flip is queued. */
	triple_flush_reports(tctx);

	/* Succeeded: page flip for frame_index is queued with the kernel. */
	return 0;
}

/* Drains all GPU buffer objects after the final flip event arrives before exit checks. */
static int
triple_finish_gpu(
	void *ctx,
	unsigned long frame_index,
	uint32_t target_index)
{
	struct triple_scene_ctx *tctx;
	struct drm_ghci_submit_bo drain_bos[MAX_BUFFER_COUNT + 3U];
	uint32_t bo_count;
	uint32_t i;

	(void)target_index;
	tctx = (struct triple_scene_ctx *)ctx;

	/* Flush any deferred SHOWING or 5-second report from the final flip event. */
	triple_flush_reports(tctx);

	/* Wait for every active GPU buffer object before reading or freeing any buffer. */
	snprintf(current_stage, sizeof(current_stage), "%s frame %lu drain", tctx->name, frame_index);
	memset(drain_bos, 0, sizeof(drain_bos));
	bo_count = 0U;
	for (i = 0U; i < tctx->num_buffers; i++) {
		drain_bos[bo_count].handle = tctx->color_bufs[i].handle;
		drain_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_WRITE;
		bo_count++;
	}

	drain_bos[bo_count].handle = tctx->res_buf->handle;
	drain_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ;
	bo_count++;

	if (tctx->depth_buf->handle != 0U) {
		drain_bos[bo_count].handle = tctx->depth_buf->handle;
		drain_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
		bo_count++;
	}
	if (tctx->use_bg_copy != 0) {
		drain_bos[bo_count].handle = tctx->bg_buf->handle;
		drain_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ;
		bo_count++;
	}

	wait_ghci_bos(drain_bos, bo_count);
	check_ghci_vm_usable();

	/* Succeeded: all GPU work has drained cleanly. */
	return 0;
}

/* Runs the GPU-rendered rotating 3D scene on GHCI scanout BOs. */
static void
run_gpu_3d_scene(
	const struct run_options *opts)
{
	struct ghci_caps_info caps_info;
	struct scanout_buffer color_bufs[MAX_BUFFER_COUNT];
	struct ghci_buffer depth_buf;
	struct ghci_buffer res_buf;
	struct ghci_buffer bg_buf;
	struct gpu_scene_layout layout;
	struct gpu_scene_edit_params edit_params;
	struct gpu_scene_res_saved res_saved;
	struct gpu_scene_rect prev_rect[MAX_BUFFER_COUNT];
	struct gpu_scene_rect cur_rect;
	struct gpu_scene_rect copy_rect;
	struct gpu_scene_vertex *mesh_verts;
	struct gpu_scene_pace report_pace;
	struct gpu_scene_pace total_pace;
	struct gpu_scene_triple_ops triple_ops;
	struct triple_scene_ctx triple_ctx;
	struct drm_mode_crtc crtc;
	struct drm_mode_crtc_page_flip flip;
	struct drm_ghci_submit_bo submit_bos[4];
	struct gpu_scene_compare_result cmp_res;
	char faces_str[32];
	uint32_t cmds[GPU_SCENE_MAX_CMD_DWORDS];
	uint32_t edit_cmds[GPU_SCENE_MAX_CMD_DWORDS];
	const uint32_t *submit_cmds;
	uint32_t cmd_dwords;
	uint32_t submit_dwords;
	uint32_t mesh_vcount;
	uint32_t bo_count;
	uint32_t conn_id;
	uint32_t width;
	uint32_t height;
	uint32_t depth_pitch;
	uint32_t num_buffers;
	uint32_t init_buf;
	uint32_t front;
	uint32_t back;
	uint32_t last_target;
	uint32_t prev_seq;
	uint32_t seq;
	unsigned long frames_done;
	unsigned long report_frames;
	unsigned long completed_frames;
	uint64_t bg_bytes;
	uint64_t first_nonbg;
	uint64_t last_nonbg;
	int64_t start_ns;
	int64_t report_ns;
	int64_t now_ns;
	int64_t t_build0;
	int64_t t_build1;
	int64_t t_sub0;
	int64_t t_sub1;
	int64_t t_wait1;
	int64_t t_flip0;
	int64_t t_flip1;
	int64_t t_ev0;
	int64_t t_ev1;
	double elapsed_sec;
	double gpu_ms;
	double report_gpu_ms;
	double dt;
	double fps;
	float angle_x;
	float angle_y;
	float last_angle_x;
	float last_angle_y;
	const char *name;
	const char *short_name;
	enum gpu_scene_variant copy_variant;
	int shown;
	int have_prev_seq;
	int fill_ret;
	int res_ret;
	int loop_ret;
	int cmp_ret;
	int is_tex;
	int is_smooth;
	int use_bg_copy;
	int use_depth;
	int use_object_region;
	uint32_t i;

	name = scene_name(opts->scene);
	short_name = scene_short_name(opts->scene);
	num_buffers = opts->buffer_count;
	is_smooth = 0;
	if (opts->scene == SCENE_TEXCUBE_SMOOTH)
		is_smooth = 1;
	is_tex = 0;
	if (opts->scene == SCENE_TEXCUBE || is_smooth != 0)
		is_tex = 1;
	use_bg_copy = 0;
	if (opts->bg_mode == BG_MODE_COPY)
		use_bg_copy = 1;
	use_object_region = 0;
	if (use_bg_copy != 0 && opts->region_mode == REGION_MODE_OBJECT)
		use_object_region = 1;
	width = active_kms.mode.hdisplay;
	height = active_kms.mode.vdisplay;
	bg_bytes = 0ULL;
	mesh_verts = NULL;
	mesh_vcount = 0U;
	memset(color_bufs, 0, sizeof(color_bufs));
	memset(&depth_buf, 0, sizeof(depth_buf));
	memset(&res_buf, 0, sizeof(res_buf));
	memset(&bg_buf, 0, sizeof(bg_buf));
	memset(&layout, 0, sizeof(layout));
	memset(&cur_rect, 0, sizeof(cur_rect));

	/* Verify the GHCI driver capabilities and create a VM. */
	snprintf(current_stage, sizeof(current_stage), "querying GHCI device");
	query_ghci_device(&caps_info);

	use_depth = resolve_use_depth(opts, &caps_info);
	copy_variant = select_copy_variant(use_depth, use_object_region);

	/* Prepare cached CPU vertices once when per-frame object bounds are active. */
	if (use_object_region != 0) {
		snprintf(current_stage, sizeof(current_stage), "building %s bounds vertices", short_name);
		mesh_verts = alloc_scene_mesh_vertices(opts->scene, &mesh_vcount);
	}

	snprintf(current_stage, sizeof(current_stage), "creating GHCI VM");
	ghci_vm_setup();

	/* Allocate two or three scanout BOs, optional depth BO, static resource BO, and background BO. */
	snprintf(current_stage, sizeof(current_stage), "creating GHCI scanout buffers");
	for (i = 0U; i < num_buffers; i++)
		ghci_scanout_create(&color_bufs[i], width, height);

	depth_pitch = (width * 4U + 63U) & ~63U;
	if (caps_info.depth_format != 0) {
		snprintf(current_stage, sizeof(current_stage), "creating GHCI depth buffer");
		ghci_buffer_create(&depth_buf, (uint64_t)depth_pitch * (uint64_t)height, 0U);
	}

	snprintf(current_stage, sizeof(current_stage), "creating GHCI resource buffer");
	ghci_buffer_create(&res_buf, GPU_SCENE_RES_SIZE, 0U);

	/* Allocate the dedicated background buffer when using --background=copy; fail on error. */
	if (use_bg_copy != 0) {
		bg_bytes = (uint64_t)color_bufs[0].pitch * (uint64_t)height;
		snprintf(current_stage, sizeof(current_stage), "creating GHCI background buffer");
		ghci_buffer_create(&bg_buf, bg_bytes, 0U);
	}

	/* Populate shaders, PSOs, render pass descriptors, and mesh buffers. */
	layout.color_va[0] = color_bufs[0].gpu_addr;
	layout.color_va[1] = color_bufs[1].gpu_addr;
	layout.color_va[2] = num_buffers >= 3U ? color_bufs[2].gpu_addr : 0ULL;
	layout.depth_va = depth_buf.gpu_addr;
	layout.res_va = res_buf.gpu_addr;
	layout.width = width;
	layout.height = height;
	layout.color_pitch = color_bufs[0].pitch;
	layout.depth_pitch = depth_pitch;
	layout.color_format = GHCI_FMT_B8G8R8A8_UNORM;
	layout.depth_format = caps_info.depth_format;
	layout.invalidate_l2 = caps_info.invalidate_l2;
	layout.use_backface_cull = 1;

	snprintf(current_stage, sizeof(current_stage), "initializing GPU scene resources");
	fill_ret = gpu_scene_fill_resources(res_buf.pixels, (size_t)res_buf.size, &layout);
	if (fill_ret != 0)
		fail_errno(EINVAL, "failed to populate GPU scene resources");

	/* Populate textured-cube shaders, descriptors, and procedural textures when needed. */
	if (is_tex != 0) {
		fill_ret = gpu_scene_fill_tex_resources(res_buf.pixels, (size_t)res_buf.size, &layout);
		if (fill_ret != 0)
			fail_errno(EINVAL, "failed to populate textured cube resources");
	}

	/* Pre-render the background once into color buffer 0, copy to bg_buf, and apply resource edits. */
	if (use_bg_copy != 0) {
		snprintf(current_stage, sizeof(current_stage), "capturing %s background buffer", name);
		capture_background_buffer(opts->scene, &layout, &color_bufs[0], &res_buf, &depth_buf, &bg_buf);

		res_ret = gpu_scene_apply_variant_resources(res_buf.pixels,
							    (size_t)res_buf.size,
							    copy_variant,
							    &res_saved);
		if (res_ret != 0)
			fail_errno(EINVAL, "failed patching render-pass and PSO state for copy mode");
	}

	/*
	 * Clear the initial scanout buffer and perform the initial CRTC modeset.
	 * Three-buffer mode starts with buffer 2 on screen so frame 0 draws into
	 * off-screen buffer 0 without colliding with active scanout.
	 */
	init_buf = num_buffers == 3U ? 2U : 0U;
	snprintf(current_stage, sizeof(current_stage), "setting initial CRTC mode");
	fill_buffer_solid(&color_bufs[init_buf], INITIAL_CLEAR_XRGB);

	conn_id = active_kms.connector_id;
	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = active_kms.crtc_id;
	crtc.fb_id = color_bufs[init_buf].fb_id;
	crtc.x = 0;
	crtc.y = 0;
	crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&conn_id;
	crtc.count_connectors = 1;
	crtc.mode = active_kms.mode;
	crtc.mode_valid = 1;
	must_drm_ioctl("DRM_IOCTL_MODE_SETCRTC", DRM_IOCTL_MODE_SETCRTC, &crtc);
	active_kms.crtc_modified = 1;

	/* Announce whether depth testing and depth clears are enabled for this scene. */
	printf("gpu-scene: %s depth %s\n", short_name, use_depth != 0 ? "on" : "off");
	fflush(stdout);

	/* Mark every color buffer as needing a full-screen background copy on first use. */
	for (i = 0U; i < num_buffers; i++) {
		prev_rect[i].x = 0U;
		prev_rect[i].y = 0U;
		prev_rect[i].width = width;
		prev_rect[i].height = height;
	}

	gpu_scene_pace_reset(&report_pace);
	gpu_scene_pace_reset(&total_pace);

	front = init_buf;
	frames_done = 0UL;
	report_frames = 0UL;
	report_gpu_ms = 0.0;
	first_nonbg = 0ULL;
	last_nonbg = 0ULL;
	last_angle_x = CUBE_START_AX;
	last_angle_y = CUBE_START_AY;
	have_prev_seq = 0;
	prev_seq = 0U;
	shown = 0;
	start_ns = monotonic_ns();
	report_ns = start_ns;

	/* Execute either the pipelined 3-buffer loop or the serial 2-buffer loop. */
	if (num_buffers == 3U) {
		memset(&triple_ctx, 0, sizeof(triple_ctx));
		triple_ctx.opts = opts;
		triple_ctx.layout = &layout;
		triple_ctx.color_bufs = color_bufs;
		triple_ctx.depth_buf = &depth_buf;
		triple_ctx.res_buf = &res_buf;
		triple_ctx.bg_buf = &bg_buf;
		triple_ctx.mesh_verts = mesh_verts;
		triple_ctx.prev_rect = prev_rect;
		triple_ctx.name = name;
		triple_ctx.short_name = short_name;
		triple_ctx.copy_variant = copy_variant;
		triple_ctx.num_buffers = num_buffers;
		triple_ctx.width = width;
		triple_ctx.height = height;
		triple_ctx.mesh_vcount = mesh_vcount;
		triple_ctx.front = front;
		triple_ctx.bg_bytes = bg_bytes;
		triple_ctx.start_ns = start_ns;
		triple_ctx.report_ns = report_ns;
		triple_ctx.last_angle_x = last_angle_x;
		triple_ctx.last_angle_y = last_angle_y;
		triple_ctx.use_bg_copy = use_bg_copy;
		triple_ctx.use_object_region = use_object_region;
		gpu_scene_pace_reset(&triple_ctx.report_pace);
		gpu_scene_pace_reset(&triple_ctx.total_pace);

		triple_ops.should_stop = triple_should_stop;
		triple_ops.submit_frame = triple_submit_frame;
		triple_ops.wait_flip = triple_wait_flip;
		triple_ops.issue_flip = triple_issue_flip;
		triple_ops.finish_gpu = triple_finish_gpu;

		completed_frames = 0UL;
		last_target = front;
		loop_ret = gpu_scene_run_triple_loop(&triple_ops,
						     &triple_ctx,
						     &completed_frames,
						     &last_target);
		if (loop_ret != 0)
			fail_errno(EIO, "triple-buffer loop failed with status %d", loop_ret);

		frames_done = triple_ctx.frames_done;
		first_nonbg = triple_ctx.first_nonbg;
		front = triple_ctx.front;
		last_angle_x = triple_ctx.last_angle_x;
		last_angle_y = triple_ctx.last_angle_y;
		total_pace = triple_ctx.total_pace;
	} else {
		/* Render and page-flip GPU frames serially on two buffers until stopped. */
		while (!stop_requested) {
			if (opts->max_frames > 0 && frames_done >= opts->max_frames)
				break;

			if (opts->max_seconds > 0.0 && frames_done > 0) {
				elapsed_sec = (double)(monotonic_ns() - start_ns) / 1000000000.0;
				if (elapsed_sec >= opts->max_seconds)
					break;
			}

			back = 1U - front;

			/* Record the active stage before building the per-frame command stream. */
			snprintf(current_stage, sizeof(current_stage), "%s frame %lu build", name, frames_done);

			/* Measure angle, rect, command build, packet edit, and BO list assembly. */
			t_build0 = monotonic_ns();
			scene_frame_angles(opts->scene, frames_done, &angle_x, &angle_y);

			cmd_dwords = build_scene_frame_cmds(opts->scene,
							    cmds,
							    GPU_SCENE_MAX_CMD_DWORDS,
							    &layout,
							    back,
							    angle_x,
							    angle_y);
			if (cmd_dwords == 0U)
				fail_errno(ENOMEM, "command buffer overflow building frame");

			/* Rewrite packets for the active copy variant, or keep draw packets verbatim. */
			if (use_bg_copy != 0) {
				memset(&edit_params, 0, sizeof(edit_params));
				edit_params.variant = copy_variant;
				edit_params.bg_src_va = bg_buf.gpu_addr;
				edit_params.color_dst_va = color_bufs[back].gpu_addr;
				edit_params.write_timestamps = 0;
				if (use_object_region != 0) {
					gpu_scene_compute_object_rect(mesh_verts,
								      mesh_vcount,
								      width,
								      height,
								      angle_x,
								      angle_y,
								      &cur_rect);
					gpu_scene_rect_union(&copy_rect, &prev_rect[back], &cur_rect);
					edit_params.color_pitch = color_bufs[back].pitch;
					edit_params.copy_rect = copy_rect;
					edit_params.render_rect = cur_rect;
				} else {
					edit_params.copy_bytes = (uint32_t)bg_bytes;
				}
				submit_dwords = gpu_scene_edit_frame_cmds(edit_cmds,
									  GPU_SCENE_MAX_CMD_DWORDS,
									  cmds,
									  cmd_dwords,
									  &edit_params);
				if (submit_dwords == 0U)
					fail_errno(ENOMEM, "command buffer overflow editing copy frame");
				submit_cmds = edit_cmds;
			} else {
				submit_cmds = cmds;
				submit_dwords = cmd_dwords;
			}

			last_angle_x = angle_x;
			last_angle_y = angle_y;

			/* List all BOs referenced by the command stream for flat-mode submission. */
			memset(submit_bos, 0, sizeof(submit_bos));
			submit_bos[0].handle = color_bufs[back].handle;
			submit_bos[0].flags = DRM_GHCI_SUBMIT_BO_WRITE;
			submit_bos[1].handle = res_buf.handle;
			submit_bos[1].flags = DRM_GHCI_SUBMIT_BO_READ;
			bo_count = 2U;
			if (depth_buf.handle != 0) {
				submit_bos[bo_count].handle = depth_buf.handle;
				submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ | DRM_GHCI_SUBMIT_BO_WRITE;
				bo_count++;
			}
			if (use_bg_copy != 0) {
				submit_bos[bo_count].handle = bg_buf.handle;
				submit_bos[bo_count].flags = DRM_GHCI_SUBMIT_BO_READ;
				bo_count++;
			}
			t_build1 = monotonic_ns();

			/* Submit to the GPU and wait for completion, timing submit and BO_WAIT separately. */
			snprintf(current_stage, sizeof(current_stage), "%s frame %lu gpu", name, frames_done);
			t_sub0 = monotonic_ns();
			submit_ghci(submit_cmds, submit_dwords, submit_bos, bo_count);
			t_sub1 = monotonic_ns();
			wait_ghci_bos(submit_bos, bo_count);
			t_wait1 = monotonic_ns();
			check_ghci_vm_usable();

			gpu_ms = (double)(t_wait1 - t_sub0) / 1000000.0;
			report_gpu_ms += gpu_ms;

			/* Record the region dirtied in this back buffer for its next reuse. */
			if (use_object_region != 0)
				prev_rect[back] = cur_rect;

			/* Confirm non-background pixels appeared on the first rendered frame. */
			if (frames_done == 0) {
				first_nonbg = gpu_scene_count_3d_foreground(color_bufs[back].pixels,
									    color_bufs[back].width,
									    color_bufs[back].height,
									    color_bufs[back].pitch);
				if (first_nonbg == 0)
					fail_errno(EIO, "first %s frame has no non-background pixels", name);
			}

			/* Page-flip the completed scanout BO and wait for the flip event. */
			snprintf(current_stage, sizeof(current_stage), "%s frame %lu flip", name, frames_done);
			memset(&flip, 0, sizeof(flip));
			flip.crtc_id = active_kms.crtc_id;
			flip.fb_id = color_bufs[back].fb_id;
			flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
			flip.user_data = (uint64_t)(frames_done + 1UL);
			t_flip0 = monotonic_ns();
			must_drm_ioctl("DRM_IOCTL_MODE_PAGE_FLIP", DRM_IOCTL_MODE_PAGE_FLIP, &flip);
			t_flip1 = monotonic_ns();

			snprintf(current_stage, sizeof(current_stage), "%s frame %lu wait", name, frames_done);
			t_ev0 = monotonic_ns();
			seq = wait_flip_event_seq(flip.user_data);
			t_ev1 = monotonic_ns();

			gpu_scene_pace_add_frame(&report_pace,
						 have_prev_seq,
						 prev_seq,
						 seq,
						 t_build1 - t_build0,
						 t_sub1 - t_sub0,
						 t_wait1 - t_sub1,
						 t_flip1 - t_flip0,
						 t_ev1 - t_ev0);
			gpu_scene_pace_add_frame(&total_pace,
						 have_prev_seq,
						 prev_seq,
						 seq,
						 t_build1 - t_build0,
						 t_sub1 - t_sub0,
						 t_wait1 - t_sub1,
						 t_flip1 - t_flip0,
						 t_ev1 - t_ev0);
			have_prev_seq = 1;
			prev_seq = seq;

			front = back;
			frames_done++;
			report_frames++;

			/* Announce display readiness as soon as the first flip completes. */
			if (!shown) {
				printf("gpu-scene: SHOWING %s %ux%u\n", name, width, height);
				fflush(stdout);
				shown = 1;
			}

			/* Report frame rate, average GPU time, and pacing breakdown every 5 seconds. */
			now_ns = monotonic_ns();
			if (now_ns - report_ns >= REPORT_INTERVAL_NS) {
				dt = (double)(now_ns - report_ns) / 1000000000.0;
				fps = dt > 0.0 ? (double)report_frames / dt : 0.0;
				printf("gpu-scene: %s frame %lu, %.1f fps, gpu %.2f ms\n",
				       name,
				       frames_done,
				       fps,
				       report_frames > 0 ? report_gpu_ms / (double)report_frames : 0.0);
				print_pace_line(short_name, "pace", num_buffers, &report_pace);
				report_ns = now_ns;
				report_frames = 0;
				report_gpu_ms = 0.0;
				gpu_scene_pace_reset(&report_pace);
			}
		}
	}

	/* Confirm at least one frame flipped and the final frame has foreground pixels. */
	snprintf(current_stage, sizeof(current_stage), "verifying final %s frame", name);
	if (frames_done == 0 || first_nonbg == 0)
		fail_errno(EIO, "no completed %s frames", name);

	/* Report overall pacing breakdown across all completed frames. */
	print_pace_line(short_name, "pace-total", num_buffers, &total_pace);

	last_nonbg = gpu_scene_count_3d_foreground(color_bufs[front].pixels,
						   color_bufs[front].width,
						   color_bufs[front].height,
						   color_bufs[front].pitch);
	if (last_nonbg == 0)
		fail_errno(EIO, "final %s frame has no non-background pixels", name);

	/* Save the final displayed frame as a PPM file if requested. */
	if (opts->save_path != NULL) {
		snprintf(current_stage, sizeof(current_stage), "saving PPM %s", opts->save_path);
		save_ppm_file(opts->save_path, &color_bufs[front]);
	}

	/* Verify the final rendered frame against the independent CPU reference. */
	if (is_tex != 0) {
		snprintf(current_stage, sizeof(current_stage), "comparing final %s frame", name);
		cmp_ret = gpu_scene_compare_texcube(color_bufs[front].pixels,
						    color_bufs[front].width,
						    color_bufs[front].height,
						    color_bufs[front].pitch,
						    last_angle_x,
						    last_angle_y,
						    is_smooth,
						    &cmp_res);
		if (cmp_ret != 0)
			fail_errno(ENOMEM, "CPU reference comparison failed");

		gpu_scene_format_face_list(cmp_res.face_mask, faces_str, sizeof(faces_str));
		printf("gpu-scene: COMPARE %s face %s pixels %llu skipped %llu bad %llu max-diff %u %s\n",
		       name,
		       faces_str,
		       (unsigned long long)cmp_res.compared_pixels,
		       (unsigned long long)cmp_res.skipped_pixels,
		       (unsigned long long)cmp_res.bad_pixels,
		       cmp_res.max_diff,
		       cmp_res.passed != 0 ? "PASS" : "FAIL");
		fflush(stdout);

		if (cmp_res.passed == 0) {
			for (i = 0U; i < cmp_res.diff_count; i++) {
				printf("gpu-scene: COMPARE diff %u (%u,%u) face %u exp=(%u,%u,%u) got=(%u,%u,%u)\n",
				       i,
				       cmp_res.diffs[i].x,
				       cmp_res.diffs[i].y,
				       (unsigned int)cmp_res.diffs[i].face,
				       (unsigned int)cmp_res.diffs[i].exp_rgb[0],
				       (unsigned int)cmp_res.diffs[i].exp_rgb[1],
				       (unsigned int)cmp_res.diffs[i].exp_rgb[2],
				       (unsigned int)cmp_res.diffs[i].got_rgb[0],
				       (unsigned int)cmp_res.diffs[i].got_rgb[1],
				       (unsigned int)cmp_res.diffs[i].got_rgb[2]);
			}
			fflush(stdout);

			restore_crtc();
			free(mesh_verts);
			for (i = 0U; i < num_buffers; i++)
				scanout_buffer_destroy(&color_bufs[i]);
			ghci_buffer_destroy(&bg_buf);
			ghci_buffer_destroy(&depth_buf);
			ghci_buffer_destroy(&res_buf);
			ghci_vm_teardown();
			if (drm_fd >= 0) {
				close(drm_fd);
				drm_fd = -1;
			}
			exit(1);
		}
	}

	/* Keep the final frame visible until interrupted when --hold is given. */
	if (opts->hold_last && !stop_requested) {
		snprintf(current_stage, sizeof(current_stage), "holding final frame");
		hold_until_stopped();
	}

	/* Restore the console CRTC before freeing scanout FBs and GPU buffers. */
	restore_crtc();
	free(mesh_verts);
	for (i = 0U; i < num_buffers; i++)
		scanout_buffer_destroy(&color_bufs[i]);
	ghci_buffer_destroy(&bg_buf);
	ghci_buffer_destroy(&depth_buf);
	ghci_buffer_destroy(&res_buf);
	ghci_vm_teardown();

	/* Report overall success after verifying both first and final frames. */
	printf("gpu-scene: PASS %s %lu frames\n", name, frames_done);
	fflush(stdout);
}

/* Runs the pure-KMS double-buffered CPU test pattern scene. */
static void
run_pattern_scene(
	const struct run_options *opts)
{
	struct scanout_buffer bufs[BUFFER_COUNT];
	struct drm_mode_crtc crtc;
	struct drm_mode_crtc_page_flip flip;
	uint32_t conn_id;
	uint32_t width;
	uint32_t height;
	uint32_t front;
	uint32_t back;
	unsigned long frames_done;
	unsigned long report_frames;
	uint64_t first_nonbg;
	uint64_t last_nonbg;
	int64_t start_ns;
	int64_t report_ns;
	int64_t now_ns;
	double elapsed_sec;
	double dt;
	double fps;
	int shown;
	uint32_t i;

	width = active_kms.mode.hdisplay;
	height = active_kms.mode.vdisplay;
	memset(bufs, 0, sizeof(bufs));

	/* Create two dumb framebuffers for double-buffered page flipping. */
	snprintf(current_stage, sizeof(current_stage), "creating pattern dumb buffers");
	for (i = 0; i < BUFFER_COUNT; i++)
		dumb_buffer_create(&bufs[i], width, height);

	/* Populate buffer 0 before the initial modeset so the first scan is valid. */
	snprintf(current_stage, sizeof(current_stage), "setting initial CRTC mode");
	draw_pattern_frame(&bufs[0], 0UL);

	conn_id = active_kms.connector_id;
	memset(&crtc, 0, sizeof(crtc));
	crtc.crtc_id = active_kms.crtc_id;
	crtc.fb_id = bufs[0].fb_id;
	crtc.x = 0;
	crtc.y = 0;
	crtc.set_connectors_ptr = (uint64_t)(uintptr_t)&conn_id;
	crtc.count_connectors = 1;
	crtc.mode = active_kms.mode;
	crtc.mode_valid = 1;
	must_drm_ioctl("DRM_IOCTL_MODE_SETCRTC", DRM_IOCTL_MODE_SETCRTC, &crtc);
	active_kms.crtc_modified = 1;

	front = 0;
	frames_done = 0;
	report_frames = 0;
	first_nonbg = 0;
	last_nonbg = 0;
	shown = 0;
	start_ns = monotonic_ns();
	report_ns = start_ns;

	/* Render and page-flip frames until the requested count, time, or signal. */
	while (!stop_requested) {
		if (opts->max_frames > 0 && frames_done >= opts->max_frames)
			break;

		if (opts->max_seconds > 0.0 && frames_done > 0) {
			elapsed_sec = (double)(monotonic_ns() - start_ns) / 1000000000.0;
			if (elapsed_sec >= opts->max_seconds)
				break;
		}

		back = 1U - front;

		/* Draw the next pattern frame into the off-screen dumb buffer. */
		snprintf(current_stage, sizeof(current_stage), "pattern frame %lu draw", frames_done);
		draw_pattern_frame(&bufs[back], frames_done);

		/* Verify non-background pixels on the first frame immediately. */
		if (frames_done == 0) {
			first_nonbg = count_non_background(&bufs[back], PATTERN_BG_COLOR);
			if (first_nonbg == 0)
				fail_errno(EIO, "first pattern frame has no non-background pixels");
		}

		/* Schedule a page flip and wait for the kernel's completion event. */
		snprintf(current_stage, sizeof(current_stage), "pattern frame %lu flip", frames_done);
		memset(&flip, 0, sizeof(flip));
		flip.crtc_id = active_kms.crtc_id;
		flip.fb_id = bufs[back].fb_id;
		flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
		flip.user_data = (uint64_t)(frames_done + 1UL);
		must_drm_ioctl("DRM_IOCTL_MODE_PAGE_FLIP", DRM_IOCTL_MODE_PAGE_FLIP, &flip);

		snprintf(current_stage, sizeof(current_stage), "pattern frame %lu wait", frames_done);
		wait_flip_event(flip.user_data);

		front = back;
		frames_done++;
		report_frames++;

		/* Announce display readiness as soon as the first flip completes. */
		if (!shown) {
			printf("gpu-scene: SHOWING pattern %ux%u\n", width, height);
			fflush(stdout);
			shown = 1;
		}

		/* Report frame rate every 5 seconds of monotonic time. */
		now_ns = monotonic_ns();
		if (now_ns - report_ns >= REPORT_INTERVAL_NS) {
			dt = (double)(now_ns - report_ns) / 1000000000.0;
			fps = dt > 0.0 ? (double)report_frames / dt : 0.0;
			printf("gpu-scene: pattern frame %lu, %.1f fps, gpu 0.00 ms\n", frames_done, fps);
			fflush(stdout);
			report_ns = now_ns;
			report_frames = 0;
		}
	}

	/* Confirm at least one frame flipped and the final frame is non-blank. */
	snprintf(current_stage, sizeof(current_stage), "verifying final pattern frame");
	if (frames_done == 0 || first_nonbg == 0)
		fail_errno(EIO, "no completed pattern frames");

	last_nonbg = count_non_background(&bufs[front], PATTERN_BG_COLOR);
	if (last_nonbg == 0)
		fail_errno(EIO, "final pattern frame has no non-background pixels");

	/* Save the final displayed frame as a PPM file if requested. */
	if (opts->save_path != NULL) {
		snprintf(current_stage, sizeof(current_stage), "saving PPM %s", opts->save_path);
		save_ppm_file(opts->save_path, &bufs[front]);
	}

	/* Keep the final frame visible until interrupted when --hold is given. */
	if (opts->hold_last && !stop_requested) {
		snprintf(current_stage, sizeof(current_stage), "holding final frame");
		hold_until_stopped();
	}

	/* Restore the console CRTC before removing our framebuffers. */
	restore_crtc();
	for (i = 0; i < BUFFER_COUNT; i++)
		scanout_buffer_destroy(&bufs[i]);

	/* Report overall success after verifying both first and final frames. */
	printf("gpu-scene: PASS pattern %lu frames\n", frames_done);
	fflush(stdout);
}

/* Prints command-line usage to stderr and exits with status 1. */
static void
usage_exit(void)
{
	fprintf(stderr,
		"usage: gpu-scene [-d DEVICE] [-n FRAMES] [-t SECONDS] [--profile] [--check-fast] [--gpu-mhz N] [--background=copy|draw] [--buffers=2|3] [--depth=auto|on|off] [--region=object|full] [--save FILE] [--hold] <pattern|cube|torus|texcube|texcube-smooth>\n"
		"       gpu-scene [-d DEVICE] --profile-mem\n"
		"  texcube-smooth: interpolation of four texels in the shader\n");
	exit(1);
}

/* Parses options and the required scene name in any argument order. */
static void
parse_arguments(
	int argc,
	char **argv,
	struct run_options *opts)
{
	const char *arg;
	const char *bg_val;
	const char *buf_val;
	const char *depth_val;
	const char *region_val;
	unsigned long count;
	double secs;
	double mhz;
	char *end;
	int i;

	/* Initialize all options to their defaults. */
	memset(opts, 0, sizeof(*opts));
	opts->device_path = DEVICE_DEFAULT;
	opts->scene = SCENE_NONE;
	opts->bg_mode = BG_MODE_COPY;
	opts->buffer_count = GPU_SCENE_MAX_COLOR_TARGETS;
	opts->depth_mode = DEPTH_MODE_AUTO;
	opts->region_mode = REGION_MODE_OBJECT;

	/* Walk argv supporting short options, long options, and the scene name. */
	for (i = 1; i < argc; i++) {
		arg = argv[i];
		if (strcmp(arg, "-d") == 0) {
			if (i + 1 >= argc)
				usage_exit();
			opts->device_path = argv[++i];
		} else if (strcmp(arg, "-n") == 0) {
			if (i + 1 >= argc)
				usage_exit();
			errno = 0;
			count = strtoul(argv[++i], &end, 10);
			if (errno != 0 || end == argv[i] || *end != '\0')
				usage_exit();
			opts->max_frames = count;
			opts->frames_set = 1;
		} else if (strcmp(arg, "-t") == 0) {
			if (i + 1 >= argc)
				usage_exit();
			errno = 0;
			secs = strtod(argv[++i], &end);
			if (errno != 0 || end == argv[i] || *end != '\0' || secs < 0.0)
				usage_exit();
			opts->max_seconds = secs;
			opts->time_opt_set = 1;
		} else if (strcmp(arg, "--profile") == 0) {
			opts->profile = 1;
		} else if (strcmp(arg, "--check-fast") == 0) {
			opts->check_fast = 1;
		} else if (strcmp(arg, "--profile-mem") == 0) {
			opts->profile_mem = 1;
		} else if (strcmp(arg, "--gpu-mhz") == 0) {
			if (i + 1 >= argc)
				usage_exit();
			errno = 0;
			mhz = strtod(argv[++i], &end);
			if (errno != 0 || end == argv[i] || *end != '\0' || !(mhz > 0.0 && mhz < 1000000000.0))
				usage_exit();
			opts->gpu_mhz = mhz;
			opts->gpu_mhz_set = 1;
		} else if (strncmp(arg, "--gpu-mhz=", 10) == 0) {
			errno = 0;
			mhz = strtod(arg + 10, &end);
			if (errno != 0 || end == arg + 10 || *end != '\0' || !(mhz > 0.0 && mhz < 1000000000.0))
				usage_exit();
			opts->gpu_mhz = mhz;
			opts->gpu_mhz_set = 1;
		} else if (strcmp(arg, "--background") == 0 || strncmp(arg, "--background=", 13) == 0) {
			if (strcmp(arg, "--background") == 0) {
				if (i + 1 >= argc)
					usage_exit();
				bg_val = argv[++i];
			} else {
				bg_val = arg + 13;
			}
			if (strcmp(bg_val, "copy") == 0) {
				opts->bg_mode = BG_MODE_COPY;
			} else if (strcmp(bg_val, "draw") == 0) {
				opts->bg_mode = BG_MODE_DRAW;
			} else {
				usage_exit();
			}
			opts->bg_opt_set = 1;
		} else if (strcmp(arg, "--buffers") == 0 || strncmp(arg, "--buffers=", 10) == 0) {
			if (strcmp(arg, "--buffers") == 0) {
				if (i + 1 >= argc)
					usage_exit();
				buf_val = argv[++i];
			} else {
				buf_val = arg + 10;
			}
			if (strcmp(buf_val, "2") == 0) {
				opts->buffer_count = 2U;
			} else if (strcmp(buf_val, "3") == 0) {
				opts->buffer_count = 3U;
			} else {
				usage_exit();
			}
			opts->buffers_opt_set = 1;
		} else if (strcmp(arg, "--depth") == 0 || strncmp(arg, "--depth=", 8) == 0) {
			if (strcmp(arg, "--depth") == 0) {
				if (i + 1 >= argc)
					usage_exit();
				depth_val = argv[++i];
			} else {
				depth_val = arg + 8;
			}
			if (strcmp(depth_val, "auto") == 0) {
				opts->depth_mode = DEPTH_MODE_AUTO;
			} else if (strcmp(depth_val, "on") == 0) {
				opts->depth_mode = DEPTH_MODE_ON;
			} else if (strcmp(depth_val, "off") == 0) {
				opts->depth_mode = DEPTH_MODE_OFF;
			} else {
				usage_exit();
			}
			opts->depth_opt_set = 1;
		} else if (strcmp(arg, "--region") == 0 || strncmp(arg, "--region=", 9) == 0) {
			if (strcmp(arg, "--region") == 0) {
				if (i + 1 >= argc)
					usage_exit();
				region_val = argv[++i];
			} else {
				region_val = arg + 9;
			}
			if (strcmp(region_val, "object") == 0) {
				opts->region_mode = REGION_MODE_OBJECT;
			} else if (strcmp(region_val, "full") == 0) {
				opts->region_mode = REGION_MODE_FULL;
			} else {
				usage_exit();
			}
			opts->region_opt_set = 1;
		} else if (strcmp(arg, "--save") == 0) {
			if (i + 1 >= argc)
				usage_exit();
			opts->save_path = argv[++i];
		} else if (strcmp(arg, "--hold") == 0) {
			opts->hold_last = 1;
		} else if (arg[0] == '-') {
			usage_exit();
		} else if (opts->scene == SCENE_NONE) {
			if (strcmp(arg, "pattern") == 0) {
				opts->scene = SCENE_PATTERN;
			} else if (strcmp(arg, "cube") == 0) {
				opts->scene = SCENE_CUBE;
			} else if (strcmp(arg, "torus") == 0) {
				opts->scene = SCENE_TORUS;
			} else if (strcmp(arg, "texcube") == 0) {
				opts->scene = SCENE_TEXCUBE;
			} else if (strcmp(arg, "texcube-smooth") == 0) {
				opts->scene = SCENE_TEXCUBE_SMOOTH;
			} else {
				usage_exit();
			}
		} else {
			usage_exit();
		}
	}

	/* Validate --profile-mem independently: it takes no scene name or render options. */
	if (opts->profile_mem != 0) {
		if (opts->scene != SCENE_NONE ||
		    opts->profile != 0 ||
		    opts->check_fast != 0 ||
		    opts->frames_set != 0 ||
		    opts->time_opt_set != 0 ||
		    opts->gpu_mhz_set != 0 ||
		    opts->bg_opt_set != 0 ||
		    opts->buffers_opt_set != 0 ||
		    opts->depth_opt_set != 0 ||
		    opts->region_opt_set != 0 ||
		    opts->save_path != NULL ||
		    opts->hold_last != 0) {
			usage_exit();
		}
		return;
	}

	/* Require exactly one scene name and reject incompatible option combinations. */
	if (opts->scene == SCENE_NONE)
		usage_exit();
	if (opts->profile != 0 && opts->check_fast != 0)
		usage_exit();
	if (opts->bg_mode == BG_MODE_DRAW) {
		if (opts->depth_opt_set != 0 || opts->region_opt_set != 0)
			usage_exit();
		if (opts->buffers_opt_set == 0)
			opts->buffer_count = 2U;
		else if (opts->buffer_count != 2U)
			usage_exit();
	}
	if (opts->scene == SCENE_TORUS && opts->depth_mode == DEPTH_MODE_OFF)
		usage_exit();
	if (opts->scene == SCENE_PATTERN &&
	    (opts->buffers_opt_set != 0 || opts->depth_opt_set != 0 || opts->region_opt_set != 0)) {
		usage_exit();
	}
	if (opts->profile != 0 &&
	    (opts->scene == SCENE_PATTERN ||
	     opts->buffers_opt_set != 0 ||
	     opts->depth_opt_set != 0 ||
	     opts->region_opt_set != 0)) {
		usage_exit();
	}
	if (opts->profile != 0 && opts->frames_set != 0 && opts->max_frames == 0UL)
		usage_exit();
	if (opts->profile != 0 && opts->frames_set == 0)
		opts->max_frames = PROFILE_DEFAULT_FRAMES;
	if (opts->check_fast != 0 && (opts->scene == SCENE_PATTERN || opts->bg_mode == BG_MODE_DRAW))
		usage_exit();
	if (opts->check_fast != 0 && opts->frames_set != 0 && opts->max_frames == 0UL)
		usage_exit();
	if (opts->check_fast != 0 && opts->frames_set == 0)
		opts->max_frames = CHECK_FAST_DEFAULT_FRAMES;
}
