// Copyright 2026, michaelkrauty
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Rift CV1 Touch controllers published by cv1touchd.
 * @author Michael Krautkramer
 * @ingroup drv_cv1touch
 */

#include "xrt/xrt_defines.h"
#include "xrt/xrt_device.h"
#include "xrt/xrt_tracking.h"

#include "os/os_threading.h"
#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_predict.h"
#include "math/m_space.h"

#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "util/u_tracking_origin.h"

#include "cv1touch_interface.h"
#include "cv1touch_shm.h"

#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>


DEBUG_GET_ONCE_BOOL_OPTION(cv1touch_enable, "XRT_CV1TOUCH_ENABLE", true)
DEBUG_GET_ONCE_LOG_OPTION(cv1touch_log, "CV1TOUCH_LOG", U_LOGGING_INFO)
DEBUG_GET_ONCE_OPTION(cv1touch_shm_name, "CV1TOUCH_SHM_NAME", CV1T_SHM_NAME)

#define CV1T_DEBUG(sys, ...) U_LOG_IFL_D((sys)->log_level, __VA_ARGS__)
#define CV1T_INFO(sys, ...) U_LOG_IFL_I((sys)->log_level, __VA_ARGS__)
#define CV1T_WARN(sys, ...) U_LOG_IFL_W((sys)->log_level, __VA_ARGS__)
#define CV1T_ERROR(sys, ...) U_LOG_IFL_E((sys)->log_level, __VA_ARGS__)

// A heartbeat this old means cv1touchd crashed.
#define DAEMON_STALE_NS (2 * U_TIME_1S_IN_NS)
// How often to look for a daemon that is not running.
#define REOPEN_NS (500 * U_TIME_1MS_IN_NS)
// A sample this old is held still.
#define STALE_SAMPLE_NS (100 * U_TIME_1MS_IN_NS)
// A sample this old means cv1touchd stopped publishing the controller.
#define DEAD_SAMPLE_NS (1 * U_TIME_1S_IN_NS)
// The same during a radio gap, which cv1touchd holds for at most 10 s.
#define GAP_SAMPLE_NS (11 * U_TIME_1S_IN_NS)
// IMU only time after the last optical fix that still counts as tracked.
#define COAST_NS (250 * U_TIME_1MS_IN_NS)
// Furthest a pose is predicted from its sample.
#define MAX_PREDICT_NS (100 * U_TIME_1MS_IN_NS)
// Seqlock attempts before falling back to the last good copy.
#define READ_TRIES 1000
// Control socket send and reply timeout.
#define SOCKET_TIMEOUT_MS 100

/*!
 * Mirror-symmetric transforms from cv1touchd's factory LED/IMU controller frame
 * to the OpenXR Oculus Touch CV1 grip and aim poses.
 */
static const struct xrt_pose CV1TOUCH_GRIP_OFFSET[CV1T_HAND_COUNT] = {
    [CV1T_HAND_LEFT] =
        {
            .orientation = {+0.507804f, -0.016452f, -0.026885f, +0.860896f},
            .position = {+0.000240f, -0.033058f, +0.037104f},
        },
    [CV1T_HAND_RIGHT] =
        {
            .orientation = {+0.507804f, +0.016452f, +0.026885f, +0.860896f},
            .position = {-0.000240f, -0.033058f, +0.037104f},
        },
};

static const struct xrt_pose CV1TOUCH_AIM_OFFSET[CV1T_HAND_COUNT] = {
    [CV1T_HAND_LEFT] =
        {
            .orientation = {+0.009323f, -0.000805f, -0.031508f, +0.999460f},
            .position = {+0.002338f, -0.001358f, -0.057319f},
        },
    [CV1T_HAND_RIGHT] =
        {
            .orientation = {+0.009323f, +0.000805f, +0.031508f, +0.999460f},
            .position = {-0.002338f, -0.001358f, -0.057319f},
        },
};

