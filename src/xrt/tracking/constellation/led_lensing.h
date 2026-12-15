// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  C API for LED lensing, for code outside the non-linear optimizer.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup tracking
 */

#pragma once

#include "xrt/xrt_defines.h"

#include "tracking/t_constellation.h"


#ifdef __cplusplus
extern "C" {
#endif

/*!
 * The offset from an LED to where its blob centroid appears, in the camera frame.
 *
 * @param lensing    The LED's lensing model.
 * @param T_cam_led  The LED position, in the camera frame.
 * @param N_cam_led  The LED normal (unit length), in the camera frame.
 */
struct xrt_vec3
led_lensing_offset(const struct t_constellation_led_lensing *lensing,
                   const struct xrt_vec3 *T_cam_led,
                   const struct xrt_vec3 *N_cam_led);

/*!
 * Transforms an LED into the camera frame, at the position its blob centroid appears.
 *
 * @param T_cam_model    The model's pose in the camera frame.
 * @param point          The LED.
 * @param out_T_cam_led  The apparent LED position, in the camera frame.
 */
void
led_lensing_transform_point(const struct xrt_pose *T_cam_model,
                            const struct t_constellation_led_point *point,
                            struct xrt_vec3 *out_T_cam_led);

/*!
 * @copydoc led_lensing_transform_point
 *
 * Takes a tracker LED directly, rather than an LED point.
 */
static inline void
led_lensing_transform_led(const struct xrt_pose *T_cam_model,
                          const struct t_constellation_tracker_led *led,
                          struct xrt_vec3 *out_T_cam_led)
{
	struct t_constellation_led_point point = t_constellation_tracker_led_get_point(led);
	led_lensing_transform_point(T_cam_model, &point, out_T_cam_led);
}

#ifdef __cplusplus
}
#endif
