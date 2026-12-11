// Copyright 2026, Finn Zeruhn
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pimax P3C board: heartbeat, commands and report streams.
 * @author Finn Zeruhn <fzeruhn@icloud.com>
 * @ingroup drv_pimax_p3c
 */

#include "xrt/xrt_config_os.h"
#include "xrt/xrt_prober.h"

#include "hid/h_hid.h"
#include "os/os_threading.h"
#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_clock_tracking.h"
#include "math/m_imu_3dof.h"
#include "math/m_mathinclude.h"
#include "math/m_relation_history.h"
#include "math/m_vec3.h"

#include "util/u_debug.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "util/u_trace_marker.h"

#include "pimax_p3c_distortion.h"
#include "pimax_p3c_hid.h"
#include "pimax_p3c_interface.h"
#include "pimax_p3c_protocol.h"

#include <inttypes.h>
#include <string.h>


/*
 *
 * Structs and defines.
 *
 */

DEBUG_GET_ONCE_LOG_OPTION(pimax_p3c_log, "PIMAX_P3C_LOG", U_LOGGING_WARN)

//! Counted from the heartbeat's start.
DEBUG_GET_ONCE_NUM_OPTION(pimax_p3c_display_sleep_ms, "PIMAX_P3C_DISPLAY_SLEEP_MS", 4000)

#define PIMAX_P3C_DEBUG(hid, ...) U_LOG_IFL_D(hid->log_level, __VA_ARGS__)
#define PIMAX_P3C_INFO(hid, ...) U_LOG_IFL_I(hid->log_level, __VA_ARGS__)
#define PIMAX_P3C_WARN(hid, ...) U_LOG_IFL_W(hid->log_level, __VA_ARGS__)
#define PIMAX_P3C_ERROR(hid, ...) U_LOG_IFL_E(hid->log_level, __VA_ARGS__)

#define PIMAX_P3C_STATUS_SETTLE_REPORTS 250
#define PIMAX_P3C_STATUS_START_TIMEOUT_MS 1000

#define PIMAX_P3C_DRAIN_INTERVAL_MS 10

//! Longer than the headset's 5.1 s re-enumeration cycle.
#define PIMAX_P3C_OPEN_TIMEOUT_MS 7000
#define PIMAX_P3C_OPEN_RETRY_MS 250

#define PIMAX_P3C_REPLY_TIMEOUT_MS 250

#define PIMAX_P3C_IMU_STILL_RAD_S 0.05f
//! Largest gyro spread over a still second that counts as lying at rest.
#define PIMAX_P3C_IMU_REST_SPREAD_RAD_S 0.0125f
#define PIMAX_P3C_IMU_STILL_SAMPLES 1000
#define PIMAX_P3C_IMU_STALE_MS 100
#define PIMAX_P3C_IMU_CLOCK_SETTLE_REPORTS 250

static const struct pimax_p3c_model models[] = {
    {
        .name = "Pimax Dream Air",
        .board_pid = 0x0044,
        .display_pid = 0x0043,
        .faceplate_built_in = true,
        .optics = &pimax_p3c_optics_dream_air,
    },
};

struct pimax_p3c_hid
{
	const struct pimax_p3c_model *model;

	//! All four are held open, or the board drops off USB.
	struct h_hid_device *devs[PIMAX_P3C_IFACE_COUNT];

	struct os_thread_helper thread;

	struct os_mutex write_mutex;

	timepoint_ns heartbeat_start_ns;

	xrt_atomic_s32_t report_count;

	xrt_atomic_s32_t lost;

	//! 0.01 mm.
	xrt_atomic_s32_t ipd;

	xrt_atomic_s32_t buttons;

	//! The command whose reply query() waits for, -1 for none.
	xrt_atomic_s32_t wanted;

	//! The command whose reply has arrived, -1 until one does.
	xrt_atomic_s32_t reply;

	struct os_mutex reply_mutex;

	//! That reply's payload, set before reply is. Protected by reply_mutex.
	uint8_t reply_payload[PIMAX_P3C_REPORT_SIZE];
	size_t reply_payload_size;

	char serial[XRT_DEVICE_NAME_LEN];

	struct
	{
		struct os_mutex mutex;

		//! Percent, -1 if the headset did not give it. Protected by mutex.
		int32_t current;
	} brightness;

	bool has_faceplate;

	//! Only the board thread touches this once fusing is set, the history locks itself.
	struct
	{
		xrt_atomic_s32_t fusing;

		struct m_imu_3dof fusion;

		struct m_relation_history *relation_hist;

		struct
		{
			uint32_t still_samples;
			struct xrt_vec3 min;
			struct xrt_vec3 max;
			bool estimated;
			float spread;
		} gyro_bias;

