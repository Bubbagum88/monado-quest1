# Quest 1 controller input: diagnosis and one-shot trace

Status 2026-12-30. Head tracking works on a headset through `q1posed`; the
**controllers reach nothing below Monado** (buttons/analog never arrive, the
right controller is sometimes lost). This note explains the pipeline, the one
coupling bug fixed here, the parts of the libossdk ABI that are still inferred
(and so the likely remaining cause), and the single read-only trace that tells
us which it is. Nothing here was run on a headset by us.

## The pipeline

```
Meta trackingservice ──libossdk.oculus.so──▶ q1posed (root) ──seqlock shm──▶ quest1 driver ──OpenXR──▶ Betta Home / hello_xr
   (InputHub / Controllers / ControllerInput)   /dev/q1track/poses        (quest1_controller.c)
```

`q1posed` loads Meta's `libossdk.oculus.so` and calls:

| factory (version arg) | used for | vtable calls q1posed makes |
|---|---|---|
| `createHeadTracker(8)` | head pose | `vt[0]` getState, `vt[1]` getIpd — **confirmed working on a headset** |
| `createInputHub(1)` | device list | `vt[0]` changed(token), `vt[1]` enumerate (0xB8-byte entries: id +0, type +8, handedness +0x10) |
| `createControllers(6)` | controller pose | `vt[0]` getState(id, t) → `Optional<RigidBodyTrackingData>` |
| `createControllerInput(1)` | buttons/analog | `vt[1]` getButtons(id), `vt[0]` getProperties(id), `vt[2]` getTouchpad(id) |
| `createHaptics(1)` | rumble | `vt[0]` setSimpleHaptics(id, amp) |

Every offset and version number for the four controller factories comes from
Quest1-SteamOS's static analysis of build `49845030443200410`
(`controllers-from-steamos.md`), **not verified by us**. Only the head path is
confirmed. Our own decompile spec
(`quest1-DECOMP research/meta-os/specs/interfaces/tracking-shm-layouts.md`)
reads the controller pose record as **`RigidBodyTrackingData` v2, 0xa8 bytes**,
a *different version and size* from the head's v5 0xa0 — but `q1posed` reads the
controller pose with the **head's field offsets and a has_value byte at 0x98**.
That mismatch is the leading suspect for "no controller pose".

## Fix made here (headset-independent, safe)

`poll_controllers` used to set `connected` **only** from a recent valid optical
pose, and cleared all buttons/analog whenever the pose was missing. So:

* at boot, before the optical LED fix locks, buttons never appeared; and
* a fast swing that loses the LEDs dropped the buttons too.

A Touch controller streams buttons and IMU over its radio independently of the
optical LED fix (3DoF when the LEDs are hidden, 6DoF when seen). `connected` now
follows the **radio** — a recent pose **or** a recent readable input — and
buttons/analog clear only when the *input itself* goes stale. The pose stays
separately gated (`pose.valid`), so the driver still reports "not positionally
tracked" correctly.

This strictly helps and cannot regress the head-only case: if the button path
never returns data (offset wrong), `input_live` stays false and `connected`
falls back to the pose exactly as before; if the pose never returns, `connected`
stays false exactly as before. It only changes behaviour when one of the two
works and the other does not — which is the improvement, and is itself
diagnostic (the serve log prints `conn`, `pose` and `btn` per controller).

If the trace below shows buttons *do* come through libossdk but the pose does
not, this fix alone makes A/B/X/Y/trigger/grip/stick usable in Betta Home with
3DoF-only aiming, which is enough to drive the menu.

## What the trace must decide

The symptom has several possible causes, each with a different fix. One
`q1posed print` run distinguishes them, because it now dumps (on the first tick)
the raw libossdk return buffers:

1. **Factories returned NULL** (wrong version arg / missing symbol). → startup
   line `hub .. controllers .. input .. haptics ..` shows a null pointer, and
   `poll_controllers` never runs. Fix: find the right version numbers.
2. **InputHub enumerate layout wrong** (stride ≠ 0xB8, or handedness ≠ +0x10).
   → `InputHub enumerate count=N` with N plausible but the per-device
   `handedness` not 1/2, or the raw entry bytes don't match
   `trackinginterface_cli ls`. Fix: correct the stride/offsets.
3. **Controller pose record offsets wrong** (v2 0xa8 vs head v5 0xa0; has_value
   not at 0x98). → `ctrl getState raw` differs in shape from `head getState raw`;
   `has_value@0x98` is 00 while a pose clearly exists. Fix: re-read the offsets
   from the dump against the known-good head dump.
4. **Button state offsets wrong** (`getButtons` has_value not at 0x98, slot
   stride ≠ 8, analog not at +0x90/+0x94). → `ctrl getButtons raw` has bits that
   move when you press, but not where the code reads them.
5. **trackingservice only hands controllers to its first client / uinput owner.**
   → everything above looks empty in `q1posed` even though
   `trackinginterface_cli getcontrollertrackingdata json` returns valid at the
   same moment. Fix belongs in start order / `ovrstub` ownership, not here.
   (Quest1-SteamOS note: `/dev/uinput` must be openable by the libossdk client or
   it aborts "Error while initializing input device: -1".)

## The one-shot trace (read-only; run on the headset)

Run with **both controllers awake, held in front of the headset, and a finger on
the triggers/A/B during the run**. `print` mode only *reads* tracking — it writes
no device state and does not touch the serving daemon's shared memory. One run
captures everything (offsets from tick 0, then a live button stream).

From the folder that holds `adb` (over wireless adb to the headset), as root.
`q1posed print SECONDS HZ` only *reads* tracking: it writes no device state and
does not touch the serving daemon's shared memory.

```sh
adb shell su -c '/system/bin/q1posed print 8 5' > q1posed-ctrl-trace.txt 2>&1
```

If `q1posed` can't find `libossdk.oculus.so` (first line is a `dlopen` error),
run it with the library path the init service uses:

```sh
adb shell su -c 'LD_LIBRARY_PATH=/system/lib64 /system/bin/q1posed print 8 5' > q1posed-ctrl-trace.txt 2>&1
```

For cross-check at the same moment (Meta's own tool, which is known to work),
capture its view of the controllers too. `su -c 'a; b'` runs only the **first**
command as root on this device, so each is its own `su -c`:

```sh
adb shell su -c 'trackinginterface_cli ls' > trackinginterface-ctrl.txt 2>&1
adb shell su -c 'trackinginterface_cli getcontrollertrackingdata json' >> trackinginterface-ctrl.txt 2>&1
adb shell su -c 'trackinginterface_cli getcontrollerbuttondata json' >> trackinginterface-ctrl.txt 2>&1
```

(Use your usual `adb connect <headset>` / `-s <serial>` for the wireless device;
the exact address is kept out of this public repo.)

Paste both files back (they contain no personal data: pose numbers, device ids
and hex buffers only). The `device … handedness`, `enumerate entry raw`,
`head getState raw` vs `ctrl getState raw`, `ctrl getButtons raw` and the
per-tick `buttons=0x…` lines together pin which of causes 1–5 it is, and the
correct offsets fall straight out of comparing the controller dump with the
head dump and with `trackinginterface_cli`.

## If libossdk's controller path is a dead end

Building our own controller 6DoF tracker from the headset cameras is reversed in
`quest1-DECOMP research/tracking/constellation-controller-tracking.md`
(PR #133) — LED-blob constellation + P3P/RANSAC + per-controller IMU fusion,
seeded by the head tracker. That is the long road (route 3) and is independent
of this libossdk wiring; this note is about getting Meta's existing controller
data through, which is the near-term blocker for Betta Home on Lineage.
