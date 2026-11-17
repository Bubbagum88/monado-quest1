// Copyright 2026, Finn Zeruhn
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface to the Pimax P3C driver.
 * @author Finn Zeruhn <fzeruhn@icloud.com>
 * @ingroup drv_pimax_p3c
 */

#pragma once

#include "xrt/xrt_compiler.h"

#ifdef __cplusplus
extern "C" {
#endif


/*!
 * @defgroup drv_pimax_p3c Pimax P3C driver
 * @ingroup drv
 *
 * @brief Pimax P3C headsets (Dream Air).
 */

struct xrt_prober;
struct xrt_device;
struct pimax_p3c_hid;

//! True if a supported headset is on USB.
bool
pimax_p3c_hid_is_present(struct xrt_prober *xp);

//! Starts the heartbeat, which turns the displays on. NULL if the board cannot be opened.
struct pimax_p3c_hid *
pimax_p3c_hid_create(struct xrt_prober *xp);

void
pimax_p3c_hid_destroy(struct pimax_p3c_hid **hid_ptr);

//! False if the headset reports that its Lighthouse faceplate is off.
bool
pimax_p3c_hid_has_faceplate(struct pimax_p3c_hid *hid);

/*!
 * The head device, created once the displays have had time to come up. It takes @p hid and @p tracker and destroys
 * them with itself.
 *
 * The head pose is that of @p tracker. Without one the board's IMU tracks the head's rotation.
 */
struct xrt_device *
pimax_p3c_hmd_create(struct pimax_p3c_hid *hid, struct xrt_device *tracker);

/*!
 * @dir drivers/pimax_p3c
 *
 * @brief @ref drv_pimax_p3c files.
 */


#ifdef __cplusplus
}
#endif
