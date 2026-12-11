// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Header defining the constellation tracker parameters and functions.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup xrt_iface
 */

#pragma once

#include "xrt/xrt_tracking.h"

#include "tracking/t_constellation.h"

#include "tracking/t_tracking.h"


#ifdef __cplusplus
extern "C" {
#endif

#define XRT_CONSTELLATION_MAX_TRACKING_MOSAICS (1)

struct t_constellation_tracker;

/*!
 * @public @memberof t_constellation_tracker

 * A constellation tracker camera is a single camera that the constellation tracker will use to track devices. The
 * constellation tracker will provide the blob sink for this camera.
 */
struct t_constellation_tracker_camera
{
	//! The calibration for this camera
	struct t_camera_calibration calibration;

	//! The position of this camera, in the mosaic's tracking origin.
	struct xrt_pose pose_in_origin;
	/*
	 * Whether this camera has a concrete pose in the tracking origin, or if we don't know the current position and
	 * need to compute it.
	 */
	bool has_concrete_pose;

	/*!
	 * The blob sink for this camera, this is an out parameter filled in by the constellation tracker, and you are
	 * expected to pass this to your blobwatch implementation.
	 */
	struct t_blob_sink *blob_sink;
};

/*!
 * @public @memberof t_constellation_tracker
 *
 * A constellation tracker camera mosaic is a set of cameras that may or may not be physically attached, but
 * importantly, they all fire at the same time and are synchronized with each other.
 */
struct t_constellation_tracker_camera_mosaic
{
	/*
	 * The constellation tracking source for this mosaic, if any. This is used as the origin of any cameras in the
	 * mosaic.
	 */
	struct t_constellation_tracker_tracking_source *tracking_origin;

	//! The cameras in this mosaic, with their blob sinks filled in by the constellation tracker.
	struct t_constellation_tracker_camera cameras[XRT_TRACKING_MAX_FRAME_SOURCES];
	//! The number of cameras in this mosaic.
	size_t num_cameras;
};

struct t_constellation_tracker_device_fusion_params
{
	/*!
	 * The calibration details for the pushed IMU samples.
	 */
	struct xrt_imu_noise_calibration imu_calibration;

	/*!
	 * How strongly to anchor the IMU->Model orientation to identity.
	 *
	 * This is counted in radians from identity, with 1.0 meaning an SO(3) error of
	 * 1 radian corresponds to a residual of 1.0.
	 *
	 * A value of 0 means no anchor.
	 */
	float imu_orientation_anchor_rad;
};

/*!
 * @public @memberof t_constellation_tracker
 *
 * Parameters for adding a device to the constellation tracker.
 */
struct t_constellation_tracker_device_params
{
	//! The constellation pattern for this device.
	struct t_constellation_tracker_led_model led_model;

	/*!
	 * The IMU sink for this device. This pointer is filled in by the constellation tracker. After adding the device
	 * to the constellation tracker, drivers should send IMU samples to this sink.
	 */
	struct xrt_imu_sink *imu_sink;
	/*!
	 * The parameters to pass to the sensor fusion.
	 */
	struct t_constellation_tracker_device_fusion_params fusion_params;
};

enum t_constellation_tracker_flags
{
	T_CONSTELLATION_TRACKER_FLAGS_NONE = 0,
	/*!
	 * Whether the constellation tracker should be deterministic.
	 * Turn this on if you require consistent results, at the cost of performance.
	 */
	T_CONSTELLATION_TRACKER_FLAGS_DETERMINISTIC = 1 << 0,
};

/*!
 * @public @memberof t_constellation_tracker
 */
struct t_constellation_tracker_params
{
	//! Flags for the constellation tracker, see t_constellation_tracker_flags
	enum t_constellation_tracker_flags flags;
	struct t_constellation_tracker_camera_mosaic mosaics[XRT_CONSTELLATION_MAX_TRACKING_MOSAICS];
	size_t num_mosaics;
};

/*!
 * @public @memberof t_constellation_tracker
 *
 * The solve path that was taken for a particular solve.
 */
enum t_constellation_tracker_solve_type
{
	CONSTELLATION_SOLVE_TYPE_INVALID,

	//! The predicted prior of the pose matched the watched blobs (tight error bounds, requires less LEDs).
	CONSTELLATION_SOLVE_TYPE_PREDICTED_PRIOR_TIGHT,
	//! The predicted prior of the pose matched the watched blobs (loose error bounds, requires more LEDs).
	CONSTELLATION_SOLVE_TYPE_PREDICTED_PRIOR_LOOSE,
	//! The blob labels from the blobwatch were accepted.
	CONSTELLATION_SOLVE_TYPE_BLOB_LABELS,
	//! The last known pose of the device was tried and succeeded.
	CONSTELLATION_SOLVE_TYPE_LAST_KNOWN_POSE,
	//! A shallow search for valid poses on the watched blobs produced an accepted pose.
	CONSTELLATION_SOLVE_TYPE_SHALLOW_CORRESPONDENCE_SEARCH,
	//! A deep search for valid poses on the watched blobs produced an accepted pose.
	CONSTELLATION_SOLVE_TYPE_DEEP_CORRESPONDENCE_SEARCH,

	//! No solve. After doing RANSAC/optimization no blobs matched.
	CONSTELLATION_SOLVE_TYPE_NO_BLOBS_AFTER_RANSAC,
	//! No solve. It was seen too recently for a slow search to be attempted.
	CONSTELLATION_SOLVE_TYPE_NO_SOLVE_SLOW_SKIPPED_SEEN_BY_OTHER_CAMERA,
	//! No solve. A deep search is delayed until shallow fails for too long.
	CONSTELLATION_SOLVE_TYPE_NO_SOLVE_DELAYED_DEEP,
	//! No solve. All slow recovery strategies failed.
	CONSTELLATION_SOLVE_TYPE_NO_SOLVE,

	CONSTELLATION_SOLVE_TYPE_COUNT,
};

/*!
 * @public @memberof t_constellation_tracker
 */
int
t_constellation_tracker_create(struct xrt_frame_context *xfctx,
                               struct t_constellation_tracker_params *params,
                               struct t_constellation_tracker **out_tracker);

int
t_constellation_tracker_add_device(struct t_constellation_tracker *tracker,
                                   struct t_constellation_tracker_device_params *params,
                                   struct t_constellation_tracker_device *device,
                                   t_constellation_device_id_t *out_device_id);

int
t_constellation_tracker_remove_device(struct t_constellation_tracker *tracker, t_constellation_device_id_t device);

struct xrt_tracking_origin *
t_constellation_tracker_get_tracking_origin(struct t_constellation_tracker *tracker);

int
t_constellation_tracker_get_tracked_pose(struct t_constellation_tracker *tracker,
                                         t_constellation_device_id_t device,
                                         timepoint_ns when_ns,
                                         struct xrt_space_relation *out_relation);

#ifdef __cplusplus
}
#endif