enum cv1touch_input_index
{
	CV1TOUCH_GRIP_POSE,
	CV1TOUCH_AIM_POSE,
	CV1TOUCH_PALM_POSE,
	CV1TOUCH_LOWER_CLICK, // X or A
	CV1TOUCH_LOWER_TOUCH,
	CV1TOUCH_UPPER_CLICK, // Y or B
	CV1TOUCH_UPPER_TOUCH,
	CV1TOUCH_MENU_CLICK, // menu on the left, system on the right
	CV1TOUCH_SQUEEZE_VALUE,
	CV1TOUCH_TRIGGER_TOUCH,
	CV1TOUCH_TRIGGER_VALUE,
	CV1TOUCH_THUMBSTICK_CLICK,
	CV1TOUCH_THUMBSTICK_TOUCH,
	CV1TOUCH_THUMBSTICK,
	CV1TOUCH_THUMBREST_TOUCH,
	CV1TOUCH_TRIGGER_PROXIMITY,
	CV1TOUCH_THUMB_PROXIMITY,
	CV1TOUCH_INPUT_COUNT,
};

struct cv1touch_haptic
{
	float duration_s;
	float frequency_hz;
	float amplitude;
	bool pending;
};

//! State shared by both controllers.
struct cv1touch_system
{
	struct xrt_reference ref;
	struct xrt_tracking_origin origin;
	enum u_logging_level log_level;
	const char *shm_name;
	char socket_path[sizeof(((struct sockaddr_un *)NULL)->sun_path)];

	//! Guards everything below up to haptic_thread.
	struct os_mutex mutex;
	const struct cv1t_shm *shm;
	int64_t last_open_ns;
	bool tried_open;
	bool warned_version;
	struct cv1t_controller_state last[CV1T_HAND_COUNT];
	bool have_last[CV1T_HAND_COUNT];

	//! Sends haptics to cv1touchd; its mutex guards haptic, haptic_next_hand and haptic_warned.
	struct os_thread_helper haptic_thread;
	struct cv1touch_haptic haptic[CV1T_HAND_COUNT];
	int haptic_next_hand;
	bool haptic_warned;
};

struct cv1touch_device
{
	struct xrt_device base;
	struct cv1touch_system *sys;
	int hand;
};

static inline struct cv1touch_device *
cv1touch_device(struct xrt_device *xdev)
{
	return (struct cv1touch_device *)xdev;
}


/*
 *
 * Shared memory.
 *
 */

static const struct cv1t_shm *
map_segment(const char *name)
{
	int fd = shm_open(name, O_RDONLY | O_CLOEXEC, 0);
	if (fd < 0) {
		return NULL;
	}

	// cv1touchd creates the object before sizing it, and touching an unsized mapping faults.
	struct stat st;
	if (fstat(fd, &st) < 0 || (size_t)st.st_size < sizeof(struct cv1t_shm)) {
		close(fd);
		return NULL;
	}

	void *ptr = mmap(NULL, sizeof(struct cv1t_shm), PROT_READ, MAP_SHARED, fd, 0);
	close(fd);

	return ptr == MAP_FAILED ? NULL : (const struct cv1t_shm *)ptr;
}

static void
unmap_segment(const struct cv1t_shm *shm)
{
	munmap((void *)shm, sizeof(*shm));
}

static bool
daemon_alive(const struct cv1t_shm *shm, int64_t now_ns)
{
	if (__atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != CV1T_SHM_MAGIC) {
		return false;
	}
	int64_t heartbeat_ns = (int64_t)__atomic_load_n(&shm->heartbeat_host_ns, __ATOMIC_ACQUIRE);
	return now_ns - heartbeat_ns <= DAEMON_STALE_NS;
}

static bool
segment_valid(const struct cv1t_shm *shm, int64_t now_ns)
{
	if (__atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != CV1T_SHM_MAGIC) {
		return false;
	}
	if (shm->version != CV1T_SHM_VERSION || shm->size != sizeof(struct cv1t_shm)) {
		return false;
	}
	return daemon_alive(shm, now_ns);
}

static void
system_close_locked(struct cv1touch_system *sys)
{
	if (sys->shm != NULL) {
		unmap_segment(sys->shm);
	}
	sys->shm = NULL;
	sys->have_last[CV1T_HAND_LEFT] = false;
	sys->have_last[CV1T_HAND_RIGHT] = false;
}

