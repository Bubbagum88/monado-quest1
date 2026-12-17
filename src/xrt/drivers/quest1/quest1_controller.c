// Copyright 2026, Quest 1 Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Quest 1 Touch controller (oculus/touch_controller): pose and buttons from the pose daemon.
 *
 * The daemon publishes libossdk's controller state in shared memory (quest1_track_shm.h). Button
 * bit numbers follow Quest1-SteamOS docs/tracking-ipc.md section 3.4 (MIT, static analysis of Meta
 * build 49845030443200410): 0 trigger click, 1 home, 2 back/menu, 3 stick click, 6 trigger touch,
 * 7 grip digital, 8 A/X, 9 A/X touch, 10 B/Y, 11 B/Y touch, 12 thumb prox, 16 thumbrest touch.
 * NOT yet checked against presses on a headset: the raw mask is logged when it changes.
 *
 * Haptics: written to /dev/q1track/haptics (Q1TRACK_HAPTIC_PATH), which the daemon sends to libossdk.
 * Button mapping cross-checked with Quest1-SteamOS src/monado quest1_hmd.c lines ~749-755 (their working
 * Meta-mode driver): left menu = bit 2, right Oculus = bit 1, stick touch = bit 12, trigger touch = bit 6.
 *
 * @ingroup drv_quest1
 */

#include "xrt/xrt_device.h"

#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h" // IWYU pragma: keep

#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "util/u_var.h"

#include "quest1_interface.h"
#include "quest1_guardian.h"
#include "quest1_track_shm.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define Q1_STALE_NS (100 * U_TIME_1MS_IN_NS)
#define Q1_MAX_EXTRAPOLATE_NS (50 * U_TIME_1MS_IN_NS)

// OSSDK Input v1 button bits (see file comment).
#define B_TRIGGER (1u << 0)
#define B_HOME (1u << 1)
#define B_BACK (1u << 2)
#define B_STICK (1u << 3)
#define B_TRIGGER_TOUCH (1u << 6)
#define B_GRIP (1u << 7)
#define B_AX (1u << 8)
#define B_AX_TOUCH (1u << 9)
#define B_BY (1u << 10)
#define B_BY_TOUCH (1u << 11)
#define B_THUMB_PROX (1u << 12)
#define B_TRIGGER_PROX (1u << 13)
#define B_THUMBREST (1u << 16)

DEBUG_GET_ONCE_LOG_OPTION(quest1_ctrl_log, "QUEST1_LOG", U_LOGGING_INFO)

enum quest1_ctrl_input
{
	IN_A_X_CLICK, // A on the right, X on the left
	IN_A_X_TOUCH,
	IN_B_Y_CLICK,
	IN_B_Y_TOUCH,
	IN_MENU_OR_SYSTEM, // left: menu, right: system
	IN_SQUEEZE,
	IN_TRIGGER_TOUCH,
	IN_TRIGGER_VALUE,
	IN_THUMBSTICK_CLICK,
	IN_THUMBSTICK_TOUCH,
	IN_THUMBSTICK,
	IN_THUMBREST_TOUCH,
	IN_GRIP_POSE,
	IN_AIM_POSE,
	IN_COUNT,
};

struct quest1_ctrl
{
	struct xrt_device base;
	enum u_logging_level log_level;
	const struct q1track_shm *shm;
	size_t shm_size;
	int slot; // 0 left, 1 right
	uint32_t last_buttons;
	bool had_pose;
	uint32_t n_update, n_pose, n_pose_ok; // call counters, logged once a second
	int64_t last_diag_ns;
	struct q1track_haptics *haptic; // NULL until the daemon's file can be opened
};

static struct quest1_ctrl *
ctrl_cast(struct xrt_device *xdev)
{
	return (struct quest1_ctrl *)xdev;
}

static bool
read_ctrl(const struct q1track_shm *shm, int slot, struct q1track_controller *out, int64_t *out_update_ns)
{
	for (int tries = 0; tries < 100; tries++) {
		uint32_t s1 = __atomic_load_n(&shm->seq, __ATOMIC_ACQUIRE);
		if (s1 & 1u) {
			continue;
		}
		struct q1track_controller c = shm->controller[slot];
		int64_t upd = shm->update_ns;
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		uint32_t s2 = __atomic_load_n(&shm->seq, __ATOMIC_RELAXED);
		if (s1 == s2) {
			*out = c;
			*out_update_ns = upd;
			return true;
		}
	}
	return false;
}

static void
ctrl_destroy(struct xrt_device *xdev)
{
	struct quest1_ctrl *c = ctrl_cast(xdev);
	u_var_remove_root(c);
	if (c->haptic != NULL) {
		munmap(c->haptic, sizeof(*c->haptic));
	}
	if (c->shm != NULL) {
		munmap((void *)c->shm, c->shm_size);
	}
	u_device_free(&c->base);
}

