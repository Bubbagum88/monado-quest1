// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  LED lensing, templated so it can run inside autodiff residuals.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup tracking
 */

#pragma once

#include "tracking/t_constellation.h"

#include <Eigen/Core>
#include <Eigen/Geometry>


namespace xrt::tracking::constellation::optimizer {

//! Where `1 - cos(theta)` stops growing, the lensing is not modelled past this.
constexpr double kLensingMaxU = 1.2;

/*!
 * The offset from an LED to where its blob centroid appears, in the camera frame.
 *
 * @param lensing    The LED's lensing model.
 * @param T_cam_led  The LED position, in the camera frame.
 * @param N_cam_led  The LED normal (unit length), in the camera frame.
 */
template <typename T>
inline Eigen::Vector3<T>
lensingOffset(const t_constellation_led_lensing &lensing,
              const Eigen::Vector3<T> &T_cam_led,
              const Eigen::Vector3<T> &N_cam_led)
{
	const Eigen::Vector3<T> zero = Eigen::Vector3<T>::Zero();

	if (lensing.num_coefficients == 0) {
		return zero;
	}

	const T dist_sq = T_cam_led.squaredNorm();
	if (!(dist_sq > T(0))) {
		return zero;
	}

	// The ray from the camera to the LED, and how dead on the LED is to the camera.
	const Eigen::Vector3<T> view = T_cam_led / sqrt(dist_sq);
	const T cos_theta = -N_cam_led.dot(view);
	if (!(cos_theta < T(1))) {
		return zero;
	}

	// The normal with its view-ray component removed, the direction the centroid moves in.
	const Eigen::Vector3<T> tangent = N_cam_led + cos_theta * view;
	const T tangent_sq = tangent.squaredNorm();
	if (!(tangent_sq > T(1e-18))) {
		return zero;
	}

	T u = T(1) - cos_theta;
	if (u > T(kLensingMaxU)) {
		u = T(kLensingMaxU);
	}

	T d = T(0);
	for (uint32_t i = 0; i < lensing.num_coefficients; i++) {
		d = d * u + T(lensing.coefficients[i]);
	}
	d *= u;

	return tangent * (d / sqrt(tangent_sq));
}

/*!
 * Transforms an LED into the camera frame, at the position its blob centroid appears.
 *
 * @param Q_cam_model  The model's orientation in the camera frame.
 * @param T_cam_model  The model's position in the camera frame.
 * @param point        The LED.
 */
template <typename T>
inline Eigen::Vector3<T>
transformLedPoint(const Eigen::Quaternion<T> &Q_cam_model,
                  const Eigen::Vector3<T> &T_cam_model,
                  const t_constellation_led_point &point)
{
	const Eigen::Vector3<T> T_model_led(T(point.position.x), T(point.position.y), T(point.position.z));
	const Eigen::Vector3<T> T_cam_led = Q_cam_model * T_model_led + T_cam_model;

	if (point.lensing.num_coefficients == 0) {
		return T_cam_led;
	}

	const Eigen::Vector3<T> N_model_led(T(point.normal.x), T(point.normal.y), T(point.normal.z));
	return T_cam_led + lensingOffset<T>(point.lensing, T_cam_led, Q_cam_model * N_model_led);
}

} // namespace xrt::tracking::constellation::optimizer