		struct
		{
			struct m_clock_bit_extender device;
			time_duration_ns device2mono;
			uint32_t report_count;
			//! Device clock.
			timepoint_ns last_fusion_ns;
			//! Monotonic clock.
			timepoint_ns last_pose_ns;
		} clock;
	} imu;

	enum u_logging_level log_level;
};


/*
 *
 * Commands.
 *
 */

static uint8_t
crc8(const uint8_t *data, size_t size)
{
	uint8_t crc = 0;

	for (size_t i = 0; i < size; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++) {
			crc = (crc & 0x80) != 0 ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
		}
	}

	return crc;
}

static bool
send_command(struct pimax_p3c_hid *hid,
             enum pimax_p3c_cmd cmd,
             enum pimax_p3c_sub_device sub_device,
             const uint8_t *payload,
             uint8_t payload_size)
{
	// Behind a zero report ID.
	uint8_t buf[1 + PIMAX_P3C_REPORT_SIZE] = {0};
	uint8_t *frame = &buf[1];

	assert(payload_size < PIMAX_P3C_REPORT_SIZE - PIMAX_P3C_FRAME_PAYLOAD_OFFSET);

	frame[0] = PIMAX_P3C_MAGIC_HOST;
	frame[1] = PIMAX_P3C_FRAME_LENGTH_OVERHEAD + payload_size;
	frame[2] = cmd;
	frame[3] = sub_device;
	memcpy(&frame[PIMAX_P3C_FRAME_PAYLOAD_OFFSET], payload, payload_size);

	os_mutex_lock(&hid->write_mutex);
	int ret = h_hid_write(hid->devs[PIMAX_P3C_IFACE_COMMAND], buf, sizeof(buf));
	os_mutex_unlock(&hid->write_mutex);

	return ret >= 0;
}

/*!
 * Sends a command and waits for the board thread to see the reply, whose payload is copied to @p out_reply. The
 * payload's size, or -1 if no reply came. One query at a time: the reply has one slot.
 */
static int32_t
query(struct pimax_p3c_hid *hid,
      enum pimax_p3c_cmd cmd,
      enum pimax_p3c_sub_device sub_device,
      const uint8_t *payload,
      uint8_t payload_size,
      uint8_t out_reply[PIMAX_P3C_REPORT_SIZE])
{
	const timepoint_ns deadline_ns =
	    os_monotonic_get_ns() + (timepoint_ns)PIMAX_P3C_REPLY_TIMEOUT_MS * U_TIME_1MS_IN_NS;
	bool replied = false;

	xrt_atomic_s32_store(&hid->reply, -1);
	xrt_atomic_s32_store(&hid->wanted, cmd);

	if (send_command(hid, cmd, sub_device, payload, payload_size)) {
		while (xrt_atomic_s32_load(&hid->lost) == 0 && os_monotonic_get_ns() < deadline_ns) {
			if (xrt_atomic_s32_load(&hid->reply) == (int32_t)cmd) {
				replied = true;
				break;
			}
			os_nanosleep(PIMAX_P3C_DRAIN_INTERVAL_MS * U_TIME_1MS_IN_NS);
		}
	}

	xrt_atomic_s32_store(&hid->wanted, -1);

	int32_t ret = -1;
	if (replied) {
		os_mutex_lock(&hid->reply_mutex);
		memcpy(out_reply, hid->reply_payload, hid->reply_payload_size);
		ret = (int32_t)hid->reply_payload_size;
		os_mutex_unlock(&hid->reply_mutex);
	}

	return ret;
}

//! query() with a one-byte payload. The reply's first payload byte, or -1.
static int32_t
query_byte(struct pimax_p3c_hid *hid, enum pimax_p3c_cmd cmd, enum pimax_p3c_sub_device sub_device, uint8_t value)
{
	uint8_t reply[PIMAX_P3C_REPORT_SIZE];
	if (query(hid, cmd, sub_device, &value, 1, reply) < 1) {
		return -1;
	}

	return reply[0];
}

static void
put_field_name(uint8_t out[PIMAX_P3C_FIELD_NAME_SIZE], const char *name)
{
	size_t length = strlen(name);
	assert(length <= PIMAX_P3C_FIELD_NAME_SIZE);

	memset(out, 0, PIMAX_P3C_FIELD_NAME_SIZE);
	for (size_t i = 0; i < length; i++) {
		out[i] = (uint8_t)name[i];
	}
}

