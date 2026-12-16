drop21 = drop20 + MAILBOX present mode. UNTESTED on a headset. q1posed unchanged (drop17's).
Why: drop18/19 LAT lines showed every frame scanning out 24-29 ms after present. With FIFO and 3 images Android's
BufferQueue keeps about two frames queued; drop19's vsync skip could not drain it (refills at once).
MAILBOX = async BufferQueue: SurfaceFlinger takes the newest buffer each vsync, so a frame waits at most one vsync.
Monado still renders once per vsync (no extra GPU work). drop19's vsync skip now runs only with FIFO.
Logcat to check: "Quest 1 present mode MAILBOX (mailbox available ...)" and "Swapchain: 3 images ... present mode".
Expect in LAT: call_to_scanout ~10-17 ms (was 29), late_vs_target well under one vsync.
Back to FIFO: adb shell setprop debug.monado.present_mode fifo, then force-stop Monado.
Install like drop19/20 (APK + client lib), then force-stop the Monado package so the service restarts.
