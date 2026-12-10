// Copyright 2026, michaelkrauty
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shared memory ABI published by cv1touchd, version 4.
 *
 * cv1touchd is the single writer of the POSIX shared memory object
 * CV1T_SHM_NAME; readers map it read-only. Every timestamp is CLOCK_MONOTONIC
 * nanoseconds. Poses are in the cv1touch world frame: metres, right-handed,
 * +Y up, quaternions stored x y z w. The hand slots, the sensor block and the
 * alignment are each guarded by a seqlock: the sequence is odd while the
 * writer is mid-update, and a copy is consistent when the sequence is even and
 * unchanged across it. Haptics are not in this segment; they are requests on
 * cv1touchd's control socket.
 *
 * Reader rules:
 * - fstat the object and require st_size >= sizeof(cv1t_shm) before mmap,
 *   mapping an unsized object faults on first access.
 * - Trust nothing until magic equals CV1T_SHM_MAGIC (acquire load) and
 *   version and size match.
 * - A daemon exit zeroes magic; a crash leaves it set, so a stale
 *   heartbeat_host_ns is the crash signal. A restarted daemon creates a new
 *   object: open it again by name.
 * - Gate inputs and poses on CV1T_FLAG_CONNECTED, positions on
 *   CV1T_FLAG_POSITION.
 *
 * @author Michael Krautkramer
 * @ingroup drv_cv1touch
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif


#define CV1T_SHM_NAME "/cv1touch"
#define CV1T_SHM_MAGIC 0x54315643u // "CV1T" little-endian
#define CV1T_SHM_VERSION 4u
#define CV1T_MAX_SENSORS 8

enum
{
	CV1T_HAND_LEFT = 0,
	CV1T_HAND_RIGHT = 1,
	CV1T_HAND_COUNT = 2,
};

// cv1t_controller_state::flags
#define CV1T_FLAG_CALIBRATED (1u << 0u) // factory calibration read, controller paired and seen
#define CV1T_FLAG_CONNECTED (1u << 1u)  // IMU samples arriving, or held through a radio gap
#define CV1T_FLAG_POSITION (1u << 2u)   // optical position fix within the hold window
#define CV1T_FLAG_RADIO_GAP (1u << 3u)  // no IMU sample for over 100 ms (at most 10 s), state held
#define CV1T_FLAG_ASLEEP (1u << 4u)     // the gap began still and sleep beacons arrive

// cv1t_controller_state::buttons
#define CV1T_BTN_A (1u << 0u)
#define CV1T_BTN_B (1u << 1u)
#define CV1T_BTN_X (1u << 2u)
#define CV1T_BTN_Y (1u << 3u)
#define CV1T_BTN_SYSTEM (1u << 4u) // right: Oculus button, left: menu button
#define CV1T_BTN_STICK (1u << 5u)

// cv1t_controller_state::touches
#define CV1T_TOUCH_A (1u << 0u)
#define CV1T_TOUCH_B (1u << 1u)
#define CV1T_TOUCH_X (1u << 2u)
#define CV1T_TOUCH_Y (1u << 3u)
#define CV1T_TOUCH_TRIGGER (1u << 4u)
#define CV1T_TOUCH_STICK (1u << 5u)
#define CV1T_TOUCH_THUMBREST (1u << 6u)

enum
{
	CV1T_CAP_STICK = 0,
	CV1T_CAP_BY = 1,
	CV1T_CAP_TRIGGER = 2,
	CV1T_CAP_AX = 3,
	CV1T_CAP_THUMBREST = 4,
	CV1T_CAP_COUNT = 5,
};

typedef struct cv1t_controller_state
{
	uint64_t sample_host_ns;            // host clock estimate of the newest IMU sample
	uint64_t received_host_ns;          // when its radio report was read
	uint64_t publish_host_ns;           // when the daemon published this snapshot
	uint64_t last_position_fix_host_ns; // newest optical position fix, 0 = never
	uint64_t device_time_ns;            // controller clock of the newest IMU sample
	float orient[4];                    // x y z w, world from controller
	float pos[3];                       // metres, world
	float raw_orient[4];                // unfiltered pose
	float raw_pos[3];
	float lin_vel[3];   // m/s world, of the point pos gives
	float ang_vel[3];   // rad/s controller frame, gyro bias not removed
	float lin_acc[3];   // m/s^2
	float gyro_raw[3];  // rad/s IMU frame, bias not removed
	float gyro_bias[3]; // rad/s, ang_vel minus this is the body rate
	float imu_accel[3]; // newest IMU sample, m/s^2 IMU frame
	float imu_gyro[3];  // same sample, rad/s
	float pos_stddev[3];
	float rot_stddev[3];
	float trigger;  // 0..1
	float grip;     // 0..1
	float stick[2]; // -1..1
	float cap[CV1T_CAP_COUNT];
	uint32_t flags;
	uint32_t buttons;
	uint32_t touches;
	int32_t battery_percent; // 0..100, -1 not known yet
} cv1t_controller_state;

