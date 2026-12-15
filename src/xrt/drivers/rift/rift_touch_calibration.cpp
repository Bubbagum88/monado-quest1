// Copyright 2025, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Code to parse and handle the Rift Touch configuration data.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup drv_rift
 */

#include "util/u_json.hpp"
#include "util/u_logging.h"
#include "util/u_debug.h"
#include "util/u_time.h"

#include "math/m_api.h"
#include "math/m_vec3.h"

#include "rift_internal.h"

#include <string.h>
#include <math.h>


using xrt::auxiliary::util::json::JSONNode;


extern "C" bool
rift_touch_calibration_parse(const char *calibration_data,
                             size_t calibration_size,
                             struct rift_touch_controller_calibration *out_calibration)
{
	memset(out_calibration, 0, sizeof(*out_calibration));

	try {
		JSONNode root{std::string{calibration_data, calibration_size}};
		if (root.isInvalid()) {
			U_LOG_E("Failed to parse JSON config data.");
			return false;
		}

		auto tracked_object = root["TrackedObject"];

		if (tracked_object["JsonVersion"].asInt() != 2) {
			U_LOG_E("Unsupported JSON version %d", tracked_object["JsonVersion"].asInt());
			return false;
		}

		out_calibration->joy_x_range[0] = static_cast<uint16_t>(tracked_object["JoyXRangeMin"].asInt());
		out_calibration->joy_x_range[1] = static_cast<uint16_t>(tracked_object["JoyXRangeMax"].asInt());
		out_calibration->joy_x_dead[0] = static_cast<uint16_t>(tracked_object["JoyXDeadMin"].asInt());
		out_calibration->joy_x_dead[1] = static_cast<uint16_t>(tracked_object["JoyXDeadMax"].asInt());

		out_calibration->joy_y_range[0] = static_cast<uint16_t>(tracked_object["JoyYRangeMin"].asInt());
		out_calibration->joy_y_range[1] = static_cast<uint16_t>(tracked_object["JoyYRangeMax"].asInt());
		out_calibration->joy_y_dead[0] = static_cast<uint16_t>(tracked_object["JoyYDeadMin"].asInt());
		out_calibration->joy_y_dead[1] = static_cast<uint16_t>(tracked_object["JoyYDeadMax"].asInt());

		out_calibration->trigger_range[0] = static_cast<uint16_t>(tracked_object["TriggerMinRange"].asInt());
		out_calibration->trigger_range[1] = static_cast<uint16_t>(tracked_object["TriggerMidRange"].asInt());
		out_calibration->trigger_range[2] = static_cast<uint16_t>(tracked_object["TriggerMaxRange"].asInt());

		out_calibration->middle_range[0] = static_cast<uint16_t>(tracked_object["MiddleMinRange"].asInt());
		out_calibration->middle_range[1] = static_cast<uint16_t>(tracked_object["MiddleMidRange"].asInt());
		out_calibration->middle_range[2] = static_cast<uint16_t>(tracked_object["MiddleMaxRange"].asInt());
		out_calibration->middle_flipped = tracked_object["MiddleFlipped"].asBool();

		auto cap_sense_min = tracked_object["CapSenseMin"];
		auto cap_sense_touch = tracked_object["CapSenseTouch"];
		for (int i = 0; i < 8; i++) {
			out_calibration->cap_sense_min[i] = static_cast<uint16_t>(cap_sense_min[i].asInt());
			out_calibration->cap_sense_touch[i] = static_cast<uint16_t>(cap_sense_touch[i].asInt());
		}

		auto gyro_calibration_array = tracked_object["GyroCalibration"];
		for (int i = 0; i < 9; i++) {
			out_calibration->gyro_calibration[i / 3][i % 3] = gyro_calibration_array[i].asDouble();
		}
		out_calibration->gyro_offset.x = gyro_calibration_array[9 + 0].asDouble();
		out_calibration->gyro_offset.y = gyro_calibration_array[9 + 1].asDouble();
		out_calibration->gyro_offset.z = gyro_calibration_array[9 + 2].asDouble();

		auto accel_calibration_array = tracked_object["AccCalibration"];
		for (int i = 0; i < 9; i++) {
			out_calibration->accel_calibration[i / 3][i % 3] = accel_calibration_array[i].asDouble();
		}
		out_calibration->accel_offset.x = accel_calibration_array[9 + 0].asDouble();
		out_calibration->accel_offset.y = accel_calibration_array[9 + 1].asDouble();
		out_calibration->accel_offset.z = accel_calibration_array[9 + 2].asDouble();

		auto imu_position_array = tracked_object["ImuPosition"];
		out_calibration->T_model_imu.x = imu_position_array[0].asDouble();
		out_calibration->T_model_imu.y = imu_position_array[1].asDouble();
		out_calibration->T_model_imu.z = imu_position_array[2].asDouble();

		/*
		 * The lensing models, "ModelN": [num_coefficients, c0, c1, ...], each LED picks one by index. We
		 * only take models we can hold, an LED with any other model is left without lensing.
		 */
		auto lensing_models = tracked_object["Lensing"];

		auto leds = tracked_object["ModelPoints"];
		out_calibration->num_leds = leds.asObject().size();
		out_calibration->leds =
		    U_TYPED_ARRAY_CALLOC(struct rift_touch_controller_led, out_calibration->num_leds);

		for (size_t i = 0; i < out_calibration->num_leds; i++) {
			auto led_object = leds["Point" + std::to_string(i)];

			auto &led = out_calibration->leds[i];

			led.position.x = led_object[0].asDouble();
			led.position.y = led_object[1].asDouble();
			led.position.z = led_object[2].asDouble();

			led.normal.x = led_object[3].asDouble();
			led.normal.y = led_object[4].asDouble();
			led.normal.z = led_object[5].asDouble();

			led.loose_angle_rad = DEG_TO_RAD(led_object[6].asDouble());
			led.tight_angle_rad = DEG_TO_RAD(led_object[7].asDouble());

			led.lensing_model = led_object[8].asInt(-1);
			led.lensing = {};

			if (led.lensing_model >= 0 && lensing_models.isObject()) {
				auto model = lensing_models["Model" + std::to_string(led.lensing_model)];
				const int num_coefficients = model[0].asInt(0);

				if (num_coefficients > 0 &&
				    num_coefficients <= T_CONSTELLATION_LED_LENSING_MAX_COEFFICIENTS) {
					led.lensing.num_coefficients = static_cast<uint32_t>(num_coefficients);
					for (int c = 0; c < num_coefficients; c++) {
						led.lensing.coefficients[c] =
						    static_cast<float>(model[c + 1].asDouble());
					}
				} else {
					U_LOG_W("LED %zu uses lensing model %d with %d coefficients, ignoring it", i,
					        led.lensing_model, num_coefficients);
				}
			}
		}
	} catch (const std::exception &e) {
		U_LOG_E("Exception while parsing touch controller calibration JSON: %s", e.what());
		return false;
	}

