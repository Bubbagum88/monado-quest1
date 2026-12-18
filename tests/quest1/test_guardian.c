// Copyright 2026, Betta / quest1 contributors.
// SPDX-License-Identifier: BSL-1.0
// PC test for the Quest 1 boundary engine: sh tests/quest1/run.sh
#include "../../src/xrt/drivers/quest1/quest1_guardian.h"

#include <math.h>
#include <stdio.h>

static int fails;
#define CHECK(c)                                                                                                       \
	do {                                                                                                           \
		if (!(c)) {                                                                                            \
			printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                             \
			fails++;                                                                                       \
		}                                                                                                      \
	} while (0)
#define NEAR(a, b, e) CHECK(fabs((double)(a) - (double)(b)) <= (e))

int
main(void)
{
	// A 4 m x 3 m room centred on the origin.
	float xs[4] = {-2, 2, 2, -2}, zs[4] = {-1.5f, -1.5f, 1.5f, 1.5f};
	NEAR(q1g_signed_distance(xs, zs, 4, 0, 0, NULL, NULL), 1.5f, 1e-5);
	NEAR(q1g_signed_distance(xs, zs, 4, 1.8f, 0, NULL, NULL), 0.2f, 1e-5);
	NEAR(q1g_signed_distance(xs, zs, 4, 3, 0, NULL, NULL), -1.0f, 1e-5);
	float nx, nz;
	q1g_signed_distance(xs, zs, 4, 3, 0.5f, &nx, &nz);
	NEAR(nx, 2, 1e-5);
	NEAR(nz, 0.5f, 1e-5);
	CHECK(q1g_signed_distance(xs, zs, 2, 0, 0, NULL, NULL) == Q1G_NO_DISTANCE);

	// Trigger: inside and far from the edge: nothing; within 0.5 m: triggered; past -0.25: outside; past -6: far.
	CHECK(q1g_trigger(1.5f, Q1G_HMD_TRIGGER_M) == 0);
	CHECK(q1g_trigger(0.4f, Q1G_HMD_TRIGGER_M) == Q1G_TRIGGERED);
	CHECK(q1g_trigger(-0.1f, Q1G_HMD_TRIGGER_M) == Q1G_TRIGGERED);
	CHECK(q1g_trigger(-0.3f, Q1G_HMD_TRIGGER_M) == (Q1G_TRIGGERED | Q1G_OUTSIDE));
	CHECK(q1g_trigger(-7.0f, Q1G_HMD_TRIGGER_M) == (Q1G_TRIGGERED | Q1G_OUTSIDE | Q1G_FAR_OUTSIDE));
	CHECK(q1g_trigger(0.9f, 5.0f) == Q1G_TRIGGERED);   // clamped to 1 m
	CHECK(q1g_trigger(1.1f, 5.0f) == 0);
	CHECK(q1g_trigger(Q1G_NO_DISTANCE, 0.5f) == 0);

	// Inscribed rectangle of the plain room is the room.
	float w, d;
	CHECK(q1g_inscribed_rect(xs, zs, 4, 0, 0, &w, &d));
	NEAR(w * d, 12.0f, 0.5f);
	// An L-shaped room: the notch at x > 0, z > 0 is cut out, centred at (-0.5,-0.5).
	float lx[6] = {-2, 2, 2, 0, 0, -2}, lz[6] = {-2, -2, 0, 0, 2, 2};
	CHECK(q1g_inscribed_rect(lx, lz, 6, -0.5f, -0.5f, &w, &d));
	CHECK(q1g_inside(lx, lz, 6, -0.5f + w / 2 - 0.01f, -0.5f + d / 2 - 0.01f));
	CHECK(w >= Q1G_MIN_BOX_SIDE_M && d >= Q1G_MIN_BOX_SIDE_M);
	// Origin outside, or a box under 3 ft: none.
	CHECK(!q1g_inscribed_rect(xs, zs, 4, 5, 0, &w, &d));
	float sx[4] = {-0.4f, 0.4f, 0.4f, -0.4f}, sz[4] = {-2, -2, 2, 2};
	CHECK(!q1g_inscribed_rect(sx, sz, 4, 0, 0, &w, &d));

	// Force show.
	NEAR(q1g_force_show_alpha(0, 1000, 250, false), 0.75f, 1e-6);
	NEAR(q1g_force_show_alpha(0, 1000, 2000, false), 0.0f, 0);
	NEAR(q1g_force_show_alpha(0, 1000, 2000, true), 1.0f, 0);

	printf("%s (%d failures)\n", fails ? "RESULT FAIL" : "RESULT PASS", fails);
	return fails ? 1 : 0;
}
