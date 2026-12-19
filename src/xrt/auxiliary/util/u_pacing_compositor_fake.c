// Copyright 2020-2024, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  For generating a fake timing.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup aux_util
 */

#include "xrt/xrt_config_drivers.h"
#include "xrt/xrt_config_os.h"
#include "os/os_time.h"

#include "util/u_var.h"
#include "util/u_time.h"
#include "util/u_misc.h"
#include "util/u_debug.h"
#include "util/u_pacing.h"
#include "util/u_metrics.h"
#include "util/u_logging.h"
#include "util/u_live_stats.h"
#include "util/u_trace_marker.h"

#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#if defined(XRT_OS_ANDROID) && defined(XRT_BUILD_DRIVER_QUEST1)
#include <sys/system_properties.h>
#endif

DEBUG_GET_ONCE_LOG_OPTION(log_level_fake, "U_PACING_COMPOSITOR_FAKE_LOG", U_LOGGING_INFO)

#define UPC_LOG_T(...) U_LOG_IFL_T(debug_get_log_option_log_level_fake(), __VA_ARGS__)
#define UPC_LOG_D(...) U_LOG_IFL_D(debug_get_log_option_log_level_fake(), __VA_ARGS__)
#define UPC_LOG_I(...) U_LOG_IFL_I(debug_get_log_option_log_level_fake(), __VA_ARGS__)
#define UPC_LOG_W(...) U_LOG_IFL_W(debug_get_log_option_log_level_fake(), __VA_ARGS__)
#define UPC_LOG_E(...) U_LOG_IFL_E(debug_get_log_option_log_level_fake(), __VA_ARGS__)


/*
 *
 * Structs and defines.
 *
 */

#if defined(XRT_OS_ANDROID) && defined(XRT_BUILD_DRIVER_QUEST1)
/*
 * Quest 1 / Lineage: with the 3-image FIFO swapchain a presented frame reaches the panel up to about two vsyncs
 * later than the 4 ms the pacer assumes, so the head pose was predicted for too early a time and the view lagged
 * ("slightly delayed", isaac 2026-12-15). Android can not set environment variables for the service, so the offset
 * is also read from the system property debug.monado.display_offset_ms (setprop, then restart the service).
 */
#define Q1_DEFAULT_PRESENT_TO_DISPLAY_OFFSET_MS 18.0f
static float
debug_get_float_option_present_to_display_offset_ms(void)
{
	char value[PROP_VALUE_MAX] = {0};
	if (__system_property_get("debug.monado.display_offset_ms", value) > 0) {
		return strtof(value, NULL);
	}
	return Q1_DEFAULT_PRESENT_TO_DISPLAY_OFFSET_MS;
}
#else
DEBUG_GET_ONCE_FLOAT_OPTION(present_to_display_offset_ms, "U_PACING_COMP_PRESENT_TO_DISPLAY_OFFSET_MS", 4.0f)
#endif
#if defined(XRT_OS_ANDROID) && defined(XRT_BUILD_DRIVER_QUEST1)
// Quest 1: the compositor (distortion on an Adreno 540) needs longer than the default 3 ms to finish before the
// vsync it targets; a frame that is late shows one refresh later (about a third of frames in drop13/14 logs).
// GUESS until the COMP lines say otherwise: wake 6 ms ahead. Override: setprop debug.monado.comp_time_ms N.
static float
debug_get_float_option_min_comp_time_ms(void)
{
	char value[PROP_VALUE_MAX] = {0};
	if (__system_property_get("debug.monado.comp_time_ms", value) > 0) {
		return strtof(value, NULL);
	}
	return 6.0f;
}
#else
DEBUG_GET_ONCE_FLOAT_OPTION(min_comp_time_ms, "U_PACING_COMP_MIN_TIME_MS", 3.0f)
#endif
DEBUG_GET_ONCE_FLOAT_OPTION(comp_time_fraction_percent, "U_PACING_COMP_TIME_FRACTION_PERCENT", 20.0f)
DEBUG_GET_ONCE_BOOL_OPTION(live_stats, "U_PACING_LIVE_STATS", false)

// We keep track of this number of frames.
#define FRAME_COUNT 8

/*
 * Internal helper for keeping track of frame data.
 */
