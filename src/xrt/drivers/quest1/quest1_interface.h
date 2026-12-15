// Copyright 2026, Quest 1 Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface to the Quest 1 driver (head pose from the Quest 1 pose daemon).
 * @ingroup drv_quest1
 */

#pragma once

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
 * Creates one Touch controller (oculus/touch_controller) fed by the pose daemon. device_type is
 * XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER or XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER; the controller
 * shares the head's tracking origin.
 *
 * @ingroup drv_quest1
 */
struct xrt_device *
quest1_controller_create(struct xrt_device *head, enum xrt_device_type device_type);

#ifdef __cplusplus
}
#endif