//! Keeps the mapping on the running daemon, opening it again after a restart.
static bool
system_ensure_open_locked(struct cv1touch_system *sys, int64_t now_ns)
{
	if (sys->shm != NULL && !daemon_alive(sys->shm, now_ns)) {
		CV1T_INFO(sys, "cv1touchd went away, controllers disconnected");
		system_close_locked(sys);
	}
	if (sys->shm != NULL) {
		return true;
	}
	if (sys->tried_open && now_ns - sys->last_open_ns < REOPEN_NS) {
		return false;
	}
	sys->tried_open = true;
	sys->last_open_ns = now_ns;

	const struct cv1t_shm *shm = map_segment(sys->shm_name);
	if (shm == NULL) {
		return false;
	}
	if (__atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE) != CV1T_SHM_MAGIC) {
		unmap_segment(shm);
		return false;
	}
	if (shm->version != CV1T_SHM_VERSION || shm->size != sizeof(struct cv1t_shm)) {
		if (!sys->warned_version) {
			CV1T_ERROR(sys,
			           "cv1touchd shared memory is version %u (%u bytes), expected version %u (%zu bytes)",
			           shm->version, shm->size, CV1T_SHM_VERSION, sizeof(struct cv1t_shm));
			sys->warned_version = true;
		}
		unmap_segment(shm);
		return false;
	}
	if (!daemon_alive(shm, now_ns)) {
		// Left behind by a crashed daemon.
		unmap_segment(shm);
		return false;
	}

	sys->shm = shm;
	CV1T_INFO(sys, "Connected to cv1touchd (generation %" PRIx64 ")", shm->generation);
	return true;
}

//! Consistent copy of one hand slot, or false if the writer kept it busy.
static bool
read_slot(const struct cv1t_slot *slot, struct cv1t_controller_state *out)
{
	for (int i = 0; i < READ_TRIES; i++) {
		uint32_t seq = __atomic_load_n(&slot->seq, __ATOMIC_ACQUIRE);
		if ((seq & 1u) != 0) {
			continue;
		}
		memcpy(out, (const void *)&slot->state, sizeof(*out));
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		if (__atomic_load_n(&slot->seq, __ATOMIC_RELAXED) == seq) {
			return true;
		}
	}
	return false;
}

static bool
system_read_hand(struct cv1touch_system *sys, int hand, int64_t now_ns, struct cv1t_controller_state *out)
{
	bool ok = false;

	os_mutex_lock(&sys->mutex);
	if (system_ensure_open_locked(sys, now_ns)) {
		if (read_slot(&sys->shm->hands[hand], &sys->last[hand])) {
			sys->have_last[hand] = true;
		}
		ok = sys->have_last[hand];
		*out = sys->last[hand];
	}
	os_mutex_unlock(&sys->mutex);

	return ok;
}

//! Whether the state shows a connected controller whose sample is still current.
static bool
state_live(const struct cv1t_controller_state *st, int64_t now_ns)
{
	if ((st->flags & CV1T_FLAG_CONNECTED) == 0) {
		return false;
	}
	int64_t age_ns = now_ns - (int64_t)st->sample_host_ns;
	int64_t max_ns = (st->flags & CV1T_FLAG_RADIO_GAP) != 0 ? GAP_SAMPLE_NS : DEAD_SAMPLE_NS;
	return age_ns <= max_ns;
}


/*
 *
 * Haptics.
 *
 */

//! Formats a non-negative scaled integer as ASCII decimal regardless of LC_NUMERIC.
static uint32_t
scale_rounded(float value, uint32_t scale)
{
	if (!(value > 0.0f)) {
		return 0;
	}
	return (uint32_t)lroundf(value * (float)scale);
}

//! One request line to cv1touchd's control socket, true on an "ok" reply.
static bool
send_control_line(const char *path, const char *line)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		return false;
	}

	struct timeval tv = {.tv_sec = 0, .tv_usec = SOCKET_TIMEOUT_MS * 1000};
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	struct sockaddr_un addr = {.sun_family = AF_UNIX};
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

	char reply[64] = {0};
	size_t got = 0;
	bool ok = connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
	          send(fd, line, strlen(line), MSG_NOSIGNAL) == (ssize_t)strlen(line);
	while (ok && got < sizeof(reply) - 1 && memchr(reply, '\n', got) == NULL) {
		ssize_t n = recv(fd, reply + got, sizeof(reply) - 1 - got, 0);
		ok = n > 0;
		got += ok ? (size_t)n : 0;
	}
	close(fd);

	return ok && strncmp(reply, "ok", 2) == 0;
}