struct frame
{
	//! An arbitrary id that identifies this frame. Set in `pc_predict`.
	int64_t frame_id;

	//! When should the compositor wake up. Set in `pc_predict`.
	int64_t predicted_wake_up_time_ns;

	//! When should the compositor present the frame.
	int64_t predicted_present_time_ns;

	//! When should the frame be displayed.
	int64_t predicted_display_time_ns;

	//! The period that the pacer used for this frame.
	int64_t predicted_display_period_ns;

	//! When this frame was last used for a prediction. Set in `pc_predict`.
	int64_t when_predict_ns;

	/*!
	 * When the compositor woke up after its equivalent of wait_frame.
	 * Set in `pc_mark_point` with `U_TIMING_POINT_WAKE_UP`.
	 */
	int64_t when_woke_ns;

	/*!
	 * When the compositor began rendering a frame. Set in `pc_mark_point`
	 * with `U_TIMING_POINT_BEGIN`.
	 */
	int64_t when_began_ns;

	/*!
	 * When the compositor began submitting the work to the GPU, after
	 * it completed building the command buffers. Set in `pc_mark_point`
	 * with `U_TIMING_POINT_SUBMIT_BEGIN`.
	 */
	int64_t when_submit_began_ns;

	/*!
	 * When the compositor completed submitting the work to the GPU. Set in
	 * `pc_mark_point` with `U_TIMING_POINT_SUBMIT_END`.
	 */
	int64_t when_submit_end_ns;
};

/*!
 * A very simple pacer that tries it best to pace a compositor. Used when the
 * compositor can't get any good or limited feedback from the presentation
 * engine about timing.
 */
struct fake_timing
{
	struct u_pacing_compositor base;

	/*!
	 * The periodicity of the display.
	 */
	int64_t frame_period_ns;

	/*!
	 * When the last frame was presented, not displayed.
	 */
	int64_t last_present_time_ns;

	/*!
	 * The present time we use in Monado is when the pixels of the active area
	 * start scanning out. However, that's not always when photons are emitted,
	 * this applies an offset so we predict when the photons are emitted to the
	 * user.
	 */
	struct u_var_draggable_f32 present_to_display_offset_ms;

	//! The amount of time that the application needs to render frame.
	int64_t comp_time_ns;

	//! This won't run out, trust me.
	int64_t frame_id_generator;

	//! Frames we keep track off.
	struct frame frames[FRAME_COUNT];

	//! Live stats we keep track off.
	struct u_live_stats_ns cpu, draw, submit, gpu, gpu_delay, total_frame;

	/*!
	 * Quest 1 / Android: sync to the real scanout times that VK_GOOGLE_display_timing reports (pc_info).
	 * Without them last_present_time_ns never advanced, so the pacer's vsync grid had an arbitrary phase and
	 * every frame scanned out 17-27 ms after the vsync it was rendered for (drop18 LAT lines, 2026-12-16).
	 */
	bool q1_sync;
	bool q1_fifo; // present mode forced to FIFO (vsync skip to drain the queue)
	int64_t q1_last_actual_ns;
	int64_t q1_last_actual_id;
	int64_t q1_last_info_ns; //!< when the last report arrived (stale reports -> old behaviour)
	double q1_late_ema_ns;   //!< scanout minus target vsync, smoothed
	int64_t q1_last_skip_ns;
};


/*
 *
 * Helper functions.
 *
 */

static inline struct fake_timing *
fake_timing(struct u_pacing_compositor *upc)
{
	return (struct fake_timing *)upc;
}

static struct frame *
get_frame_or_null(struct fake_timing *ft, int64_t frame_id)
{
	uint64_t index = (uint64_t)frame_id % FRAME_COUNT;
	struct frame *f = &ft->frames[index];

	if (f->frame_id == frame_id) {
		return f;
	}
	// Just drop it, doesn't happen during normal operation.
	return NULL;
}

static struct frame *
get_new_frame(struct fake_timing *ft)
{
	int64_t frame_id = ++ft->frame_id_generator;

	uint64_t index = (uint64_t)frame_id % FRAME_COUNT;
	struct frame *f = &ft->frames[index];

	// We don't care if it has been fully finished.
	U_ZERO(f);
	f->frame_id = frame_id;

	return f;
}

