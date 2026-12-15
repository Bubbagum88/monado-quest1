// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  C API for LED lensing, wrapping the templated implementation.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup tracking
 */

#include "math/m_eigen_interop.hpp"

#include "led_lensing.h"
#include "optimizer/led_lensing.hpp"


using namespace xrt::auxiliary::math;
using namespace xrt::tracking::constellation::optimizer;

extern "C" struct xrt_vec3
led_lensing_offset(const struct t_constellation_led_lensing *lensing,
                   const struct xrt_vec3 *T_cam_led,
                   const struct xrt_vec3 *N_cam_led)
{
	struct xrt_vec3 out;
	map_vec3(out) = lensingOffset<float>(*lensing, map_vec3(*T_cam_led), map_vec3(*N_cam_led));
	return out;
}

extern "C" void
led_lensing_transform_point(const struct xrt_pose *T_cam_model,
                            const struct t_constellation_led_point *point,
                            struct xrt_vec3 *out_T_cam_led)
{
	map_vec3(*out_T_cam_led) =
	    transformLedPoint<float>(map_quat(T_cam_model->orientation), map_vec3(T_cam_model->position), *point);
}
