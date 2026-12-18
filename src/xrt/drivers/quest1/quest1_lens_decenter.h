// Copyright 2026, Quest1-SteamOS contributors (nicolas-riera, sheazywi), adapted for Monado on LineageOS
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Quest 1 per-panel lens-to-panel alignment ("decenter"), as Meta's runtime applies it. Header only.
 *
 * Adapted from Quest1-SteamOS (MIT, used with the authors' permission), docs/quest1-lens.md. Meta's compositor reads
 * /persist/calibration/display/{left,right}/{left,right}_screen_offset.json; only when "source" is "AUTO" does it use
 * "decenter" ([x, y] in panel pixels), truncated toward zero to whole pixels ("roll" is not read), and shifts the
 * eye's output image by it: x as read for the left eye and negated for the right eye, y as read (x right, y up).
 * With the lens model that is lensToScreen - shift * pixel pitch.
 *
 * Monado's service is an app uid and cannot read /persist, so the root pose daemon (q1posed) parses the files at
 * start and writes /dev/q1track/decenter ("left H V\nright H V\n", the values as Meta reads them, before the right
 * eye's sign change). The driver reads that file first and the /persist files as a fallback. The files are per unit
 * data: nothing from them goes in the repository.
 */
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define Q1_DECENTER_DIR "/persist/calibration/display"
#define Q1_DECENTER_PATH "/dev/q1track/decenter"
#define Q1_DECENTER_PIXEL_M (0.0594f / 1440.0f) //!< panel pixel pitch, 41.25 um

//! One side's file in /persist: the truncated decenter in pixels as Meta reads it (0, 0 when the file is missing,
//! malformed or its source is not AUTO, where Meta keeps zero as well). Returns true if a value was read.
static inline bool
q1_decenter_read_file(const char *side, int out[2])
{
	out[0] = out[1] = 0;
	char path[128], buf[1024];
	snprintf(path, sizeof(path), Q1_DECENTER_DIR "/%s/%s_screen_offset.json", side, side);
	FILE *f = fopen(path, "r"); // read only, never written
	if (f == NULL) {
		return false;
	}
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = '\0';
	const char *p = strstr(buf, "\"source\""); // the quoted key, so "auto_decenter" does not match
	if (p == NULL || (p = strchr(p + 8, ':')) == NULL) {
		return false;
	}
	while (*++p == ' ') {
	}
	if (strncmp(p, "\"AUTO\"", 6) != 0) {
		return false;
	}
	p = strstr(buf, "\"decenter\"");
	if (p == NULL || (p = strchr(p + 10, '[')) == NULL) {
		return false;
	}
	char *end;
	double x = strtod(p + 1, &end);
	if (end == p + 1 || (end = strchr(end, ',')) == NULL) {
		return false;
	}
	char *end2;
	double y = strtod(end + 1, &end2);
	if (end2 == end + 1) {
		return false;
	}
	out[0] = (int)x; // truncation toward zero, as in Meta's reader
	out[1] = (int)y;
	return true;
}

//! Both sides, from the daemon's file if it exists, else from /persist. Raw values (right eye not yet negated).
static inline void
q1_decenter_read_both(int l[2], int r[2])
{
	l[0] = l[1] = r[0] = r[1] = 0;
	FILE *f = fopen(Q1_DECENTER_PATH, "r");
	if (f != NULL) {
		int a, b, c, d;
		int got = fscanf(f, "left %d %d right %d %d", &a, &b, &c, &d);
		fclose(f);
		if (got == 4) {
			l[0] = a;
			l[1] = b;
			r[0] = c;
			r[1] = d;
			return;
		}
	}
	q1_decenter_read_file("left", l);
	q1_decenter_read_file("right", r);
}

/*!
 * Meta's image shift of one eye in lens-model metres (x right, y up): subtract it from lensToScreen. view 0 is the
 * left eye. Read once and cached; zero without calibration.
 */
static inline void
q1_decenter_shift_m(int view, float out[2])
{
	static int shift[2][2];
	static bool read;
	if (!read) {
		int l[2], r[2];
		q1_decenter_read_both(l, r);
		shift[0][0] = l[0];
		shift[0][1] = l[1];
		shift[1][0] = -r[0]; // Meta negates the right eye's horizontal value
		shift[1][1] = r[1];
		read = true;
	}
	out[0] = (float)shift[view != 0][0] * Q1_DECENTER_PIXEL_M;
	out[1] = (float)shift[view != 0][1] * Q1_DECENTER_PIXEL_M;
}