typedef struct cv1t_slot
{
	uint32_t seq; // seqlock, odd while the writer is mid-update
	uint32_t reserved;
	cv1t_controller_state state;
} cv1t_slot;

typedef struct cv1t_sensor_status
{
	char serial[32];
	uint32_t placed;
	uint32_t frames;
	uint32_t pose_fixes[CV1T_HAND_COUNT];
	float camera_orient[4];
	float camera_pos[3];
	uint32_t reserved;
} cv1t_sensor_status;

// cv1t_alignment::valid
#define CV1T_ALIGN_LIGHTHOUSE (1u << 0u)
#define CV1T_ALIGN_RENDER_LEFT (1u << 1u)
#define CV1T_ALIGN_RENDER_RIGHT (1u << 2u)

typedef struct cv1t_alignment
{
	uint64_t universe_id;
	uint32_t valid;
	uint32_t reserved_position;
	float lighthouse_orient[4]; // lighthouse universe from cv1touch world, x y z w
	float lighthouse_pos[3];
	float render_orient[CV1T_HAND_COUNT][4]; // controller frame from render model frame
	float render_pos[CV1T_HAND_COUNT][3];
	uint32_t reserved_rotation;
} cv1t_alignment;

typedef struct cv1t_shm
{
	uint32_t magic; // written last on create, zeroed on daemon exit
	uint32_t version;
	uint32_t size;
	uint32_t update_futex; // incremented after each publish round, futex word
	uint64_t generation;   // random per daemon start
	uint64_t heartbeat_host_ns;
	uint32_t daemon_pid;
	uint32_t sensor_count; // guarded by sensor_seq
	uint32_t sensor_seq;
	uint32_t reserved;
	cv1t_slot hands[CV1T_HAND_COUNT];
	cv1t_sensor_status sensors[CV1T_MAX_SENSORS];
	uint32_t alignment_seq;
	uint32_t reserved2;
	cv1t_alignment alignment;
} cv1t_shm;


#ifdef __cplusplus
#define CV1T_STATIC_ASSERT(c, m) static_assert(c, m)
#else
#define CV1T_STATIC_ASSERT(c, m) _Static_assert(c, m)
#endif

