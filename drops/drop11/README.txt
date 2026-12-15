drop11 = drop9 + the quest1 driver renders the frame rotated by 180 degrees (distortion u,v flipped, eyes' viewports swapped), because the swapchain's preTransform is ROTATE_180 and upstream only pre-rotates for 90/270. drop10's identity preTransform crashed and is withdrawn.
q1posed unchanged from drop9 (eccd33bb...). Same stable key: adb install -r works. Install the three files together. gzip'd; sha256 is of the uncompressed file.
Expected: the view upright, left eye's image in the left lens. If it is upright but left/right eyes are swapped or mirrored, tell me which.