static void
send_haptic(struct cv1touch_system *sys, int hand, const struct cv1touch_haptic *haptic)
{
	// Format with integer division so LC_NUMERIC never emits a decimal comma.
	uint32_t dur_10k = scale_rounded(haptic->duration_s, 10000u);
	uint32_t freq_10 = scale_rounded(haptic->frequency_hz, 10u);
	uint32_t amp_1k = scale_rounded(haptic->amplitude, 1000u);

	char line[96];
	snprintf(line, sizeof(line), "haptic %s %u.%04u %u.%01u %u.%03u\n", hand == CV1T_HAND_LEFT ? "left" : "right",
	         dur_10k / 10000u, dur_10k % 10000u, freq_10 / 10u, freq_10 % 10u, amp_1k / 1000u, amp_1k % 1000u);

	bool ok = sys->socket_path[0] != '\0' && send_control_line(sys->socket_path, line);

	// Warn once per run of failures.
	os_thread_helper_lock(&sys->haptic_thread);
	if (!ok && !sys->haptic_warned) {
		CV1T_WARN(sys, "Could not send haptics to cv1touchd at '%s'", sys->socket_path);
	}
	sys->haptic_warned = !ok;
	os_thread_helper_unlock(&sys->haptic_thread);
}

//! Sends the newest haptic request per hand, off the caller's thread.
static void *
haptic_run(void *ptr)
{
	struct cv1touch_system *sys = (struct cv1touch_system *)ptr;

	os_thread_name_self("cv1touch: haptics");

	os_thread_helper_lock(&sys->haptic_thread);
	while (os_thread_helper_is_running_locked(&sys->haptic_thread)) {
		int hand = -1;
		for (int i = 0; i < CV1T_HAND_COUNT; i++) {
			int cand = (sys->haptic_next_hand + i) % CV1T_HAND_COUNT;
			if (sys->haptic[cand].pending) {
				hand = cand;
				break;
			}
		}
		if (hand < 0) {
			os_thread_helper_wait_locked(&sys->haptic_thread);
			continue;
		}

		struct cv1touch_haptic haptic = sys->haptic[hand];
		sys->haptic[hand].pending = false;
		sys->haptic_next_hand = (hand + 1) % CV1T_HAND_COUNT;

		os_thread_helper_unlock(&sys->haptic_thread);
		send_haptic(sys, hand, &haptic);
		os_thread_helper_lock(&sys->haptic_thread);
	}
	os_thread_helper_unlock(&sys->haptic_thread);

	return NULL;
}

//! Into cv1touchd's accepted ranges: duration (0, 10] s, frequency (0, 1000] Hz, amplitude [0, 1].
static struct cv1touch_haptic
haptic_from_vibration(const struct xrt_output_value_vibration *v)
{
	float duration_s = v->duration_ns > 0 ? (float)time_ns_to_s(v->duration_ns) : 0.01f;
	float frequency_hz = v->frequency > 0.0f && isfinite(v->frequency) ? v->frequency : 320.0f;
	float amplitude = isfinite(v->amplitude) ? v->amplitude : 0.0f;

	return (struct cv1touch_haptic){
	    // The line carries 4 and 1 decimals, so keep the minimums printable.
	    .duration_s = CLAMP(duration_s, 0.001f, 10.0f),
	    .frequency_hz = CLAMP(frequency_hz, 1.0f, 1000.0f),
	    .amplitude = CLAMP(amplitude, 0.0f, 1.0f),
	    .pending = true,
	};
}


/*
 *
 * Device functions.
 *
 */

static void
cv1touch_system_destroy(struct cv1touch_system *sys)
{
	os_thread_helper_destroy(&sys->haptic_thread);
	system_close_locked(sys);
	os_mutex_destroy(&sys->mutex);
	free(sys);
}

static void
cv1touch_device_destroy(struct xrt_device *xdev)
{
	struct cv1touch_device *dev = cv1touch_device(xdev);

	if (xrt_reference_dec_and_is_zero(&dev->sys->ref)) {
		cv1touch_system_destroy(dev->sys);
	}
	u_device_free(&dev->base);
}

static const struct xrt_pose *
pose_offset_for_input(int hand, enum xrt_input_name name)
{
	switch (name) {
	case XRT_INPUT_TOUCH_GRIP_POSE:
	case XRT_INPUT_GENERIC_PALM_POSE: return &CV1TOUCH_GRIP_OFFSET[hand];
	case XRT_INPUT_TOUCH_AIM_POSE: return &CV1TOUCH_AIM_OFFSET[hand];
	default: return NULL;
	}
}

