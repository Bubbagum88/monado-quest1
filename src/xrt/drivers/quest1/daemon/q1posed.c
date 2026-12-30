// Copyright 2026, Quest 1 Monado contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Quest 1 pose daemon: Meta's head tracking into shared memory for Monado's quest1 driver.
 *
 * An Android (bionic) executable, run as root by init. It loads Meta's public libossdk.oculus.so,
 * asks trackingservice for the head pose and publishes it at a fixed rate in a seqlock file
 * (../quest1_track_shm.h) that the driver maps read-only. It is not part of the Monado build:
 * build it with build.sh (NDK), install as /system/bin/q1posed, start it from an init .rc.
 *
 * libossdk ABI (from Quest1-SteamOS docs/tracking-ipc.md, MIT, static analysis of build
 * 49845030443200410, not verified by us on a headset): createHeadTracker(8) returns an
 * IHeadTracker v8; vtable[0] getState(const int64_t *t) returns Optional<RigidBodyTrackingData v5>
 * through the x8 return slot (has_value byte at +0xA0), vtable[1] getIpd() returns an
 * Optional<float> packed in x0. Needs trackingservice, vrfocusserver (uid 0 gets tracking focus)
 * and a vrpowermanager reporting RUNNING.
 *
 * Usage: q1posed serve [hz]   publish poses (default 500 Hz)
 *        q1posed print [seconds] [hz]   print poses (default 10 s at 10 Hz)
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../quest1_track_shm.h"

struct head_state
{ // Optional<RigidBodyTrackingData v5>, over-allocated
	_Alignas(16) uint8_t b[0x100];
};
typedef struct head_state (*head_get_state_fn)(void *self, const int64_t *t);
typedef uint64_t (*head_get_ipd_fn)(void *self);

/*
 * Controllers (Quest1-SteamOS q1trackd.c, MIT; docs/tracking-ipc.md 2.4, 3.3, 3.4): InputHub v1 lists
 * the devices (0xB8-byte entries: id +0, type +8, handedness +0x10), Controllers v6 gives poses,
 * ControllerInput v1 buttons. Unverified by us on a headset.
 */
struct big_state
{
	_Alignas(16) uint8_t b[0x100];
};
struct dev_array
{
	void *data;
	uint64_t count;
	uint8_t rest[48];
};
typedef struct big_state (*ctrl_get_state_fn)(void *self, uint64_t id, int64_t t);
typedef struct big_state (*cin_get_buttons_fn)(void *self, uint64_t id);
typedef uint64_t (*cin_get_touchpad_fn)(void *self, uint64_t id);
typedef uint64_t (*hub_changed_fn)(void *self, uint64_t *token);
typedef struct dev_array (*hub_enum_fn)(void *self);

static void *head; // IHeadTracker v8
static void *hub, *ctrls, *cinput, *haptics;
typedef uint64_t (*haptic_simple_fn)(void *self, uint64_t id, float amp);
static struct q1track_haptics *hap;

#define MAXDEV 4
static struct
{
	uint64_t id;
	uint32_t type, hand;
} devs[MAXDEV];
static int ndevs;
//! libossdk handedness values (Quest1-SteamOS: 1 left, 2 right); printed at discovery to confirm.
static uint32_t HAND_LEFT = 1, HAND_RIGHT = 2;
static int g_raw; //!< print mode: dump the raw button slots

static int64_t
now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

//! Print mode only: dump a raw libossdk return buffer so the real field/has_value offsets can be
//! read off a headset and compared with the inferred Quest1-SteamOS layout (see CONTROLLER-INPUT.md).
static void
dump_hex(const char *label, const uint8_t *b, int n)
{
	printf("  %s (%d bytes):", label, n);
	for (int i = 0; i < n; i++) {
		if (i % 16 == 0) {
			printf("\n   +%03x:", i);
		}
		printf(" %02x", b[i]);
	}
	printf("\n");
}

