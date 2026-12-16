drop17 = drop16 + playspace (floor height and boundary set by the shell). UNTESTED on a headset.
Needs the NEW q1posed (creates /dev/q1track/playspace-cmd and /dev/q1track/playspace, mode 0666).
Shell writes commands (STAGE coordinates) into /dev/q1track/playspace-cmd:
  floor Y | floor_reset | boundary X Z X Z ... | boundary_clear
Monado applies them within ~250 ms, empties the file, and publishes /dev/q1track/playspace:
  version 1 / floor_set / lift_m / bounds_m W D / boundary X Z ... (current STAGE)
xrGetReferenceSpaceBoundsRect(STAGE) returns the centred rectangle inside the boundary's bounding box.
Per boot only: Meta's tracking origin moves at every trackingservice start (no persisted map on Lineage).
Format: src/xrt/drivers/quest1/quest1_track_shm.h.
