# Monado on the Oculus Quest 1 (LineageOS)

This fork runs [Monado](https://monado.freedesktop.org/) as the OpenXR runtime on a
**Quest 1 running LineageOS 17.1** (Android 10, Adreno 540). Head and Touch controller
poses come from Meta's own tracking stack, which runs natively on Lineage; Monado
supplies the OpenXR API, the compositor and the lens distortion.

**Status (2026-12-15).** Works on a headset: Vulkan compositor at about 72 fps (with
slips, see below), head tracking, both controllers appear in the session, Betta Home runs
as an OpenXR client. **Not working or untested:** controller buttons (the right controller
is lost below Monado, under investigation), haptics with a held controller, aim/grip
offsets, the recenter and eye-height changes (drop13 on), frame stats files (drop15). Frame
pacing still misses a refresh in many seconds. Nothing here has been run on more than one
headset.

Controller input is traced in
[`src/xrt/drivers/quest1/daemon/CONTROLLER-INPUT.md`](src/xrt/drivers/quest1/daemon/CONTROLLER-INPUT.md):
`q1posed` now treats a controller as connected when its **radio** is up (a recent pose *or* a
recent input reading), not only when the optical LED fix holds, so buttons and analog no longer
depend on optical position. The libossdk controller ABI it reads is still inferred from
Quest1-SteamOS and not confirmed against our decompile; that doc has the one-shot read-only
`q1posed print` trace that pins the remaining cause.

## What was added to upstream Monado

| Piece | Where | What it does |
|---|---|---|
| Quest 1 driver | `src/xrt/drivers/quest1/` | Head device (`quest1_hmd.c`), two `oculus/touch_controller` devices (`quest1_controller.c`), Meta lens distortion, build flag `-Pquest1` (Gradle) / `XRT_BUILD_DRIVER_QUEST1`. |
| Pose daemon `q1posed` | `src/xrt/drivers/quest1/daemon/` | Root process that loads Meta's `libossdk` (head tracker, input hub, controllers, haptics) and publishes poses/buttons into a seqlock shared-memory file `/dev/q1track/poses`; haptics come back through `/dev/q1track/haptics`. |
| 180 degree flip | `quest1_hmd.c` | Lineage's panel needs `ORIENTATION_180`; Android's pre-rotate only covers 90/270, so the driver flips the distortion output and swaps the eye viewports (`QUEST1_FLIP_180`, default on). |
| No `VK_EXT_debug_utils` on Android | compositor | The Adreno driver rejects it at `vkCreateInstance`. |
| 3 swapchain images, 100% render scale | `comp_target_swapchain.c`, `comp_settings.c` | 2 images gave exactly 36 fps (every second vsync); 3 give about 71 fps. 140% scale saturated the GPU. |
| Display offset | `u_pacing_compositor_fake.c` | Present-to-display offset 18 ms (was 4 ms) so the head pose is predicted far enough ahead; property `debug.monado.display_offset_ms`, read at service start. |
| Eye height and recenter | `quest1_hmd.c` | libossdk has no floor, so poses are lifted 1.6 m (`debug.monado.eye_height_m`). Holding the **right Oculus button for 1 s** recenters heading and x/z. |
| Controller pose hold | `quest1_controller.c` | A pose lost for under 200 ms keeps the last pose, so a grabbed panel is not dropped on a fast swing. |
| Frame timing | compositor, pacers | Logcat lines `FPS:`, `APP frames`, `COMP:` once a second, also written to world-readable `/dev/q1track/frametimes` (3 text lines). |
| Compositor wake time | `u_pacing_compositor_fake.c` | The compositor starts 6 ms before the target vsync (was 3 ms); property `debug.monado.comp_time_ms`. |
| Playspace | `quest1_hmd.c`, `quest1_track_shm.h`, `comp_multi_compositor.c` | Meta's tracking gives no floor or boundary on Lineage, so the shell sets them through `/dev/q1track/playspace-cmd` (`floor Y`, `boundary X Z ...`). STAGE moves to that floor, the boundary stays put through recenters, `/dev/q1track/playspace` publishes the state, and `xrGetReferenceSpaceBoundsRect(STAGE)` returns a centred rectangle. Per boot only (no persisted tracking map yet). |
| Helpers | `lineage-tools/` | `ovrstub` (binder stand-ins for Meta's VrApi/vrpowermanager so `trackingservice` runs on Lineage), `vkprobe` (Vulkan check), install scripts, image files, handoff notes. |

## Build

Needs the Android SDK, NDK r28c, `glslang-tools`, `libeigen3-dev`, and a `local.properties`
with `sdk.dir` (never commit it).

```
ANDROID_HOME=/path/to/sdk ./gradlew -Pquest1 :src:xrt:targets:openxr_android:assembleOutOfProcessDebug
cd src/xrt/drivers/quest1/daemon && ANDROID_NDK=/path/to/ndk sh build.sh   # q1posed
```

Sign the APK with a stable key (a changing key makes `adb install -r` fail with
`UPDATE_INCOMPATIBLE`). **Never commit the keystore.**

## Install (prebuilt drops)

`drops/dropN/` holds gzipped `Monado.apk`, `libmonado-service.so`, `libopenxr.monado.so`
(and `q1posed` where it changed), `SHA256SUMS` (of the uncompressed files) and a README with
what changed. The APK and both libraries must come from the same drop. The loader needs
`/system/etc/openxr/1/active_runtime.json`, an entry in `public.libraries-monado.txt`, and the
client library named `libopenxr.monado.so`; `lineage-tools/image/` has examples. Everything
here is installed by the Lineage image/test thread; see `drops/drop*/README.txt`.

## Credits and licences

The Quest 1 driver (`src/xrt/drivers/quest1/`) and `q1posed` are ours (BSL-1.0, like Monado).

* **Monado**: Collabora and the Monado contributors (BSL-1.0, licences in `LICENSES/`). This fork
  follows upstream `5654211e`.
* **Khronos Group**: the OpenXR loader and `hello_xr` (Apache-2.0).
* **Quest1-SteamOS** by nicolas-riera (MIT): the pose shared-memory layout (`q1track_shm`), the
  `q1trackd`/`ovrstub` approach, the libossdk call sequence and controller button layout, and
  lens numbers. Read against their repository at `dda4302`.
* **openquest** (DIYTechnologist, ryanm101): facts only. No licence, no code copied.
* **Basalt** (BSD-3) and the Monado SLAM dataset paper (arXiv 2508.00088): the direction for
  tracking beyond Meta's stack (not used yet).
* **LineageOS** and the Essential `mata` maintainers for the base, and literallycat for the
  Monterey device tree (`Bubbagum88/lineage_device_oculus_monterey`).
* Betta Home (`Bubbagum88/betta-quest`) is the first OpenXR client.
* Meta's libraries are **not** included or redistributed; they come from the headset's own firmware.
