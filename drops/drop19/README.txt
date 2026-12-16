drop19 = drop18 + scanout sync. UNTESTED on a headset. q1posed unchanged (drop17's).
drop18 measured every frame scanning out 17-27 ms after the vsync it was rendered for: the fake pacer's vsync grid
had an arbitrary phase (it never got real present times on Android) and the FIFO queue stayed full.
Now: real scanout times (VK_GOOGLE_display_timing) set the grid phase; when frames are >1.2 vsync late on average
one vsync is skipped (at most every 2 s) to drain the queue; display offset = 4 ms + measured lateness.
Off switch: setprop debug.monado.scanout_sync 0, restart the service. debug.monado.display_offset_ms still overrides.
Expect in LAT lines: late_vs_target near 0, call_to_scanout near the compositor wake (6 ms).
