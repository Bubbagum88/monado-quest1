# Controller setup in Quest1-SteamOS (dda4302), for the Controllers thread

Read from their source (Linux stack, MIT). Nothing here is verified on Lineage.

## Root cause candidate for "None connected"
trackingservice only learns controllers from OVRRemoteService, a system_server binder
service. Without it libossdk says "None connected" even though the sensors HAL sees the
controllers (their docs/tracking-6dof.md, 11-09 and 11-11).

Their ovrstub stands in for OVRRemoteService and announces each controller through the
status callback: onStatus(handedness int: 0 right, 1 left, 2 unknown).
- It announces only after the sensors HAL reports the controller connected.
- Only the first announce counts. If it fails ("ControllerTrackingGlue: Failed to get
  PairedControllerInfo") later ones are ignored.
- A null status aborts trackingservice ("Received nullptr status (unpaired controller)
  but RemoteTrackedDevice is valid").
- trackingservice then asks for the controller's event fd (getDeviceEventFd).
- The ids come from a file, theirs /run/q1track/controllers, ours (adapted ovrstub)
  /dev/q1track/controllers. One line per controller:
  `<16 hex id> <1 left | 2 right> <1 connected | 0 not yet>`
- Their device/fakelogd.py writes that file by parsing the sensors HAL log with
  `Syncboss input ([0-9a-f]{16}) hardware type \d+, subtype ([12]), revision ?(\S*)`
  (empty revision = not connected yet). It also prints stateChangeNotifierFunc ...
  paired=2 connected=2 lines.
- On Lineage nothing writes that file yet: a logcat watcher is needed. Run ovrstub with
  --log to see "OVRRemoteService: controller ..." lines.

## (1) Start order (device/holo-android-tracking.sh)
setup (dirs, props) -> hwservicemanager -> ovrstub (optionally real runtimeipcbroker)
-> settingsserver (uid 1000), vrfocusserver, ashmemd (uid 9999), adsprpcd, telemetry HAL,
power HAL, iad HAL -> sensors HAL (root, owns SyncBoss) -> cameramuxmodeservice and
calibrationserver (bound to the HAL) -> trackingservice (uid 1000) -> q1trackd (root).
No sensorproxy or mrsystemservice.

## (2) Props, files, devices
- persist.ovr.skipctrlfwupdate=1 (they also hide lcon_archive.bin, lcon-downgrade.bin)
- vendor.syncbosshal.fw_update_complete=true
- persist.oculus.nrcversion=INPUT only for their v72 hand engine
- dirs, uid 1000: /data/misc/tracking (0777), /data/oculus/{settings,preferences},
  /data/vendor/misc/sensors/controllercal, /vision/tempMaps
- /persist/calibration copied to tmpfs (calibrationserver writes online/)
- /dev/uinput openable by uid 1000 (chown 1000, 0600) or libossdk aborts
  "Error while initializing input device: -1"
- /dev/adsprpc-smd and -secure: uid 1000
- knobs they mention but do not set: persist.ovr.ignorectrlcalfail,
  vendor.syncbosshal.pulsar_blocklist, pulsar_afh

## (3) How q1trackd gets controller poses
libossdk factories: createInputHub v1 (vtable[0] changed(token), [1] enumerate with
0xB8-byte entries: id +0, type +8, handedness +0x10; [5] battery), createControllers(6)
for poses, createControllerInput(1) for buttons, createHaptics(1). No attach step in
q1trackd: devices show up once trackingservice has taken them.

## (4) Pairing
They never pair. Radio is beacon mode; paired controllers (MCU whitelist, max 6) connect
when a button wakes them. syncboss_input_pair is refused while input runs. Meta route:
OVRRemoteService scanAndPair*, `pairing_ctl start [-l id] [-r id] [-t s] [-a]`, HAL
IControllerManagementClient pairController. Combo: right Oculus+B, left Menu+Y until the
LED blinks. Their trackingservice only took a controller that woke before or at stack
start, so wake controllers after trackingservice is up and the file says connected=1.
