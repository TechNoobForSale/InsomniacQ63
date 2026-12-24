#!/system/bin/sh
# Records what happens before the phone shuts itself down.
# Installed as /data/adb/service.d/s26_trap.sh, so Magisk starts it on every boot.
# It only reads logs and writes to /data/local/tmp/trap. It changes nothing else.
# Remove with: rm /data/adb/service.d/s26_trap.sh

DIR=/data/local/tmp/trap
mkdir -p "$DIR"
chmod 755 "$DIR"
STAMP=$(date +%m%d_%H%M%S)

# Keep only the 6 newest recordings
for p in boot log kmsg batt; do
  ls -t "$DIR" | grep "^${p}_[0-9_]*\.txt$" | tail -n +7 | while read -r f; do
    rm -f "$DIR/$f" "$DIR/$f".*
  done
done

# Why the previous session ended
{
  date
  for k in ro.boot.bootreason sys.boot.reason sys.boot.reason.last \
           persist.sys.boot.reason persist.sys.boot.reason.history; do
    echo "== $k"
    getprop "$k"
  done
  echo "== pstore"
  ls -l /sys/fs/pstore 2>&1
  for f in /sys/fs/pstore/console-ramoops* /proc/last_kmsg; do
    [ -r "$f" ] && { echo "== $f"; tail -c 300000 "$f"; }
  done
} > "$DIR/boot_$STAMP.txt" 2>&1

# System log, limited to about 80 MB
logcat -b all -v threadtime -f "$DIR/log_$STAMP.txt" -r 16384 -n 4 >/dev/null 2>&1 &

# Kernel log
dmesg -w > "$DIR/kmsg_$STAMP.txt" 2>&1 &

# Battery as the kernel sees it, every 3 seconds
(
  B=/sys/class/power_supply/battery
  while true; do
    echo "$(date +%T) cap=$(cat $B/capacity 2>/dev/null) uV=$(cat $B/voltage_now 2>/dev/null) uA=$(cat $B/current_now 2>/dev/null) temp=$(cat $B/temp 2>/dev/null) st=$(cat $B/status 2>/dev/null)"
    sleep 3
  done
) > "$DIR/batt_$STAMP.txt" 2>&1 &

# logcat creates its file readable by root only, so open it up for adb pull
sleep 5
chmod 644 "$DIR"/*
exit 0
