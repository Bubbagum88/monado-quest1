// Copyright 2026, Quest 1 Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Quest 1 HMD: head pose from the pose daemon's shared memory, Meta's Quest 1 lens model.
 *
 * Lens numbers (CatmullRom10 knots, chromatic terms, panel size, lens offsets, FOV) are Meta's
 * runtime defaults for the Quest 1, as documented in Quest1-SteamOS docs/quest1-lens.md (MIT).
 * The per-unit display decenter (quest1_lens_decenter.h) is applied to the lens mapping.
 *
 * @ingroup drv_quest1
 */

#include "xrt/xrt_device.h"
#include "xrt/xrt_session.h"

#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h" // IWYU pragma: keep

#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_distortion_mesh.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "util/u_var.h"
#include "util/u_visibility_mask.h"

#include "quest1_interface.h"
#include <sys/system_properties.h>
#include <stdlib.h>
#include "quest1_track_shm.h"
#include "quest1_lens_decenter.h"
#include "quest1_guardian.h"

#include <errno.h>
#include <pthread.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define Q1_PANEL_W 1440
#define Q1_PANEL_H 1600
#define Q1_REFRESH_HZ 72
#define Q1_PANEL_W_M 0.0594f
#define Q1_PANEL_H_M 0.0660f
#define Q1_METERS_PER_TAN_ANGLE 0.0389f
#define Q1_LENS_TO_SCREEN_X 0.002986f // panel centre - lens centre, mirrored per eye
#define Q1_LENS_TO_SCREEN_Y -0.00272f

//! The pose is dropped from "tracked" when the daemon has not updated for this long.
#define Q1_STALE_NS (100 * U_TIME_1MS_IN_NS)
//! Never extrapolate further than this from the daemon's sample.
#define Q1_MAX_EXTRAPOLATE_NS (50 * U_TIME_1MS_IN_NS)

//! The swapchain is created with preTransform ROTATE_180 (the display's own transform), which makes the
//! platform expect a buffer rotated by 180 degrees: Monado only pre-rotates for 90/270, so the driver does it.
DEBUG_GET_ONCE_BOOL_OPTION(quest1_flip_180, "QUEST1_FLIP_180", true)
DEBUG_GET_ONCE_LOG_OPTION(quest1_log, "QUEST1_LOG", U_LOGGING_INFO)
DEBUG_GET_ONCE_OPTION(quest1_shm, "QUEST1_TRACK_SHM", Q1TRACK_SHM_PATH)

struct quest1_hmd
{
	struct xrt_device base;
	enum u_logging_level log_level;
	const struct q1track_shm *shm; // read-only mapping of the daemon's file
	size_t shm_size;
};

static inline struct quest1_hmd *
quest1_hmd(struct xrt_device *xdev)
{
	return (struct quest1_hmd *)xdev;
}

#define Q1_INFO(h, ...) U_LOG_XDEV_IFL_I(&(h)->base, (h)->log_level, __VA_ARGS__)
#define Q1_ERROR(h, ...) U_LOG_XDEV_IFL_E(&(h)->base, (h)->log_level, __VA_ARGS__)


/*
 *
 * Shared memory.
 *
 */

const struct q1track_shm *
quest1_map_shm(size_t *out_size)
{
	const char *path = debug_get_option_quest1_shm();
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		U_LOG_I("quest1: cannot open %s: %s", path, strerror(errno));
		return NULL;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(struct q1track_shm)) {
		U_LOG_I("quest1: %s is %lld bytes, want %zu", path, (long long)st.st_size, sizeof(struct q1track_shm));
		close(fd);
		return NULL;
	}
	void *p = mmap(NULL, sizeof(struct q1track_shm), PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	if (p == MAP_FAILED) {
		return NULL;
	}
	const struct q1track_shm *shm = (const struct q1track_shm *)p;
	if (shm->magic != Q1TRACK_MAGIC || shm->version != Q1TRACK_VERSION) {
		U_LOG_I("quest1: %s has magic %08x version %u, want %08x / %u", path, (unsigned)shm->magic,
		        (unsigned)shm->version, (unsigned)Q1TRACK_MAGIC, (unsigned)Q1TRACK_VERSION);
		munmap(p, sizeof(struct q1track_shm));
		return NULL;
	}
	*out_size = sizeof(struct q1track_shm);
	return shm;
}

