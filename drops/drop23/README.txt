drop23 = drop22 + try SCHED_FIFO 2 on Monado's compositor/multi threads (service only; client lib unchanged).
Not tested. Monado's threads only got nice -16 so far, so Home's CPU load could delay them (drop21 stalls).
Logcat: "quest1: thread '...' is SCHED_FIFO 2" (worked) or "SCHED_FIFO refused ... (errno N)" (SELinux/capability: then it
needs a sepolicy/rlimit change in the image; send the errno to the Lineage thread). Off: setprop debug.monado.sched_fifo 0.
Compare comp wake_late_max_ms (drop22 field) before/after.
