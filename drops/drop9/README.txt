drop9 = drop8 + haptics + Touch bindings cross-checked with Quest1-SteamOS. gzip'd; sha256 of the uncompressed file.
Signed with monado-stable (cert sha256 502f410b...): `adb install -r` of Monado.apk works over drop8.
Install Monado.apk, libmonado-service.so, libopenxr.monado.so together. q1posed: stop service, replace /system/bin/q1posed, start it.
q1posed now creates /dev/q1track/haptics (mode 0666) which the Monado driver writes; vibration through hello_xr/Betta needs both new.
