#!/system/bin/sh
# Read-only malware check for the "S26 Ultra" clone. No root needed, changes nothing.
# Usage: sh /data/local/tmp/s26_check.sh   ->  /data/local/tmp/s26_check.txt
OUT=/data/local/tmp/s26_check.txt
MARK='load_jm_model|DEXNewClassLoaderExt|___andver_log_println|jm_model_config|com@system@framework@media|/ext_oat|wo87sf|lzgefon|he2o9t|0gubvi|s6jvxl'
main() {
for p in com.android.sys.prot com.otauc.aiot.tbx.fota com.yun.wth.er com.zotoo.cockwiget com.android.ext.instruction com.lmkj.looptest; do
  echo "===== $p"
  pm path $p | sed 's/^package://' | while read -r f; do
    ls -l "$f"; md5sum "$f"; sha256sum "$f"
  done
  dumpsys package $p | grep -E 'userId=|sharedUser=|versionName=|versionCode=|firstInstallTime=|lastUpdateTime=|signatures=|enabled=|granted=true' | sort -u | head -60
  echo "running: $(ps -A -o NAME | grep -c "^$p")"
done
echo "===== known bad packages from the same family"
pm list packages | grep -E 'com\.android\.(system\.lite|sys\.|non\.szcz)|com\.mobile\.applock|com\.dmstudio\.weather|com\.dl\.guard\.lock|appicon\.diy|picturetranslate' || echo none
echo "===== Triada markers (0 = not found)"
for f in /system/lib64/libandroid_runtime.so /system/lib/libandroid_runtime.so; do
  ls -l $f; echo "$f lines with markers: $(grep -acE "$MARK" $f)"
  grep -aoE "$MARK" $f | sort | uniq -c
done
echo "===== accessibility"
settings get secure enabled_accessibility_services
}
main > "$OUT" 2>&1
echo "Done: $OUT ($(wc -l < "$OUT") lines)"