static int64_t
predict_next_frame_present_time(struct fake_timing *ft, int64_t now_ns)
{
	int64_t time_needed_ns = ft->comp_time_ns;
	int64_t period_ns = ft->frame_period_ns;
	int64_t predicted_present_time_ns = ft->last_present_time_ns + period_ns;

	// Jump straight to the first slot at/after the deadline: stepping by one period was
	// O(uptime) where last_present_time_ns never advances (no vblank feedback, e.g. Android).
	int64_t deadline_ns = now_ns + time_needed_ns;
	if (deadline_ns > predicted_present_time_ns) {
		int64_t behind_ns = deadline_ns - predicted_present_time_ns;
		int64_t steps = (behind_ns + period_ns - 1) / period_ns;
		predicted_present_time_ns += steps * period_ns;
	}

#if defined(XRT_OS_ANDROID) && defined(XRT_BUILD_DRIVER_QUEST1)
	if (ft->q1_sync && ft->q1_last_actual_ns != 0 && now_ns - ft->q1_last_info_ns < 200 * U_TIME_1MS_IN_NS) {
		// Put the target on the real vsync grid: reported scanout times are vsyncs, so snap to the nearest
		// one (only the phase is taken from them, never the frame count, so lateness can not feed back).
		int64_t d = predicted_present_time_ns - ft->q1_last_actual_ns;
		int64_t k = (d >= 0 ? d + period_ns / 2 : d - period_ns / 2) / period_ns;
		predicted_present_time_ns = ft->q1_last_actual_ns + k * period_ns;
		while (predicted_present_time_ns < deadline_ns) {
			predicted_present_time_ns += period_ns;
		}
		// A FIFO queue that filled up once stays full: frames then scan out a whole vsync or more after
		// their target. Skip one vsync to drain a frame, at most every 2 s, and measure again.
		// Only with FIFO (debug.monado.present_mode fifo): with MAILBOX there is no queue to drain, and the
		// skip would only drop a frame every 2 s.
		if (ft->q1_fifo && ft->q1_late_ema_ns > 1.2 * (double)period_ns && now_ns - ft->q1_last_skip_ns > 2 * U_TIME_1S_IN_NS) {
			UPC_LOG_I("Quest 1: frames %.1f ms late on average, skipping one vsync to drain the queue",
			          ft->q1_late_ema_ns / 1e6);
			predicted_present_time_ns += period_ns;
			ft->q1_last_skip_ns = now_ns;
			ft->q1_late_ema_ns = 0.0;
		}
		ft->last_present_time_ns = predicted_present_time_ns - period_ns;
	}
#endif

	return predicted_present_time_ns;
}

static int64_t
calc_display_time(struct fake_timing *ft, int64_t present_time_ns)
{
	double offset_ms = ft->present_to_display_offset_ms.val;
#if defined(XRT_OS_ANDROID) && defined(XRT_BUILD_DRIVER_QUEST1)
	if (ft->q1_sync && ft->q1_last_info_ns != 0) {
		// Synced: the target vsync is real, so the offset is the panel's own delay (Monado's 4 ms default)
		// plus whatever lateness is still measured. A display_offset_ms property overrides this.
		char value[PROP_VALUE_MAX] = {0};
		if (__system_property_get("debug.monado.display_offset_ms", value) <= 0) {
			double late_ms = ft->q1_late_ema_ns / 1e6;
			// With scanout timewarp (quest1_hmd.c, on by default) the compositor asks for the pose at the
			// first row's lighting time and at the last row's, so the offset is where row 0 lights: the
			// measured scanout start plus 0.1 ms. Without it (debug.monado.scanout_warp 0) the old single
			// pose 4 ms after the scanout start is used. Quest1-SteamOS measured the same: row 0 about 0.1 ms
			// after the vsync, 1600 rows in 13.75 ms (docs/direct-scanout.md).
			char sw[PROP_VALUE_MAX] = {0};
			bool scanout_warp = !(__system_property_get("debug.monado.scanout_warp", sw) > 0 && sw[0] == '0');
			offset_ms = (scanout_warp ? 0.1 : 4.0) + (late_ms > 0.0 ? late_ms : 0.0);
		}
	}
#endif
	int64_t offset_ns = time_ms_f_to_ns(offset_ms);
	return present_time_ns + offset_ns;
}

