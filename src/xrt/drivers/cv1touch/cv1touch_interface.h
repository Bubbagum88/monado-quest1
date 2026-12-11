// Copyright 2026, michaelkrauty
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface to the cv1touchd Rift CV1 Touch controller driver.
 * @author Michael Krautkramer
 * @ingroup drv_cv1touch
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct xrt_device;

/*!
 * @defgroup drv_cv1touch cv1touch driver
 * @ingroup drv
 *
 * @brief Oculus Rift CV1 Touch controllers tracked by cv1touchd, read from its
 * shared memory, with haptics sent to its control socket.
 */

/*!
 * Whether the cv1touch driver is enabled (XRT_CV1TOUCH_ENABLE) and a live
 * cv1touchd shared memory segment is present.
 *
 * @ingroup drv_cv1touch
 */
bool
cv1touch_is_running(void);

/*!
 * Create the left and right controllers if the driver is enabled and cv1touchd
 * is running.
 *
 * Reads the shared memory object named by CV1TOUCH_SHM_NAME, default
 * "/cv1touch". The controllers share a tracking origin of their own, the
 * cv1touch world frame.
 *
 * @param[out] out_xdevs Left then right controller.
 * @return Number of devices created: 2, or 0 when disabled or cv1touchd is not running.
 * @ingroup drv_cv1touch
 */
uint32_t
cv1touch_create_devices(struct xrt_device *out_xdevs[2]);

/*!
 * @dir drivers/cv1touch
 *
 * @brief @ref drv_cv1touch files.
 */


#ifdef __cplusplus
}
#endif
