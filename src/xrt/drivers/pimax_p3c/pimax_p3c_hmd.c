// Copyright 2026, Finn Zeruhn
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pimax P3C head device.
 * @author Finn Zeruhn <fzeruhn@icloud.com>
 * @ingroup drv_pimax_p3c
 */

#include "xrt/xrt_device.h"
#include "xrt/xrt_visibility_mask.h"

#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"

#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_distortion_mesh.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "util/u_var.h"
#include "util/u_visibility_mask.h"

#include "pimax_p3c_distortion.h"
#include "pimax_p3c_hid.h"
#include "pimax_p3c_interface.h"

#include <stdio.h>
#include <string.h>


/*
 *
 * Structs and defines.
 *
 */

DEBUG_GET_ONCE_LOG_OPTION(pimax_p3c_log, "PIMAX_P3C_LOG", U_LOGGING_WARN)
DEBUG_GET_ONCE_FLOAT_OPTION(pimax_p3c_override_ipd, "PIMAX_P3C_OVERRIDE_IPD_MM", -1.0f)

#define PIMAX_P3C_WARN(hmd, ...) U_LOG_XDEV_IFL_W(&hmd->base, hmd->log_level, __VA_ARGS__)

enum pimax_p3c_hmd_input
{
	PIMAX_P3C_HMD_INPUT_HEAD_POSE,
	PIMAX_P3C_HMD_INPUT_SYSTEM_CLICK,
	PIMAX_P3C_HMD_INPUT_VOLUME_UP_CLICK,
	PIMAX_P3C_HMD_INPUT_VOLUME_DOWN_CLICK,
	PIMAX_P3C_HMD_INPUT_COUNT,
};

struct pimax_p3c_hmd
{
	struct xrt_device base;

	struct pimax_p3c_hid *hid;

	const struct pimax_p3c_optics *optics;

	//! NULL if only the board's IMU tracks the head.
	struct xrt_device *tracker;

	enum u_logging_level log_level;
};

static inline struct pimax_p3c_hmd *
pimax_p3c_hmd(struct xrt_device *xdev)
{
	return (struct pimax_p3c_hmd *)xdev;
}


/*
 *
 * Device functions.
 *
 */

static void
pimax_p3c_hmd_destroy(struct xrt_device *xdev)
{
	struct pimax_p3c_hmd *hmd = pimax_p3c_hmd(xdev);

	xrt_device_destroy(&hmd->tracker);
	pimax_p3c_hid_destroy(&hmd->hid);

	u_var_remove_root(hmd);

	u_device_free(&hmd->base);
}

static xrt_result_t
pimax_p3c_hmd_update_inputs(struct xrt_device *xdev)
{
	struct pimax_p3c_hmd *hmd = pimax_p3c_hmd(xdev);

	int64_t now = os_monotonic_get_ns();
	uint32_t buttons = pimax_p3c_hid_get_buttons(hmd->hid);

	struct xrt_input *inputs = hmd->base.inputs;
	inputs[PIMAX_P3C_HMD_INPUT_SYSTEM_CLICK].value.boolean = (buttons & PIMAX_P3C_BUTTON_SYSTEM) != 0;
	inputs[PIMAX_P3C_HMD_INPUT_SYSTEM_CLICK].timestamp = now;
	inputs[PIMAX_P3C_HMD_INPUT_VOLUME_UP_CLICK].value.boolean = (buttons & PIMAX_P3C_BUTTON_VOLUME_UP) != 0;
	inputs[PIMAX_P3C_HMD_INPUT_VOLUME_UP_CLICK].timestamp = now;
	inputs[PIMAX_P3C_HMD_INPUT_VOLUME_DOWN_CLICK].value.boolean = (buttons & PIMAX_P3C_BUTTON_VOLUME_DOWN) != 0;
	inputs[PIMAX_P3C_HMD_INPUT_VOLUME_DOWN_CLICK].timestamp = now;

	return XRT_SUCCESS;
}

