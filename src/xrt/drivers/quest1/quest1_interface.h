// Copyright 2026, Quest 1 Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface to the Quest 1 driver (head pose from the Quest 1 pose daemon).
 * @ingroup drv_quest1
 */

#pragma once

#include <stdbool.h>

#include <stddef.h>
#include "xrt/xrt_device.h"

struct q1track_shm;
#ifdef __cplusplus
extern "C" {
#endif

/*!
 * @defgroup drv_quest1 Quest 1 driver
 * @ingroup drv
 *
 * Head tracking for the Oculus Quest 1 running LineageOS. Poses come from Meta's trackingservice
 * through a separate root daemon and a shared-memory file (quest1_track_shm.h). Display geometry
 * and lens distortion are Meta's Quest 1 defaults (CatmullRom10).
 */

/*!
 * True if the pose daemon's shared-memory file exists and holds our magic, so the builder only
 * offers this driver on a Quest 1 whose daemon runs.
 *
 * @ingroup drv_quest1
 */
bool
quest1_detect(void);

/*!
 * Creates the HMD device. Returns NULL if the shared memory cannot be mapped.
 *
 * @ingroup drv_quest1
 */
struct xrt_device *
quest1_hmd_create(void);

/*!
 * Maps the daemon's shared-memory file read-only (NULL if absent or wrong magic/version). The caller
 * munmaps it with the size written to out_size.
 *
 * @ingroup drv_quest1
 */
const struct q1track_shm *
quest1_map_shm(size_t *out_size);

/*!
 * Recenter: makes the head's current heading and floor position (x, z) the origin, for the head and the
 * controllers alike. Meta's tracking space has its origin where tracking started; this is what the Oculus
 * button held for one second does on a Quest.
 *
 * @ingroup drv_quest1
 */
void
quest1_recenter_now(const struct q1track_shm *shm);

//! Applies the recenter to a pose and its velocities (identity until the first recenter).
void
quest1_recenter_apply(struct xrt_space_relation *rel);

//! Call with the right controller's button mask each time it is read: a one second hold of the Oculus
//! button (bit 1) recenters.
void
quest1_recenter_poll(const struct q1track_shm *shm, uint32_t right_buttons, int64_t now_ns);

struct xrt_session_event_sink;

//! Sink that broadcasts to every session; a recenter pushes REFERENCE_SPACE_CHANGE_PENDING through it.
void
quest1_set_event_sink(struct xrt_session_event_sink *broadcast);

/*!
 * Creates one Touch controller (oculus/touch_controller) fed by the pose daemon. device_type is
 * XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER or XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER; the controller
 * shares the head's tracking origin.
 *
 * @ingroup drv_quest1
 */
struct xrt_device *
quest1_controller_create(struct xrt_device *head, enum xrt_device_type device_type);

//! Playspace: reads shell commands (Q1TRACK_PLAYSPACE_CMD_PATH) at most every 250 ms.
void
quest1_playspace_poll(int64_t now_ns);

//! Largest centred STAGE rectangle inside the boundary (sides >= 3 ft); false when there is none.
bool
quest1_playspace_bounds(float *out_width, float *out_depth);

//! One device's raw (pre-recenter) floor position for the boundary trigger (device: enum q1g_device).
void
quest1_guardian_device(int device, float raw_x, float raw_z, bool tracked);

#ifdef __cplusplus
}
#endif