//! Seqlock read of the head pose and the update time.
static bool
read_head(const struct q1track_shm *shm, struct q1track_pose *out_pose, int64_t *out_update_ns)
{
	for (int tries = 0; tries < 100; tries++) {
		uint32_t s1 = __atomic_load_n(&shm->seq, __ATOMIC_ACQUIRE);
		if (s1 & 1u) {
			continue;
		}
		struct q1track_pose p = shm->head;
		int64_t upd = shm->update_ns;
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		uint32_t s2 = __atomic_load_n(&shm->seq, __ATOMIC_RELAXED);
		if (s1 == s2) {
			*out_pose = p;
			*out_update_ns = upd;
			return true;
		}
	}
	return false;
}


/*
 *
 * Recenter.
 *
 */

static struct
{
	struct xrt_quat q;   // rotation applied to every pose (about +Y)
	struct xrt_vec3 p0;  // position that becomes the origin (x, z only)
	bool active;
} g_recenter = {{0, 0, 0, 1}, {0, 0, 0}, false};

// Playspace state (see "Playspace" below).
static struct
{
	bool init;
	float eye;         // default lift (debug.monado.eye_height_m)
	float lift;        // metres added to every y: the STAGE floor is this far below the tracking origin
	bool floor_set;
	int n;             // boundary points, in the raw (pre-recenter) x/z frame
	float px[Q1TRACK_PLAYSPACE_MAX_POINTS], pz[Q1TRACK_PLAYSPACE_MAX_POINTS];
	int64_t last_poll_ns;
	bool dirty;        // state file needs rewriting
	float hold;        // Oculus-button hold progress 0..1 (shown by the shell as the recenter ring)
	uint32_t seq;      // completed recenters since the service started
	uint32_t trig[Q1G_DEVICES]; // boundary trigger flags per device (quest1_guardian.h)
	float dist[Q1G_DEVICES];    // signed distance to the boundary per device, metres (positive inside)
} g_ps;

//! Broadcast sink of all sessions (set by the builder), for the reference-space-change event.
static struct xrt_session_event_sink *g_broadcast;

void
quest1_set_event_sink(struct xrt_session_event_sink *broadcast)
{
	g_broadcast = broadcast;
}

static void *
recenter_event_thread(void *arg)
{
	(void)arg;
	if (g_broadcast == NULL) {
		return NULL;
	}
	// LOCAL, LOCAL_FLOOR and STAGE all moved: every session gets XrEventDataReferenceSpaceChangePending
	// for each, so apps that placed content against the old origin place it again.
	const enum xrt_reference_space_type types[3] = {XRT_SPACE_REFERENCE_TYPE_LOCAL,
	                                                XRT_SPACE_REFERENCE_TYPE_LOCAL_FLOOR,
	                                                XRT_SPACE_REFERENCE_TYPE_STAGE};
	for (int i = 0; i < 3; i++) {
		union xrt_session_event xse = XRT_STRUCT_INIT;
		xse.ref_change.event_type = XRT_SESSION_EVENT_REFERENCE_SPACE_CHANGE_PENDING;
		xse.ref_change.ref_type = types[i];
		xse.ref_change.pose_valid = false;
		xse.ref_change.pose_in_previous_space = (struct xrt_pose)XRT_POSE_IDENTITY;
		xse.ref_change.timestamp_ns = os_monotonic_get_ns();
		if (xrt_session_event_sink_push(g_broadcast, &xse) != XRT_SUCCESS) {
			U_LOG_E("quest1: could not push the reference space change event (%d)", i);
		}
	}
	U_LOG_I("quest1: reference space change sent to all sessions");
	return NULL;
}

static struct xrt_quat
quat_mul(struct xrt_quat a, struct xrt_quat b)
{
	return (struct xrt_quat){
	    a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
	    a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
	    a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
	    a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
	};
}

static struct xrt_vec3
quat_rot(struct xrt_quat q, struct xrt_vec3 v)
{
	struct xrt_quat qv = {v.x, v.y, v.z, 0.0f};
	struct xrt_quat qc = {-q.x, -q.y, -q.z, q.w};
	struct xrt_quat r = quat_mul(quat_mul(q, qv), qc);
	return (struct xrt_vec3){r.x, r.y, r.z};
}

