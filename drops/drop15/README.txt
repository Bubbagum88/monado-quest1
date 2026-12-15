drop15 = drop14 + stats file for apps + APP/COMP lines that actually log. UNTESTED on headset.
Needs the NEW q1posed (it creates /dev/q1track/frametimes mode 0666); restart q1posed, then the Monado service.
/dev/q1track/frametimes, rewritten once a second, three text lines:
  present fps=71.9 slipped=3 worst_ms=29.1
  app frames=72 wake_begin_avg_ms=.. cpu_avg_ms=.. cpu_max_ms=.. gpu_avg_ms=.. gpu_max_ms=.. over_period=N
  comp frames=72 cpu_avg_ms=.. cpu_max_ms=.. gpu_avg_ms=.. gpu_max_ms=..   (gpu -1 = no GPU timestamps on this device)
Logcat: "FPS:", "APP frames", "COMP:" (APP/COMP were silent in drop14: app pacer log level was WARN).
