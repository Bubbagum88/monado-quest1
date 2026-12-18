// Copyright 2026, Betta / quest1 contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Quest 1 boundary engine (see quest1_guardian.h).
 * @ingroup drv_quest1
 */
#include "quest1_guardian.h"

#include <math.h>
#include <stddef.h>

bool
q1g_inside(const float *xs, const float *zs, int n, float x, float z)
{
	bool in = false;
	for (int i = 0, j = n - 1; i < n; j = i++) {
		if ((zs[i] > z) != (zs[j] > z) && x < (xs[j] - xs[i]) * (z - zs[i]) / (zs[j] - zs[i]) + xs[i]) {
			in = !in;
		}
	}
	return in;
}

float
q1g_signed_distance(const float *xs, const float *zs, int n, float x, float z, float *out_nx, float *out_nz)
{
	if (n < 3) {
		return Q1G_NO_DISTANCE;
	}
	double best = 1e30, bx = xs[0], bz = zs[0];
	for (int i = 0; i < n; i++) {
		int j = (i + 1) % n;
		double dx = xs[j] - xs[i], dz = zs[j] - zs[i];
		double len2 = dx * dx + dz * dz;
		double t = len2 > 0 ? ((x - xs[i]) * dx + (z - zs[i]) * dz) / len2 : 0;
		t = t < 0 ? 0 : t > 1 ? 1 : t;
		double px = xs[i] + t * dx, pz = zs[i] + t * dz;
		double d2 = (px - x) * (px - x) + (pz - z) * (pz - z);
		if (d2 < best) {
			best = d2;
			bx = px;
			bz = pz;
		}
	}
	if (out_nx != NULL) {
		*out_nx = (float)bx;
	}
	if (out_nz != NULL) {
		*out_nz = (float)bz;
	}
	float d = (float)sqrt(best);
	return q1g_inside(xs, zs, n, x, z) ? d : -d;
}

uint32_t
q1g_trigger(float d, float t)
{
	if (d >= Q1G_NO_DISTANCE) {
		return 0;
	}
	if (t > Q1G_TRIGGER_MAX_M) {
		t = Q1G_TRIGGER_MAX_M;
	}
	uint32_t f = 0;
	if (d <= t) {
		f |= Q1G_TRIGGERED;
	}
	if (d < Q1G_OUTSIDE_M) {
		f |= Q1G_OUTSIDE;
	}
	if (d < Q1G_FAR_OUTSIDE_M) {
		f |= Q1G_FAR_OUTSIDE;
	}
	return f;
}

// Segments (a,b) and (c,d) cross properly.
static bool
seg_cross(float ax, float az, float bx, float bz, float cx, float cz, float dx, float dz)
{
	float d1 = (dx - cx) * (az - cz) - (dz - cz) * (ax - cx);
	float d2 = (dx - cx) * (bz - cz) - (dz - cz) * (bx - cx);
	float d3 = (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
	float d4 = (bx - ax) * (dz - az) - (bz - az) * (dx - ax);
	return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

static bool
rect_inside(const float *xs, const float *zs, int n, float cx, float cz, float hw, float hd)
{
	float rx[4] = {cx - hw, cx + hw, cx + hw, cx - hw};
	float rz[4] = {cz - hd, cz - hd, cz + hd, cz + hd};
	for (int k = 0; k < 4; k++) {
		if (!q1g_inside(xs, zs, n, rx[k], rz[k])) {
			return false;
		}
	}
	for (int i = 0; i < n; i++) {
		int j = (i + 1) % n;
		// An outline vertex inside the rectangle means a notch cuts into it.
		if (xs[i] > cx - hw && xs[i] < cx + hw && zs[i] > cz - hd && zs[i] < cz + hd) {
			return false;
		}
		for (int k = 0; k < 4; k++) {
			int m = (k + 1) % 4;
			if (seg_cross(xs[i], zs[i], xs[j], zs[j], rx[k], rz[k], rx[m], rz[m])) {
				return false;
			}
		}
	}
	return true;
}

bool
q1g_inscribed_rect(const float *xs, const float *zs, int n, float cx, float cz, float *out_w, float *out_d)
{
	if (n < 3 || !q1g_inside(xs, zs, n, cx, cz)) {
		return false;
	}
	// The farthest any outline point is: no half side can exceed it.
	float reach = 0;
	for (int i = 0; i < n; i++) {
		reach = fmaxf(reach, fmaxf(fabsf(xs[i] - cx), fabsf(zs[i] - cz)));
	}
	float best = 0, bw = 0, bd = 0;
	const int samples = 64;
	for (int s = 1; s <= samples; s++) {
		float hw = reach * (float)s / samples;
		if (!rect_inside(xs, zs, n, cx, cz, hw, 0.001f)) {
			break; // a wider rectangle cannot fit either
		}
		float lo = 0.001f, hi = reach;
		for (int it = 0; it < 24; it++) {
			float mid = 0.5f * (lo + hi);
			if (rect_inside(xs, zs, n, cx, cz, hw, mid)) {
				lo = mid;
			} else {
				hi = mid;
			}
		}
		float w = 2 * hw, d = 2 * lo;
		if (w >= Q1G_MIN_BOX_SIDE_M && d >= Q1G_MIN_BOX_SIDE_M && w * d > best) {
			best = w * d;
			bw = w;
			bd = d;
		}
	}
	if (best <= 0) {
		return false;
	}
	*out_w = bw;
	*out_d = bd;
	return true;
}

float
q1g_force_show_alpha(int64_t start_ns, int64_t end_ns, int64_t now_ns, bool indefinitely)
{
	if (indefinitely) {
		return 1.0f;
	}
	if (end_ns <= start_ns || now_ns >= end_ns) {
		return 0.0f;
	}
	double a = (double)(end_ns - now_ns) / (double)(end_ns - start_ns);
	return (float)(a < 0 ? 0 : a > 1 ? 1 : a);
}
