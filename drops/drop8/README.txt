drop8 = drop7 + Touch controllers + 3-image swapchain on Android. gzip'd; sha256 is of the uncompressed file.
Install Monado.apk, libmonado-service.so and libopenxr.monado.so together, as before (client/service must match).
q1posed (new, arm64 bionic): replace /system/bin/q1posed (chmod 755, root) and restart it (stop/start the init service).
`q1posed print 10 10` prints head and controllers with the raw button slots; button layout is a first guess from Quest1-SteamOS, unverified.
Monado.apk is signed with the stable key monado-stable.keystore (cert SHA-256 502f410b...). Earlier drops (6,7) used a lost debug key, so drop8 needs a one-time uninstall/replace; later drops sign with the same key and install -r works.
