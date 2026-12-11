// Copyright 2026, Finn Zeruhn
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pimax P3C board.
 * @author Finn Zeruhn <fzeruhn@icloud.com>
 * @ingroup drv_pimax_p3c
 */

#pragma once

#include "xrt/xrt_compiler.h"

#ifdef __cplusplus
extern "C" {
#endif


struct xrt_space_relation;
struct pimax_p3c_optics;
struct pimax_p3c_hid;

struct pimax_p3c_model
{
	const char *name;

	uint16_t board_pid;

	//! Stays on USB while the board comes and goes.
	uint16_t display_pid;

	//! Not removable: a headset reporting none is faulty.
	bool faceplate_built_in;

	const struct pimax_p3c_optics *optics;
};

enum pimax_p3c_button
{
	PIMAX_P3C_BUTTON_SYSTEM = 1 << 0,
	PIMAX_P3C_BUTTON_VOLUME_UP = 1 << 1,
	PIMAX_P3C_BUTTON_VOLUME_DOWN = 1 << 2,
};

/*!
 * Sleeps until PIMAX_P3C_DISPLAY_SLEEP_MS after the heartbeat's start, so the panels are up.
 *
 * @note The compositor should wait for the displays instead.
 */
void
pimax_p3c_hid_wait_for_display(struct pimax_p3c_hid *hid);

const struct pimax_p3c_model *
pimax_p3c_hid_get_model(struct pimax_p3c_hid *hid);

//! The headset's serial number, empty if it did not give one.
const char *
pimax_p3c_hid_get_serial(struct pimax_p3c_hid *hid);

//! Meters, 0 until known.
float
pimax_p3c_hid_get_ipd(struct pimax_p3c_hid *hid);

//! @ref pimax_p3c_button bits.
uint32_t
pimax_p3c_hid_get_buttons(struct pimax_p3c_hid *hid);

//! Starts fusing the IMU's samples into an orientation, call before pimax_p3c_hid_get_orientation().
void
pimax_p3c_hid_start_orientation(struct pimax_p3c_hid *hid);

//! Predicted for the time given. Once the samples stop coming, the last orientation, no longer flagged as tracked.
void
pimax_p3c_hid_get_orientation(struct pimax_p3c_hid *hid,
                              int64_t at_timestamp_ns,
                              struct xrt_space_relation *out_relation);

//! The panels' brightness in percent, -1 if the headset did not give it.
int32_t
pimax_p3c_hid_get_brightness(struct pimax_p3c_hid *hid);

/*!
 * Applies a panel brightness in percent, or adds @p percent to the current one if @p relative, clamped to what the
 * panels take, and stores it on the board, which applies it the next time the panels come on. False if it could not
 * be sent or the brightness is not known.
 */
bool
pimax_p3c_hid_set_brightness(struct pimax_p3c_hid *hid, int32_t percent, bool relative);


#ifdef __cplusplus
}
#endif