static xrt_result_t
pimax_p3c_hmd_get_tracked_pose(struct xrt_device *xdev,
                               enum xrt_input_name name,
                               int64_t at_timestamp_ns,
                               struct xrt_space_relation *out_relation)
{
	struct pimax_p3c_hmd *hmd = pimax_p3c_hmd(xdev);

	if (name != XRT_INPUT_GENERIC_HEAD_POSE) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&hmd->base, hmd->log_level, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}

	if (hmd->tracker == NULL) {
		pimax_p3c_hid_get_orientation(hmd->hid, at_timestamp_ns, out_relation);
		return XRT_SUCCESS;
	}

	return xrt_device_get_tracked_pose(hmd->tracker, XRT_INPUT_GENERIC_HEAD_POSE, at_timestamp_ns, out_relation);
}

static xrt_result_t
pimax_p3c_hmd_get_view_poses(struct xrt_device *xdev,
                             const struct xrt_vec3 *default_eye_relation,
                             int64_t at_timestamp_ns,
                             enum xrt_view_type view_type,
                             uint32_t view_count,
                             struct xrt_space_relation *out_head_relation,
                             struct xrt_fov *out_fovs,
                             struct xrt_pose *out_poses)
{
	struct pimax_p3c_hmd *hmd = pimax_p3c_hmd(xdev);

	struct xrt_vec3 eye_relation = *default_eye_relation;

	float lens_separation = pimax_p3c_hid_get_ipd(hmd->hid);
	float override_ipd_mm = debug_get_float_option_pimax_p3c_override_ipd();
	if (override_ipd_mm > 0.0f) {
		eye_relation.x = override_ipd_mm / 1000.0f;
	} else if (lens_separation > 0.0f) {
		eye_relation.x = lens_separation;
	}

	xrt_result_t xret = u_device_get_view_poses( //
	    xdev,                                    //
	    &eye_relation,                           //
	    at_timestamp_ns,                         //
	    view_type,                               //
	    view_count,                              //
	    out_head_relation,                       //
	    out_fovs,                                //
	    out_poses);                              //
	if (xret != XRT_SUCCESS) {
		return xret;
	}

	for (uint32_t i = 0; i < view_count; i++) {
		pimax_p3c_distortion_get_view_orientation(hmd->optics, i, &out_poses[i].orientation);
	}

	return XRT_SUCCESS;
}

static xrt_result_t
pimax_p3c_hmd_compute_distortion(
    struct xrt_device *xdev, uint32_t view, float u, float v, struct xrt_uv_triplet *out_result)
{
	pimax_p3c_distortion_compute(pimax_p3c_hmd(xdev)->optics, view, u, v, out_result);

	return XRT_SUCCESS;
}

/*!
 * The lenses show all of each view: the panel reaches past the image on every side, where the compositor repeats the
 * image's edge, so even the corners are seen.
 */
static xrt_result_t
pimax_p3c_hmd_get_visibility_mask(struct xrt_device *xdev,
                                  enum xrt_visibility_mask_type type,
                                  uint32_t view_index,
                                  struct xrt_visibility_mask **out_mask)
{
	if (type == XRT_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH) {
		u_visibility_mask_get_noop(type, out_mask);
		return *out_mask != NULL ? XRT_SUCCESS : XRT_ERROR_ALLOCATION;
	}

	static const uint32_t triangles[] = {0, 1, 2, 0, 2, 3};
	static const uint32_t line_loop[] = {0, 1, 2, 3};
	const bool loop = type == XRT_VISIBILITY_MASK_TYPE_LINE_LOOP;
	const uint32_t *indices = loop ? line_loop : triangles;
	const uint32_t index_count = loop ? ARRAY_SIZE(line_loop) : ARRAY_SIZE(triangles);
	const uint32_t vertex_count = 4;

	const size_t size = sizeof(struct xrt_visibility_mask) + sizeof(uint32_t) * index_count +
	                    sizeof(struct xrt_vec2) * vertex_count;
	struct xrt_visibility_mask *mask = U_CALLOC_WITH_CAST(struct xrt_visibility_mask, size);
	if (mask == NULL) {
		*out_mask = NULL;
		return XRT_ERROR_ALLOCATION;
	}