static bool
quat_finite_nonzero(const struct xrt_quat *q)
{
	if (!isfinite(q->x) || !isfinite(q->y) || !isfinite(q->z) || !isfinite(q->w)) {
		return false;
	}
	float norm_sq = q->x * q->x + q->y * q->y + q->z * q->z + q->w * q->w;
	return isfinite(norm_sq) && norm_sq > 1e-12f;
}

static xrt_result_t
cv1touch_device_get_tracked_pose(struct xrt_device *xdev,
                                 const enum xrt_input_name name,
                                 const int64_t at_timestamp_ns,
                                 struct xrt_space_relation *const out_relation)
{
	struct cv1touch_device *dev = cv1touch_device(xdev);
	const struct xrt_pose *pose_offset = pose_offset_for_input(dev->hand, name);

	if (pose_offset == NULL) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&dev->base, dev->sys->log_level, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}

	*out_relation = (struct xrt_space_relation)XRT_SPACE_RELATION_ZERO;

	int64_t now_ns = os_monotonic_get_ns();
	struct cv1t_controller_state st;
	if (!system_read_hand(dev->sys, dev->hand, now_ns, &st) || !state_live(&st, now_ns)) {
		return XRT_SUCCESS;
	}

	struct xrt_quat orient = {st.orient[0], st.orient[1], st.orient[2], st.orient[3]};
	struct xrt_vec3 pos = {st.pos[0], st.pos[1], st.pos[2]};
	if (!quat_finite_nonzero(&orient) || !math_vec3_validate(&pos)) {
		return XRT_SUCCESS;
	}
	math_quat_normalize(&orient);

	int64_t sample_ns = (int64_t)st.sample_host_ns;
	bool stale = now_ns - sample_ns > STALE_SAMPLE_NS;
	// A radio gap holds the controller as it was, not placed in time.
	bool gap = (st.flags & CV1T_FLAG_RADIO_GAP) != 0;
	bool moving = !stale && !gap;
	bool fixed = st.last_position_fix_host_ns != 0 && now_ns - (int64_t)st.last_position_fix_host_ns <= COAST_NS;

	struct xrt_space_relation rel = XRT_SPACE_RELATION_ZERO;
	rel.pose.orientation = orient;
	rel.pose.position = pos;
	uint32_t flags =
	    (uint32_t)XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | (uint32_t)XRT_SPACE_RELATION_POSITION_VALID_BIT;

	if (moving) {
		// The gyro rate less its bias is in the controller frame, Monado wants it in the base space.
		struct xrt_vec3 body = {
		    st.ang_vel[0] - st.gyro_bias[0],
		    st.ang_vel[1] - st.gyro_bias[1],
		    st.ang_vel[2] - st.gyro_bias[2],
		};
		flags |= (uint32_t)XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT;
		if (math_vec3_validate(&body)) {
			math_quat_rotate_vec3(&rel.pose.orientation, &body, &rel.angular_velocity);
			flags |= (uint32_t)XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT;
		}
	}
	if (moving && fixed && (st.flags & CV1T_FLAG_POSITION) != 0) {
		// Without a recent optical fix the position is held, never extrapolated.
		struct xrt_vec3 lin_vel = {st.lin_vel[0], st.lin_vel[1], st.lin_vel[2]};
		flags |= (uint32_t)XRT_SPACE_RELATION_POSITION_TRACKED_BIT;
		if (math_vec3_validate(&lin_vel)) {
			rel.linear_velocity = lin_vel;
			flags |= (uint32_t)XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT;
		}
	} else if (moving && fixed) {
		flags |= (uint32_t)XRT_SPACE_RELATION_POSITION_TRACKED_BIT;
	}
	rel.relation_flags = (enum xrt_space_relation_flags)flags;

	struct xrt_space_relation predicted = rel;
	if (moving) {
		int64_t predict_ns = CLAMP(at_timestamp_ns - sample_ns, -MAX_PREDICT_NS, MAX_PREDICT_NS);
		m_predict_relation(&rel, time_ns_to_s(predict_ns), &predicted);
	}

	// Apply the controller-to-OpenXR pose offset and its tangential lever-arm velocity.
	struct xrt_relation_chain xrc = {0};
	m_relation_chain_push_pose(&xrc, pose_offset);
	m_relation_chain_push_relation(&xrc, &predicted);
	m_relation_chain_resolve(&xrc, out_relation);

	return XRT_SUCCESS;
}

