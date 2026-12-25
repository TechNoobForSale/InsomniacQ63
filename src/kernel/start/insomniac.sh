#!/system/bin/sh
# InsomniacQ63 start script. init runs it from the boot image:
#   early   before the system services start: loads insomniac.ko and puts the 100 C throttling profiles in place
#   late    when the boot has finished: lets apps read the temperatures, writes a report, clears the crash counter
# Safe mode: after two starts in a row that crashed before the phone had run for three minutes, or while the file
# /data/adb/insomniac/disable exists, nothing of this is loaded. The phone then has stock voltages and throttling.
HERE=${0%/*}
D=/data/adb/insomniac
LOG=$D/boot.log
REPORT=/data/local/tmp/insomniac_boot.txt
TP=/vendor/etc/.tp
# the phone's own throttling profiles by checksum, any other version is left alone
PROFILES="thermal.conf:9f4b511c3af036a980f75400d528580d6a6db8ec
.thermal_policy_00:1e5debb22206540a6c0611e11214019b8ffc49e8
.thermal_policy_01:f10d5a3950e0e22c015ea7066d64cb89d34c68bc
.thermal_policy_05:23ef09859272c1a694df07ce3ad5fddca0634667
.thermal_meta.conf:b4e79edb34fa7d3ed427238172d9a8273d1aa8a4"

say() { read up rest < /proc/uptime; echo "$up $*" >> $LOG; }
sum() { set -- $(sha1sum < "$1"); echo "$1"; }

throttling() {
	for p in $PROFILES; do
		f=${p%%:*}
		if [ "$(sum $TP/$f)" != "${p#*:}" ]; then
			say "throttling: $TP/$f is not the stock file, nothing changed"
			return
		fi
	done
	mkdir -p $D/tp
	for p in $PROFILES; do
		f=${p%%:*}
		cp "$HERE/q63$f" "$D/tp/$f" && chown 0:0 "$D/tp/$f" && chmod 644 "$D/tp/$f" &&
			chcon u:object_r:vendor_configs_file:s0 "$D/tp/$f" && mount -o bind "$D/tp/$f" "$TP/$f"
		if [ "$(sum $TP/$f)" != "$(sum "$HERE/q63$f")" ]; then
			say "throttling: could not replace $f"
			return
		fi
	done
	say "throttling: limit 100 C"
}

early() {
	mkdir -p $D
	chmod 700 $D
	[ -f $LOG ] && mv $LOG $LOG.old
	say "start, kernel $(uname -r)"
	say "charging screen when off: $($HERE/q63env /dev/block/by-name/para 2>&1)"
	tries=0
	[ -f $D/tries ] && read tries < $D/tries
	case $tries in ''|*[!0-9]*) tries=0 ;; esac
	if [ -f $D/disable ]; then
		say "SAFE MODE, $D/disable exists"
		return
	fi
	if [ $tries -ge 2 ]; then
		say "SAFE MODE, the last $tries starts crashed"
		return
	fi
	echo $((tries + 1)) > $D/tries
	sync
	if insmod $HERE/insomniac.ko 2>> $LOG; then
		say "module: loaded"
	else
		say "module: NOT loaded"
	fi
	throttling
}

temperatures() {
	P=$HERE/magiskpolicy
	[ -x $P ] || P=/data/adb/magisk/magiskpolicy
	set --
	for t in untrusted_app untrusted_app_27 untrusted_app_25 priv_app platform_app system_app; do
		set -- "$@" "allow $t sysfs_therm dir { getattr open read search }" \
			"allow $t sysfs_therm file { getattr open read }" "allow $t sysfs_therm lnk_file { getattr read }"
	done
	if $P --live "$@" >> $LOG 2>&1; then
		say "temperatures: open to apps"
	else
		say "temperatures: could not open them to apps"
	fi
}

report() {
	C=/sys/devices/system/cpu/cpufreq
	cat /proc/version
	echo "module version: $(cat /sys/kernel/insomniac/version 2>&1)"
	echo "heat guard:"
	cat /sys/kernel/insomniac/heat 2>&1
	G=/sys/kernel/tegra_gpu
	echo "gpu: now $(cat $G/gpu_rate 2>&1), min $(cat $G/gpu_floor_rate 2>&1), max $(cat $G/gpu_cap_rate 2>&1)"
	echo "  steps: $(cat $G/gpu_available_rates 2>&1)"
	for v in /sys/kernel/insomniac/gpu_*_mv; do echo "  ${v##*/} $(cat $v 2>&1)"; done
	[ -f /sys/kernel/insomniac/ram_hold ] && echo "ram: overclocked, kept at its top speed: $(cat /sys/kernel/insomniac/ram_hold)"
	for p in 0 4; do
		echo "cpu$p: min $(cat $C/policy$p/scaling_min_freq), max $(cat $C/policy$p/scaling_max_freq), top step $(cat $C/policy$p/cpuinfo_max_freq)"
		echo "  steps: $(cat $C/policy$p/scaling_available_frequencies)"
	done
	echo "voltage lines: $(grep -c : $C/vdd_table/vdd_levels 2>&1)"
	echo "throttling profile: $(sum $TP/thermal.conf)"
	for z in /sys/class/thermal/thermal_zone*; do
		read t < $z/type && read v < $z/temp && echo "  $t $v"
	done 2> /dev/null
	echo "--- log"
	cat $LOG
	echo "--- kernel messages"
	dmesg | grep insomniac
}

late() {
	temperatures
	report > $REPORT 2>&1
	chmod 644 $REPORT
	sleep 180
	rm -f $D/tries
	say "stable for three minutes"
}

case $1 in
	early|late) $1 ;;
	*) echo "usage: insomniac.sh early|late" ;;
esac