//! False if the headset did not answer with a one-byte value.
static bool
read_field_byte(struct pimax_p3c_hid *hid, const char *name, uint8_t *out_value)
{
	uint8_t request[PIMAX_P3C_FIELD_NAME_SIZE];
	put_field_name(request, name);

	uint8_t reply[PIMAX_P3C_REPORT_SIZE];
	int32_t size = query(hid, PIMAX_P3C_CMD_FIELD_READ, PIMAX_P3C_SUB_DEVICE_HMD, request, sizeof(request), reply);
	if (size < (int32_t)sizeof(struct pimax_p3c_field_byte)) {
		return false;
	}

	struct pimax_p3c_field_byte field;
	memcpy(&field, reply, sizeof(field));
	if (memcmp(field.name, request, sizeof(request)) != 0 || field.length != sizeof(field.value)) {
		return false;
	}

	*out_value = field.value;

	return true;
}

//! The reply is not waited for.
static bool
write_field_byte(struct pimax_p3c_hid *hid, const char *name, uint8_t value)
{
	struct pimax_p3c_field_byte field = {.length = sizeof(field.value), .value = value};
	put_field_name(field.name, name);

	return send_command(hid, PIMAX_P3C_CMD_FIELD_WRITE, PIMAX_P3C_SUB_DEVICE_HMD, (const uint8_t *)&field,
	                    sizeof(field));
}

static void
send_heartbeat(struct pimax_p3c_hid *hid)
{
	const uint8_t fps = PIMAX_P3C_HEARTBEAT_FPS_MEASURE;

	// Ignoring errors, a lost board shows as a failed read.
	(void)send_command(hid, PIMAX_P3C_CMD_PC_HEARTBEAT, PIMAX_P3C_SUB_DEVICE_HMD, &fps, 1);
}


/*
 *
 * IMU.
 *
 */

/*!
 * @ref m_imu_3dof only estimates the gyro bias when asked. The bias is the size
 * of a slow head movement, so stillness is judged by how little the readings vary.
 */
static void
request_gyro_bias_when_still(struct pimax_p3c_hid *hid, const struct xrt_vec3 *gyro)
{
	struct xrt_vec3 *min = &hid->imu.gyro_bias.min;
	struct xrt_vec3 *max = &hid->imu.gyro_bias.max;

	if (m_vec3_len(*gyro) >= PIMAX_P3C_IMU_STILL_RAD_S) {
		hid->imu.gyro_bias.still_samples = 0;
		return;
	}

	if (hid->imu.gyro_bias.still_samples == 0) {
		*min = *gyro;
		*max = *gyro;
	} else {
		min->x = fminf(min->x, gyro->x);
		min->y = fminf(min->y, gyro->y);
		min->z = fminf(min->z, gyro->z);
		max->x = fmaxf(max->x, gyro->x);
		max->y = fmaxf(max->y, gyro->y);
		max->z = fmaxf(max->z, gyro->z);
	}

	if (++hid->imu.gyro_bias.still_samples < PIMAX_P3C_IMU_STILL_SAMPLES) {
		return;
	}
	hid->imu.gyro_bias.still_samples = 0;

	float spread = fmaxf(max->x - min->x, fmaxf(max->y - min->y, max->z - min->z));
	if (spread > PIMAX_P3C_IMU_REST_SPREAD_RAD_S && hid->imu.gyro_bias.estimated &&
	    spread >= hid->imu.gyro_bias.spread) {
		return;
	}

	if (!hid->imu.gyro_bias.estimated) {
		PIMAX_P3C_DEBUG(hid, "Headset has been still, estimating the gyro bias.");
	}

	hid->imu.fusion.gyro_bias.manually_fire = true;
	hid->imu.gyro_bias.spread = spread;
	hid->imu.gyro_bias.estimated = true;
}

//! The IMU is turned half a turn about the vertical axis.
static void
convert_imu_sample(const struct pimax_p3c_imu_sample *sample, struct xrt_vec3 *out_accel, struct xrt_vec3 *out_gyro)
{
	const double accel_scale = MATH_GRAVITY_M_S2 / PIMAX_P3C_IMU_ACCEL_COUNTS_PER_G;
	const double gyro_scale = (M_PI / 180.0) / PIMAX_P3C_IMU_GYRO_COUNTS_PER_DEG;

	out_accel->x = (float)((int16_t)__be16_to_cpu(sample->accel[0]) * -accel_scale);
	out_accel->y = (float)((int16_t)__be16_to_cpu(sample->accel[1]) * accel_scale);
	out_accel->z = (float)((int16_t)__be16_to_cpu(sample->accel[2]) * -accel_scale);

	out_gyro->x = (float)((int16_t)__be16_to_cpu(sample->gyro[0]) * -gyro_scale);
	out_gyro->y = (float)((int16_t)__be16_to_cpu(sample->gyro[1]) * gyro_scale);
	out_gyro->z = (float)((int16_t)__be16_to_cpu(sample->gyro[2]) * -gyro_scale);
}

//! @ref m_imu_3dof_update asserts on timestamps going backwards.
static timepoint_ns
ensure_forward_progress(timepoint_ns *last_ns, timepoint_ns timestamp_ns)
{
	if (timestamp_ns <= *last_ns) {
		timestamp_ns = *last_ns + 1;
	}

	*last_ns = timestamp_ns;

	return timestamp_ns;
}

