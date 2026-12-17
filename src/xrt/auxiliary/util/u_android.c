// Copyright 2026, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Various helpers for doing Android specific things.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Korcan Hussein <korcan.hussein@collabora.com>
 * @ingroup aux_util
 */

#include "util/u_android.h"

#include <sys/resource.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <errno.h>
#include <sched.h>
#include <sys/system_properties.h>
#include "util/u_logging.h"
#include "xrt/xrt_config_drivers.h"


/*
 *
 * Helper functions.
 *
 */



/*
 *
 * 'Exported' functions.
 *
 */

bool
u_android_try_to_set_highest_priority_on_thread(enum u_logging_level log_level, const char *name)
{
	const pid_t tid0 = gettid();
#if defined(XRT_BUILD_DRIVER_QUEST1)
	/*
	 * Quest 1 (LineageOS): the service shares cores with Home, which showed up as compositor stalls. Try
	 * SCHED_FIFO first (the Lineage image may allow it for this app; an ordinary Android app does not) and
	 * say in the log what happened, so the next headset log settles it. debug.monado.sched_fifo 0 skips it.
	 */
	{
		char val[PROP_VALUE_MAX] = {0};
		bool off = __system_property_get("debug.monado.sched_fifo", val) > 0 && val[0] == '0';
		if (!off) {
			struct sched_param sp = {.sched_priority = 2};
			if (sched_setscheduler(tid0, SCHED_FIFO, &sp) == 0) {
				U_LOG_IFL_I(log_level, "quest1: thread '%s' is SCHED_FIFO 2", name);
				return true;
			}
			U_LOG_IFL_I(log_level, "quest1: SCHED_FIFO refused for '%s' (errno %d), using nice", name, errno);
		}
	}
#endif
	(void)tid0;

	enum
	{
		ANDROID_PRIORITY_AUDIO = -16,
		ANDROID_PRIORITY_URGENT_DISPLAY = -8,
	};

	//! Priorities ordered from highest to lowest.
	const int priorities[2] = {
	    ANDROID_PRIORITY_AUDIO,
	    ANDROID_PRIORITY_URGENT_DISPLAY,
	};

	const pid_t tid = gettid();

	for (uint32_t i = 0; i < ARRAY_SIZE(priorities); ++i) {
		if (setpriority(PRIO_PROCESS, tid, priorities[i]) == 0) {
			return true;
		}
	}

	return false;
}