//! One line a second: is Monado calling us, what does the daemon publish, how old is it.
static void
ctrl_diag(struct quest1_ctrl *c, const struct q1track_controller *s, bool ok, int64_t upd, int64_t now)
{
	if (now - c->last_diag_ns < U_TIME_1S_IN_NS) {
		return;
	}
	c->last_diag_ns = now;
	U_LOG_XDEV_IFL_I(&c->base, c->log_level,
	                 "diag: update_inputs %u pose_calls %u (with pose %u) | shm ok=%d id=%016llx conn=%u buttons=0x%05x "
	                 "trig=%.2f grip=%.2f stick=%.2f,%.2f pose.valid=%u age=%lld ms",
	                 c->n_update, c->n_pose, c->n_pose_ok, ok, (unsigned long long)s->id, s->connected,
	                 (unsigned)s->buttons, s->trigger, s->grip, s->stick_x, s->stick_y, s->pose.valid,
	                 (long long)((now - upd) / U_TIME_1MS_IN_NS));
	c->n_update = c->n_pose = c->n_pose_ok = 0;
}

static inline bool
live_pre(const struct q1track_controller *s, bool ok)
{
	return ok && s->connected;
}

static xrt_result_t
ctrl_update_inputs(struct xrt_device *xdev)
{
	struct quest1_ctrl *c = ctrl_cast(xdev);
	struct q1track_controller s;
	int64_t upd;
	bool ok = read_ctrl(c->shm, c->slot, &s, &upd);
	c->n_update++;
	if (c->slot == 1 && live_pre(&s, ok)) {
		quest1_recenter_poll(c->shm, s.buttons, os_monotonic_get_ns());
	}
	ctrl_diag(c, &s, ok, upd, os_monotonic_get_ns());
	bool live = ok && s.connected && os_monotonic_get_ns() - upd <= Q1_STALE_NS;
	if (!live) {
		memset(&s, 0, sizeof(s));
	}
	int64_t now = os_monotonic_get_ns();
	struct xrt_input *in = c->base.inputs;
	uint32_t b = s.buttons;

	if (b != c->last_buttons) {
		// First guess at the layout: log every change so presses can be compared with it.
		U_LOG_XDEV_IFL_I(&c->base, c->log_level, "raw buttons 0x%05x trigger %.2f grip %.2f stick %.2f,%.2f",
		                 (unsigned)b, s.trigger, s.grip, s.stick_x, s.stick_y);
		c->last_buttons = b;
	}

#define SET_BOOL(idx, cond)                                                                                            \
	in[idx].timestamp = now;                                                                                       \
	in[idx].value.boolean = (cond)
#define SET_F32(idx, v)                                                                                                \
	in[idx].timestamp = now;                                                                                       \
	in[idx].value.vec1.x = (v)

	SET_BOOL(IN_A_X_CLICK, b & B_AX);
	SET_BOOL(IN_A_X_TOUCH, b & (B_AX | B_AX_TOUCH));
	SET_BOOL(IN_B_Y_CLICK, b & B_BY);
	SET_BOOL(IN_B_Y_TOUCH, b & (B_BY | B_BY_TOUCH));
	// Left controller has the menu button (the "back" bit); the right has the Oculus button (home).
	SET_BOOL(IN_MENU_OR_SYSTEM, c->slot == 0 ? (b & B_BACK) : (b & B_HOME));
	SET_F32(IN_SQUEEZE, s.grip);
	SET_BOOL(IN_TRIGGER_TOUCH, b & (B_TRIGGER_TOUCH | B_TRIGGER));
	SET_F32(IN_TRIGGER_VALUE, s.trigger);
	SET_BOOL(IN_THUMBSTICK_CLICK, b & B_STICK);
	SET_BOOL(IN_THUMBSTICK_TOUCH, (b & (B_STICK | B_THUMB_PROX)) || s.stick_x != 0.0f || s.stick_y != 0.0f);
	in[IN_THUMBSTICK].timestamp = now;
	in[IN_THUMBSTICK].value.vec2.x = s.stick_x;
	in[IN_THUMBSTICK].value.vec2.y = s.stick_y;
	SET_BOOL(IN_THUMBREST_TOUCH, b & B_THUMBREST);
	return XRT_SUCCESS;
}

