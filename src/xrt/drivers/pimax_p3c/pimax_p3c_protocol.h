// Copyright 2026, Finn Zeruhn
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pimax P3C USB HID protocol.
 * @author Finn Zeruhn <fzeruhn@icloud.com>
 * @ingroup drv_pimax_p3c
 */

#pragma once

#include "xrt/xrt_byte_order.h"

#include <assert.h>


#define PIMAX_P3C_VID 0x34a4

/*
 * Host frames are 0x58, the length of what follows, the command, the sub-device, the payload and a zero.
 * Replies are 0x4c, then the same with a CRC-8 of the payload (polynomial 0x07) in place of the zero.
 */
#define PIMAX_P3C_REPORT_SIZE 64
#define PIMAX_P3C_MAGIC_HOST 0x58
#define PIMAX_P3C_MAGIC_DEVICE 0x4c
#define PIMAX_P3C_FRAME_PAYLOAD_OFFSET 4
//! The command, the sub-device and the checksum byte, counted in the length with the payload.
#define PIMAX_P3C_FRAME_LENGTH_OVERHEAD 3

enum pimax_p3c_iface
{
	PIMAX_P3C_IFACE_COMMAND = 0,
	PIMAX_P3C_IFACE_CONTROLLER_STATUS = 1,
	PIMAX_P3C_IFACE_HMD_STATUS = 2,
	PIMAX_P3C_IFACE_MCU_LOG = 3,
	PIMAX_P3C_IFACE_COUNT,
};

enum pimax_p3c_sub_device
{
	PIMAX_P3C_SUB_DEVICE_HMD = 0x00,
};

enum pimax_p3c_cmd
{
	PIMAX_P3C_CMD_READ_SERIAL = 0x16,
	PIMAX_P3C_CMD_FIELD_WRITE = 0x26,
	PIMAX_P3C_CMD_FIELD_READ = 0x27,
	PIMAX_P3C_CMD_PANEL_BRIGHTNESS = 0x2a,
	PIMAX_P3C_CMD_FACEPLATE_CTRL = 0x2b,
	PIMAX_P3C_CMD_FACEPLATE_STATUS = 0x2c,
	PIMAX_P3C_CMD_PC_HEARTBEAT = 0x39,
};

//! What Pimax Play sends with PIMAX_P3C_CMD_READ_SERIAL.
#define PIMAX_P3C_READ_SERIAL_ARG 0x1e
#define PIMAX_P3C_FACEPLATE_CTRL_ON 0x01

/*
 * Named fields the board keeps across power cycles, named by up to 8 bytes, zero-padded. A read sends the name and is
 * answered with the name, the value's length and the value. A write sends the name, the length and the value.
 */
#define PIMAX_P3C_FIELD_NAME_SIZE 8

//! One byte, in percent. The board applies it when the panels come on.
#define PIMAX_P3C_FIELD_PANEL_BRIGHTNESS "pbrg"
#define PIMAX_P3C_PANEL_BRIGHTNESS_MIN 1
#define PIMAX_P3C_PANEL_BRIGHTNESS_MAX 100

#define PIMAX_P3C_HMD_STATUS_HEADER "\x53\x31\x08\x00"

#define PIMAX_P3C_HEARTBEAT_INTERVAL_MS 200
//! The device measures the video rate itself.
#define PIMAX_P3C_HEARTBEAT_FPS_MEASURE 0x00

enum pimax_p3c_faceplate_status
{
	PIMAX_P3C_FACEPLATE_PRESENT = 1 << 0,
	PIMAX_P3C_FACEPLATE_ON = 1 << 1,
};

#pragma pack(push, 1)

struct pimax_p3c_imu_sample
{
	__be16 temperature;
	__be16 accel[3];
	__be16 gyro[3];
};

struct pimax_p3c_hmd_status_report
{
	uint8_t header[4];
	__le32 timestamp_us;
	uint8_t zero0[4];
	struct pimax_p3c_imu_sample first;
	__le16 interval_us;
	struct pimax_p3c_imu_sample second;
	uint8_t unknown0[3];
	__le16 ipd;
	uint8_t unknown1;
	uint8_t zero1;
	uint8_t buttons;
	uint8_t padding[14];
};

//! A one-byte named field, as written and as a read is answered.
struct pimax_p3c_field_byte
{
	uint8_t name[PIMAX_P3C_FIELD_NAME_SIZE];
	uint8_t length;
	uint8_t value;
};

#pragma pack(pop)

static_assert(sizeof(struct pimax_p3c_hmd_status_report) == PIMAX_P3C_REPORT_SIZE, "bad struct size");
static_assert(sizeof(struct pimax_p3c_field_byte) == PIMAX_P3C_FIELD_NAME_SIZE + 2, "bad struct size");

//! Measured: two samples per report from a ~993 Hz sensor.
#define PIMAX_P3C_IMU_REPORT_RATE_HZ 496.0
#define PIMAX_P3C_IMU_ACCEL_COUNTS_PER_G 2048.0
#define PIMAX_P3C_IMU_GYRO_COUNTS_PER_DEG 16.384

// Lens separation as the motors report it.
#define PIMAX_P3C_IPD_UNIT_METERS 0.00001f
#define PIMAX_P3C_IPD_MIN 5000
#define PIMAX_P3C_IPD_MAX 8000