static int
load_ossdk(void)
{
	void *lib = dlopen("libossdk.oculus.so", RTLD_NOW);
	if (!lib) {
		fprintf(stderr, "q1posed: dlopen libossdk.oculus.so: %s\n", dlerror());
		return -1;
	}
	// Binder threads for the trackingservice and vrfocus callbacks (the CLI starts them too).
	void *ndk = dlopen("libbinder_ndk.so", RTLD_NOW);
	void (*start_pool)(void) = ndk ? (void (*)(void))dlsym(ndk, "ABinderProcess_startThreadPool") : NULL;
	if (start_pool) {
		start_pool();
	} else {
		fprintf(stderr, "q1posed: no ABinderProcess_startThreadPool\n");
	}
	void *(*create_head)(long) = (void *(*)(long))dlsym(lib, "createHeadTracker");
	if (!create_head || !(head = create_head(8))) {
		fprintf(stderr, "q1posed: createHeadTracker(8) failed\n");
		return -1;
	}
	void *(*create)(long);
	if ((create = (void *(*)(long))dlsym(lib, "createInputHub"))) {
		hub = create(1);
	}
	if ((create = (void *(*)(long))dlsym(lib, "createControllers"))) {
		ctrls = create(6);
	}
	if ((create = (void *(*)(long))dlsym(lib, "createControllerInput"))) {
		cinput = create(1);
	}
	if ((create = (void *(*)(long))dlsym(lib, "createHaptics"))) {
		haptics = create(1);
	}
	// Not fatal: the head works without them.
	fprintf(stderr, "q1posed: hub %p controllers %p input %p haptics %p\n", hub, ctrls, cinput, haptics);
	return 0;
}

static void
get_head(int64_t t, struct q1track_pose *out)
{
	void **vt = *(void ***)head;
	struct head_state s;
	memset(&s, 0, sizeof(s));
	s = ((head_get_state_fn)vt[0])(head, &t);
	if (g_raw) {
		// The head works on a headset, so this buffer is the known-good Rosetta stone for the
		// Optional<RigidBodyTrackingData> wrapper and field offsets the controllers reuse.
		dump_hex("head getState raw", s.b, 0xb0);
		printf("    head has_value@0xa0=%02x byte0=%02x\n", s.b[0xA0], s.b[0x00]);
	}
	memset(out, 0, sizeof(*out));
	if (!s.b[0xA0] || !s.b[0x00]) {
		return;
	}
	out->valid = 1;
	memcpy(&out->status, s.b + 0x04, 4);
	memcpy(out->orientation, s.b + 0x10, 16);
	memcpy(out->position, s.b + 0x20, 12);
	memcpy(out->angular_velocity, s.b + 0x2c, 12);
	memcpy(out->linear_velocity, s.b + 0x38, 12);
	memcpy(out->angular_acceleration, s.b + 0x44, 12);
	memcpy(out->linear_acceleration, s.b + 0x50, 12);
	memcpy(&out->sample_ns, s.b + 0x60, 8);
	memcpy(&out->predicted_ns, s.b + 0x68, 8);
}

static float
get_ipd(void)
{
	void **vt = *(void ***)head;
	uint64_t r = ((head_get_ipd_fn)vt[1])(head);
	float ipd;
	uint32_t bits = (uint32_t)r;
	memcpy(&ipd, &bits, 4);
	return (r >> 32) & 0xff ? ipd : 0.0f;
}


