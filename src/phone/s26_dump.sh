#!/system/bin/sh
# Read-only hardware/firmware map for the "S26 Ultra" clone. No root needed.
# Skips IMEI, serials, MACs, SIM/network details and the apps you installed.
# Usage: sh /data/local/tmp/s26_dump.sh   ->  /data/local/tmp/s26_dump.txt
OUT=/data/local/tmp/s26_dump.txt
PRIV='serial|default\.im[0-9]|sys\.sn\]|icid|imei|meid|iccid|imsi|msisdn|macaddr|mac_addr|btmac|wifimac|bssid|ssid|hostname|\[gsm\.|\[net\.|\[dhcp|phone_?num|line1|chipid|chip_id|\.uid\]|cpuid'

sec() { echo; echo "===== $* ====="; }
show() { # print readable files as "path: content"
  for f in "$@"; do
    [ -e "$f" ] || continue
    v=$(cat "$f" 2>/dev/null) && echo "$f: $v" || echo "$f: (denied)"
  done
}

main() {
sec "PROPS (private ones removed)"
getprop | grep -viE "$PRIV"

sec "KERNEL"
uname -a
cat /proc/version
zcat /proc/config.gz 2>/dev/null | grep -E '^CONFIG_(LOCALVERSION|ARCH_|MACH_|MTK_PLATFORM|MODULE_SIG|MODVERSIONS|KPROBES|IKCONFIG|CPU_FREQ|GKI|CFI|LTO|SECURITY_SELINUX|OVERLAY)' || echo "config.gz not readable"

sec "SOC / CPU"
grep -vi '^serial' /proc/cpuinfo
show /sys/devices/soc0/machine /sys/devices/soc0/family /sys/devices/soc0/soc_id /sys/devices/soc0/revision
show /proc/device-tree/model /proc/device-tree/compatible | tr '\000' ' '; echo
for c in /sys/devices/system/cpu/cpu[0-9]*; do
  show $c/regs/identification/midr_el1 $c/cpu_capacity $c/online
done
for p in /sys/devices/system/cpu/cpufreq/policy*; do
  show $p/related_cpus $p/cpuinfo_min_freq $p/cpuinfo_max_freq $p/scaling_max_freq $p/scaling_available_frequencies $p/scaling_governor $p/scaling_driver
  show $p/stats/time_in_state
done

sec "GPU"
dumpsys SurfaceFlinger 2>/dev/null | grep -m3 -E 'GLES:|Vulkan'
for d in /sys/class/devfreq/*; do
  show $d/available_frequencies $d/max_freq $d/cur_freq $d/governor
done
show /proc/gpufreq/gpufreq_opp_dump /proc/gpufreqv2/gpu_working_opp_table

sec "RAM (is 16GB real?)"
grep -E 'MemTotal|SwapTotal|MemAvailable|CmaTotal' /proc/meminfo
cat /proc/swaps 2>/dev/null
echo "zone pages (independent check, normally 4kB each):"
grep -E 'Node|present|managed' /proc/zoneinfo 2>/dev/null
dumpsys meminfo 2>/dev/null | grep -E 'Total RAM|ZRAM'
show /sys/block/zram0/disksize
getconf PAGESIZE 2>/dev/null

sec "STORAGE (is 1TB real?)"
echo "size is in 512-byte sectors"
show /sys/block/mmcblk*/size /sys/block/sd[a-z]/size
show /sys/block/mmcblk0/device/name /sys/block/mmcblk0/device/type /sys/block/sda/device/vendor /sys/block/sda/device/model
cat /proc/partitions 2>/dev/null
df -k 2>/dev/null
ls -l /dev/block/by-name 2>&1 | head -120
ls /dev/block/platform 2>&1

sec "BATTERY"
dumpsys battery
dumpsys batterystats 2>/dev/null | grep -iE -m6 'capacity'
for b in /sys/class/power_supply/*; do
  show $b/type $b/charge_full_design $b/charge_full $b/charge_counter $b/technology
done

sec "DISPLAY"
wm size; wm density
dumpsys display 2>/dev/null | grep -m4 -E 'DisplayDeviceInfo|supportedModes'

sec "CAMERAS (real sensor sizes)"
dumpsys media.camera 2>/dev/null | grep -E -A1 'Number of camera|Camera HAL device|pixelArraySize|lens.facing|sensor.info.physicalSize' | head -80

sec "SENSORS / FEATURES"
dumpsys sensorservice 2>/dev/null | grep -E '^0x|^ *[0-9a-fx]+\)' | head -60
pm list features

sec "BOOT / MODDING"
show /vendor/build.prop /vendor/etc/fstab.*
ls -l /vendor/lib/modules /vendor_dlkm/lib/modules /vendor/firmware 2>/dev/null | head -250
ls -l /vendor/lib64/hw /vendor/lib/hw 2>/dev/null
id; getenforce
echo "oem_unlock setting: $(settings get global oem_unlock_allowed 2>/dev/null)"

sec "THERMAL"
dumpsys thermalservice 2>/dev/null | head -60
for t in /sys/class/thermal/thermal_zone*; do
  show $t/type $t/temp $t/trip_point_0_temp $t/trip_point_1_temp
done

sec "SYSTEM APPS (your own apps are not listed)"
pm list packages -s -f
echo "device admins:"; dumpsys device_policy 2>/dev/null | grep -E 'ComponentInfo|admin=' | head
echo "accessibility: $(settings get secure enabled_accessibility_services)"
sha256sum /system/lib64/libandroid_runtime.so /system/lib/libandroid_runtime.so /system/framework/framework.jar /system/framework/services.jar 2>/dev/null
}

main > "$OUT" 2>&1
echo "Done: $OUT ($(wc -l < "$OUT") lines)"