void
quest1_recenter_now(const struct q1track_shm *shm)
{
	struct q1track_pose p;
	int64_t upd;
	if (!read_head(shm, &p, &upd) || !p.valid) {
		return;
	}
	struct xrt_quat q = {p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]};
	struct xrt_vec3 fwd = quat_rot(q, (struct xrt_vec3){0.0f, 0.0f, -1.0f});
	if (fwd.x * fwd.x + fwd.z * fwd.z < 0.01f) {
		return; // looking straight up or down: no heading
	}
	float yaw = atan2f(-fwd.x, -fwd.z); // heading, 0 when looking along -Z
	// R = rotation about +Y by -yaw: turns the current heading back to -Z.
	g_recenter.q = (struct xrt_quat){0.0f, sinf(-yaw / 2.0f), 0.0f, cosf(-yaw / 2.0f)};
	g_recenter.p0 = (struct xrt_vec3){p.position[0], 0.0f, p.position[2]};
	g_recenter.active = true;
	g_ps.seq++;
	g_ps.dirty = true;
	// Pushed from its own thread: this runs inside a pose or input query, and the broadcast takes the
	// session list lock.
	pthread_t th;
	if (pthread_create(&th, NULL, recenter_event_thread, NULL) == 0) {
		pthread_detach(th);
	}
	U_LOG_I("quest1: recentered at heading %.1f deg, position (%.2f, %.2f)", (double)(yaw * 180.0f / (float)M_PI),
	        (double)p.position[0], (double)p.position[2]);
}

/*
 *
 * Playspace: floor height and boundary set by the shell (see quest1_track_shm.h).
 *
 */


static void
playspace_init(void)
{
	if (g_ps.init) {
		return;
	}
	g_ps.init = true;
	char val[PROP_VALUE_MAX] = {0};
	g_ps.eye = __system_property_get("debug.monado.eye_height_m", val) > 0 ? (float)atof(val) : 1.6f;
	g_ps.lift = g_ps.eye;
	for (int i = 0; i < Q1G_DEVICES; i++) {
		g_ps.dist[i] = Q1G_NO_DISTANCE;
	}
	g_ps.dirty = true;
	U_LOG_I("quest1: eye height %.2f m above STAGE until the shell sets a floor", (double)g_ps.eye);
}

// raw x/z -> STAGE x/z (recenter applied).
static void
raw_to_stage_xz(float x, float z, float *ox, float *oz)
{
	struct xrt_vec3 d = {x, 0.0f, z};
	if (g_recenter.active) {
		d.x -= g_recenter.p0.x;
		d.z -= g_recenter.p0.z;
		d = quat_rot(g_recenter.q, d);
	}
	*ox = d.x;
	*oz = d.z;
}

// STAGE x/z -> raw x/z (inverse of the recenter).
static void
stage_to_raw_xz(float x, float z, float *ox, float *oz)
{
	struct xrt_vec3 d = {x, 0.0f, z};
	if (g_recenter.active) {
		struct xrt_quat qi = {-g_recenter.q.x, -g_recenter.q.y, -g_recenter.q.z, g_recenter.q.w};
		d = quat_rot(qi, d);
		d.x += g_recenter.p0.x;
		d.z += g_recenter.p0.z;
	}
	*ox = d.x;
	*oz = d.z;
}

bool
quest1_playspace_bounds(float *out_width, float *out_depth)
{
	if (!g_ps.init || g_ps.n < 3) {
		return false;
	}
	// The largest rectangle centred on the STAGE origin that stays inside the polygon (concave rooms
	// included), each side at least 3 ft as on stock (quest1_guardian.c). Apps that need the exact shape
	// read the polygon from Q1TRACK_PLAYSPACE_PATH.
	float xs[Q1TRACK_PLAYSPACE_MAX_POINTS], zs[Q1TRACK_PLAYSPACE_MAX_POINTS];
	for (int i = 0; i < g_ps.n; i++) {
		raw_to_stage_xz(g_ps.px[i], g_ps.pz[i], &xs[i], &zs[i]);
	}
	return q1g_inscribed_rect(xs, zs, g_ps.n, 0.0f, 0.0f, out_width, out_depth);
}