static int64_t
get_percent_of_time(int64_t time_ns, double fraction_percent)
{
	double fraction = fraction_percent / 100.0;
	return time_s_to_ns(time_ns_to_s(time_ns) * fraction);
}

static void
print_and_reset(struct fake_timing *ft)
{
	struct u_pp_sink_stack_only sink;
	u_pp_delegate_t dg = u_pp_sink_stack_only_init(&sink);

	u_pp(dg, "Compositor frame timing:\n");
	u_ls_ns_print_header(dg);
	u_pp(dg, "\n");
	u_ls_ns_print_and_reset(&ft->cpu, dg);
	u_pp(dg, "\n");
	u_ls_ns_print_and_reset(&ft->draw, dg);
	u_pp(dg, "\n");
	u_ls_ns_print_and_reset(&ft->submit, dg);
	u_pp(dg, "\n");
	u_ls_ns_print_and_reset(&ft->gpu, dg);
	u_pp(dg, "\n");
	u_ls_ns_print_and_reset(&ft->gpu_delay, dg);
	u_pp(dg, "\n");
	u_ls_ns_print_and_reset(&ft->total_frame, dg);

	UPC_LOG_I("%s", sink.buffer);
}

static void
calc_frame_stats(struct fake_timing *ft, struct frame *f)
{
	if (!debug_get_bool_option_live_stats()) {
		return;
	}

	int64_t cpu_ns = f->when_began_ns - f->when_woke_ns;
	int64_t draw_ns = f->when_submit_began_ns - f->when_began_ns;
	int64_t submit_ns = f->when_submit_end_ns - f->when_submit_began_ns;

	bool full = false;
	full |= u_ls_ns_add(&ft->cpu, cpu_ns);
	full |= u_ls_ns_add(&ft->draw, draw_ns);
	full |= u_ls_ns_add(&ft->submit, submit_ns);

	if (full) {
		print_and_reset(ft);
	}
}

static void
calc_gpu_stats(struct fake_timing *ft, struct frame *f, int64_t gpu_start_ns, int64_t gpu_end_ns)
{
	if (!debug_get_bool_option_live_stats()) {
		return;
	}

	int64_t then_ns = f->when_submit_began_ns;
	int64_t delay_ns = gpu_start_ns > then_ns ? gpu_start_ns - then_ns : 0;
	int64_t gpu_ns = gpu_end_ns - gpu_start_ns;
	int64_t frame_ns = gpu_end_ns - f->when_woke_ns;

	bool full = false;
	full |= u_ls_ns_add(&ft->gpu, gpu_ns);
	full |= u_ls_ns_add(&ft->gpu_delay, delay_ns);
	full |= u_ls_ns_add(&ft->total_frame, frame_ns);

	if (full) {
		print_and_reset(ft);
	}
}


/*
 *
 * Member functions.
 *
 */

static void
pc_allocate_frame(struct u_pacing_compositor *upc, int64_t *out_frame_id)
{
	struct fake_timing *ft = fake_timing(upc);

	struct frame *f = get_new_frame(ft);

	*out_frame_id = f->frame_id;
}

