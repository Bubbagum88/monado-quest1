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

	bool has_faceplate;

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
send_heartbeat(struct pimax_p3c_hid *hid)
{
	const uint8_t fps = PIMAX_P3C_HEARTBEAT_FPS_MEASURE;

	// Ignoring errors, a lost board shows as a failed read.
	(void)send_command(hid, PIMAX_P3C_CMD_PC_HEARTBEAT, PIMAX_P3C_SUB_DEVICE_HMD, &fps, 1);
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

	if (xrt_atomic_s32_load(&hid->report_count) < PIMAX_P3C_STATUS_SETTLE_REPORTS) {
		xrt_atomic_s32_inc_return(&hid->report_count);
	}
}

static bool
drain(struct pimax_p3c_hid *hid)
{
	uint8_t buf[PIMAX_P3C_REPORT_SIZE];

	for (int i = 0; i < PIMAX_P3C_IFACE_COUNT; i++) {
		while (true) {
			int ret = h_hid_read(hid->devs[i], buf, sizeof(buf), 0);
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

		if (!drain(hid)) {
			// Not an error before the first reports, open_board() retries.
			if (xrt_atomic_s32_load(&hid->report_count) >= PIMAX_P3C_STATUS_SETTLE_REPORTS) {
				PIMAX_P3C_ERROR(hid, "Lost the headset, the panels stay dark until Monado restarts.");
			}
			xrt_atomic_s32_store(&hid->buttons, 0);
			xrt_atomic_s32_store(&hid->lost, 1);
			os_thread_helper_lock(&hid->thread);
			break;
		}

		os_nanosleep(PIMAX_P3C_DRAIN_INTERVAL_MS * U_TIME_1MS_IN_NS);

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

	if (!open_board(xp, hid)) {
		pimax_p3c_hid_destroy(&hid);
		return NULL;
	}

	PIMAX_P3C_INFO(hid, "%s opened.", hid->model->name);

	check_faceplate(hid);
	read_serial(hid);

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
	os_mutex_destroy(&hid->reply_mutex);
	os_mutex_destroy(&hid->write_mutex);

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
