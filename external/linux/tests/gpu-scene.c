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
 *     gpu-scene [options] <pattern|cube|torus>
 *
 * Options:
 *     -d DEVICE       DRM card device (default /dev/dri/card0)
 *     -n FRAMES       number of frames to flip (0 runs until stopped)
 *     -t SECONDS      stop after SECONDS of monotonic time
 *     --save FILE     write the last displayed frame as a binary PPM
 *     --hold          keep the last frame displayed until stopped
 *
 * The pattern scene uses only standard KMS dumb buffers and page flips so that
 * it works on any KMS driver.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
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

#define DEVICE_DEFAULT		"/dev/dri/card0"
#define WAIT_SECONDS		10
#define REPORT_INTERVAL_NS	5000000000LL
#define CONNECTOR_CONNECTED	1U
#define CONNECTOR_DISCONNECTED	2U
#define BUFFER_COUNT		2U
#define PATTERN_BG_COLOR	0xFF101820U
#define PATTERN_GRID_COLOR	0xFF485868U
#define PATTERN_AXIS_COLOR	0xFF8098B0U
#define PATTERN_BORDER_COLOR	0xFFFFFFFFU
#define PATTERN_SQUARE_FILL	0xFFFFB020U
#define PATTERN_SQUARE_EDGE	0xFFFFFFFFU
#define PATTERN_GRID_STEP	32U
#define EVENT_READ_BYTES	1024U
#define PROBE_RETRIES		4U

/* Scenes selectable on the command line. */
enum scene_kind {
	SCENE_NONE = 0,
	SCENE_PATTERN,
	SCENE_CUBE,
	SCENE_TORUS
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
	uint8_t *pixels;
	int is_dumb;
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
 * Defaults open /dev/dri/card0 and flip frames until interrupted.
 */
struct run_options {
	const char *device_path;
	const char *save_path;
	enum scene_kind scene;
	unsigned long max_frames;
	double max_seconds;
	int hold_last;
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
static void wait_flip_event(uint64_t expected_user_data);
static void hold_until_stopped(void);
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

	/* Dispatch to the requested scene implementation. */
	if (opts.scene == SCENE_PATTERN) {
		run_pattern_scene(&opts);
	} else {
		fail_errno(ENOSYS, "scene %s is not implemented yet", scene_name(opts.scene));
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

	/* Return a placeholder for an unset scene kind. */
	return "unknown";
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

/* Waits up to WAIT_SECONDS for the matching DRM_EVENT_FLIP_COMPLETE event. */
static void
wait_flip_event(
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
					return;
				}
			}

			offset += ev.length;
		}
	}
}

/* Sleeps in short intervals keeping the last frame displayed until stopped. */
static void
hold_until_stopped(void)
{
	/* Wait until SIGINT or SIGTERM sets stop_requested. */
	while (!stop_requested)
		(void)poll(NULL, 0, 100);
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
		"usage: gpu-scene [-d DEVICE] [-n FRAMES] [-t SECONDS] [--save FILE] [--hold] <pattern|cube|torus>\n");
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
	unsigned long count;
	double secs;
	char *end;
	int i;

	/* Initialize all options to their defaults. */
	memset(opts, 0, sizeof(*opts));
	opts->device_path = DEVICE_DEFAULT;
	opts->scene = SCENE_NONE;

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
		} else if (strcmp(arg, "-t") == 0) {
			if (i + 1 >= argc)
				usage_exit();
			errno = 0;
			secs = strtod(argv[++i], &end);
			if (errno != 0 || end == argv[i] || *end != '\0' || secs < 0.0)
				usage_exit();
			opts->max_seconds = secs;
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
			} else {
				usage_exit();
			}
		} else {
			usage_exit();
		}
	}

	/* Require exactly one scene name. */
	if (opts->scene == SCENE_NONE)
		usage_exit();
}