static xrt_result_t
ctrl_get_tracked_pose(struct xrt_device *xdev,
                      enum xrt_input_name name,
                      int64_t at_timestamp_ns,
                      struct xrt_space_relation *out_relation)
{
	struct quest1_ctrl *c = ctrl_cast(xdev);
	if (name != XRT_INPUT_TOUCH_GRIP_POSE && name != XRT_INPUT_TOUCH_AIM_POSE) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&c->base, c->log_level, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}

	struct xrt_space_relation rel = XRT_SPACE_RELATION_ZERO;
	*out_relation = rel;

	struct q1track_controller s;
	int64_t upd;
	c->n_pose++;
	bool ok = read_ctrl(c->shm, c->slot, &s, &upd);
	ctrl_diag(c, &s, ok, upd, os_monotonic_get_ns());
	// Short tracking dropouts (fast swings lose the optical fix) keep the last pose for 200 ms, so a grabbed
	// panel is not let go. Beyond that the controller reports "not tracked" as before.
	static struct xrt_space_relation held[2];
	static int64_t held_ns[2];
	if (!ok || !s.pose.valid || !s.connected) {
		int64_t now = os_monotonic_get_ns();
		if (held_ns[c->slot & 1] != 0 && now - held_ns[c->slot & 1] <= 200 * U_TIME_1MS_IN_NS) {
			*out_relation = held[c->slot & 1];
		}
		return XRT_SUCCESS;
	}
	if (c->slot == 1) {
		quest1_recenter_poll(c->shm, s.buttons, os_monotonic_get_ns());
	}
	c->n_pose_ok++;
	if (os_monotonic_get_ns() - upd > Q1_STALE_NS) {
		return XRT_SUCCESS;
	}
	if (!c->had_pose) {
		c->had_pose = true;
		U_LOG_XDEV_IFL_I(&c->base, c->log_level, "first pose p=(%.2f %.2f %.2f) status 0x%x", s.pose.position[0],
		                 s.pose.position[1], s.pose.position[2], s.pose.status);
	}
	const struct q1track_pose *p = &s.pose;

	int64_t dt_ns = at_timestamp_ns - p->predicted_ns;
	if (dt_ns > Q1_MAX_EXTRAPOLATE_NS) {
		dt_ns = Q1_MAX_EXTRAPOLATE_NS;
	} else if (dt_ns < -Q1_MAX_EXTRAPOLATE_NS) {
		dt_ns = -Q1_MAX_EXTRAPOLATE_NS;
	}
	float dt = (float)((double)dt_ns / (double)U_TIME_1S_IN_NS);

	struct xrt_quat q = {p->orientation[0], p->orientation[1], p->orientation[2], p->orientation[3]};
	struct xrt_vec3 av = {p->angular_velocity[0], p->angular_velocity[1], p->angular_velocity[2]};
	struct xrt_vec3 lv = {p->linear_velocity[0], p->linear_velocity[1], p->linear_velocity[2]};
	struct xrt_vec3 pos = {p->position[0], p->position[1], p->position[2]};
	if (dt != 0.0f) {
		struct xrt_quat q2;
		math_quat_integrate_velocity(&q, &av, dt, &q2);
		q = q2;
		pos.x += lv.x * dt;
		pos.y += lv.y * dt;
		pos.z += lv.z * dt;
	}
	math_quat_normalize(&q);

	// libossdk's controller pose is taken as the grip pose; whether its origin/orientation is the
	// OpenXR grip convention is not checked yet, so aim = grip for now.
	rel.pose.orientation = q;
	rel.pose.position = pos;
	rel.angular_velocity = av;
	rel.linear_velocity = lv;
	if (p->status & (Q1TRACK_ORI_VALID | Q1TRACK_ORI_TRACKED)) {
		rel.relation_flags |= XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
		                      XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
		                      XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT;
	}
	if (p->status & (Q1TRACK_POS_VALID | Q1TRACK_POS_TRACKED)) {
		rel.relation_flags |= XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT |
		                      XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT;
	}
	quest1_guardian_device(c->slot == 0 ? Q1G_LEFT : Q1G_RIGHT, rel.pose.position.x, rel.pose.position.z,
	                       (p->status & (Q1TRACK_POS_VALID | Q1TRACK_POS_TRACKED)) != 0);
	quest1_recenter_apply(&rel);
	held[c->slot & 1] = rel;
	held_ns[c->slot & 1] = os_monotonic_get_ns();
	*out_relation = rel;
	return XRT_SUCCESS;
}