static void
pc_predict_frame(struct u_pacing_compositor *upc,
                 int64_t frame_id,
                 int64_t now_ns,
                 int64_t *out_wake_up_time_ns,
                 int64_t *out_desired_present_time_ns,
                 int64_t *out_present_slop_ns,
                 int64_t *out_predicted_display_time_ns,
                 int64_t *out_predicted_display_period_ns,
                 int64_t *out_min_display_period_ns)
{
	struct fake_timing *ft = fake_timing(upc);

	struct frame *f = get_frame_or_null(ft, frame_id);
	assert(f != NULL);

	int64_t desired_present_time_ns = predict_next_frame_present_time(ft, now_ns);
	int64_t predicted_display_time_ns = calc_display_time(ft, desired_present_time_ns);

	int64_t wake_up_time_ns = desired_present_time_ns - ft->comp_time_ns;
	int64_t present_slop_ns = U_TIME_HALF_MS_IN_NS;
	int64_t predicted_display_period_ns = ft->frame_period_ns;
	int64_t min_display_period_ns = ft->frame_period_ns;

	// Set the frame info.
	f->predicted_wake_up_time_ns = wake_up_time_ns;
	f->predicted_present_time_ns = desired_present_time_ns;
	f->predicted_display_time_ns = predicted_display_time_ns;
	f->predicted_display_period_ns = predicted_display_period_ns;

	*out_wake_up_time_ns = wake_up_time_ns;
	*out_desired_present_time_ns = desired_present_time_ns;
	*out_present_slop_ns = present_slop_ns;
	*out_predicted_display_time_ns = predicted_display_time_ns;
	*out_predicted_display_period_ns = predicted_display_period_ns;
	*out_min_display_period_ns = min_display_period_ns;

	if (!u_metrics_is_active()) {
		return;
	}

	struct u_metrics_system_frame umsf = {
	    .frame_id = frame_id,
	    .predicted_display_time_ns = predicted_display_time_ns,
	    .predicted_display_period_ns = predicted_display_period_ns,
	    .desired_present_time_ns = desired_present_time_ns,
	    .wake_up_time_ns = wake_up_time_ns,
	    .present_slop_ns = present_slop_ns,
	};

	u_metrics_write_system_frame(&umsf);
}

// Diagnostic accumulators (Quest 1): compositor CPU and GPU time per second.
static int64_t q1_gpu_sum, q1_gpu_max;
static uint32_t q1_gpu_n;

static void
q1_comp_stats(struct frame *f, int64_t when_ns)
{
	static int64_t win_start, sum_cpu, max_cpu, max_wake_late;
	static uint32_t n;
	int64_t cpu_ns = f->when_submit_end_ns - f->when_woke_ns;
	// How late the compositor thread woke against the pacer's plan (scheduler delay or a long sleep).
	int64_t wake_late = f->when_woke_ns - f->predicted_wake_up_time_ns;
	max_wake_late = wake_late > max_wake_late ? wake_late : max_wake_late;
	sum_cpu += cpu_ns;
	max_cpu = cpu_ns > max_cpu ? cpu_ns : max_cpu;
	n++;
	if (win_start == 0) {
		win_start = when_ns;
	}
	if (when_ns - win_start >= U_TIME_1S_IN_NS && n > 0) {
		char l[240];
		double gpu_avg = q1_gpu_n ? time_ns_to_ms_f(q1_gpu_sum / q1_gpu_n) : -1.0;
		snprintf(l, sizeof(l),
		         "comp frames=%u cpu_avg_ms=%.1f cpu_max_ms=%.1f gpu_avg_ms=%.1f gpu_max_ms=%.1f wake_late_max_ms=%.1f",
		         n, time_ns_to_ms_f(sum_cpu / n), time_ns_to_ms_f(max_cpu), gpu_avg, time_ns_to_ms_f(q1_gpu_max),
		         time_ns_to_ms_f(max_wake_late));
		max_wake_late = 0;
		U_LOG_I("COMP: %s (gpu -1 = no GPU timestamps)", l);
		u_q1_frame_stats_set(2, l);
		sum_cpu = max_cpu = 0;
		n = 0;
		q1_gpu_sum = q1_gpu_max = 0;
		q1_gpu_n = 0;
		win_start = when_ns;
	}
}

static void
pc_mark_point(struct u_pacing_compositor *upc, enum u_timing_point point, int64_t frame_id, int64_t when_ns)
{
	struct fake_timing *ft = fake_timing(upc);
	struct frame *f = get_frame_or_null(ft, frame_id);

	// Just drop info if no frame found.
	if (f == NULL) {
		return;
	}

	// To help validate calling code.
	switch (point) {
	case U_TIMING_POINT_WAKE_UP: f->when_woke_ns = when_ns; break;
	case U_TIMING_POINT_BEGIN: f->when_began_ns = when_ns; break;
	case U_TIMING_POINT_SUBMIT_BEGIN: f->when_submit_began_ns = when_ns; break;
	case U_TIMING_POINT_SUBMIT_END:
		f->when_submit_end_ns = when_ns;
		q1_comp_stats(f, when_ns);
		calc_frame_stats(ft, f);
		break;
	default: assert(false);
	}
}