void
quest1_guardian_device(int device, float raw_x, float raw_z, bool tracked)
{
	if (!g_ps.init || device < 0 || device >= Q1G_DEVICES) {
		return;
	}
	float d = Q1G_NO_DISTANCE;
	if (tracked && g_ps.n >= 3) {
		d = q1g_signed_distance(g_ps.px, g_ps.pz, g_ps.n, raw_x, raw_z, NULL, NULL);
	}
	g_ps.dist[device] = d;
	uint32_t f = q1g_trigger(d, device == Q1G_HEAD ? Q1G_HMD_TRIGGER_M : Q1G_HAND_TRIGGER_M);
	if (f != g_ps.trig[device]) {
		g_ps.trig[device] = f;
		g_ps.dirty = true; // published at the next poll (at most every 250 ms), not every frame
	}
}

static void
playspace_write_state(void)
{
	char buf[4096];
	float w = 0.0f, d = 0.0f;
	quest1_playspace_bounds(&w, &d);
	int n = snprintf(buf, sizeof(buf), "version 1\nfloor_set %d\nlift_m %.4f\nbounds_m %.3f %.3f\n"
	                 "recenter_hold %.2f\nrecenter_seq %u\nguardian_trigger %x %x %x\nguardian_distance_m %.3f %.3f %.3f\n"
	                 "boundary",
	                 g_ps.floor_set ? 1 : 0, (double)g_ps.lift, (double)w, (double)d, (double)g_ps.hold, g_ps.seq,
	                 g_ps.trig[0], g_ps.trig[1], g_ps.trig[2], (double)g_ps.dist[0], (double)g_ps.dist[1],
	                 (double)g_ps.dist[2]);
	for (int i = 0; i < g_ps.n && n < (int)sizeof(buf) - 40; i++) {
		float x, z;
		raw_to_stage_xz(g_ps.px[i], g_ps.pz[i], &x, &z);
		n += snprintf(buf + n, sizeof(buf) - (size_t)n, " %.4f %.4f", (double)x, (double)z);
	}
	n += snprintf(buf + n, sizeof(buf) - (size_t)n, "\n");
	int fd = open(Q1TRACK_PLAYSPACE_PATH, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		return; // the daemon did not create it (older q1posed): nothing to publish
	}
	if (write(fd, buf, (size_t)n) == n) {
		ftruncate(fd, n);
	}
	close(fd);
}

static void
playspace_command(char *line)
{
	char *save = NULL;
	char *word = strtok_r(line, " \t\r", &save);
	if (word == NULL) {
		return;
	}
	if (strcmp(word, "floor") == 0) {
		char *v = strtok_r(NULL, " \t\r", &save);
		if (v != NULL) {
			float y = strtof(v, NULL);
			if (fabsf(y) < 3.0f) {
				g_ps.lift -= y;
				g_ps.floor_set = true;
				U_LOG_I("quest1: floor set (%.3f m in STAGE), lift now %.3f m", (double)y, (double)g_ps.lift);
			}
		}
	} else if (strcmp(word, "floor_reset") == 0) {
		g_ps.lift = g_ps.eye;
		g_ps.floor_set = false;
		U_LOG_I("quest1: floor reset to the default eye height %.2f m", (double)g_ps.eye);
	} else if (strcmp(word, "boundary") == 0) {
		int n = 0;
		char *xs, *zs;
		while (n < Q1TRACK_PLAYSPACE_MAX_POINTS && (xs = strtok_r(NULL, " \t\r", &save)) != NULL &&
		       (zs = strtok_r(NULL, " \t\r", &save)) != NULL) {
			stage_to_raw_xz(strtof(xs, NULL), strtof(zs, NULL), &g_ps.px[n], &g_ps.pz[n]);
			n++;
		}
		g_ps.n = n >= 3 ? n : 0;
		U_LOG_I("quest1: boundary set, %d points", g_ps.n);
	} else if (strcmp(word, "boundary_clear") == 0) {
		g_ps.n = 0;
		U_LOG_I("quest1: boundary cleared");
	} else {
		U_LOG_W("quest1: unknown playspace command '%s'", word);
		return;
	}
	g_ps.dirty = true;
}

