// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Implementation of a dynamic OpenVR devices array using the xrt_system_devices interface.
 *
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup openvr
 */

#include "xrt/xrt_tracking.h"

#include "util/u_time.h"

#include "common/openvr_logger.hpp"
#include "common/openvr_math.hpp"
#include "common/openvr_error.hpp"

#include "openvr_devices.hpp"

#include <stdexcept>


namespace xrt::state_trackers::openvr {

/*
 *
 * Device implementations
 *
 */

Device::Device(openvr_logger &logger,
               xrt_io_cache *xic,
               xrt_io_cache_device *xicdev,
               xrt_io_cache_tracking_origin *xicto)
{
	// No device
	if (xicdev == nullptr) {
		return;
	}

	this->xdev = xicdev->id;
	this->xto = xicto->id;

	std::optional<xrt_input_name> input_name = std::nullopt;

	switch (xicdev->type) {
	case XRT_DEVICE_TYPE_HMD:
		tracked_class = vr::TrackedDeviceClass_HMD;
		input_name = XRT_INPUT_GENERIC_HEAD_POSE;
		break;
	case XRT_DEVICE_TYPE_GAMEPAD:
	case XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER:
	case XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER:
	case XRT_DEVICE_TYPE_ANY_HAND_CONTROLLER: tracked_class = vr::TrackedDeviceClass_Controller; break;
	case XRT_DEVICE_TYPE_GENERIC_TRACKER: tracked_class = vr::TrackedDeviceClass_GenericTracker; break;
	default: tracked_class = vr::TrackedDeviceClass_Invalid; break;
	}

	if (input_name.has_value()) {
		xrt_result_t xret = xrt_io_cache_create_space( //
		    xic,                                       //
		    xicdev->id,                                //
		    input_name.value(),                        //
		    &this->pose_space);                        //
		if (xret != XRT_SUCCESS) {
			OPENVR_LOG_ERROR_XRET(logger, "Failed to create pose space for device %s", xret, xicdev->str);
		}
	}
}

/*
 *
 * Devices implementations
 *
 */

void
Devices::addDeviceLocked(openvr_logger &logger,
                         xrt_io_cache_info &xic_info,
                         vr::TrackedDeviceIndex_t index,
                         xrt_device_id xdev)
{
	if (index >= vr::k_unMaxTrackedDeviceCount) {
		OPENVR_LOG_ERROR(logger, "addDeviceLocked: device index %u is out of range", index);
		return;
	}

	xrt_io_cache_device *xicdev = nullptr;
	for (uint32_t i = 0; i < xic_info.device_count; i++) {
		if (xic_info.devices[i].id.val == xdev.val) {
			xicdev = &xic_info.devices[i];

			break;
		}
	}

	Device &device = this->device_array[index];
	if (device.xdev.val != 0) {
		OPENVR_LOG_ERROR(logger, "addDeviceLocked: device index %u is already occupied", index);
		return;
	}

	// Initialize the device
	device = Device(                                          //
	    logger,                                               //
	    this->xic,                                            //
	    xicdev,                                               //
	    &xic_info.tracking_origins[xicdev->tracking_origin]); //

	OPENVR_LOG_INFO(                                         //
	    logger,                                              //
	    "Added device %s at index %u with tracked class %d", //
	    xicdev->str,                                         //
	    index,                                               //
	    device.tracked_class);                               //

	this->events->trackedDeviceActivated(index);
	this->events->trackedDeviceUserInteractionStarted(index);
}

void
Devices::removeDeviceLocked(openvr_logger &logger, vr::TrackedDeviceIndex_t index)
{
	if (index >= vr::k_unMaxTrackedDeviceCount) {
		OPENVR_LOG_ERROR(logger, "removeDeviceLocked: device index %u is out of range", index);
		return;
	}

	Device &device = this->device_array[index];
	if (device.xdev.val == 0) {
		OPENVR_LOG_ERROR(logger, "removeDeviceLocked: device index %u is not occupied", index);
		return;
	}

	// Reset the slot, this releases the pose space.
	device = Device();

	this->events->trackedDeviceUserInteractionEnded(index);
	this->events->trackedDeviceDeactivated(index);
}

xrt_result_t
Devices::updateCacheLocked(openvr_logger &logger)
{
	xrt_result_t xret;

	uint64_t generation_id = 0;
	xret = xrt_io_cache_get_generation_id(this->xic, &generation_id);
	if (xret != XRT_SUCCESS) {
		OPENVR_LOG_ERROR_XRET(logger, "Failed to get xrt_io_cache generation id", xret);
		return xret;
	}

	if (generation_id == this->xic_info.generation_id) {
		return XRT_SUCCESS;
	}

	struct xrt_io_cache_info xic_info;
	xret = xrt_io_cache_get_info(this->xic, &xic_info);
	if (xret != XRT_SUCCESS) {
		OPENVR_LOG_ERROR_XRET(logger, "Failed to get xrt_io_cache_info", xret);
		return xret;
	}

	// Zero if there is no head device.
	xrt_device_id new_head_id = XRT_DEVICE_ID_INVALID;
	if (xic_info.head != -1) {
		new_head_id = xic_info.devices[xic_info.head].id;
	}

	// Leave the slot alone if it's the same device, so the application doesn't see a spurious reconnect.
	const xrt_device_id old_head_id = this->device_array[vr::k_unTrackedDeviceIndex_Hmd].xdev;
	if (new_head_id.val != old_head_id.val) {
		if (old_head_id.val != 0) {
			this->removeDeviceLocked(logger, vr::k_unTrackedDeviceIndex_Hmd);
		}

		if (new_head_id.val != 0) {
			this->addDeviceLocked(logger, xic_info, vr::k_unTrackedDeviceIndex_Hmd, new_head_id);
		}
	}

	// We're done
	this->xic_info = xic_info;

	return XRT_SUCCESS;
}

Devices::Devices(openvr_logger &logger,
                 xrt_space_overseer *xso,
                 xrt_system_devices *xsysd,
                 xrt_io_cache *xic,
                 std::shared_ptr<Events> &events)
    : xso(xso), xsysd(xsysd), xic(xic), events(events)
{
	//! @note: This is a constructor, so we can safely call it without the lock
	xrt_result_t xret = this->updateCacheLocked(logger);
	if (xret != XRT_SUCCESS) {
		throw std::runtime_error(std::string("Failed to update device IO cache state, got ") +
		                         u_str_xrt_result(xret));
	}

	xrt_space *seated = xso->semantic.local;
	if (seated == nullptr) {
		seated = xso->semantic.root;
	}

	xrt_space *standing = xso->semantic.stage;
	if (standing == nullptr) {
		standing = xso->semantic.local_floor;
	}
	if (standing == nullptr) {
		standing = xso->semantic.root;
	}

	xrt_space *raw = xso->semantic.root;

	this->space_mappings[vr::ETrackingUniverseOrigin::TrackingUniverseSeated] = seated;
	this->space_mappings[vr::ETrackingUniverseOrigin::TrackingUniverseStanding] = standing;
	this->space_mappings[vr::ETrackingUniverseOrigin::TrackingUniverseRawAndUncalibrated] = raw;
}

std::optional<Device *>
Devices::getDeviceLocked(vr::TrackedDeviceIndex_t index)
{
	if (index >= vr::k_unMaxTrackedDeviceCount) {
		return std::nullopt;
	}

	Device &device = this->device_array[index];
	if (device.xdev.val == 0 || device.tracked_class == vr::TrackedDeviceClass_Invalid) {
		return std::nullopt;
	}

	return &device;
}

std::optional<Device>
Devices::getDevice(vr::TrackedDeviceIndex_t index)
{
	std::lock_guard lock(this->lock);

	auto maybe_device = this->getDeviceLocked(index);
	if (!maybe_device.has_value()) {
		return std::nullopt;
	}

	// Copied while the lock is still held.
	return *maybe_device.value();
}

void
Devices::trackDevices(openvr_logger &logger,
                      timepoint_ns when_ns,
                      vr::ETrackingUniverseOrigin universe,
                      vr::TrackedDevicePose_t *poses,
                      uint32_t pose_count)
{
	std::lock_guard lock(this->lock);

	// Update the cache
	this->updateCacheLocked(logger);

	xrt_result_t xret;

	xrt_space *space = this->space_mappings[universe];

	xrt_pose identity_pose = XRT_POSE_IDENTITY;

	vr::TrackedDevicePose_t identity_tracked_pose = {
	    .mDeviceToAbsoluteTracking = {},
	    .vVelocity = {0.0f, 0.0f, 0.0f},
	    .vAngularVelocity = {0.0f, 0.0f, 0.0f},
	    .eTrackingResult = vr::TrackingResult_Uninitialized,
	    .bPoseIsValid = false,
	    .bDeviceIsConnected = false,
	};

	// For each device, if it's connected, update the corresponding device in the array with the new pose.
	for (vr::TrackedDeviceIndex_t i = 0; i < pose_count && i < vr::k_unMaxTrackedDeviceCount; ++i) {
		Device &device = this->device_array[i];

		xrt_device_id xdev = device.xdev;
		if (xdev.val == 0 || device.tracked_class == vr::TrackedDeviceClass_Invalid ||
		    device.pose_space == nullptr) {
			// Can't track device
			poses[i] = identity_tracked_pose;
			OPENVR_LOG_TRACE(logger, "trackDevices: device %u is not valid for tracking, skipping", i);
			continue;
		}

		//! @todo: Migrate to the multi-space variant.
		xrt_space_relation relation;
		xret = xrt_space_overseer_locate_space(this->xso, space, &identity_pose, when_ns, device.pose_space,
		                                       &identity_pose, &relation);
		if (xret != XRT_SUCCESS) {
			OPENVR_LOG_ERROR(logger, "Failed to locate device %u in space for tracking: error code %d", i,
			                 xret);
			poses[i] = identity_tracked_pose;
			continue;
		}

		vr::ETrackingResult tracking_result = vr::TrackingResult_Running_OutOfRange;
		if (relation.relation_flags & XRT_SPACE_RELATION_POSITION_VALID_BIT &&
		    relation.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) {
			tracking_result = vr::TrackingResult_Running_OK;
		} else if (relation.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) {
			tracking_result = vr::TrackingResult_Fallback_RotationOnly;
		}

		poses[i] = {
		    .mDeviceToAbsoluteTracking = {},
		    .vVelocity = xrtVec3ToHmdVector3(relation.linear_velocity),
		    .vAngularVelocity = xrtVec3ToHmdVector3(relation.angular_velocity),
		    .eTrackingResult = tracking_result,
		    .bPoseIsValid = tracking_result != vr::TrackingResult_Running_OutOfRange,
		    .bDeviceIsConnected = true,
		};
		xrtPoseToHmdMatrix34(relation.pose, poses[i].mDeviceToAbsoluteTracking);

		OPENVR_LOG_TRACE(logger, "trackDevices: device %u tracked with result %d", i, tracking_result);
	}
}

bool
Devices::getDeviceStringProperty(openvr_logger &logger,
                                 vr::TrackedDeviceIndex_t device_index,
                                 vr::ETrackedDeviceProperty prop,
                                 std::string &str,
                                 vr::ETrackedPropertyError *pError)
{
	std::lock_guard lock(this->lock);

	auto maybe_device = this->getDeviceLocked(device_index);
	if (!maybe_device.has_value()) {
		OPENVR_LOG_ERROR(logger, "getDeviceStringProperty: device index %u is out of range or invalid",
		                 device_index);
		SET_ERROR(pError, vr::ETrackedPropertyError::TrackedProp_InvalidDevice);
		return false;
	}

	auto device = maybe_device.value();
	auto xdev_id = device->xdev;

	xrt_io_cache_device *xdev = nullptr;
	for (uint32_t i = 0; i < this->xic_info.device_count; i++) {
		if (this->xic_info.devices[i].id.val == xdev_id.val) {
			xdev = &this->xic_info.devices[i];
			break;
		}
	}

	if (xdev == nullptr) {
		OPENVR_LOG_ERROR(logger, "getDeviceStringProperty: device index %u has no backing xdev?", device_index);
		SET_ERROR(pError, vr::ETrackedPropertyError::TrackedProp_InvalidDevice);
		return false;
	}

	const auto &xto = this->xic_info.tracking_origins[xdev->tracking_origin];

	switch (prop) {
	case vr::ETrackedDeviceProperty::Prop_TrackingSystemName_String:
		// @todo hardcode this based on xdev->name
		str = xto.name;
		break;
	case vr::ETrackedDeviceProperty::Prop_SerialNumber_String: str = xdev->serial; break;
	case vr::ETrackedDeviceProperty::Prop_ModelNumber_String:
		// @todo hardcode this based on xdev->name
		str = xdev->str;
		break;
	case vr::ETrackedDeviceProperty::Prop_ManufacturerName_String:
		// @todo hardcode this based on xdev->name
		str = "Monado";
		break;
	case vr::ETrackedDeviceProperty::Prop_RenderModelName_String:
		// @todo hardcode this based on xdev->name
		str = "TODO";
		break;
	default: SET_ERROR(pError, vr::ETrackedPropertyError::TrackedProp_UnknownProperty); return false;
	}

	return true;
}

bool
Devices::getTrackedDeviceActivityLevel(openvr_logger &logger,
                                       vr::TrackedDeviceIndex_t device_index,
                                       vr::EDeviceActivityLevel &activity_level)
{
	std::lock_guard lock(this->lock);

	auto maybe_device = this->getDeviceLocked(device_index);
	if (!maybe_device.has_value()) {
		OPENVR_LOG_ERROR(logger, "getTrackedDeviceActivityLevel: device index %u is out of range or invalid",
		                 device_index);
		return false;
	}

	// @todo actually implement this and don't set every device to active user interaction
	activity_level = vr::EDeviceActivityLevel::k_EDeviceActivityLevel_UserInteraction;

	return true;
}

}; // namespace xrt::state_trackers::openvr