static xrt_result_t
cv1touch_device_update_inputs(struct xrt_device *xdev)
{
	struct cv1touch_device *dev = cv1touch_device(xdev);

	int64_t now_ns = os_monotonic_get_ns();
	struct cv1t_controller_state st;
	bool live = system_read_hand(dev->sys, dev->hand, now_ns, &st) && state_live(&st, now_ns);
	if (!live) {
		// A controller that is gone reports inactive and everything released.
		U_ZERO(&st);
	}

	bool left = dev->hand == CV1T_HAND_LEFT;
	uint32_t lower_button = left ? CV1T_BTN_X : CV1T_BTN_A;
	uint32_t upper_button = left ? CV1T_BTN_Y : CV1T_BTN_B;
	uint32_t lower_touch = left ? CV1T_TOUCH_X : CV1T_TOUCH_A;
	uint32_t upper_touch = left ? CV1T_TOUCH_Y : CV1T_TOUCH_B;
	uint32_t thumb_touches = lower_touch | upper_touch | CV1T_TOUCH_STICK | CV1T_TOUCH_THUMBREST;
	bool stick_click = (st.buttons & CV1T_BTN_STICK) != 0;
	int64_t ts = st.sample_host_ns != 0 ? (int64_t)st.sample_host_ns : now_ns;

	struct xrt_input *inputs = dev->base.inputs;
	for (size_t i = 0; i < dev->base.input_count; i++) {
		inputs[i].active = live;
		inputs[i].timestamp = ts;
	}

	inputs[CV1TOUCH_LOWER_CLICK].value.boolean = (st.buttons & lower_button) != 0;
	inputs[CV1TOUCH_LOWER_TOUCH].value.boolean = (st.touches & lower_touch) != 0;
	inputs[CV1TOUCH_UPPER_CLICK].value.boolean = (st.buttons & upper_button) != 0;
	inputs[CV1TOUCH_UPPER_TOUCH].value.boolean = (st.touches & upper_touch) != 0;
	inputs[CV1TOUCH_MENU_CLICK].value.boolean = (st.buttons & CV1T_BTN_SYSTEM) != 0;
	inputs[CV1TOUCH_SQUEEZE_VALUE].value.vec1.x = CLAMP(st.grip, 0.0f, 1.0f);
	inputs[CV1TOUCH_TRIGGER_TOUCH].value.boolean = (st.touches & CV1T_TOUCH_TRIGGER) != 0;
	inputs[CV1TOUCH_TRIGGER_VALUE].value.vec1.x = CLAMP(st.trigger, 0.0f, 1.0f);
	inputs[CV1TOUCH_THUMBSTICK_CLICK].value.boolean = stick_click;
	// A thumb pressing the stick is touching it.
	inputs[CV1TOUCH_THUMBSTICK_TOUCH].value.boolean = (st.touches & CV1T_TOUCH_STICK) != 0 || stick_click;
	inputs[CV1TOUCH_THUMBSTICK].value.vec2.x = CLAMP(st.stick[0], -1.0f, 1.0f);
	inputs[CV1TOUCH_THUMBSTICK].value.vec2.y = CLAMP(st.stick[1], -1.0f, 1.0f);
	inputs[CV1TOUCH_THUMBREST_TOUCH].value.boolean = (st.touches & CV1T_TOUCH_THUMBREST) != 0;
	inputs[CV1TOUCH_TRIGGER_PROXIMITY].value.boolean = (st.touches & CV1T_TOUCH_TRIGGER) != 0;
	inputs[CV1TOUCH_THUMB_PROXIMITY].value.boolean = (st.touches & thumb_touches) != 0 || stick_click;

	return XRT_SUCCESS;
}

static xrt_result_t
cv1touch_device_set_output(struct xrt_device *xdev, enum xrt_output_name name, const struct xrt_output_value *value)
{
	struct cv1touch_device *dev = cv1touch_device(xdev);
	struct cv1touch_system *sys = dev->sys;

	if (name != XRT_OUTPUT_NAME_TOUCH_HAPTIC || value->type != XRT_OUTPUT_VALUE_TYPE_VIBRATION) {
		return XRT_ERROR_OUTPUT_UNSUPPORTED;
	}

	// Never block the caller on the socket: the newest request per hand wins.
	os_thread_helper_lock(&sys->haptic_thread);
	sys->haptic[dev->hand] = haptic_from_vibration(&value->vibration);
	os_thread_helper_signal_locked(&sys->haptic_thread);
	os_thread_helper_unlock(&sys->haptic_thread);

	return XRT_SUCCESS;
}