void
quest1_playspace_poll(int64_t now_ns)
{
	playspace_init();
	if (now_ns - g_ps.last_poll_ns < 250 * U_TIME_1MS_IN_NS) {
		return;
	}
	g_ps.last_poll_ns = now_ns;

	int fd = open(Q1TRACK_PLAYSPACE_CMD_PATH, O_RDWR | O_CLOEXEC);
	if (fd >= 0) {
		char buf[4096];
		ssize_t r = read(fd, buf, sizeof(buf) - 1);
		if (r > 0) {
			buf[r] = '\0';
			ftruncate(fd, 0);
			char *save = NULL;
			for (char *line = strtok_r(buf, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)) {
				playspace_command(line);
			}
		}
		close(fd);
	}
	if (g_ps.dirty) {
		g_ps.dirty = false;
		playspace_write_state();
	}
}

void
quest1_recenter_apply(struct xrt_space_relation *rel)
{
	playspace_init();
	if (g_recenter.active) {
		struct xrt_vec3 d = {rel->pose.position.x - g_recenter.p0.x, rel->pose.position.y,
		                     rel->pose.position.z - g_recenter.p0.z};
		rel->pose.position = quat_rot(g_recenter.q, d);
		rel->pose.orientation = quat_mul(g_recenter.q, rel->pose.orientation);
		rel->linear_velocity = quat_rot(g_recenter.q, rel->linear_velocity);
		rel->angular_velocity = quat_rot(g_recenter.q, rel->angular_velocity);
	}
	rel->pose.position.y += g_ps.lift;
}

void
quest1_recenter_poll(const struct q1track_shm *shm, uint32_t right_buttons, int64_t now_ns)
{
	static int64_t down_since_ns;
	static bool fired;
	float hold = 0.0f;
	if (!(right_buttons & 0x2u)) {
		down_since_ns = 0;
		fired = false;
	} else if (down_since_ns == 0) {
		down_since_ns = now_ns;
	} else if (!fired) {
		hold = (float)((double)(now_ns - down_since_ns) / (double)U_TIME_1S_IN_NS);
		if (hold >= 1.0f) {
			hold = 0.0f; // done: the ring goes away and the shell plays its centering animation
			fired = true;
			quest1_recenter_now(shm);
		}
	}
	// Publish the ring's progress in 5% steps (about 20 writes per hold, none while idle).
	float stepped = floorf(hold * 20.0f) / 20.0f;
	if (stepped != g_ps.hold) {
		g_ps.hold = stepped;
		g_ps.dirty = true;
		playspace_write_state();
		g_ps.dirty = false;
	}
}

bool
quest1_detect(void)
{
	size_t size;
	const struct q1track_shm *shm = quest1_map_shm(&size);
	if (shm == NULL) {
		return false;
	}
	munmap((void *)shm, size);
	return true;
}


/*
 *
 * Device functions.
 *
 */

static void
hmd_destroy(struct xrt_device *xdev)
{
	struct quest1_hmd *h = quest1_hmd(xdev);
	u_var_remove_root(h);
	if (h->shm != NULL) {
		munmap((void *)h->shm, h->shm_size);
	}
	u_device_free(&h->base);
}