	mask->type = type;
	mask->index_count = index_count;
	mask->vertex_count = vertex_count;
	memcpy(xrt_visibility_mask_get_indices(mask), indices, sizeof(uint32_t) * index_count);

	const struct xrt_fov *fov = &xdev->hmd->distortion.fov[view_index];
	const float left = tanf(fov->angle_left);
	const float right = tanf(fov->angle_right);
	const float top = tanf(fov->angle_up);
	const float bottom = tanf(fov->angle_down);

	// Counter-clockwise as the user sees them.
	struct xrt_vec2 *vertices = xrt_visibility_mask_get_vertices(mask);
	vertices[0] = (struct xrt_vec2){left, top};
	vertices[1] = (struct xrt_vec2){left, bottom};
	vertices[2] = (struct xrt_vec2){right, bottom};
	vertices[3] = (struct xrt_vec2){right, top};

	*out_mask = mask;

	return XRT_SUCCESS;
}

static xrt_result_t
pimax_p3c_hmd_get_compositor_info(struct xrt_device *xdev,
                                  const struct xrt_device_compositor_mode *mode,
                                  struct xrt_device_compositor_info *out_info)
{
	const struct pimax_p3c_optics *optics = pimax_p3c_hmd(xdev)->optics;

	// The scan runs down the panels' long side.
	const double scanout_duration = (double)optics->w_pixels / (double)optics->lines_total;

	*out_info = (struct xrt_device_compositor_info){
	    .panel_refresh_type = XRT_PANEL_REFRESH_TYPE_ROLLING,
	    .scanout_direction = XRT_SCANOUT_DIRECTION_TOP_TO_BOTTOM,
	    .scanout_time_ns = (int64_t)(mode->frame_interval_ns * scanout_duration),
	    .has_first_pixel_out_to_photons = true,
	    .first_pixel_out_to_photons_ns = optics->first_pixel_out_to_photons_ns,
	};

	return XRT_SUCCESS;
}

static xrt_result_t
pimax_p3c_hmd_get_brightness(struct xrt_device *xdev, float *out_brightness)
{
	int32_t percent = pimax_p3c_hid_get_brightness(pimax_p3c_hmd(xdev)->hid);
	if (percent < 0) {
		return XRT_ERROR_NOT_IMPLEMENTED;
	}

	*out_brightness = (float)percent / 100.0f;

	return XRT_SUCCESS;
}