static void
refresh_devices(int force)
{
	static uint64_t token;
	if (!hub) {
		return;
	}
	void **vt = *(void ***)hub;
	if (!((hub_changed_fn)vt[0])(hub, &token) && !force) {
		return;
	}
	struct dev_array a = ((hub_enum_fn)vt[1])(hub);
	ndevs = 0;
	fprintf(stderr, "q1posed: InputHub enumerate count=%llu (entry stride 0xB8 assumed)\n",
	        (unsigned long long)a.count);
	for (uint64_t i = 0; a.data && i < a.count && ndevs < MAXDEV; i++) {
		const uint8_t *e = (const uint8_t *)a.data + i * 0xB8;
		memcpy(&devs[ndevs].id, e, 8);
		memcpy(&devs[ndevs].type, e + 0x08, 4);
		memcpy(&devs[ndevs].hand, e + 0x10, 4);
		fprintf(stderr, "q1posed: device %016llx type %u handedness %u\n", (unsigned long long)devs[ndevs].id,
		        devs[ndevs].type, devs[ndevs].hand);
		if (g_raw) {
			dump_hex("  enumerate entry raw", e, 0xB8);
		}
		ndevs++;
	}
}

static void
get_ctrl_pose(uint64_t id, int64_t t, struct q1track_pose *out)
{
	void **vt = *(void ***)ctrls;
	struct big_state s;
	memset(&s, 0, sizeof(s));
	s = ((ctrl_get_state_fn)vt[0])(ctrls, id, t);
	if (g_raw) {
		// The controller pose record is a different version from the head's (the spec reads it as
		// RigidBodyTrackingData v2, 0xa8 bytes, vs the head's v5 0xa0), so the has_value byte and
		// field offsets below are inferred, not confirmed. Compare this dump with the head dump.
		dump_hex("ctrl getState raw", s.b, 0xb0);
		printf("    ctrl pose has_value@0x98=%02x byte0=%02x\n", s.b[0x98], s.b[0x00]);
	}
	memset(out, 0, sizeof(*out));
	if (!s.b[0x98] || !s.b[0x00]) {
		return;
	}
	out->valid = 1;
	memcpy(&out->status, s.b + 0x04, 4);
	memcpy(out->orientation, s.b + 0x10, 16);
	memcpy(out->position, s.b + 0x20, 12);
	memcpy(out->angular_velocity, s.b + 0x2c, 12);
	memcpy(out->linear_velocity, s.b + 0x38, 12);
	memcpy(out->angular_acceleration, s.b + 0x44, 12);
	memcpy(out->linear_acceleration, s.b + 0x50, 12);
	memcpy(&out->sample_ns, s.b + 0x60, 8);
	memcpy(&out->predicted_ns, s.b + 0x68, 8);
}

//! Fills *c and returns 1 if the controller's button/input state was readable this call (radio up),
//! 0 otherwise. The pose (c->pose.valid) is independent: a controller can stream buttons over the
//! radio with no optical position, or hold an optical pose a moment after the radio drops.
static int
get_ctrl(uint64_t id, int64_t t, struct q1track_controller *c)
{
	memset(c, 0, sizeof(*c));
	c->id = id;
	c->battery = -1.0f;
	get_ctrl_pose(id, t, &c->pose);
	c->connected = c->pose.valid;
	if (!cinput) {
		return 0;
	}
	void **vt = *(void ***)cinput;
	struct big_state s;
	memset(&s, 0, sizeof(s));
	s = ((cin_get_buttons_fn)vt[1])(cinput, id);
	if (g_raw) {
		dump_hex("ctrl getButtons raw", s.b, 0xa0);
		printf("    ctrl input has_value@0x98=%02x\n", s.b[0x98]);
	}
	if (!s.b[0x98]) {
		return 0;
	}
	c->connected = 1;
	for (int k = 0; k < 18; k++) {
		if (s.b[k * 8] & 1) {
			c->buttons |= 1u << k;
		}
	}
	memcpy(&c->trigger, s.b + 0x90, 4);
	memcpy(&c->grip, s.b + 0x94, 4);
	if (g_raw) {
		printf("  raw slots:");
		for (int k = 0; k < 18; k++) {
			printf(" %02x", s.b[k * 8]);
		}
		printf(" | analog +0x90 %02x%02x%02x%02x +0x94 %02x%02x%02x%02x\n", s.b[0x90], s.b[0x91], s.b[0x92],
		       s.b[0x93], s.b[0x94], s.b[0x95], s.b[0x96], s.b[0x97]);
	}

	// Stick position (Quest1-SteamOS): touchpad state x/y are u16 over the ButtonProperties max.
	// Held for up to 100 ms when the controller gives no reading, so a lost sample is not a jump to 0.
	static struct
	{
		uint64_t id;
		float x, y;
		int64_t t;
	} last[2];
	int slot = last[0].id == id || !last[0].id ? 0 : 1;
	last[slot].id = id;
	uint64_t tp = ((cin_get_touchpad_fn)vt[2])(cinput, id);
	static int maxx, maxy;
	if (((tp >> 48) & 0xff) != 0 && !maxx) {
		struct big_state pr;
		memset(&pr, 0, sizeof(pr));
		pr = ((cin_get_buttons_fn)vt[0])(cinput, id);
		if (pr.b[0x14]) {
			memcpy(&maxx, pr.b, 4);
			memcpy(&maxy, pr.b + 4, 4);
			fprintf(stderr, "q1posed: stick range %d x %d\n", maxx, maxy);
		}
	}
	if (((tp >> 48) & 0xff) != 0 && maxx > 0 && maxy > 0) {
		uint16_t x = (uint16_t)(tp >> 16), y = (uint16_t)(tp >> 32);
		last[slot].x = c->stick_x = ((float)x / maxx - 0.5f) * 2.0f;
		last[slot].y = c->stick_y = ((float)y / maxy - 0.5f) * -2.0f;
		last[slot].t = t;
	} else if (t - last[slot].t <= 100000000LL) {
		c->stick_x = last[slot].x;
		c->stick_y = last[slot].y;
	}
	return 1;
}

