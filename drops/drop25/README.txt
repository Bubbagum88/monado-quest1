drop25 = drop24 + scanout timewarp. UNTESTED on a headset. q1posed = drop24's (decenter), libopenxr.monado.so = rebuilt.
From Quest1-SteamOS docs/direct-scanout.md (MIT, with permission; nicolas-riera, sheazywi): the panel scans buffer row 0
first, 1600 rows in 13.75 ms, and Meta's timewarp uses each row's own lighting time. Monado already can: it asks for the
head pose at the first row's time and the last row's and blends the rotation down the picture (mesh.vert). The quest1
driver never said the panel is a rolling one, so it used one pose for the whole frame (top and bottom 1.4 deg apart in a
100 deg/s turn = sheared image while turning). Now get_compositor_info reports ROLLING, TOP_TO_BOTTOM, 13.75 ms, and the
pacer's display offset moves to row 0's lighting time (scanout start + 0.1 ms instead of + 4 ms), so the middle row stays
about where it was (+6.9 ms) and the 4 ms guess is replaced by the measured numbers.
Off: setprop debug.monado.scanout_warp 0, force-stop the Monado package (both changes follow it).
Look for: head turns without the picture bending/shearing at the edges; compare with drop24.