#define CV1T_ASSERT_OFFSET(type, field, offset)                                                                        \
	CV1T_STATIC_ASSERT(offsetof(type, field) == (offset), #type "." #field " ABI")

CV1T_STATIC_ASSERT(sizeof(cv1t_controller_state) == 256, "cv1t_controller_state ABI");
CV1T_ASSERT_OFFSET(cv1t_controller_state, sample_host_ns, 0);
CV1T_ASSERT_OFFSET(cv1t_controller_state, received_host_ns, 8);
CV1T_ASSERT_OFFSET(cv1t_controller_state, publish_host_ns, 16);
CV1T_ASSERT_OFFSET(cv1t_controller_state, last_position_fix_host_ns, 24);
CV1T_ASSERT_OFFSET(cv1t_controller_state, device_time_ns, 32);
CV1T_ASSERT_OFFSET(cv1t_controller_state, orient, 40);
CV1T_ASSERT_OFFSET(cv1t_controller_state, pos, 56);
CV1T_ASSERT_OFFSET(cv1t_controller_state, raw_orient, 68);
CV1T_ASSERT_OFFSET(cv1t_controller_state, raw_pos, 84);
CV1T_ASSERT_OFFSET(cv1t_controller_state, lin_vel, 96);
CV1T_ASSERT_OFFSET(cv1t_controller_state, ang_vel, 108);
CV1T_ASSERT_OFFSET(cv1t_controller_state, lin_acc, 120);
CV1T_ASSERT_OFFSET(cv1t_controller_state, gyro_raw, 132);
CV1T_ASSERT_OFFSET(cv1t_controller_state, gyro_bias, 144);
CV1T_ASSERT_OFFSET(cv1t_controller_state, imu_accel, 156);
CV1T_ASSERT_OFFSET(cv1t_controller_state, imu_gyro, 168);
CV1T_ASSERT_OFFSET(cv1t_controller_state, pos_stddev, 180);
CV1T_ASSERT_OFFSET(cv1t_controller_state, rot_stddev, 192);
CV1T_ASSERT_OFFSET(cv1t_controller_state, trigger, 204);
CV1T_ASSERT_OFFSET(cv1t_controller_state, grip, 208);
CV1T_ASSERT_OFFSET(cv1t_controller_state, stick, 212);
CV1T_ASSERT_OFFSET(cv1t_controller_state, cap, 220);
CV1T_ASSERT_OFFSET(cv1t_controller_state, flags, 240);
CV1T_ASSERT_OFFSET(cv1t_controller_state, buttons, 244);
CV1T_ASSERT_OFFSET(cv1t_controller_state, touches, 248);
CV1T_ASSERT_OFFSET(cv1t_controller_state, battery_percent, 252);

CV1T_STATIC_ASSERT(sizeof(cv1t_slot) == 264, "cv1t_slot ABI");
CV1T_ASSERT_OFFSET(cv1t_slot, seq, 0);
CV1T_ASSERT_OFFSET(cv1t_slot, reserved, 4);
CV1T_ASSERT_OFFSET(cv1t_slot, state, 8);

CV1T_STATIC_ASSERT(sizeof(cv1t_sensor_status) == 80, "cv1t_sensor_status ABI");
CV1T_ASSERT_OFFSET(cv1t_sensor_status, serial, 0);
CV1T_ASSERT_OFFSET(cv1t_sensor_status, placed, 32);
CV1T_ASSERT_OFFSET(cv1t_sensor_status, frames, 36);
CV1T_ASSERT_OFFSET(cv1t_sensor_status, pose_fixes, 40);
CV1T_ASSERT_OFFSET(cv1t_sensor_status, camera_orient, 48);
CV1T_ASSERT_OFFSET(cv1t_sensor_status, camera_pos, 64);
CV1T_ASSERT_OFFSET(cv1t_sensor_status, reserved, 76);

CV1T_STATIC_ASSERT(sizeof(cv1t_alignment) == 104, "cv1t_alignment ABI");
CV1T_ASSERT_OFFSET(cv1t_alignment, universe_id, 0);
CV1T_ASSERT_OFFSET(cv1t_alignment, valid, 8);
CV1T_ASSERT_OFFSET(cv1t_alignment, reserved_position, 12);
CV1T_ASSERT_OFFSET(cv1t_alignment, lighthouse_orient, 16);
CV1T_ASSERT_OFFSET(cv1t_alignment, lighthouse_pos, 32);
CV1T_ASSERT_OFFSET(cv1t_alignment, render_orient, 44);
CV1T_ASSERT_OFFSET(cv1t_alignment, render_pos, 76);
CV1T_ASSERT_OFFSET(cv1t_alignment, reserved_rotation, 100);

CV1T_STATIC_ASSERT(sizeof(cv1t_shm) == 1328, "cv1t_shm ABI");
CV1T_ASSERT_OFFSET(cv1t_shm, magic, 0);
CV1T_ASSERT_OFFSET(cv1t_shm, version, 4);
CV1T_ASSERT_OFFSET(cv1t_shm, size, 8);
CV1T_ASSERT_OFFSET(cv1t_shm, update_futex, 12);
CV1T_ASSERT_OFFSET(cv1t_shm, generation, 16);
CV1T_ASSERT_OFFSET(cv1t_shm, heartbeat_host_ns, 24);
CV1T_ASSERT_OFFSET(cv1t_shm, daemon_pid, 32);
CV1T_ASSERT_OFFSET(cv1t_shm, sensor_count, 36);
CV1T_ASSERT_OFFSET(cv1t_shm, sensor_seq, 40);
CV1T_ASSERT_OFFSET(cv1t_shm, reserved, 44);
CV1T_ASSERT_OFFSET(cv1t_shm, hands, 48);
CV1T_ASSERT_OFFSET(cv1t_shm, sensors, 576);
CV1T_ASSERT_OFFSET(cv1t_shm, alignment_seq, 1216);
CV1T_ASSERT_OFFSET(cv1t_shm, reserved2, 1220);
CV1T_ASSERT_OFFSET(cv1t_shm, alignment, 1224);

#undef CV1T_ASSERT_OFFSET


#ifdef __cplusplus
}
#endif