//! Both controller slots. "Connected" follows the radio, which a Touch controller keeps up to stream
//! buttons and IMU independently of the optical LED fix, so it is a recent pose OR a recent input
//! reading, not optical position alone (the old code gated everything on the pose and dropped buttons
//! whenever the LEDs were lost or not yet acquired). Buttons/analog clear only when the input itself
//! goes stale over 0.3 s, so a controller whose LEDs are hidden still sends A/B/trigger/grip/stick.
static void
poll_controllers(int64_t t, struct q1track_controller cs[2])
{
	static int64_t last_dev, last_pose[2], last_input[2];
	if (!ctrls || !hub) {
		return;
	}
	if (t - last_dev > 500000000LL) {
		refresh_devices(0);
		last_dev = t;
	}
	for (int i = 0; i < ndevs; i++) {
		int slot = devs[i].hand == HAND_LEFT ? 0 : devs[i].hand == HAND_RIGHT ? 1 : -1;
		if (slot < 0) {
			continue;
		}
		int input_ok = get_ctrl(devs[i].id, t, &cs[slot]);
		if (cs[slot].pose.valid) {
			last_pose[slot] = t;
		}
		if (input_ok) {
			last_input[slot] = t;
		}
		int pose_live = last_pose[slot] != 0 && t - last_pose[slot] <= 300000000LL;
		int input_live = last_input[slot] != 0 && t - last_input[slot] <= 300000000LL;
		cs[slot].connected = pose_live || input_live;
		if (!input_live) {
			cs[slot].buttons = 0;
			cs[slot].trigger = cs[slot].grip = cs[slot].stick_x = cs[slot].stick_y = 0.0f;
		}
	}
}