static xrt_result_t
pimax_p3c_hmd_set_brightness(struct xrt_device *xdev, float brightness, bool relative)
{
	if (!isfinite(brightness)) {
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	// Clamped so the conversion to percent stays in range.
	int32_t percent = (int32_t)lroundf(CLAMP(brightness, -1.0f, 1.0f) * 100.0f);
	if (!pimax_p3c_hid_set_brightness(pimax_p3c_hmd(xdev)->hid, percent, relative)) {
		return XRT_ERROR_USB_COMMAND_FAILED;
	}

	return XRT_SUCCESS;
}


/*
 *
 * 'Exported' functions.
 *
 */

struct xrt_device *
pimax_p3c_hmd_create(struct pimax_p3c_hid *hid, struct xrt_device *tracker)
{
	const struct pimax_p3c_model *model = pimax_p3c_hid_get_model(hid);
	const struct pimax_p3c_optics *optics = model->optics;

	enum u_device_alloc_flags flags =
	    (enum u_device_alloc_flags)(U_DEVICE_ALLOC_HMD | U_DEVICE_ALLOC_TRACKING_NONE);

	struct pimax_p3c_hmd *hmd = U_DEVICE_ALLOCATE(struct pimax_p3c_hmd, flags, PIMAX_P3C_HMD_INPUT_COUNT, 0);
	hmd->log_level = debug_get_log_option_pimax_p3c_log();
	hmd->hid = hid;
	hmd->optics = optics;
	hmd->tracker = tracker;

	u_device_populate_function_pointers(&hmd->base, pimax_p3c_hmd_get_tracked_pose, pimax_p3c_hmd_destroy);

	hmd->base.update_inputs = pimax_p3c_hmd_update_inputs;
	hmd->base.get_view_poses = pimax_p3c_hmd_get_view_poses;
	hmd->base.compute_distortion = pimax_p3c_hmd_compute_distortion;
	hmd->base.get_visibility_mask = pimax_p3c_hmd_get_visibility_mask;
	hmd->base.get_compositor_info = pimax_p3c_hmd_get_compositor_info;
	hmd->base.get_brightness = pimax_p3c_hmd_get_brightness;
	hmd->base.set_brightness = pimax_p3c_hmd_set_brightness;

	hmd->base.name = XRT_DEVICE_PIMAX_P3C;
	hmd->base.device_type = XRT_DEVICE_TYPE_HMD;
	snprintf(hmd->base.str, XRT_DEVICE_NAME_LEN, "%s", model->name);
	const char *serial = pimax_p3c_hid_get_serial(hid);
	if (serial[0] == '\0') {
		serial = tracker != NULL ? tracker->serial : model->name;
	}
	snprintf(hmd->base.serial, XRT_DEVICE_NAME_LEN, "%s", serial);

	hmd->base.inputs[PIMAX_P3C_HMD_INPUT_HEAD_POSE].name = XRT_INPUT_GENERIC_HEAD_POSE;
	hmd->base.inputs[PIMAX_P3C_HMD_INPUT_SYSTEM_CLICK].name = XRT_INPUT_PIMAX_P3C_SYSTEM_CLICK;
	hmd->base.inputs[PIMAX_P3C_HMD_INPUT_VOLUME_UP_CLICK].name = XRT_INPUT_PIMAX_P3C_VOLUME_UP_CLICK;
	hmd->base.inputs[PIMAX_P3C_HMD_INPUT_VOLUME_DOWN_CLICK].name = XRT_INPUT_PIMAX_P3C_VOLUME_DOWN_CLICK;

	struct xrt_hmd_parts *parts = hmd->base.hmd;

	// The two panels lie on their sides, next to each other.
	for (uint32_t i = 0; i < 2; i++) {
		struct xrt_view *view = &parts->views[i];

		view->display.w_pixels = optics->w_pixels;
		view->display.h_pixels = optics->h_pixels;

		view->viewport.x_pixels = i * optics->h_pixels;
		view->viewport.y_pixels = 0;
		view->viewport.w_pixels = optics->h_pixels;
		view->viewport.h_pixels = optics->w_pixels;

		pimax_p3c_distortion_get_fov(optics, i, &parts->distortion.fov[i]);
	}

	parts->views[0].rot = u_device_rotation_right;
	parts->views[1].rot = u_device_rotation_left;

	parts->screens[0].w_pixels = optics->h_pixels * 2;
	parts->screens[0].h_pixels = optics->w_pixels;
	parts->screens[0].nominal_frame_interval_ns = U_TIME_1S_IN_NS / optics->refresh_hz;

	parts->blend_modes[0] = XRT_BLEND_MODE_OPAQUE;
	parts->blend_mode_count = 1;

	parts->distortion.models = XRT_DISTORTION_MODEL_COMPUTE;
	parts->distortion.preferred = XRT_DISTORTION_MODEL_COMPUTE;
	u_distortion_mesh_fill_in_compute(&hmd->base);

	hmd->base.supported.compositor_info = true;
	hmd->base.supported.brightness_control = pimax_p3c_hid_get_brightness(hid) >= 0;

	if (tracker != NULL) {
		hmd->base.tracking_origin = tracker->tracking_origin;
		hmd->base.supported.orientation_tracking = tracker->supported.orientation_tracking;
		hmd->base.supported.position_tracking = tracker->supported.position_tracking;
	} else {
		pimax_p3c_hid_start_orientation(hid);
		hmd->base.supported.orientation_tracking = true;
		PIMAX_P3C_WARN(hmd, "No tracker, the head is tracked in rotation only.");
	}

	u_var_add_root(hmd, hmd->base.str, true);
	u_var_add_log_level(hmd, &hmd->log_level, "Log Level");

	pimax_p3c_hid_wait_for_display(hid);

	return &hmd->base;
}
