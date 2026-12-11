// Copyright 2026, Finn Zeruhn
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pimax P3C panels and lens distortion.
 * @author Finn Zeruhn <fzeruhn@icloud.com>
 * @ingroup drv_pimax_p3c
 */

#pragma once

#include "xrt/xrt_defines.h"

#ifdef __cplusplus
extern "C" {
#endif


struct pimax_p3c_lens;

struct pimax_p3c_optics
{
	//! Size of each eye's panel, upright.
	uint32_t w_pixels;
	uint32_t h_pixels;

	uint32_t refresh_hz;

	//! Lines per frame of the video mode.
	uint32_t lines_total;

	//! First pixel out to the middle of the first row's lit time.
	int64_t first_pixel_out_to_photons_ns;

	const struct pimax_p3c_lens *lens;
};

extern const struct pimax_p3c_optics pimax_p3c_optics_dream_air;

//! The view's field of view, widened to reach the panel's corners.
void
pimax_p3c_distortion_get_fov(const struct pimax_p3c_optics *optics, uint32_t view, struct xrt_fov *out_fov);

//! The view's orientation in the head, along its lens axis.
void
pimax_p3c_distortion_get_view_orientation(const struct pimax_p3c_optics *optics,
                                          uint32_t view,
                                          struct xrt_quat *out_orientation);

//! The image UV to sample for each colour channel at a panel UV, for @ref xrt_device::compute_distortion.
void
pimax_p3c_distortion_compute(
    const struct pimax_p3c_optics *optics, uint32_t view, float u, float v, struct xrt_uv_triplet *out_result);


#ifdef __cplusplus
}
#endif