static xrt_result_t
cv1touch_device_get_battery_status(struct xrt_device *xdev, bool *out_present, bool *out_charging, float *out_charge)
{
	struct cv1touch_device *dev = cv1touch_device(xdev);

	int64_t now_ns = os_monotonic_get_ns();
	struct cv1t_controller_state st;
	bool live = system_read_hand(dev->sys, dev->hand, now_ns, &st) && state_live(&st, now_ns);

	*out_present = live && st.battery_percent >= 0;
	*out_charging = false;
	*out_charge = *out_present ? (float)st.battery_percent / 100.0f : 0.0f;

	return XRT_SUCCESS;
}


/*
 *
 * Creation.
 *
 */

static struct cv1touch_device *
cv1touch_device_create(struct cv1touch_system *sys, int hand)
{
	struct cv1touch_device *dev =
	    U_DEVICE_ALLOCATE(struct cv1touch_device, U_DEVICE_ALLOC_NO_FLAGS, CV1TOUCH_INPUT_COUNT, 1);
	if (dev == NULL) {
		return NULL;
	}

	bool left = hand == CV1T_HAND_LEFT;
	dev->sys = sys;
	dev->hand = hand;
	xrt_reference_inc(&sys->ref);

	dev->base.name = XRT_DEVICE_TOUCH_CONTROLLER_RIFT_CV1;
	dev->base.device_type = left ? XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER : XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER;
	dev->base.tracking_origin = &sys->origin;
	snprintf(dev->base.str, XRT_DEVICE_NAME_LEN, "Rift CV1 Touch %s (cv1touch)", left ? "Left" : "Right");
	snprintf(dev->base.serial, XRT_DEVICE_NAME_LEN, "cv1touch-%s", left ? "left" : "right");

	struct xrt_input *inputs = dev->base.inputs;
	inputs[CV1TOUCH_GRIP_POSE].name = XRT_INPUT_TOUCH_GRIP_POSE;
	inputs[CV1TOUCH_AIM_POSE].name = XRT_INPUT_TOUCH_AIM_POSE;
	inputs[CV1TOUCH_PALM_POSE].name = XRT_INPUT_GENERIC_PALM_POSE;
	inputs[CV1TOUCH_LOWER_CLICK].name = left ? XRT_INPUT_TOUCH_X_CLICK : XRT_INPUT_TOUCH_A_CLICK;
	inputs[CV1TOUCH_LOWER_TOUCH].name = left ? XRT_INPUT_TOUCH_X_TOUCH : XRT_INPUT_TOUCH_A_TOUCH;
	inputs[CV1TOUCH_UPPER_CLICK].name = left ? XRT_INPUT_TOUCH_Y_CLICK : XRT_INPUT_TOUCH_B_CLICK;
	inputs[CV1TOUCH_UPPER_TOUCH].name = left ? XRT_INPUT_TOUCH_Y_TOUCH : XRT_INPUT_TOUCH_B_TOUCH;
	inputs[CV1TOUCH_MENU_CLICK].name = left ? XRT_INPUT_TOUCH_MENU_CLICK : XRT_INPUT_TOUCH_SYSTEM_CLICK;
	inputs[CV1TOUCH_SQUEEZE_VALUE].name = XRT_INPUT_TOUCH_SQUEEZE_VALUE;
	inputs[CV1TOUCH_TRIGGER_TOUCH].name = XRT_INPUT_TOUCH_TRIGGER_TOUCH;
	inputs[CV1TOUCH_TRIGGER_VALUE].name = XRT_INPUT_TOUCH_TRIGGER_VALUE;
	inputs[CV1TOUCH_THUMBSTICK_CLICK].name = XRT_INPUT_TOUCH_THUMBSTICK_CLICK;
	inputs[CV1TOUCH_THUMBSTICK_TOUCH].name = XRT_INPUT_TOUCH_THUMBSTICK_TOUCH;
	inputs[CV1TOUCH_THUMBSTICK].name = XRT_INPUT_TOUCH_THUMBSTICK;
	inputs[CV1TOUCH_THUMBREST_TOUCH].name = XRT_INPUT_TOUCH_THUMBREST_TOUCH;
	inputs[CV1TOUCH_TRIGGER_PROXIMITY].name = XRT_INPUT_TOUCH_TRIGGER_PROXIMITY;
	inputs[CV1TOUCH_THUMB_PROXIMITY].name = XRT_INPUT_TOUCH_THUMB_PROXIMITY;
	dev->base.outputs[0].name = XRT_OUTPUT_NAME_TOUCH_HAPTIC;

	u_device_populate_function_pointers(&dev->base, cv1touch_device_get_tracked_pose, cv1touch_device_destroy);
	dev->base.update_inputs = cv1touch_device_update_inputs;
	dev->base.set_output = cv1touch_device_set_output;
	dev->base.get_battery_status = cv1touch_device_get_battery_status;

	dev->base.supported.orientation_tracking = true;
	dev->base.supported.position_tracking = true;
	dev->base.supported.battery_status = true;

	cv1touch_device_update_inputs(&dev->base);

	return dev;
}