static void
pc_info(struct u_pacing_compositor *upc,
        int64_t frame_id,
        int64_t desired_present_time_ns,
        int64_t actual_present_time_ns,
        int64_t earliest_present_time_ns,
        int64_t present_margin_ns,
        int64_t when_ns)
{
	/*
	 * The compositor might call this function because it selected the
	 * fake timing code even tho displaying timing is available.
	 */
	struct fake_timing *ft = fake_timing(upc);
	if (!ft->q1_sync || actual_present_time_ns <= 0 || frame_id <= ft->q1_last_actual_id) {
		return;
	}
	ft->q1_last_actual_ns = actual_present_time_ns;
	ft->q1_last_actual_id = frame_id;
	ft->q1_last_info_ns = when_ns;
	double late = (double)(actual_present_time_ns - desired_present_time_ns);
	ft->q1_late_ema_ns = ft->q1_late_ema_ns == 0.0 ? late : ft->q1_late_ema_ns * 0.95 + late * 0.05;
	(void)earliest_present_time_ns;
	(void)present_margin_ns;
}

static void
pc_info_gpu(
    struct u_pacing_compositor *upc, int64_t frame_id, int64_t gpu_start_ns, int64_t gpu_end_ns, int64_t when_ns)
{
	struct fake_timing *ft = fake_timing(upc);

	struct frame *f = get_frame_or_null(ft, frame_id);
	if (f != NULL) {
		calc_gpu_stats(ft, f, gpu_start_ns, gpu_end_ns);

		q1_gpu_sum += gpu_end_ns - gpu_start_ns;
		q1_gpu_max = (int64_t)(gpu_end_ns - gpu_start_ns) > q1_gpu_max ? (int64_t)(gpu_end_ns - gpu_start_ns) : q1_gpu_max;
		q1_gpu_n++;
	}

	if (u_metrics_is_active()) {
		struct u_metrics_system_gpu_info umgi = {
		    .frame_id = frame_id,
		    .gpu_start_ns = gpu_start_ns,
		    .gpu_end_ns = gpu_end_ns,
		    .when_ns = when_ns,
		};

		u_metrics_write_system_gpu_info(&umgi);
	}

#ifdef U_TRACE_PERCETTO // Uses Percetto specific things.
	if (U_TRACE_CATEGORY_IS_ENABLED(timing)) {
#define TE_BEG(TRACK, TIME, NAME) U_TRACE_EVENT_BEGIN_ON_TRACK_DATA(timing, TRACK, TIME, NAME, PERCETTO_I(frame_id))
#define TE_END(TRACK, TIME) U_TRACE_EVENT_END_ON_TRACK(timing, TRACK, TIME)

		TE_BEG(pc_gpu, gpu_start_ns, "gpu");
		TE_END(pc_gpu, gpu_end_ns);

#undef TE_BEG
#undef TE_END
	}
#endif

#ifdef U_TRACE_TRACY
	int64_t diff_ns = gpu_end_ns - gpu_start_ns;
	TracyCPlot("Compositor GPU(ms)", time_ns_to_ms_f(diff_ns));
#endif
}

static void
pc_update_vblank_from_display_control(struct u_pacing_compositor *upc, int64_t last_vblank_ns)
{
	struct fake_timing *ft = fake_timing(upc);

	// Use the last vblank time to sync to the output.
	ft->last_present_time_ns = last_vblank_ns;
}

static void
pc_update_present_offset(struct u_pacing_compositor *upc, int64_t frame_id, int64_t present_to_display_offset_ns)
{
	struct fake_timing *ft = fake_timing(upc);

	// not associating with frame IDs right now.
	(void)frame_id;

	double offset_ms = time_ns_to_ms_f(present_to_display_offset_ns);

	ft->present_to_display_offset_ms.val = offset_ms;
}

static void
pc_destroy(struct u_pacing_compositor *upc)
{
	struct fake_timing *ft = fake_timing(upc);

	u_var_remove_root(ft);

	free(ft);
}


/*
 *
 * 'Exported' functions.
 *
 */

