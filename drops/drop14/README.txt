drop14 = drop13 + frame counters + controller dropout hold. UNTESTED on headset.
Log lines, once a second, in the Monado service logcat (grep -E "FPS:|APP frames|COMP frames"):
 FPS:  presents/s, number of intervals > 20 ms, worst interval  (swapchain present, tells if frames slip)
 APP frames: app wake->begin, begin->delivered (app CPU), delivered->gpu done (app GPU), count over one period
 COMP frames: compositor wake->submit end, GPU time, GPU start delay
Read together: if APP begin->delivered or app GPU max > 13.9 ms the app (Betta) misses; if COMP GPU/CPU max > 13.9 the compositor does.
Controllers: a lost pose keeps the last pose for 200 ms (grabbed panels no longer drop on fast swings).