static struct q1track_haptics *
open_haptics(void)
{
	int fd = open(Q1TRACK_HAPTIC_PATH, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		return NULL;
	}
	void *p = mmap(NULL, sizeof(struct q1track_haptics), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (p == MAP_FAILED) {
		return NULL;
	}
	struct q1track_haptics *h = p;
	if (h->magic != Q1TRACK_HAPTIC_MAGIC) {
		munmap(p, sizeof(*h));
		return NULL;
	}
	return h;
}

static xrt_result_t
ctrl_set_output(struct xrt_device *xdev, enum xrt_output_name name, const struct xrt_output_value *value)
{
	struct quest1_ctrl *c = ctrl_cast(xdev);
	if (name != XRT_OUTPUT_NAME_TOUCH_HAPTIC) {
		return XRT_SUCCESS;
	}
	if (c->haptic == NULL) {
		c->haptic = open_haptics(); // the daemon may have started after us
		if (c->haptic == NULL) {
			return XRT_SUCCESS;
		}
	}
	float amp = value->vibration.amplitude;
	amp = amp < 0.0f ? 0.0f : (amp > 1.0f ? 1.0f : amp);
	int64_t dur = value->vibration.duration_ns > 0 ? value->vibration.duration_ns : 20 * U_TIME_1MS_IN_NS;
	c->haptic->amplitude[c->slot] = amp;
	c->haptic->until_ns[c->slot] = os_monotonic_get_ns() + dur;
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_fetch_add(&c->haptic->seq[c->slot], 1, __ATOMIC_RELEASE);
	return XRT_SUCCESS;
}


struct xrt_device *
quest1_controller_create(struct xrt_device *head, enum xrt_device_type device_type)
{
	enum u_device_alloc_flags flags = (enum u_device_alloc_flags)(U_DEVICE_ALLOC_TRACKING_NONE);
	struct quest1_ctrl *c = U_DEVICE_ALLOCATE(struct quest1_ctrl, flags, IN_COUNT, 1);
	if (c == NULL) {
		return NULL;
	}
	c->log_level = debug_get_log_option_quest1_ctrl_log();
	c->shm = quest1_map_shm(&c->shm_size);
	if (c->shm == NULL) {
		u_device_free(&c->base);
		return NULL;
	}
	bool left = device_type == XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER;
	c->slot = left ? 0 : 1;

	c->base.update_inputs = ctrl_update_inputs;
	c->base.get_tracked_pose = ctrl_get_tracked_pose;
	c->base.set_output = ctrl_set_output;
	c->base.destroy = ctrl_destroy;
	c->base.name = XRT_DEVICE_TOUCH_CONTROLLER;
	c->base.device_type = device_type;
	c->base.tracking_origin = head->tracking_origin;
	c->base.supported.orientation_tracking = true;
	c->base.supported.position_tracking = true;
	snprintf(c->base.str, XRT_DEVICE_NAME_LEN, "Oculus Quest %s Touch Controller", left ? "Left" : "Right");
	snprintf(c->base.serial, XRT_DEVICE_NAME_LEN, "quest1-%s-controller", left ? "left" : "right");

	struct xrt_input *in = c->base.inputs;
#define NAME(idx, n) in[idx].name = XRT_INPUT_TOUCH_##n
	if (left) {
		NAME(IN_A_X_CLICK, X_CLICK);
		NAME(IN_A_X_TOUCH, X_TOUCH);
		NAME(IN_B_Y_CLICK, Y_CLICK);
		NAME(IN_B_Y_TOUCH, Y_TOUCH);
		NAME(IN_MENU_OR_SYSTEM, MENU_CLICK);
	} else {
		NAME(IN_A_X_CLICK, A_CLICK);
		NAME(IN_A_X_TOUCH, A_TOUCH);
		NAME(IN_B_Y_CLICK, B_CLICK);
		NAME(IN_B_Y_TOUCH, B_TOUCH);
		NAME(IN_MENU_OR_SYSTEM, SYSTEM_CLICK);
	}
	NAME(IN_SQUEEZE, SQUEEZE_VALUE);
	NAME(IN_TRIGGER_TOUCH, TRIGGER_TOUCH);
	NAME(IN_TRIGGER_VALUE, TRIGGER_VALUE);
	NAME(IN_THUMBSTICK_CLICK, THUMBSTICK_CLICK);
	NAME(IN_THUMBSTICK_TOUCH, THUMBSTICK_TOUCH);
	NAME(IN_THUMBSTICK, THUMBSTICK);
	NAME(IN_THUMBREST_TOUCH, THUMBREST_TOUCH);
	NAME(IN_GRIP_POSE, GRIP_POSE);
	NAME(IN_AIM_POSE, AIM_POSE);
	c->base.outputs[0].name = XRT_OUTPUT_NAME_TOUCH_HAPTIC;
	c->haptic = open_haptics();

	u_var_add_root(c, c->base.str, true);
	u_var_add_log_level(c, &c->log_level, "log_level");
	U_LOG_XDEV_IFL_I(&c->base, c->log_level, "%s controller from the pose daemon", left ? "left" : "right");
	return &c->base;
}