static xrt_result_t
hmd_get_tracked_pose(struct xrt_device *xdev,
                     enum xrt_input_name name,
                     int64_t at_timestamp_ns,
                     struct xrt_space_relation *out_relation)
{
	struct quest1_hmd *h = quest1_hmd(xdev);
	if (name != XRT_INPUT_GENERIC_HEAD_POSE) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&h->base, h->log_level, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}

	struct xrt_space_relation rel = XRT_SPACE_RELATION_ZERO;
	*out_relation = rel;

	struct q1track_pose p;
	int64_t update_ns;
	if (!read_head(h->shm, &p, &update_ns) || !p.valid) {
		return XRT_SUCCESS; // not tracked yet
	}
	int64_t now_ns = os_monotonic_get_ns();
	if (now_ns - update_ns > Q1_STALE_NS) {
		return XRT_SUCCESS; // the daemon stopped
	}

	// The daemon predicts to its own time; move on from there to the requested one.
	int64_t dt_ns = at_timestamp_ns - p.predicted_ns;
	{
		// Once a second: how old the sample is, and how far ahead the app asks for the pose (latency diagnostics).
		static int64_t last_diag_ns;
		if (now_ns - last_diag_ns > U_TIME_1S_IN_NS) {
			last_diag_ns = now_ns;
			Q1_INFO(h, "diag: daemon update age %.2f ms, requested time %+.2f ms from now, from daemon prediction %+.2f ms",
			        (double)(now_ns - update_ns) / 1e6, (double)(at_timestamp_ns - now_ns) / 1e6,
			        (double)dt_ns / 1e6);
		}
	}
	if (dt_ns > Q1_MAX_EXTRAPOLATE_NS) {
		dt_ns = Q1_MAX_EXTRAPOLATE_NS;
	} else if (dt_ns < -Q1_MAX_EXTRAPOLATE_NS) {
		dt_ns = -Q1_MAX_EXTRAPOLATE_NS;
	}
	float dt = (float)((double)dt_ns / (double)U_TIME_1S_IN_NS);

	struct xrt_quat q = {p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]};
	struct xrt_vec3 av = {p.angular_velocity[0], p.angular_velocity[1], p.angular_velocity[2]};
	struct xrt_vec3 lv = {p.linear_velocity[0], p.linear_velocity[1], p.linear_velocity[2]};
	struct xrt_vec3 pos = {p.position[0], p.position[1], p.position[2]};

	if (dt != 0.0f) {
		struct xrt_quat q2;
		math_quat_integrate_velocity(&q, &av, dt, &q2);
		q = q2;
		pos.x += lv.x * dt;
		pos.y += lv.y * dt;
		pos.z += lv.z * dt;
	}
	math_quat_normalize(&q);

	rel.pose.orientation = q;
	rel.pose.position = pos;
	rel.angular_velocity = av;
	rel.linear_velocity = lv;
	if (p.status & (Q1TRACK_ORI_VALID | Q1TRACK_ORI_TRACKED)) {
		rel.relation_flags |= XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
		                      XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
		                      XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT;
	}
	if (p.status & (Q1TRACK_POS_VALID | Q1TRACK_POS_TRACKED)) {
		rel.relation_flags |= XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT |
		                      XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT;
	}
	quest1_playspace_poll(os_monotonic_get_ns());
	// Boundary trigger from the raw (pre-recenter) position: the boundary is kept in that frame.
	quest1_guardian_device(Q1G_HEAD, rel.pose.position.x, rel.pose.position.z,
	                       (p.status & (Q1TRACK_POS_VALID | Q1TRACK_POS_TRACKED)) != 0);
	quest1_recenter_apply(&rel);
	*out_relation = rel;
	return XRT_SUCCESS;
}

/*!
 * Scanout timewarp: the panel is scanned row by row, 1600 rows in 13.75 ms, buffer row 0 first (top to bottom of
 * the buffer the compositor draws, which is already the 180 degree rotated one). Monado then asks for the head pose
 * at the first row's lighting time and at the last row's and interpolates the rotation down the picture, instead of
 * one pose for the whole frame: in a 100 deg/s turn the top and bottom were 1.4 degrees apart. Numbers from
 * Quest1-SteamOS docs/direct-scanout.md (MIT, with permission; nicolas-riera, sheazywi): 116 lines a millisecond.
 * debug.monado.scanout_warp 0 turns it off (the pacer's display offset follows the same property).
 */
static xrt_result_t
hmd_get_compositor_info(struct xrt_device *xdev,
                        const struct xrt_device_compositor_mode *mode,
                        struct xrt_device_compositor_info *out_info)
{
	char val[PROP_VALUE_MAX] = {0};
	bool on = !(__system_property_get("debug.monado.scanout_warp", val) > 0 && val[0] == '0');
	*out_info = (struct xrt_device_compositor_info){
	    .panel_refresh_type = on ? XRT_PANEL_REFRESH_TYPE_ROLLING : XRT_PANEL_REFRESH_TYPE_GLOBAL,
	    .scanout_direction = XRT_SCANOUT_DIRECTION_TOP_TO_BOTTOM,
	    .scanout_time_ns = on ? 13750000 : 0,
	};
	(void)mode;
	return XRT_SUCCESS;
}

static xrt_result_t
hmd_get_visibility_mask(struct xrt_device *xdev,
                        enum xrt_visibility_mask_type type,
                        uint32_t view_index,
                        struct xrt_visibility_mask **out_mask)
{
	struct xrt_fov fov = xdev->hmd->distortion.fov[view_index];
	u_visibility_mask_get_default(type, &fov, out_mask);
	return XRT_SUCCESS;
}


