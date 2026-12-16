# Monado on Lineage (Quest 1): handoff, 2026-12-15 ~14:25 UTC

Goal: run Monado (OpenXR) on LineageOS 17.1 on isaac's Quest 1, hello_xr first, then Betta Home.
Plan: artifact https://claude.ai/artifact/QkK56QEcvzKGysgEM16UGm. Memory: /channel_private/monado-lineage.md.
isaac's rules: read the logs first; no reboots/flashes unless he says; show diffs before pushing (he
said "push all threads" 14:07 = OK for ready work); never choose paths on his PC; be blunt, say what
was tested vs guessed. The Lineage thread (cmsg_01XcduLKJKY88hw7MPgfPEYCPpq5E9rjy9jf3QF16VhGXN) owns
the headset; I never touch it. Controllers thread: cmsg_...73CKHLUyK9VBHshzzhrhzP. Betta Lineage thread:
cmsg_...6YvP65aYr7ntf9ZGMzQJTy (Betta Home needs GLES, projection+quad layers, STAGE/LOCAL).

## Gates
- Step 0 Vulkan on Lineage: PASSED (vkprobe, Adreno 540, API 1.1.128).
- Step 1 trackingservice head pose: PASSED. Step 2 q1posed (pose daemon -> /dev/q1track/poses):
  PASSED, runs at boot (test 34+). Controller poses+buttons also come out of trackingservice
  (needs calibrationserver before trackingservice); NOT yet in q1posed/Monado.
- Step 3 hello_xr (GLES, loader 1.1.65) on Monado: IN PROGRESS, see below. Nothing drawn yet.

## Repos
- Bubbagum88/monado-quest1 (private fork of Monado main 5654211e). PR1 driver (merged), PR2 q1posed
  (merged), PR3 -Pquest1 gradle flag (merged), PR4 "Quest 1: fixes from the first hello_xr runs"
  (open, assigned to isaac, branch claude/project-thread-qt2wbo; includes drop6 source).
- Local clone /home/user/monado-quest1 (container only; may be gone). local.properties (sdk.dir) is
  uncommitted and must never be committed.

## Where things are (/mnt/project-files/monado-lineage/)
- LIVE-TEST.md, live-install.sh (drop1 procedure), controllers-from-steamos.md
- apk/ Monado-quest1-debug*.apk (old), hello_xr-OpenGLES-debug.apk (sha 016b3b17...)
- drop3..drop6/: each = Monado.apk + libmonado-service.so + libopenxr.monado.so (+q1posed in drop3).
  drop6 (latest, in test now): Monado.apk 96643f35, service lib 8cb40487, client lib 6b5aa164.
  Install all three together (client/service git tags must match). Layout on the headset:
  /system/priv-app/Monado/Monado.apk (+ lib/arm64/libmonado-service.so), /system/lib64/libopenxr.monado.so,
  /system/etc/public.libraries-monado.txt (lists libopenxr.monado.so; name must be libopenxr.<company>.so),
  /system/etc/openxr/1/active_runtime.json (library_path libopenxr.monado.so), appops SYSTEM_ALERT_WINDOW allow.
- review/0001..0007 patches, vkprobe/ (vkprobe, vkprobe2 with Monado-list test, source), ovrstub/, logs/.
- image/ (older staging for the first image attempt).

## What the live runs showed (fixes already in PR 4 / drops)
1. Loader: only /system/etc/openxr/1/active_runtime.json works (no broker app, no env var). App linker
   namespace needs the public.libraries-<name>.txt trick and a lib named libX.<name>.so. DONE.
2. Client derived the APK path from the lib path -> now uses PackageManager (android_load_class.cpp). DONE.
3. quest1 builder not selected: /dev/q1track was 0700 (init umask); q1posed now chmods 0755. DONE, builder now selects.
4. VK_EXT_debug_report required -> optional (not created anywhere). DONE.
5. vk_deinit_mutex asserted when Vulkan init failed early; now skips uninitialised mutexes. DONE.
6. MonadoService.onCreate startService threw when app idle -> startForegroundService try/catch. DONE (drop5 ran OK; headset must be awake: keyevent 224 + dismiss keyguard).
7. vkCreateInstance VK_ERROR_EXTENSION_NOT_PRESENT: vkprobe2 proved VK_EXT_debug_utils is listed but rejected by the Adreno driver; dropped on Android in comp_compositor.c. drop6 = this fix, UNTESTED.

## Next steps
1. Read the drop6 logcat (Lineage thread copies to logs/). Expect next failures at: device creation, comp_window_android / the overlay surface (SYSTEM_ALERT_WINDOW, MonadoView), swapchain/AHB import, ipc client "Service not registered" follow-ons.
2. First frame: hello_xr cube in the lenses via upstream Vulkan compositor (GLES clients are supported by upstream through AHB import, so a new GLES compositor is NOT needed). Panel is 2880x1600@72, needs ORIENTATION_180 handled by SurfaceFlinger (driver adds no rotation); Meta lens distortion is in the quest1 driver.
3. Betta xr-probe (log tag BettaXrProbe) and Home next; send logs to the Betta Lineage thread.
4. Controllers: extend q1posed shm (q1track_shm.h v1 already has controller slots; port the createControllers/createControllerInput calls from Quest1-SteamOS q1trackd.c) and write a Monado controller driver (touch profile). Ids: right 5bfec3b06fd80aab, left 7e1d3a5234617868. getcontrollerbuttondata keys: b0,b1,grip,tr,ts,ts_x,ts_y,back,home etc.
5. Robustness: client/service git-tag check (IPC_IGNORE_VERSION=1 bypass), foreground-service notification, per-unit display decenter from /persist, multi-client z-order for Home hand-off.
6. Bake all hand changes into the image (Lineage thread, test 36+). Keep PR 4 updated; push to claude/project-thread-qt2wbo only.

## Build setup (container; redo if lost)
- Network: allowlist has gitlab.freedesktop.org, dl.google.com, jitpack.io (added via update_environment). github.com ok.
- Android SDK in /tmp/sdk (platforms 34/35, build-tools 34.0.0, cmake 3.22.1, NDK 26.3.11579264 and 23.2 auto-installed by gradle); NDK r28c at /tmp/ndk/android-ndk-r28c for q1posed (src/xrt/drivers/quest1/daemon/build.sh with ANDROID_NDK set).
- apt: glslang-tools libeigen3-dev (Eigen3_DIR=/usr/share/eigen3/cmake) for native CMake builds.
- Monado APK: cd monado-quest1; ANDROID_HOME=/tmp/sdk ./gradlew --no-daemon -q -Pquest1 :src:xrt:targets:openxr_android:assembleOutOfProcessDebug (~4 min; arm64 only + Quest1 driver). Output src/xrt/targets/openxr_android/build/outputs/apk/outOfProcess/debug/.
- hello_xr: OpenXR-SDK-Source/src/tests/hello_xr, gradlew assembleOpenGLESDebug with sdk.dir in local.properties.
- vkprobe: needs Vulkan-Headers v1.1.128 in hdr/vh, build.sh (clang 18 + lld, no NDK). /mnt/project-files is noexec: build in /tmp.
- Quest1-SteamOS (nicolas-riera, MIT, dda4302) was the prior art: ovrstub, q1trackd, lens numbers.
