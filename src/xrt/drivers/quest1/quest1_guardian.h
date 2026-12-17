// Copyright 2026, Betta / quest1 contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Quest 1 boundary engine: distance to the play-area outline, per-device trigger, inscribed rectangle.
 *
 * Rules rewritten from a line-by-line read of Meta's v50 libguardian.so (Guardian 50.0.0.198.257, code
 * 455911167): behaviour only, our own code. See doc/QUEST1-GUARDIAN.md. Pure C, no Monado types, so it is
 * tested on a PC (tests/quest1/test_guardian.c).
 * @ingroup drv_quest1
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! Devices the trigger looks at (read: 0 headset, 1 left hand, 2 right hand).
enum q1g_device
{
	Q1G_HEAD = 0,
	Q1G_LEFT = 1,
	Q1G_RIGHT = 2,
	Q1G_DEVICES = 3,
};

//! Per-device trigger flags (read: 0x20 triggered, 0x80 far outside).
#define Q1G_TRIGGERED 0x20u
#define Q1G_FAR_OUTSIDE 0x80u
#define Q1G_OUTSIDE 0x01u //!< Betta's own bit: past the outside line (d < Q1G_OUTSIDE_M)

//! Read: a device more than 0.25 m outside counts as outside (literal in the trigger code).
#define Q1G_OUTSIDE_M (-0.25f)
//! Read: more than 6 m outside is "far outside" (literal).
#define Q1G_FAR_OUTSIDE_M (-6.0f)
//! Read: default headset trigger distance, guardian_settings.json hmdTriggerDistance.
#define Q1G_HMD_TRIGGER_M 0.5f
//! Hand trigger distance: stock keeps its default in a constant the decompile does not print. Betta's choice.
#define Q1G_HAND_TRIGGER_M 0.5f
//! Read: trigger distances are clamped to at most 1.0 m.
#define Q1G_TRIGGER_MAX_M 1.0f
//! Read: a play-area box side must be at least 3 ft.
#define Q1G_MIN_BOX_SIDE_M 0.9144f
//! Read: with nothing to measure from, the distance is reported as 10000.
#define Q1G_NO_DISTANCE 10000.0f

/*!
 * Signed distance from (x, z) to a closed outline: positive inside, negative outside (read). Optionally
 * the nearest outline point. Returns Q1G_NO_DISTANCE when n < 3.
 */
float
q1g_signed_distance(const float *xs, const float *zs, int n, float x, float z, float *out_nx, float *out_nz);

//! Even-odd point-in-outline test.
bool
q1g_inside(const float *xs, const float *zs, int n, float x, float z);

/*!
 * Trigger flags for one device at signed distance d with trigger distance t (read): triggered when the
 * device is within t of the edge or outside it; Q1G_OUTSIDE below Q1G_OUTSIDE_M; far outside below
 * Q1G_FAR_OUTSIDE_M. The speed term stock adds is not here (its constant is not printed).
 */
uint32_t
q1g_trigger(float d, float t);

/*!
 * Largest rectangle centred on (cx, cz), axis-aligned, that stays inside the outline. Each side must be at
 * least Q1G_MIN_BOX_SIDE_M (read), else false. Betta's search (stock fits a box along chords and moves
 * the stage to it; Monado keeps STAGE where the recenter put it).
 */
bool
q1g_inscribed_rect(const float *xs, const float *zs, int n, float cx, float cz, float *out_w, float *out_d);

/*!
 * Timed force-show (read: forceShowForTime): opacity = clamp((end - now) / (end - start), 0, 1); an
 * indefinite force-show is 1.0.
 */
float
q1g_force_show_alpha(int64_t start_ns, int64_t end_ns, int64_t now_ns, bool indefinitely);

#ifdef __cplusplus
}
#endif
