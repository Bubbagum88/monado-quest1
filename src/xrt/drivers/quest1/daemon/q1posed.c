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

static void *head; // IHeadTracker v8

static int64_t
now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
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
	return 0;
}

static void
get_head(int64_t t, struct q1track_pose *out)
{
	void **vt = *(void ***)head;
	struct head_state s;
	memset(&s, 0, sizeof(s));
	s = ((head_get_state_fn)vt[0])(head, &t);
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
			struct q1track_pose p;
			get_head(now_ns(), &p);
			printf("valid=%u status=0x%x q=(%.3f %.3f %.3f %.3f) p=(%.3f %.3f %.3f)\n", p.valid, p.status,
			       p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3], p.position[0],
			       p.position[1], p.position[2]);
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
		float ipd = (n % hz == 0) ? get_ipd() : shm->ipd; // IPD changes slowly: ask once a second
		__atomic_store_n(&shm->seq, shm->seq + 1, __ATOMIC_RELAXED); // odd: writing
		__atomic_thread_fence(__ATOMIC_RELEASE);
		shm->head = p;
		shm->ipd = ipd;
		shm->update_ns = t;
		shm->updates = ++n;
		__atomic_store_n(&shm->seq, shm->seq + 1, __ATOMIC_RELEASE); // even: done
		if (t - last_log > 5000000000LL) {
			last_log = t;
			fprintf(stderr, "q1posed: %llu updates, head valid=%u status=0x%x\n", (unsigned long long)n,
			        p.valid, p.status);
		}
	}
}
