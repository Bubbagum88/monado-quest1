#!/system/bin/sh
# Run as root on the headset (Lineage), after the APK was pushed to /data/local/tmp.
# Not yet run anywhere. Everything it changes is listed at the end so it lands in the image.
set -x
APK=/data/local/tmp/Monado-quest1-debug.apk
PKG=org.freedesktop.monado.openxr_runtime.out_of_process
[ -f $APK ] || { echo "no $APK"; exit 1; }
sha256sum $APK            # expect cf84339db6f24a8e771a6b1102e543af9d66b25452b5aed521dcc35426623b1d
pm install -r $APK || exit 2
appops set $PKG SYSTEM_ALERT_WINDOW allow
cd /data/local/tmp && unzip -o $APK lib/arm64-v8a/libopenxr_monado.so || exit 3
mount -o remount,rw / || { echo "remount rw failed, read dmesg"; dmesg | tail -20; exit 4; }
cp /data/local/tmp/lib/arm64-v8a/libopenxr_monado.so /system/lib64/libopenxr_monado.so
chmod 644 /system/lib64/libopenxr_monado.so
mkdir -p /system/etc/openxr/1
cat > /system/etc/openxr/1/active_runtime.json <<'J'
{
  "file_format_version": "1.0.0",
  "runtime": {
    "name": "Monado (Quest 1)",
    "library_path": "libopenxr_monado.so"
  }
}
J
chmod 644 /system/etc/openxr/1/active_runtime.json
ls -l /system/lib64/libopenxr_monado.so /system/etc/openxr/1/active_runtime.json /dev/q1track/
mount -o remount,ro /
echo "CHANGED: pm install $PKG; appops SYSTEM_ALERT_WINDOW allow; /system/lib64/libopenxr_monado.so; /system/etc/openxr/1/active_runtime.json"