bool
cv1touch_is_running(void)
{
	if (!debug_get_bool_option_cv1touch_enable()) {
		return false;
	}
	const struct cv1t_shm *shm = map_segment(debug_get_option_cv1touch_shm_name());
	if (shm == NULL) {
		return false;
	}
	bool live = segment_valid(shm, os_monotonic_get_ns());
	unmap_segment(shm);
	return live;
}

uint32_t
cv1touch_create_devices(struct xrt_device *out_xdevs[2])
{
	if (!debug_get_bool_option_cv1touch_enable()) {
		return 0;
	}

	struct cv1touch_system *sys = U_TYPED_CALLOC(struct cv1touch_system);
	if (sys == NULL) {
		return 0;
	}
	sys->log_level = debug_get_log_option_cv1touch_log();
	sys->shm_name = debug_get_option_cv1touch_shm_name();

	if (os_mutex_init(&sys->mutex) != 0) {
		free(sys);
		return 0;
	}
	if (os_thread_helper_init(&sys->haptic_thread) != 0) {
		os_mutex_destroy(&sys->mutex);
		free(sys);
		return 0;
	}

	os_mutex_lock(&sys->mutex);
	bool running = system_ensure_open_locked(sys, os_monotonic_get_ns());
	os_mutex_unlock(&sys->mutex);
	if (!running) {
		CV1T_DEBUG(sys, "cv1touchd is not running (no shared memory '%s')", sys->shm_name);
		cv1touch_system_destroy(sys);
		return 0;
	}

	// cv1touchd serves its control socket from $XDG_RUNTIME_DIR/cv1touch.
	const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
	int len = runtime_dir != NULL && runtime_dir[0] != '\0'
	              ? snprintf(sys->socket_path, sizeof(sys->socket_path), "%s/cv1touch/control.sock", runtime_dir)
	              : snprintf(sys->socket_path, sizeof(sys->socket_path), "/run/user/%u/cv1touch/control.sock",
	                         (unsigned)getuid());
	if (len < 0 || (size_t)len >= sizeof(sys->socket_path)) {
		CV1T_ERROR(sys, "cv1touchd control socket path is too long, haptics disabled");
		sys->socket_path[0] = '\0';
	}

	u_tracking_origin_init(&sys->origin, XRT_TRACKING_TYPE_CONSTELLATION, "cv1touch");

	if (os_thread_helper_start(&sys->haptic_thread, haptic_run, sys) != 0) {
		CV1T_ERROR(sys, "Failed to start the haptics thread");
		cv1touch_system_destroy(sys);
		return 0;
	}

	// Each device holds a reference: the last one destroyed frees the system.
	struct cv1touch_device *left = cv1touch_device_create(sys, CV1T_HAND_LEFT);
	if (left == NULL) {
		cv1touch_system_destroy(sys);
		return 0;
	}
	struct cv1touch_device *right = cv1touch_device_create(sys, CV1T_HAND_RIGHT);
	if (right == NULL) {
		cv1touch_device_destroy(&left->base);
		return 0;
	}

	out_xdevs[0] = &left->base;
	out_xdevs[1] = &right->base;
	return 2;
}