	out_calibration->tracker_led_model = {
	    .leds = U_TYPED_ARRAY_CALLOC(t_constellation_tracker_led, out_calibration->num_leds),
	    .led_count = static_cast<uint32_t>(out_calibration->num_leds),
	    .match_parameters =
	        {
	            .min_leds_for_correspondence_search_without_prior = 7,
	            .min_leds_for_correspondence_search_with_prior = 5,
	        },
	    // No special visibility function
	    .compute_led_visibility = nullptr,
	};

	for (uint32_t i = 0; i < out_calibration->num_leds; i++) {
		const auto &json_led = out_calibration->leds[i];
		auto &tracker_led = out_calibration->tracker_led_model.leds[i];

		tracker_led = {
		    .position = m_vec3_sub(json_led.position, out_calibration->T_model_imu),
		    .normal = json_led.normal,
		    // 5mm
		    .radius_m = 0.005f,
		    //! @todo: we might want to consider splitting it in two like oculus has
		    .visibility_angle = json_led.tight_angle_rad,
		    .id = static_cast<t_constellation_led_id_it>(i),
		    .lensing = json_led.lensing,
		};
	}

	out_calibration->imu_noise_calibration = {
	    .nominal_sample_interval_ns = 2 * U_TIME_1MS_IN_NS,
	    .gyro =
	        {
	            // 0.002 rad/s per sample (the HMD uses 0.01)
	            .noise_density = 8.9442719e-5,
	            // An isotropic 2.5e-5/3 of the squared rate per sample, so the same on and across axes
	            .scale_factor_noise_density = 1.2909944e-4,
	            .cross_axis_noise_density = 1.2909944e-4,
	            // 0.97 * 2000 deg/s
	            .axis_saturation = 33.8593875,
	            .saturated_noise_density = 0.15114995,
	            .bias_random_walk = 1e-4,
	            .bias_initial_sigma = 1.9513374e-4,
	        },
	    .accel =
	        {
	            // 0.05 m/s^2 per sample
	            .noise_density = 2.2360680e-3,
	            .scale_factor_noise_density = 1.2909944e-4,
	            .cross_axis_noise_density = 1.2909944e-4,
	            // 0.97 * 16 G
	            .axis_saturation = 152.2512,
	            .saturated_noise_density = 2.1232020,
	            .bias_random_walk = 1e-3,
	            .bias_initial_sigma = 1.1485572e-3,
	        },
	    .accel_scale_random_walk = 1e-5,
	    .accel_scale_initial_sigma = 0.05,
	};

	return true;
}
