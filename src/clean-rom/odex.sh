#!/bin/bash
: "${WORK:?set WORK to the working folder, see README}"
# odex.sh <runner> <isa> <filter> <dex path on phone> <out dir in chroot> [extra dex2oat args...]
run=$1; isa=$2; f=$3; dex=$4; out=$5; shift 5
n=$(basename $dex); n=${n%.*}
exec $run /apex/com.android.runtime/bin/dex2oat --avoid-storing-invocation --runtime-arg -Xms64m --runtime-arg -Xmx512m --class-loader-context='&' \
 --boot-image=/system/framework/boot.art --dex-file=$dex --dex-location=$dex --oat-file=$out/$n.odex --oat-location=$(dirname $dex)/oat/$isa/$n.odex \
 --android-root=/tmp/empty --instruction-set=$isa --instruction-set-variant=cortex-a53 --instruction-set-features=default \
 --no-generate-debug-info --abort-on-hard-verifier-error --force-determinism --no-inline-from=core-oj.jar --copy-dex-files=false \
 --compiler-filter=$f --compilation-reason=prebuilt -j1 "$@"