static void
fuse_imu_samples(struct pimax_p3c_hid *hid, const struct pimax_p3c_hmd_status_report *report)
{
	const struct pimax_p3c_imu_sample *samples[] = {&report->first, &report->second};

	uint32_t timestamp_us = __le32_to_cpu(report->timestamp_us);
	if (hid->imu.clock.report_count == 0) {
		hid->imu.clock.device.last = timestamp_us;
	}
	m_clock_bit_extender_update(&hid->imu.clock.device, timestamp_us, U_TIME_1US_IN_NS);

	// Only the first sample is timestamped, the report is sent once the last is taken.
	const timepoint_ns interval_ns = (timepoint_ns)__le16_to_cpu(report->interval_us) * U_TIME_1US_IN_NS;
	const timepoint_ns last_device_ns = hid->imu.clock.device.clock + ((int)ARRAY_SIZE(samples) - 1) * interval_ns;

	timepoint_ns now_ns = os_monotonic_get_ns();
	timepoint_ns pose_ns = m_clock_offset_a2b((float)PIMAX_P3C_IMU_REPORT_RATE_HZ, last_device_ns, now_ns,
	                                          &hid->imu.clock.device2mono);

	if (hid->imu.clock.report_count < PIMAX_P3C_IMU_CLOCK_SETTLE_REPORTS) {
		hid->imu.clock.report_count++;
		return;
	}

	for (int i = 0; i < (int)ARRAY_SIZE(samples); i++) {
		struct xrt_vec3 accel;
		struct xrt_vec3 gyro;

		convert_imu_sample(samples[i], &accel, &gyro);

		// Fused on the device clock, the offset to the monotonic clock jumps after a stall.
		timepoint_ns this_ns = hid->imu.clock.device.clock + i * interval_ns;
		this_ns = ensure_forward_progress(&hid->imu.clock.last_fusion_ns, this_ns);

		m_imu_3dof_update(&hid->imu.fusion, (uint64_t)this_ns, &accel, &gyro);
		request_gyro_bias_when_still(hid, &gyro);
	}

	struct xrt_vec3 gyro_unbiased = m_vec3_sub(hid->imu.fusion.last.gyro, hid->imu.fusion.gyro_bias.value);
	struct xrt_vec3 angular_velocity;
	math_quat_rotate_derivative(&hid->imu.fusion.rot, &gyro_unbiased, &angular_velocity);

	struct xrt_space_relation relation = {
	    .relation_flags = (enum xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
	                                                      XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
	                                                      XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT),
	    .pose = {.orientation = hid->imu.fusion.rot, .position = XRT_VEC3_ZERO},
	    .linear_velocity = XRT_VEC3_ZERO,
	    .angular_velocity = angular_velocity,
	};

	pose_ns = ensure_forward_progress(&hid->imu.clock.last_pose_ns, pose_ns);

	m_relation_history_push(hid->imu.relation_hist, &relation, pose_ns);
}


/*
 *
 * Report streams.
 *
 */

static void
parse_reply(struct pimax_p3c_hid *hid, const uint8_t *buf, int len)
{
	// The command, the sub-device, one payload byte and the checksum.
	if (len < 2 || buf[0] != PIMAX_P3C_MAGIC_DEVICE || buf[1] < 4 || 2 + buf[1] > len) {
		return;
	}

	const uint8_t *payload = &buf[PIMAX_P3C_FRAME_PAYLOAD_OFFSET];
	size_t payload_size = buf[1] - PIMAX_P3C_FRAME_LENGTH_OVERHEAD;
	if (crc8(payload, payload_size) != payload[payload_size]) {
		PIMAX_P3C_DEBUG(hid, "Reply to command 0x%02x has a bad checksum.", buf[2]);
		return;
	}

	if (buf[2] == xrt_atomic_s32_load(&hid->wanted)) {
		os_mutex_lock(&hid->reply_mutex);
		memcpy(hid->reply_payload, payload, payload_size);
		hid->reply_payload_size = payload_size;
		os_mutex_unlock(&hid->reply_mutex);

		xrt_atomic_s32_store(&hid->reply, buf[2]);
	}
}

