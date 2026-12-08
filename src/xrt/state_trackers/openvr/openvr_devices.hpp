// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Implementation of a dynamic OpenVR devices array using the xrt_system_devices interface.
 *
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup openvr
 */

#pragma once

#include "xrt/xrt_device.h"
#include "xrt/xrt_system.h"
#include "xrt/xrt_space.h"

#include "util/u_time.h"
#include "util/u_pinned.hpp"

#include "common/openvr_logger.hpp"

#include "openvr_events.hpp"

#include "openvr_interfaces_unified.h"

#include <array>
#include <optional>
#include <memory>
#include <mutex>
#include <utility>


namespace xrt::state_trackers::openvr {

struct Devices;

/*!
 * A device exposed through OpenVR.
 *
 * Unmovable and uncopyable, to prevent accidental moves which would cause
 * the pose_space reference counting to be messed up.
 */
struct Device
{
public: // Fields
	xrt_device_id xdev XRT_DEVICE_ID_INVALID;
	xrt_tracking_origin_id xto XRT_TRACKING_ORIGIN_ID_INVALID;

	vr::TrackedDeviceClass tracked_class{vr::TrackedDeviceClass_Invalid};

	// @todo: Select the correct pose input for the device type
	xrt_space *pose_space{nullptr};

public: // Methods
	Device() = default;
	Device(openvr_logger &logger,
	       xrt_io_cache *xic,
	       xrt_io_cache_device *xicdev,
	       xrt_io_cache_tracking_origin *xicto);

	//! Copies take their own reference on @ref pose_space.
	Device(const Device &other) : xdev(other.xdev), xto(other.xto), tracked_class(other.tracked_class)
	{
		xrt_space_reference(&this->pose_space, other.pose_space);
	}

	Device &
	operator=(const Device &other)
	{
		this->xdev = other.xdev;
		this->xto = other.xto;
		this->tracked_class = other.tracked_class;
		xrt_space_reference(&this->pose_space, other.pose_space);

		return *this;
	}

	//! Moves transfer the reference on @ref pose_space, leaving @p other empty.
	Device(Device &&other) noexcept
	{
		*this = std::move(other);
	}

	Device &
	operator=(Device &&other) noexcept
	{
		if (this == &other) {
			return *this;
		}

		// Drop our own reference before taking over the other one.
		xrt_space_reference(&this->pose_space, nullptr);

		this->xdev = std::exchange(other.xdev, xrt_device_id{});
		this->xto = std::exchange(other.xto, xrt_tracking_origin_id{});
		this->tracked_class = std::exchange(other.tracked_class, vr::TrackedDeviceClass_Invalid);
		this->pose_space = std::exchange(other.pose_space, nullptr);

		return *this;
	}

	~Device()
	{
		xrt_space_reference(&this->pose_space, nullptr);
	}
};

struct Devices
{
public: // Fields
	std::mutex lock{};

	xrt_space_overseer *xso{nullptr};
	xrt_system_devices *xsysd{nullptr};
	xrt_io_cache *xic{nullptr};

	xrt_io_cache_info xic_info{};

	std::shared_ptr<Events> events{};

	std::array<Device, vr::k_unMaxTrackedDeviceCount> device_array{};

	/*!
	 * Mapping of OpenVR tracking universe origins to `xrt_space`s, populated during session creation.
	 * All spaces will fall back to `root` if the specific space best matching a universe is not available.
	 */
	std::array<xrt_space *, vr::ETrackingUniverseOrigin::TrackingUniverseRawAndUncalibrated + 1> space_mappings{};

private: // Methods
	void
	addDeviceLocked(openvr_logger &logger,
	                xrt_io_cache_info &xic_info,
	                vr::TrackedDeviceIndex_t index,
	                xrt_device_id xdev);

	void
	removeDeviceLocked(openvr_logger &logger, vr::TrackedDeviceIndex_t index);

	xrt_result_t
	updateCacheLocked(openvr_logger &logger);

	/*!
	 * Like @ref getDevice, but returns a pointer into @ref device_array instead of a copy. The caller must hold
	 * @ref lock for as long as the pointer is used.
	 */
	std::optional<Device *>
	getDeviceLocked(vr::TrackedDeviceIndex_t index);

public: // Methods
	Devices() = default;
	Devices(openvr_logger &logger,
	        xrt_space_overseer *xso,
	        xrt_system_devices *xsysd,
	        xrt_io_cache *xic,
	        std::shared_ptr<Events> &events);

	/*!
	 * Retrieves a copy of a device by its tracked device index. The copy stays usable even if the device is
	 * removed afterwards.
	 *
	 * @param index The index of the tracked device.
	 * @return An optional containing the device if it exists, or std::nullopt if it does not.
	 */
	std::optional<Device>
	getDevice(vr::TrackedDeviceIndex_t index);

	void
	trackDevices(openvr_logger &logger,
	             timepoint_ns when_ns,
	             vr::ETrackingUniverseOrigin universe,
	             vr::TrackedDevicePose_t *poses,
	             uint32_t pose_count);

	bool
	getDeviceStringProperty(openvr_logger &logger,
	                        vr::TrackedDeviceIndex_t device_index,
	                        vr::ETrackedDeviceProperty prop,
	                        std::string &out_str,
	                        vr::ETrackedPropertyError *pError);

	bool
	getTrackedDeviceActivityLevel(openvr_logger &logger,
	                              vr::TrackedDeviceIndex_t device_index,
	                              vr::EDeviceActivityLevel &activity_level);
};

}; // namespace xrt::state_trackers::openvr