static struct q1track_haptics *
open_haptics(void)
{
	int fd = open(Q1TRACK_HAPTIC_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
	if (fd < 0 || ftruncate(fd, sizeof(struct q1track_haptics)) != 0) {
		fprintf(stderr, "q1posed: %s: %s\n", Q1TRACK_HAPTIC_PATH, strerror(errno));
		return NULL;
	}
	fchmod(fd, 0666); // the Monado service (an app uid) writes it
	void *p = mmap(NULL, sizeof(struct q1track_haptics), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (p == MAP_FAILED) {
		return NULL;
	}
	struct q1track_haptics *h = p;
	memset(h, 0, sizeof(*h));
	__atomic_store_n(&h->magic, Q1TRACK_HAPTIC_MAGIC, __ATOMIC_RELEASE);
	return h;
}

//! Same refresh logic as Quest1-SteamOS q1trackd send_haptics (amplitude re-sent every 40 ms while active).
static void
send_haptics(const struct q1track_controller cs[2], int64_t now)
{
	static uint32_t last_seq[2];
	static int64_t last_sent[2];
	if (!haptics || !hap) {
		return;
	}
	for (int i = 0; i < 2; i++) {
		if (!cs[i].id || !cs[i].connected) {
			continue;
		}
		int active = hap->until_ns[i] > now && hap->amplitude[i] > 0.0f;
		uint32_t seq = __atomic_load_n(&hap->seq[i], __ATOMIC_ACQUIRE);
		if (seq != last_seq[i] || (active && now - last_sent[i] > 40000000LL) ||
		    (!active && last_sent[i] && now - last_sent[i] > 60000000LL)) {
			float a = active ? hap->amplitude[i] : 0.0f;
			void **vt = *(void ***)haptics;
			((haptic_simple_fn)vt[0])(haptics, cs[i].id, a);
			last_seq[i] = seq;
			last_sent[i] = active ? now : 0;
		}
	}
}

static struct q1track_shm *
open_shm(void)
{
	const char *path = getenv("QUEST1_TRACK_SHM");
	if (!path) {
		path = Q1TRACK_SHM_PATH;
	}
	char dir[256];
	snprintf(dir, sizeof(dir), "%s", path);
	char *slash = strrchr(dir, '/');
	if (slash && slash != dir) {
		*slash = 0;
		mkdir(dir, 0755);
		chmod(dir, 0755); // init gives services umask 077: the app uid must be able to open the file
	}
	int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (fd < 0 || ftruncate(fd, sizeof(struct q1track_shm)) != 0) {
		fprintf(stderr, "q1posed: %s: %s\n", path, strerror(errno));
		return NULL;
	}
	fchmod(fd, 0644); // the driver reads it as another uid
	void *p = mmap(NULL, sizeof(struct q1track_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (p == MAP_FAILED) {
		fprintf(stderr, "q1posed: mmap: %s\n", strerror(errno));
		return NULL;
	}
	struct q1track_shm *shm = p;
	memset(shm, 0, sizeof(*shm));
	shm->version = Q1TRACK_VERSION;
	shm->writer_pid = (uint32_t)getpid();
	__atomic_store_n(&shm->magic, Q1TRACK_MAGIC, __ATOMIC_RELEASE); // last: readers check it first
	return shm;
}

static void
sleep_until(int64_t t)
{
	struct timespec ts = {t / 1000000000, t % 1000000000};
	clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
}

int
main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "serve";
	setvbuf(stderr, NULL, _IOLBF, 0);
	if (load_ossdk() != 0) {
		return 1;
	}

	if (!strcmp(mode, "print")) {
		int secs = argc > 2 ? atoi(argv[2]) : 10;
		int hz = argc > 3 ? atoi(argv[3]) : 10;
		if (secs < 1) secs = 1;
		if (hz < 1) hz = 1;
		for (int i = 0; i < secs * hz; i++) {
			// Raw buffer dumps only on the first tick: enough to read the offsets, but they would
			// bury the per-tick button stream (which is what shows a press) if left on every tick.
			g_raw = (i == 0);
			struct q1track_pose p;
			get_head(now_ns(), &p);
			printf("valid=%u status=0x%x q=(%.3f %.3f %.3f %.3f) p=(%.3f %.3f %.3f)\n", p.valid, p.status,
			       p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3], p.position[0],
			       p.position[1], p.position[2]);
			struct q1track_controller cs[2];
			memset(cs, 0, sizeof(cs));
			poll_controllers(now_ns(), cs);
			for (int k = 0; k < 2; k++) {
				if (cs[k].id) {
					printf("%s id=%016llx conn=%u buttons=0x%05x trig=%.2f grip=%.2f stick=(%.2f %.2f) "
					       "pose valid=%u status=0x%x p=(%.3f %.3f %.3f)\n",
					       k ? "R" : "L", (unsigned long long)cs[k].id, cs[k].connected, cs[k].buttons,
					       cs[k].trigger, cs[k].grip, cs[k].stick_x, cs[k].stick_y, cs[k].pose.valid,
					       cs[k].pose.status, cs[k].pose.position[0], cs[k].pose.position[1],
					       cs[k].pose.position[2]);
				}
			}
			fflush(stdout);
			usleep(1000000 / hz);
		}
		return 0;
	}
	if (strcmp(mode, "serve") != 0) {
		fprintf(stderr, "usage: %s serve [hz] | print [seconds] [hz]\n", argv[0]);
		return 2;
	}

	int hz = argc > 2 ? atoi(argv[2]) : 500;
	if (hz < 10 || hz > 2000) {
		hz = 500;
	}
	struct q1track_shm *shm = open_shm();
	if (!shm) {
		return 1;
	}
	hap = open_haptics();
	{
		// World-readable frame-timing text file the Monado service rewrites once a second (apps may read it).
		// Text files the Monado service (an app uid) and the shell read or write; created here because the
		// directory is root's. frametimes: frame timing; playspace-cmd / playspace: floor and boundary
		// (quest1_track_shm.h). Emptied at each daemon start.
		static const char *const files[] = {"/dev/q1track/frametimes", Q1TRACK_PLAYSPACE_CMD_PATH,
		                                    Q1TRACK_PLAYSPACE_PATH};
		for (size_t k = 0; k < sizeof(files) / sizeof(files[0]); k++) {
			int sfd = open(files[k], O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
			if (sfd >= 0) {
				fchmod(sfd, 0666);
				close(sfd);
			}
		}
	}
	// Real-time for this thread only; libossdk's binder threads stay normal.
	struct sched_param sp = {.sched_priority = 10};
	if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0) {
		fprintf(stderr, "q1posed: no SCHED_FIFO (%s), continuing\n", strerror(errno));
	}
	fprintf(stderr, "q1posed: serving head pose at %d Hz\n", hz);

	int64_t period = 1000000000LL / hz, next = now_ns();
	uint64_t n = 0;
	int64_t last_log = 0;
	for (;;) {
		next += period;
		sleep_until(next);
		int64_t t = now_ns();
		struct q1track_pose p;
		get_head(t, &p);
		struct q1track_controller cs[2];
		memset(cs, 0, sizeof(cs));
		poll_controllers(t, cs);
		send_haptics(cs, t);
		float ipd = (n % hz == 0) ? get_ipd() : shm->ipd; // IPD changes slowly: ask once a second
		__atomic_store_n(&shm->seq, shm->seq + 1, __ATOMIC_RELAXED); // odd: writing
		__atomic_thread_fence(__ATOMIC_RELEASE);
		shm->head = p;
		memcpy((void *)shm->controller, cs, sizeof(cs));
		shm->ipd = ipd;
		shm->update_ns = t;
		shm->updates = ++n;
		__atomic_store_n(&shm->seq, shm->seq + 1, __ATOMIC_RELEASE); // even: done
		if (t - last_log > 5000000000LL) {
			last_log = t;
			fprintf(stderr,
			        "q1posed: %llu updates, head valid=%u status=0x%x, "
			        "ctrl L(conn=%u pose=%u btn=0x%05x) R(conn=%u pose=%u btn=0x%05x)\n",
			        (unsigned long long)n, p.valid, p.status, cs[0].connected, cs[0].pose.valid,
			        cs[0].buttons, cs[1].connected, cs[1].pose.valid, cs[1].buttons);
		}
	}
}
