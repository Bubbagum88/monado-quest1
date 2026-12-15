# Monado live test on Lineage (no reflash)

Status: written from source and the Khronos loader order we verified; NOTHING here has run
on the headset. Read logcat first at every step (isaac's rule). Every on-headset change
must be recorded so it lands in the image (test 36 file list: image/ folder next to this).

Files: /mnt/project-files/monado-lineage/image/
- Monado/Monado.apk (sha256 cf84339d...), Monado/lib/arm64/*.so (same libs, extracted)
- etc/openxr/1/active_runtime.json  (library_path "libopenxr_monado.so")
- etc/permissions/privapp-permissions-monado.xml

## Why the loader needs /system (or a broker)
The Khronos Android loader looks for a runtime in this order: installable broker app,
system broker app, then /product /odm /oem /vendor /system `etc/openxr/1/active_runtime.json`.
There is no env var (XR_RUNTIME_JSON is not in that list). We have no broker app, so the
live test puts the json in /system/etc/openxr/1 with root. That needs /system writable:
    su -c 'mount -o remount,rw /'      (Lineage 17.1: /system is the root mount; if it
                                         refuses, say so and read dmesg/logcat before retrying)
If /system cannot be remounted rw, the fallback is the next image (test 36), not more tricks.

## Steps
1. Install the service app: `adb install -r Monado.apk`
   (package org.freedesktop.monado.openxr_runtime.out_of_process)
   Log: `adb logcat -d | grep -i -E "monado|PackageManager"`
2. Grant the overlay: `adb shell appops set org.freedesktop.monado.openxr_runtime.out_of_process SYSTEM_ALERT_WINDOW allow`
   (the compositor window is an overlay; this is why the manifest asks for it)
3. Runtime client lib where apps can dlopen it, plus the json (root, after remount rw):
       cp libopenxr_monado.so /system/lib64/        (chmod 644)
       mkdir -p /system/etc/openxr/1; cp active_runtime.json there (chmod 644)
   UNVERIFIED: whether an app's linker namespace may load /system/lib64 libs by bare name.
   If logcat shows a dlopen error, the loader log names the path it tried: send it to me.
4. Pose daemon must be running (it is at boot on test 34/35): `ls -l /dev/q1track/poses`.
   Head pose only is enough for the first frame; controllers are not needed.
5. Client: a hello_xr / probe APK (I am building hello_xr for Android now; Betta's xr-probe
   only logs, it draws nothing). Start it; watch `adb logcat | grep -i -E "monado|openxr|hello|q1|quest1"`.
6. Expected first signs: loader picks the Monado runtime, Monado service starts,
   `quest1` builder selected (log line from t_builder_quest1), then a compositor window.

## What to send back
Full logcat from step 1 on (not only the tail), and `ls -l /dev/q1track/`.

## One-script version (APK on isaac's PC: C:\Users\Isaac\Downloads\Monado-quest1-debug.apk)
Check the hash first (PowerShell): `(Get-FileHash C:\Users\Isaac\Downloads\Monado-quest1-debug.apk -Algorithm SHA256).Hash`
must be CF84339DB6F24A8E771A6B1102E543AF9D66B25452B5AED521DCC35426623B1D.
`adb push` the APK and live-install.sh (this folder) to /data/local/tmp (a device path), then
run live-install.sh as root. It prints every step, remounts / rw, copies, remounts ro, and
ends with the list of changes to bake into test 36. Nothing is written on the PC.
