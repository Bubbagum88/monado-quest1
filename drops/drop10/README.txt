drop10 = drop9 + swapchain preTransform IDENTITY on the Quest 1 (fixes the upside-down view: SurfaceFlinger already rotates 180).
q1posed unchanged from drop9 (eccd33bb...). Same stable key: adb install -r works. Install the three files together. gzip'd; sha256 is of the uncompressed file.
The log prints "Surface transform: current 0x.. supported 0x.. using preTransform 0x.." (0x1 = identity, 0x40 = rotate 180).
