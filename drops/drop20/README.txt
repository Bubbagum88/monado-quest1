drop20 = drop19 + recenter for the shell. UNTESTED on a headset. q1posed unchanged (drop17's).
- Holding the right Oculus button 1 s recenters (as before) AND now sends XrEventDataReferenceSpaceChangePending
  for LOCAL, LOCAL_FLOOR and STAGE to every session, so Betta Home places its panels in front of you again
  (betta-quest PR 199). Before, Home's old head offset stacked on the new origin: panels ended up to the side.
- Ring + centering animation: /dev/q1track/playspace gains
    recenter_hold F   0..1 while the button is held (0.05 steps, 0 = not held)
    recenter_seq N    +1 at each completed recenter
  Home draws the ring from recenter_hold and plays the centering animation when recenter_seq goes up.
- Logcat: "quest1: recentered at heading ..." then "quest1: reference space change sent to all sessions".
Install the same way as drop19 (APK + client lib), then force-stop the Monado package so the service restarts.