static void
parse_hmd_status_report(struct pimax_p3c_hid *hid, const uint8_t *buf, int len)
{
	struct pimax_p3c_hmd_status_report report;
	if (len < (int)sizeof(report) || memcmp(buf, PIMAX_P3C_HMD_STATUS_HEADER, sizeof(report.header)) != 0) {
		PIMAX_P3C_DEBUG(hid, "Malformed status report, %i bytes.", len);
		return;
	}
	memcpy(&report, buf, sizeof(report));

	uint16_t ipd = __le16_to_cpu(report.ipd);
	if (ipd >= PIMAX_P3C_IPD_MIN && ipd <= PIMAX_P3C_IPD_MAX) {
		xrt_atomic_s32_store(&hid->ipd, ipd);
	}
	xrt_atomic_s32_store(&hid->buttons, report.buttons);

	if (xrt_atomic_s32_load(&hid->imu.fusing) != 0) {
		fuse_imu_samples(hid, &report);
	}

	if (xrt_atomic_s32_load(&hid->report_count) < PIMAX_P3C_STATUS_SETTLE_REPORTS) {
		xrt_atomic_s32_inc_return(&hid->report_count);
	}
}

//! Waits @p status_wait_ms for a status report, so that one is read as it arrives.
static bool
drain(struct pimax_p3c_hid *hid, int status_wait_ms)
{
	uint8_t buf[PIMAX_P3C_REPORT_SIZE];

	for (int i = 0; i < PIMAX_P3C_IFACE_COUNT; i++) {
		int wait_ms = i == PIMAX_P3C_IFACE_HMD_STATUS ? status_wait_ms : 0;

		while (true) {
			int ret = h_hid_read(hid->devs[i], buf, sizeof(buf), wait_ms);
			wait_ms = 0;
			if (ret < 0) {
				PIMAX_P3C_DEBUG(hid, "Read from interface %i failed (%i).", i, ret);
				return false;
			}
			if (ret == 0) {
				break;
			}
			if (i == PIMAX_P3C_IFACE_HMD_STATUS) {
				parse_hmd_status_report(hid, buf, ret);
			} else if (i == PIMAX_P3C_IFACE_COMMAND) {
				parse_reply(hid, buf, ret);
			}
		}
	}

	return true;
}

static void *
run_thread(void *ptr)
{
	struct pimax_p3c_hid *hid = (struct pimax_p3c_hid *)ptr;
	U_TRACE_SET_THREAD_NAME("P3C: Board");
	os_thread_name_self("P3C: Board");

	timepoint_ns next_heartbeat_ns = 0;

	os_thread_helper_lock(&hid->thread);
	while (os_thread_helper_is_running_locked(&hid->thread)) {
		os_thread_helper_unlock(&hid->thread);

		timepoint_ns now_ns = os_monotonic_get_ns();
		if (now_ns >= next_heartbeat_ns) {
			send_heartbeat(hid);
			next_heartbeat_ns = now_ns + PIMAX_P3C_HEARTBEAT_INTERVAL_MS * U_TIME_1MS_IN_NS;
		}

		// While fusing, wait on the status interface: a report's arrival dates its samples.
		bool fusing = xrt_atomic_s32_load(&hid->imu.fusing) != 0;

		if (!drain(hid, fusing ? PIMAX_P3C_DRAIN_INTERVAL_MS : 0)) {
			// Not an error before the first reports, open_board() retries.
			if (xrt_atomic_s32_load(&hid->report_count) >= PIMAX_P3C_STATUS_SETTLE_REPORTS) {
				PIMAX_P3C_ERROR(hid, "Lost the headset, the panels stay dark until Monado restarts.");
			}
			xrt_atomic_s32_store(&hid->buttons, 0);
			xrt_atomic_s32_store(&hid->lost, 1);
			os_thread_helper_lock(&hid->thread);
			break;
		}

		if (!fusing) {
			os_nanosleep(PIMAX_P3C_DRAIN_INTERVAL_MS * U_TIME_1MS_IN_NS);
		}

		os_thread_helper_lock(&hid->thread);
	}
	os_thread_helper_unlock(&hid->thread);

	return NULL;
}


/*
 *
 * Opening.
 *
 */

static bool
wait_for_status(struct pimax_p3c_hid *hid)
{
	timepoint_ns deadline_ns =
	    os_monotonic_get_ns() + (timepoint_ns)PIMAX_P3C_STATUS_START_TIMEOUT_MS * U_TIME_1MS_IN_NS;

	while (xrt_atomic_s32_load(&hid->report_count) < PIMAX_P3C_STATUS_SETTLE_REPORTS) {
		if (xrt_atomic_s32_load(&hid->lost) != 0 || os_monotonic_get_ns() >= deadline_ns) {
			return false;
		}
		os_nanosleep(PIMAX_P3C_DRAIN_INTERVAL_MS * U_TIME_1MS_IN_NS);
	}

	return true;
}

static bool
start_thread(struct pimax_p3c_hid *hid)
{
	if (os_thread_helper_init(&hid->thread) != 0) {
		PIMAX_P3C_ERROR(hid, "Failed to init the thread.");
		return false;
	}

	hid->heartbeat_start_ns = os_monotonic_get_ns();
	if (os_thread_helper_start(&hid->thread, run_thread, hid) != 0) {
		PIMAX_P3C_ERROR(hid, "Failed to start the thread.");
		return false;
	}

	return true;
}

