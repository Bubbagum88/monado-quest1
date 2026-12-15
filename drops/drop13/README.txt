drop13 = drop12 + eye height + recenter. UNTESTED on headset.
- All poses (head, controllers) lifted by 1.6 m so STAGE/LOCAL floor is below the user (override: setprop debug.monado.eye_height_m 1.7, then restart the Monado service).
- Recenter: hold the RIGHT Oculus button for 1 s (heading + x/z reset; logs "quest1: recentered").
Install same as drop12 (gunzip, install -r Monado.apk, replace the two .so); q1posed unchanged.
