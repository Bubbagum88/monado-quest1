// Copyright 2026, Quest 1 Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shared-memory pose contract between the Quest 1 pose daemon and the quest1 driver.
 *
 * Layout and field meanings follow Quest1-SteamOS's q1track_shm.h (MIT), so the same daemon
 * can serve both. One writer (the pose daemon, a bionic root process that reads Meta's
 * trackingservice through libossdk), any number of readers. Seqlock: the writer makes `seq`
 * odd, writes, then makes it even again; a reader retries while `seq` is odd or changed
 * during its copy.
 *
 * Poses are in libossdk's tracking space (metres, +Y up, -Z forward, quaternions x,y,z,w) and
 * timestamps are CLOCK_MONOTONIC nanoseconds. That is already the OpenXR convention.
 *
 * @ingroup drv_quest1
 */
#pragma once

#include <stdint.h>

//! Default path on Android (Lineage): a tmpfs file made by the daemon's init service. Override with QUEST1_TRACK_SHM.
#define Q1TRACK_SHM_PATH "/dev/q1track/poses"
#define Q1TRACK_MAGIC 0x4b525431u // "1TRK"
#define Q1TRACK_VERSION 1

#define Q1TRACK_ORI_TRACKED 0x1u
#define Q1TRACK_POS_TRACKED 0x2u
#define Q1TRACK_ORI_VALID 0x4u
#define Q1TRACK_POS_VALID 0x8u

struct q1track_pose
{
	uint32_t valid;       // libossdk returned a state
	uint32_t status;      // Q1TRACK_* bits
	int64_t sample_ns;    // tracking sample time
	int64_t predicted_ns; // time the pose is predicted for
	float orientation[4]; // x, y, z, w
	float position[3];
	float angular_velocity[3]; // rad/s, tracking space
	float linear_velocity[3];  // m/s
	float angular_acceleration[3];
	float linear_acceleration[3];
};

struct q1track_controller
{
	uint64_t id; // libossdk DeviceId, 0 = none
	uint32_t connected;
	uint32_t buttons; // OSSDK::Input::v1::Button bits
	float trigger, grip;
	float stick_x, stick_y;
	float battery; // 0..1, < 0 = unknown
	uint32_t pad;
	struct q1track_pose pose;
};

struct q1track_shm
{
	uint32_t magic, version;
	volatile uint32_t seq;
	uint32_t writer_pid;
	int64_t update_ns; // CLOCK_MONOTONIC time of the last update (staleness check)
	uint64_t updates;
	float ipd; // metres, 0 = unknown
	uint32_t pad;
	struct q1track_pose head;
	struct q1track_controller controller[2]; // [0] left, [1] right

	// client -> daemon: haptics (amplitude 0..1 until the given time)
	volatile uint32_t haptic_seq[2];
	float haptic_amplitude[2];
	int64_t haptic_until_ns[2];
};

/*
 * Haptic requests: Monado's service is not root and the pose file is read-only for it, so haptics
 * go through this small separate file (mode 0666, created by the daemon). The driver writes amplitude
 * and until-time, then increments seq; the daemon sends libossdk setSimpleHaptics(id, amp) every
 * <= 40 ms while active and 0 once finished (the controller expects a refresh every <= 50 ms).
 */
#define Q1TRACK_HAPTIC_PATH "/dev/q1track/haptics"
#define Q1TRACK_HAPTIC_MAGIC 0x48505431u // "1TPH"

struct q1track_haptics
{
	uint32_t magic;
	volatile uint32_t seq[2]; // [0] left, [1] right
	float amplitude[2];       // 0..1
	int64_t until_ns[2];      // CLOCK_MONOTONIC
};

/*
 * Playspace (floor and boundary). Meta's trackingservice has no floor or boundary on Lineage (on Meta's OS
 * Guardian owns them, and the tracking origin is the head when the stack starts), so the shell sets them
 * and Monado's quest1 driver keeps them. Both files are text, mode 0666, created empty by the daemon.
 *
 * Commands, written by the shell into Q1TRACK_PLAYSPACE_CMD_PATH (whole file, one command per line,
 * coordinates in the OpenXR STAGE space as the shell sees it at that moment); the driver applies them
 * within about 250 ms and empties the file:
 *   floor Y                 the floor is at height Y in STAGE now (STAGE moves so that it is at 0)
 *   floor_reset             back to the default eye height (debug.monado.eye_height_m, 1.6 m)
 *   boundary X Z X Z ...    boundary polygon on the floor, up to 64 points (kept fixed in the room:
 *                           a later recenter does not move it)
 *   boundary_clear
 *
 * State, written by the driver into Q1TRACK_PLAYSPACE_PATH after each change (also after a recenter):
 *   version 1
 *   floor_set 0|1
 *   lift_m F                metres between the tracking origin and the STAGE floor
 *   bounds_m W D            largest centred STAGE rectangle inside the boundary, sides >= 0.9144 m, reported by
 *                           xrGetReferenceSpaceBoundsRect (0 0 = none)
 *   recenter_hold F         Oculus button hold progress 0..1 in 0.05 steps (0 = not held): the recenter ring
 *   recenter_seq N          completed recenters since the service started (+1 = play the centering animation;
 *                           every session also gets XrEventDataReferenceSpaceChangePending for LOCAL,
 *                           LOCAL_FLOOR and STAGE)
 *   guardian_trigger H L R  boundary trigger flags (hex) for head, left, right: 0x20 within the trigger distance
 *                           (0.5 m) of the edge or outside it, 0x1 more than 0.25 m outside, 0x80 more than 6 m
 *                           outside (quest1_guardian.h); written on change, at most every 250 ms
 *   guardian_distance_m H L R  signed distance to the edge at that write, positive inside (10000 = unknown)
 *   boundary X Z X Z ...    the polygon in the current STAGE space (empty when none)
 *
 * Lifetime: tmpfs, gone at reboot. Without a persisted tracking map the tracking origin moves at every
 * trackingservice start anyway, so a stored floor or boundary would be wrong after it.
 */
#define Q1TRACK_PLAYSPACE_CMD_PATH "/dev/q1track/playspace-cmd"
#define Q1TRACK_PLAYSPACE_PATH "/dev/q1track/playspace"
#define Q1TRACK_PLAYSPACE_MAX_POINTS 64
