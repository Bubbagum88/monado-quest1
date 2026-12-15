// Copyright 2026, Quest 1 Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface to the Quest 1 driver (head pose from the Quest 1 pose daemon).
 * @ingroup drv_quest1
 */

#pragma once

#include "xrt/xrt_device.h"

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

#ifdef __cplusplus
}
#endif
