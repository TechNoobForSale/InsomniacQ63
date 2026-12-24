#!/system/bin/sh
# Hides the two malware apps with a Magisk module, then restarts the phone.
# The real system partition is not modified.
# Undo with: rm -rf /data/adb/modules/s26_clean   (then reboot)

[ "$(id -u)" = 0 ] || { echo "ERROR: run this as root"; exit 1; }
[ -d /data/adb/modules ] || { echo "ERROR: Magisk modules folder not found"; exit 1; }

for a in Rxd_AD AiotFota; do
  [ -d "/system/app/$a" ] || { echo "ERROR: /system/app/$a not found, nothing changed"; exit 1; }
done

M=/data/adb/modules/s26_clean
rm -rf "$M"
mkdir -p "$M/system/app" || exit 1

cat > "$M/module.prop" <<EOF
id=s26_clean
name=S26 malware removal
version=1
versionCode=1
author=local
description=Hides com.android.sys.prot and com.otauc.aiot.tbx.fota
EOF

# An empty folder marked .replace takes the place of the real one
for a in Rxd_AD AiotFota; do
  mkdir "$M/system/app/$a"
  touch "$M/system/app/$a/.replace"
done

find "$M" -type d -exec chmod 755 {} \;
find "$M" -type f -exec chmod 644 {} \;
chcon -R u:object_r:system_file:s0 "$M/system"

if [ -f "$M/system/app/Rxd_AD/.replace" ] && [ -f "$M/system/app/AiotFota/.replace" ]; then
  sync
  echo "MODULE INSTALLED, restarting"
  sleep 1
  /system/bin/reboot
else
  echo "ERROR: module files are missing"
  exit 1
fi
