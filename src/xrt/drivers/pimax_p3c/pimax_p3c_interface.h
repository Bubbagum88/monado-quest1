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
 * @dir drivers/pimax_p3c
 *
 * @brief @ref drv_pimax_p3c files.
 */


#ifdef __cplusplus
}
#endif