static void
close_interfaces(struct pimax_p3c_hid *hid)
{
	for (int i = 0; i < PIMAX_P3C_IFACE_COUNT; i++) {
		if (hid->devs[i] != NULL) {
			h_hid_destroy(hid->devs[i]);
			hid->devs[i] = NULL;
		}
	}
}

static const struct pimax_p3c_model *
find_model(const struct xrt_prober_device *dev)
{
	if (dev->bus != XRT_BUS_TYPE_USB || dev->vendor_id != PIMAX_P3C_VID) {
		return NULL;
	}

	for (size_t i = 0; i < ARRAY_SIZE(models); i++) {
		if (dev->product_id == models[i].board_pid) {
			return &models[i];
		}
	}

	return NULL;
}

static bool
open_interfaces(struct xrt_prober *xp, struct pimax_p3c_hid *hid)
{
	struct xrt_prober_device **xpdevs = NULL;
	size_t xpdev_count = 0;

	if (xrt_prober_lock_list(xp, &xpdevs, &xpdev_count) != XRT_SUCCESS) {
		PIMAX_P3C_ERROR(hid, "Failed to lock the prober list.");
		return false;
	}

	bool ok = false;
	for (size_t i = 0; i < xpdev_count; i++) {
		struct xrt_prober_device *dev = xpdevs[i];
		const struct pimax_p3c_model *model = find_model(dev);
		if (model == NULL) {
			continue;
		}

		hid->model = model;
		ok = true;
		for (int iface = 0; iface < PIMAX_P3C_IFACE_COUNT; iface++) {
			if (xrt_prober_open_hid_interface(xp, dev, iface, &hid->devs[iface]) != 0) {
				PIMAX_P3C_DEBUG(hid, "Could not open interface %i.", iface);
				ok = false;
				break;
			}
		}
		break;
	}

	xrt_prober_unlock_list(xp, &xpdevs);

	if (!ok) {
		close_interfaces(hid);
	}

	return ok;
}

static void
close_board(struct pimax_p3c_hid *hid)
{
	if (hid->thread.initialized) {
		os_thread_helper_destroy(&hid->thread);
	}

	close_interfaces(hid);

	xrt_atomic_s32_store(&hid->report_count, 0);
	xrt_atomic_s32_store(&hid->lost, 0);
}

//! Opened just before a re-enumeration, the streams die at once, so probe again and retry.
static bool
open_board(struct xrt_prober *xp, struct pimax_p3c_hid *hid)
{
	const timepoint_ns deadline_ns =
	    os_monotonic_get_ns() + (timepoint_ns)PIMAX_P3C_OPEN_TIMEOUT_MS * U_TIME_1MS_IN_NS;

	while (true) {
		if (open_interfaces(xp, hid)) {
			if (start_thread(hid) && wait_for_status(hid)) {
				return true;
			}
			close_board(hid);
		}

		if (os_monotonic_get_ns() >= deadline_ns) {
#ifdef XRT_OS_LINUX
			PIMAX_P3C_ERROR(hid, "Failed to open the headset, are the xr-hardware udev rules installed?");
#else
			PIMAX_P3C_ERROR(hid, "Failed to open the headset.");
#endif
			return false;
		}

		PIMAX_P3C_INFO(hid, "Headset not ready, probing again.");
		os_nanosleep(PIMAX_P3C_OPEN_RETRY_MS * U_TIME_1MS_IN_NS);

		if (xrt_prober_probe(xp) != XRT_SUCCESS) {
			PIMAX_P3C_ERROR(hid, "Failed to probe for the headset.");
			return false;
		}
	}
}

//! Switches the Lighthouse faceplate on if the headset has left it off.
static void
check_faceplate(struct pimax_p3c_hid *hid)
{
	int32_t status = query_byte(hid, PIMAX_P3C_CMD_FACEPLATE_STATUS, PIMAX_P3C_SUB_DEVICE_HMD, 0x00);
	PIMAX_P3C_DEBUG(hid, "Lighthouse faceplate status %i.", status);

	hid->has_faceplate = true;

	if (status < 0) {
		return;
	}

	if ((status & PIMAX_P3C_FACEPLATE_PRESENT) == 0) {
		if (hid->model->faceplate_built_in) {
			PIMAX_P3C_WARN(hid,
			               "The headset does not detect its Lighthouse faceplate, it may not be tracked.");
		} else {
			hid->has_faceplate = false;
		}
		return;
	}

	if ((status & PIMAX_P3C_FACEPLATE_ON) == 0) {
		if (query_byte(hid, PIMAX_P3C_CMD_FACEPLATE_CTRL, PIMAX_P3C_SUB_DEVICE_HMD,
		               PIMAX_P3C_FACEPLATE_CTRL_ON) >= 0) {
			PIMAX_P3C_INFO(hid, "Lighthouse faceplate was off, switched it on.");
		} else {
			PIMAX_P3C_WARN(hid, "Lighthouse faceplate is off and did not confirm being switched on.");
		}
	}
}

