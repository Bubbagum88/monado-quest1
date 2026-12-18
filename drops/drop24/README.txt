drop24 = drop23 + per-unit panel decenter (from Quest1-SteamOS docs/quest1-lens.md, MIT, nicolas-riera + sheazywi). Untested.
Meta shifts each eye's image by the whole-pixel "decenter" in /persist/calibration/display/{left,right}/*_screen_offset.json
(source AUTO). Monado ignored it, so each eye was off by a few pixels. The driver now applies it.
The service can't read /persist, so the new q1posed (root) writes /dev/q1track/decenter ("left H V / right H V") at start;
the driver reads that first, /persist second. Needs the new q1posed (in this drop) AND the new libopenxr.monado.so/APK.
Check: cat /dev/q1track/decenter ; logcat/stderr "q1posed: panel decenter left read right read". All zero = no change.
Hand test without a new q1posed: as root write that file yourself from the two json files (docs/quest1-lens.md).
Built after merging the Guardian boundary engine (PR 8) from main.