/*
 *
 * Lens distortion: Meta's Quest 1 defaults (Oculus SDK LensConfig, CatmullRom10).
 *
 */

static const float q1_k[11] = {1.0f,    1.0374f, 1.0810f, 1.1330f, 1.1970f, 1.2754f,
                               1.3771f, 1.5133f, 1.7018f, 1.9732f, 2.3000f};

//! Scale from screen radius squared to tan-angle (MaxR = 1), as the runtime evaluates it.
static float
q1_catmull_rom10(float rsq)
{
	const float *K = q1_k;
	float f = 10.0f * rsq;
	int k = (int)floorf(f);
	k = k < 0 ? 0 : (k > 10 ? 10 : k);
	float t = f - (float)k;
	float p0, m0, p1, m1;
	if (k == 0) {
		p0 = 1.0f;
		m0 = K[1] - K[0];
		p1 = K[1];
		m1 = 0.5f * (K[2] - K[0]);
	} else if (k < 9) {
		p0 = K[k];
		m0 = 0.5f * (K[k + 1] - K[k - 1]);
		p1 = K[k + 1];
		m1 = 0.5f * (K[k + 2] - K[k]);
	} else if (k == 9) {
		p0 = K[9];
		m0 = 0.5f * (K[10] - K[8]);
		p1 = K[10];
		m1 = K[10] - K[9];
	} else {
		p0 = K[10];
		m0 = K[10] - K[9];
		p1 = p0 + m0;
		m1 = m0;
	}
	float omt = 1.0f - t;
	return (p0 * (1.0f + 2.0f * t) + m0 * t) * omt * omt + (p1 * (1.0f + 2.0f * omt) - m1 * omt) * t * t;
}

static xrt_result_t
hmd_compute_distortion(struct xrt_device *xdev, uint32_t view, float u, float v, struct xrt_uv_triplet *out)
{
	const struct xrt_fov *fov = &xdev->hmd->distortion.fov[view];

	// Output pixel (u, v) of the rotated buffer is pixel (1 - u, 1 - v) of the upright eye image.
	if (debug_get_bool_option_quest1_flip_180()) {
		u = 1.0f - u;
		v = 1.0f - v;
	}

	// Point on this eye's panel relative to the lens centre, y up, in tan units at the centre.
	float sx = view == 0 ? -1.0f : 1.0f;
	// Per-unit panel alignment (Meta's "decenter"): the image is shifted by whole pixels, none without calibration.
	float shift[2];
	q1_decenter_shift_m((int)view, shift);
	float x = ((u - 0.5f) * Q1_PANEL_W_M + sx * Q1_LENS_TO_SCREEN_X - shift[0]) / Q1_METERS_PER_TAN_ANGLE;
	float y = ((0.5f - v) * Q1_PANEL_H_M + Q1_LENS_TO_SCREEN_Y - shift[1]) / Q1_METERS_PER_TAN_ANGLE;
	float rsq = x * x + y * y;
	float s = q1_catmull_rom10(rsq);

	float tl = tanf(fov->angle_left), tr = tanf(fov->angle_right);
	float tu = tanf(fov->angle_up), td = tanf(fov->angle_down);
	const float chroma[3] = {0.996f - 0.007f * rsq, 1.0f, 1.006f + 0.020f * rsq};
	struct xrt_vec2 *uv[3] = {&out->r, &out->g, &out->b};
	for (int c = 0; c < 3; c++) {
		float tx = x * s * chroma[c], ty = y * s * chroma[c];
		uv[c]->x = (tx - tl) / (tr - tl);
		uv[c]->y = (tu - ty) / (tu - td);
	}
	return XRT_SUCCESS;
}

