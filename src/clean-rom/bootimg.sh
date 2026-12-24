#!/bin/bash
: "${WORK:?set WORK to the working folder, see README}"
# bootimg.sh <isa> <outdir-in-chroot> <jar override dir or ''> <profile>
isa=$1; out=$2; ov=$3; prof=${4:-/system/etc/boot-image.prof}
J=$(grep -h DEX2OATBOOTCLASSPATH $WORK/sup/m/system/init.environ.rc | awk '{print $3}' | tr ':' ' ')
A=(); for j in $J; do f=$j; [ -n "$ov" ] && [ -f "$WORK/r/root$ov/$(basename $j)" ] && f=$ov/$(basename $j); A+=(--dex-file=$f --dex-location=$j); done
mkdir -p $WORK/r/root$out/$isa
exec $WORK/r/run.sh /apex/com.android.runtime/bin/dex2oat --runtime-arg -Xms64m --runtime-arg -Xmx512m "${A[@]}" --compiler-filter=speed-profile --profile-file=$prof --dirty-image-objects=/system/etc/dirty-image-objects \
 --oat-file=$out/$isa/boot.oat --oat-location=/system/framework/$isa/boot.oat --image=$out/$isa/boot.art --base=0x70000000 --instruction-set=$isa --instruction-set-variant=cortex-a53 --instruction-set-features=default \
 --android-root=/tmp/empty --no-inline-from=core-oj.jar --abort-on-hard-verifier-error --generate-mini-debug-info -j2