//! The reply is a length and that many characters.
static void
read_serial(struct pimax_p3c_hid *hid)
{
	const uint8_t arg = PIMAX_P3C_READ_SERIAL_ARG;
	uint8_t payload[PIMAX_P3C_REPORT_SIZE];
	int32_t ret = query(hid, PIMAX_P3C_CMD_READ_SERIAL, PIMAX_P3C_SUB_DEVICE_HMD, &arg, 1, payload);
	if (ret < 1) {
		PIMAX_P3C_DEBUG(hid, "The headset did not give its serial number.");
		return;
	}

	size_t size = (size_t)ret;
	size_t count = payload[0];
	if (count > size - 1) {
		count = size - 1;
	}

	size_t length = 0;
	for (size_t i = 0; i < count && length < sizeof(hid->serial) - 1; i++) {
		uint8_t c = payload[1 + i];
		if (c >= 0x20 && c <= 0x7e) {
			hid->serial[length++] = (char)c;
		}
	}
	hid->serial[length] = '\0';

	PIMAX_P3C_DEBUG(hid, "Serial number '%s'.", hid->serial);
}

static void
read_brightness(struct pimax_p3c_hid *hid)
{
	uint8_t value;
	if (!read_field_byte(hid, PIMAX_P3C_FIELD_PANEL_BRIGHTNESS, &value) || value < PIMAX_P3C_PANEL_BRIGHTNESS_MIN ||
	    value > PIMAX_P3C_PANEL_BRIGHTNESS_MAX) {
		PIMAX_P3C_DEBUG(hid, "The headset did not give its panel brightness.");
		return;
	}

	os_mutex_lock(&hid->brightness.mutex);
	hid->brightness.current = value;
	os_mutex_unlock(&hid->brightness.mutex);

	PIMAX_P3C_DEBUG(hid, "Panel brightness %u%%.", value);
}


/*
 *
 * 'Exported' functions.
 *
 */

bool
pimax_p3c_hid_is_present(struct xrt_prober *xp)
{
	struct xrt_prober_device **xpdevs = NULL;
	size_t xpdev_count = 0;

	if (xrt_prober_lock_list(xp, &xpdevs, &xpdev_count) != XRT_SUCCESS) {
		return false;
	}

	bool present = false;
	for (size_t i = 0; i < xpdev_count && !present; i++) {
		const struct xrt_prober_device *dev = xpdevs[i];
		if (dev->bus != XRT_BUS_TYPE_USB || dev->vendor_id != PIMAX_P3C_VID) {
			continue;
		}

		for (size_t k = 0; k < ARRAY_SIZE(models) && !present; k++) {
			present = dev->product_id == models[k].board_pid || dev->product_id == models[k].display_pid;
		}
	}

	xrt_prober_unlock_list(xp, &xpdevs);

	return present;
}

struct pimax_p3c_hid *
pimax_p3c_hid_create(struct xrt_prober *xp)
{
	struct pimax_p3c_hid *hid = U_TYPED_CALLOC(struct pimax_p3c_hid);
	hid->log_level = debug_get_log_option_pimax_p3c_log();
	xrt_atomic_s32_store(&hid->wanted, -1);
	xrt_atomic_s32_store(&hid->reply, -1);
	os_mutex_init(&hid->write_mutex);
	os_mutex_init(&hid->reply_mutex);
	os_mutex_init(&hid->brightness.mutex);
	hid->brightness.current = -1;

	if (!open_board(xp, hid)) {
		pimax_p3c_hid_destroy(&hid);
		return NULL;
	}

	PIMAX_P3C_INFO(hid, "%s opened.", hid->model->name);

	check_faceplate(hid);
	read_serial(hid);
	read_brightness(hid);

	return hid;
}

void
pimax_p3c_hid_destroy(struct pimax_p3c_hid **hid_ptr)
{
	struct pimax_p3c_hid *hid = *hid_ptr;
	if (hid == NULL) {
		return;
	}

	close_board(hid);
	os_mutex_destroy(&hid->brightness.mutex);
	os_mutex_destroy(&hid->reply_mutex);
	os_mutex_destroy(&hid->write_mutex);

	if (hid->imu.relation_hist != NULL) {
		m_imu_3dof_close(&hid->imu.fusion);
		m_relation_history_destroy(&hid->imu.relation_hist);
	}

	free(hid);
	*hid_ptr = NULL;
}