static void
setup_display(struct quest1_hmd *h)
{
	struct xrt_hmd_parts *hmd = h->base.hmd;

	// One 2880x1600 screen. The display is ORIENTATION_180 in the device tree and the swapchain's
	// preTransform is ROTATE_180, so the buffer is rendered rotated by 180 degrees (QUEST1_FLIP_180).
	hmd->screens[0].w_pixels = 2 * Q1_PANEL_W;
	hmd->screens[0].h_pixels = Q1_PANEL_H;
	hmd->screens[0].nominal_frame_interval_ns = U_TIME_1S_IN_NS / Q1_REFRESH_HZ;
	hmd->view_count = 2;

	// Meta's runtime: up 47, down 53, outer 52, inner 42 degrees.
	const struct xrt_fov fov_left = {.angle_left = DEG_TO_RAD(-52.0),
	                                 .angle_right = DEG_TO_RAD(42.0),
	                                 .angle_up = DEG_TO_RAD(47.0),
	                                 .angle_down = DEG_TO_RAD(-53.0)};
	for (int e = 0; e < 2; e++) {
		hmd->distortion.fov[e] = fov_left;
		if (e == 1) { // mirror for the right eye
			hmd->distortion.fov[e].angle_left = -fov_left.angle_right;
			hmd->distortion.fov[e].angle_right = -fov_left.angle_left;
		}
		hmd->views[e].display.w_pixels = Q1_PANEL_W;
		hmd->views[e].display.h_pixels = Q1_PANEL_H;
		// A buffer rotated by 180 degrees has the left eye in the right half.
		bool flip = debug_get_bool_option_quest1_flip_180();
		hmd->views[e].viewport.x_pixels = (e == 0) != flip ? 0 : Q1_PANEL_W;
		hmd->views[e].viewport.y_pixels = 0;
		hmd->views[e].viewport.w_pixels = Q1_PANEL_W;
		hmd->views[e].viewport.h_pixels = Q1_PANEL_H;
		hmd->views[e].rot = u_device_rotation_ident;
	}

	size_t idx = 0;
	hmd->blend_modes[idx++] = XRT_BLEND_MODE_OPAQUE;
	hmd->blend_mode_count = idx;

	hmd->distortion.models = XRT_DISTORTION_MODEL_COMPUTE;
	hmd->distortion.preferred = XRT_DISTORTION_MODEL_COMPUTE;
	h->base.compute_distortion = hmd_compute_distortion;
	u_distortion_mesh_fill_in_compute(&h->base);
}

struct xrt_device *
quest1_hmd_create(void)
{
	enum u_device_alloc_flags flags = (enum u_device_alloc_flags)(U_DEVICE_ALLOC_HMD | U_DEVICE_ALLOC_TRACKING_NONE);
	struct quest1_hmd *h = U_DEVICE_ALLOCATE(struct quest1_hmd, flags, 1, 0);
	h->log_level = debug_get_log_option_quest1_log();

	h->shm = quest1_map_shm(&h->shm_size);
	if (h->shm == NULL) {
		Q1_ERROR(h, "cannot map the pose daemon's shared memory (%s): is the daemon running?",
		         debug_get_option_quest1_shm());
		u_device_free(&h->base);
		return NULL;
	}

	h->base.update_inputs = u_device_noop_update_inputs;
	h->base.get_tracked_pose = hmd_get_tracked_pose;
	h->base.get_view_poses = u_device_get_view_poses;
	h->base.get_visibility_mask = hmd_get_visibility_mask;
	h->base.get_compositor_info = hmd_get_compositor_info;
	h->base.supported.compositor_info = true;
	h->base.destroy = hmd_destroy;
	h->base.name = XRT_DEVICE_GENERIC_HMD;
	h->base.device_type = XRT_DEVICE_TYPE_HMD;
	h->base.inputs[0].name = XRT_INPUT_GENERIC_HEAD_POSE;
	h->base.supported.orientation_tracking = true;
	h->base.supported.position_tracking = true;
	snprintf(h->base.str, XRT_DEVICE_NAME_LEN, "Oculus Quest");
	snprintf(h->base.serial, XRT_DEVICE_NAME_LEN, "quest1-hmd");
	h->base.tracking_origin->type = XRT_TRACKING_TYPE_OTHER;
	snprintf(h->base.tracking_origin->name, XRT_TRACKING_NAME_LEN, "Quest 1 (Meta tracking)");

	setup_display(h);

	u_var_add_root(h, "Quest 1 HMD", true);
	u_var_add_log_level(h, &h->log_level, "log_level");

	Q1_INFO(h, "head pose from %s", debug_get_option_quest1_shm());
	return &h->base;
}
