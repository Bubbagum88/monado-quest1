// Copyright 2026, Finn Zeruhn
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Builder for Pimax P3C headsets.
 * @author Finn Zeruhn <fzeruhn@icloud.com>
 * @ingroup xrt_iface
 */

#include "xrt/xrt_config_drivers.h"
#include "xrt/xrt_device.h"
#include "xrt/xrt_prober.h"
#include "xrt/xrt_system.h"

#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_system_helpers.h"
#include "util/u_trace_marker.h"

#include "target_builder_helpers.h"
#include "target_builder_interface.h"

#include "pimax_p3c/pimax_p3c_interface.h"

#ifdef XRT_BUILD_DRIVER_STEAMVR_LIGHTHOUSE
#include "steamvr_lh/steamvr_lh_interface.h"
#endif


/*
 *
 * Misc stuff.
 *
 */

#ifdef XRT_BUILD_DRIVER_STEAMVR_LIGHTHOUSE
DEBUG_GET_ONCE_LOG_OPTION(pimax_p3c_log, "PIMAX_P3C_LOG", U_LOGGING_WARN)
DEBUG_GET_ONCE_BOOL_OPTION(steamvr_enable, "STEAMVR_LH_ENABLE", false)

#define PIMAX_P3C_INFO(...) U_LOG_IFL_I(debug_get_log_option_pimax_p3c_log(), __VA_ARGS__)
#define PIMAX_P3C_WARN(...) U_LOG_IFL_W(debug_get_log_option_pimax_p3c_log(), __VA_ARGS__)
#endif

static const char *driver_list[] = {
    "pimax_p3c",
#ifdef XRT_BUILD_DRIVER_STEAMVR_LIGHTHOUSE
    "steamvr_lh",
#endif
};


/*
 *
 * Member functions.
 *
 */

static xrt_result_t
pimax_p3c_estimate_system(struct xrt_builder *xb,
                          cJSON *config,
                          struct xrt_prober *xp,
                          struct xrt_builder_estimate *estimate)
{
	U_ZERO(estimate);

	estimate->certain.head = pimax_p3c_hid_is_present(xp);

	return XRT_SUCCESS;
}

static xrt_result_t
pimax_p3c_open_system_impl(struct xrt_builder *xb,
                           cJSON *config,
                           struct xrt_prober *xp,
                           struct xrt_tracking_origin *origin,
                           struct xrt_system_devices *xsysd,
                           struct xrt_frame_context *xfctx,
                           struct t_builder_options *tbo)
{
	DRV_TRACE_MARKER();

	// The board first: the displays come up and the faceplate is switched on while Lighthouse is discovered.
	struct pimax_p3c_hid *hid = pimax_p3c_hid_create(xp);
	if (hid == NULL) {
		return XRT_ERROR_DEVICE_CREATION_FAILED;
	}

#ifdef XRT_BUILD_DRIVER_STEAMVR_LIGHTHOUSE
	if (!pimax_p3c_hid_has_faceplate(hid)) {
		PIMAX_P3C_INFO("The headset has no Lighthouse faceplate on.");
	} else if (!debug_get_bool_option_steamvr_enable()) {
		PIMAX_P3C_WARN("Lighthouse tracking needs STEAMVR_LH_ENABLE=1.");
	} else if (steamvr_lh_create_devices(xp, xsysd) != XRT_SUCCESS) {
		PIMAX_P3C_WARN("The SteamVR Lighthouse driver did not start.");
	}
#endif

	// The head takes the place of the Lighthouse device that tracks it.
	struct xrt_device *tracker = NULL;
	size_t head_index = xsysd->static_xdev_count;
	for (size_t i = 0; i < xsysd->static_xdev_count; i++) {
		if (xsysd->static_xdevs[i]->device_type == XRT_DEVICE_TYPE_HMD) {
			tracker = xsysd->static_xdevs[i];
			head_index = i;
			break;
		}
	}

	struct xrt_device *head_xdev = pimax_p3c_hmd_create(hid, tracker);

	xsysd->static_xdevs[head_index] = head_xdev;
	if (tracker == NULL) {
		xsysd->static_xdev_count++;
	}

	int head, eyes, face, left, right, gamepad;
	u_device_assign_xdev_roles(xsysd->static_xdevs, xsysd->static_xdev_count, &head, &eyes, &face, &left, &right,
	                           &gamepad);

#define SET_HT_ROLES(SRC)                                                                                              \
	tbo->hand_tracking.SRC.left = u_system_devices_get_ht_device_##SRC##_left(xsysd);                              \
	tbo->hand_tracking.SRC.right = u_system_devices_get_ht_device_##SRC##_right(xsysd);
	SET_HT_ROLES(unobstructed)
	SET_HT_ROLES(conforming)
#undef SET_HT_ROLES

	tbo->head = head_xdev;

	if (left != XRT_DEVICE_ROLE_UNASSIGNED) {
		tbo->left = xsysd->static_xdevs[left];
	}
	if (right != XRT_DEVICE_ROLE_UNASSIGNED) {
		tbo->right = xsysd->static_xdevs[right];
	}
	if (gamepad != XRT_DEVICE_ROLE_UNASSIGNED) {
		tbo->gamepad = xsysd->static_xdevs[gamepad];
	}

	// Lighthouse tracks in the stage space.
	if (tracker != NULL) {
		tbo->T_stage_local = (struct xrt_pose)XRT_POSE_IDENTITY;
	}

	return XRT_SUCCESS;
}

static void
pimax_p3c_destroy(struct xrt_builder *xb)
{
	free(xb);
}


/*
 *
 * 'Exported' functions.
 *
 */

struct xrt_builder *
t_builder_pimax_p3c_create(void)
{
	struct t_builder *tb = U_TYPED_CALLOC(struct t_builder);

	// xrt_builder fields.
	tb->base.estimate_system = pimax_p3c_estimate_system;
	tb->base.open_system = t_builder_open_system_static_roles;
	tb->base.destroy = pimax_p3c_destroy;
	tb->base.identifier = "pimax_p3c";
	tb->base.name = "Pimax P3C (Dream Air)";
	tb->base.driver_identifiers = driver_list;
	tb->base.driver_identifier_count = ARRAY_SIZE(driver_list);

	// t_builder fields.
	tb->open_system_static_roles = pimax_p3c_open_system_impl;

	return &tb->base;
}
