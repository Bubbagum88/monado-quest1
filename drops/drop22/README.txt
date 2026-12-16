drop22 = drop21 + stall diagnostics (service only; the client lib needs no update, drop21's d208dd46 is fine).
drop21 result: steady 71.7 fps, frames scan out 14.1 ms after target = SurfaceFlinger's fixed one-vsync step
(latch, then scanout next vsync; the pose prediction already includes it). Left: seconds where the compositor
itself drops to 59-61 frames with frames 28-55 ms late, while Home stalls.
New fields, to tell which of three causes it is:
  comp ... wake_late_max_ms        compositor thread woke late (CPU scheduling: Home's threads on the same cores)
  scanout ... extra_vsync=N        frames more than 1.5 vsync late (real misses, not SF's fixed step)
  scanout ... acquire_max_ms       blocked waiting for a free swapchain image
  scanout ... present_call_max_ms  blocked in vkQueuePresentKHR (GPU busy with Home's work: queue priority)
Also check logcat once for "Created device and GRAPHICS queue with VK_QUEUE_GLOBAL_PRIORITY_..." .
Install: APK only, then force-stop the Monado package.