xrt_result_t
u_pc_fake_create(int64_t estimated_frame_period_ns, int64_t now_ns, struct u_pacing_compositor **out_upc)
{
	struct fake_timing *ft = U_TYPED_CALLOC(struct fake_timing);
	ft->base.allocate_frame = pc_allocate_frame;
	ft->base.predict_frame = pc_predict_frame;
	ft->base.mark_point = pc_mark_point;
	ft->base.info = pc_info;
	ft->base.info_gpu = pc_info_gpu;
	ft->base.update_vblank_from_display_control = pc_update_vblank_from_display_control;
	ft->base.update_present_offset = pc_update_present_offset;
	ft->base.destroy = pc_destroy;
	ft->frame_period_ns = estimated_frame_period_ns;
#if defined(XRT_OS_ANDROID) && defined(XRT_BUILD_DRIVER_QUEST1)
	{
		char value[PROP_VALUE_MAX] = {0};
		ft->q1_sync = !(__system_property_get("debug.monado.scanout_sync", value) > 0 && value[0] == '0');
		UPC_LOG_I("Quest 1 scanout sync %s (debug.monado.scanout_sync)", ft->q1_sync ? "on" : "off");
		char mode[PROP_VALUE_MAX] = {0};
		ft->q1_fifo = __system_property_get("debug.monado.present_mode", mode) > 0 && strcmp(mode, "fifo") == 0;
	}
#endif

	snprintf(ft->cpu.name, ARRAY_SIZE(ft->cpu.name), "cpu");
	snprintf(ft->draw.name, ARRAY_SIZE(ft->draw.name), "draw");
	snprintf(ft->submit.name, ARRAY_SIZE(ft->submit.name), "submit");
	snprintf(ft->gpu.name, ARRAY_SIZE(ft->gpu.name), "gpu");
	snprintf(ft->gpu_delay.name, ARRAY_SIZE(ft->gpu_delay.name), "gpu_delay");
	snprintf(ft->total_frame.name, ARRAY_SIZE(ft->total_frame.name), "total_frame");

	// An arbitrary guess, that happens to be based on Index.
	float present_to_display_offset_ms = debug_get_float_option_present_to_display_offset_ms();
	UPC_LOG_I("Present to display offset: %.1f ms", (double)present_to_display_offset_ms);

	// Present to display offset, aka vblank to pixel turning into photons.
	ft->present_to_display_offset_ms = (struct u_var_draggable_f32){
	    .val = present_to_display_offset_ms,
	    .min = 1.0, // A lot of things assumes this is not negative.
	    .step = 0.1,
	    .max = +40.0,
	};

	// Set comp_time_ms to a percentage of the frame time.
	float comp_time_fraction_percent = fabsf(debug_get_float_option_comp_time_fraction_percent());
	ft->comp_time_ns = get_percent_of_time(estimated_frame_period_ns, comp_time_fraction_percent);

	// Or at least a certain amount of time.
	double min_comp_time_ms_f = debug_get_float_option_min_comp_time_ms();
	int64_t min_comp_time_ns = time_ms_f_to_ns(min_comp_time_ms_f);

	if (ft->comp_time_ns < min_comp_time_ns) {
		ft->comp_time_ns = min_comp_time_ns;
	}

	// Make the next present time be in the future.
	ft->last_present_time_ns = now_ns + U_TIME_1MS_IN_NS * 50;

	// U variable tracking.
	u_var_add_root(ft, "Compositor timing info", true);
	u_var_add_draggable_f32(ft, &ft->present_to_display_offset_ms, "Present to display offset(ms)");
	u_var_add_ro_i64(ft, &ft->frame_period_ns, "Frame period(ns)");
	u_var_add_i64(ft, &ft->comp_time_ns, "Compositor time(ns)");
	u_var_add_ro_i64(ft, &ft->last_present_time_ns, "Last present time(ns)");

	// Return value.
	*out_upc = &ft->base;

	UPC_LOG_I(
	    "Created pacer (non-feedback version aka \"fake\")"
	    "\n\testimated_frame_period: %fms"
	    "\n\tpercentage: %f%%"
	    "\n\tmin_comp_time: %fms"
	    "\n\tcomp_time: %fms",
	    time_ns_to_ms_f(estimated_frame_period_ns), comp_time_fraction_percent, min_comp_time_ms_f,
	    time_ns_to_ms_f(ft->comp_time_ns));

	return XRT_SUCCESS;
}
