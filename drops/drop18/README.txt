drop18 = drop17 + scanout latency measurement. UNTESTED on a headset. q1posed unchanged (drop17's).
New logcat line once a second "LAT: scanout frames=.. call_to_scanout_avg_ms max_ms late_vs_target_avg_ms max_ms missed_target margin_avg_ms",
also 4th line of /dev/q1track/frametimes. Source: VK_GOOGLE_display_timing actual present times vs Monado's present call and target vsync.
If it says "VK_GOOGLE_display_timing not available", the driver lacks it and the measurement needs dumpsys SurfaceFlinger --latency instead.