const struct pimax_p3c_model *
pimax_p3c_hid_get_model(struct pimax_p3c_hid *hid)
{
	return hid->model;
}

void
pimax_p3c_hid_wait_for_display(struct pimax_p3c_hid *hid)
{
	const int64_t sleep_ms = debug_get_num_option_pimax_p3c_display_sleep_ms();
	const timepoint_ns until_ns = hid->heartbeat_start_ns + sleep_ms * U_TIME_1MS_IN_NS;
	const timepoint_ns now_ns = os_monotonic_get_ns();

	if (now_ns >= until_ns) {
		return;
	}

	PIMAX_P3C_INFO(hid, "Giving the display %" PRIi64 " ms more to come up.",
	               (int64_t)((until_ns - now_ns) / U_TIME_1MS_IN_NS));
	os_nanosleep(until_ns - now_ns);
}

bool
pimax_p3c_hid_has_faceplate(struct pimax_p3c_hid *hid)
{
	return hid->has_faceplate;
}

const char *
pimax_p3c_hid_get_serial(struct pimax_p3c_hid *hid)
{
	return hid->serial;
}

float
pimax_p3c_hid_get_ipd(struct pimax_p3c_hid *hid)
{
	return (float)xrt_atomic_s32_load(&hid->ipd) * PIMAX_P3C_IPD_UNIT_METERS;
}

uint32_t
pimax_p3c_hid_get_buttons(struct pimax_p3c_hid *hid)
{
	return (uint32_t)xrt_atomic_s32_load(&hid->buttons);
}

void
pimax_p3c_hid_start_orientation(struct pimax_p3c_hid *hid)
{
	m_relation_history_create(&hid->imu.relation_hist);
	m_imu_3dof_init(&hid->imu.fusion, M_IMU_3DOF_USE_GRAVITY_DUR_20MS);

	struct xrt_space_relation identity = XRT_SPACE_RELATION_ZERO;
	identity.relation_flags = XRT_SPACE_RELATION_ORIENTATION_VALID_BIT;
	m_relation_history_push(hid->imu.relation_hist, &identity, os_monotonic_get_ns());

	xrt_atomic_s32_store(&hid->imu.fusing, 1);
}

void
pimax_p3c_hid_get_orientation(struct pimax_p3c_hid *hid,
                              int64_t at_timestamp_ns,
                              struct xrt_space_relation *out_relation)
{
	struct xrt_space_relation relation = XRT_SPACE_RELATION_ZERO;

	int64_t latest_ns = 0;
	struct xrt_space_relation latest = XRT_SPACE_RELATION_ZERO;
	bool have_latest = m_relation_history_get_latest(hid->imu.relation_hist, &latest_ns, &latest);
	if (have_latest &&
	    os_monotonic_get_ns() - latest_ns > (timepoint_ns)PIMAX_P3C_IMU_STALE_MS * U_TIME_1MS_IN_NS) {
		relation = latest;
		relation.relation_flags &=
		    ~(XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT);
		relation.angular_velocity = (struct xrt_vec3)XRT_VEC3_ZERO;
	} else if (m_relation_history_get(hid->imu.relation_hist, at_timestamp_ns, &relation) ==
	           M_RELATION_HISTORY_RESULT_INVALID) {
		PIMAX_P3C_ERROR(hid, "No poses have been pushed into the relation history.");
	}

	if ((relation.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) != 0) {
		math_quat_normalize(&relation.pose.orientation);
	}

	*out_relation = relation;
}

int32_t
pimax_p3c_hid_get_brightness(struct pimax_p3c_hid *hid)
{
	os_mutex_lock(&hid->brightness.mutex);
	int32_t value = hid->brightness.current;
	os_mutex_unlock(&hid->brightness.mutex);

	return value;
}

bool
pimax_p3c_hid_set_brightness(struct pimax_p3c_hid *hid, int32_t percent, bool relative)
{
	os_mutex_lock(&hid->brightness.mutex);

	bool ok = hid->brightness.current >= 0;
	if (ok) {
		int32_t value = relative ? hid->brightness.current + percent : percent;
		value = CLAMP(value, PIMAX_P3C_PANEL_BRIGHTNESS_MIN, PIMAX_P3C_PANEL_BRIGHTNESS_MAX);

		const uint8_t payload = (uint8_t)value;
		ok = send_command(hid, PIMAX_P3C_CMD_PANEL_BRIGHTNESS, PIMAX_P3C_SUB_DEVICE_HMD, &payload, 1);
		if (ok) {
			hid->brightness.current = value;
			if (!write_field_byte(hid, PIMAX_P3C_FIELD_PANEL_BRIGHTNESS, payload)) {
				PIMAX_P3C_WARN(hid, "Could not store the panel brightness on the headset.");
			}
		}
	}

	os_mutex_unlock(&hid->brightness.mutex);

	return ok;
}
