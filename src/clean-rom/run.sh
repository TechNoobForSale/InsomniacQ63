#!/bin/bash
: "${WORK:?set WORK to the working folder, see README}"
# usage: run.sh <prog> args...   runs a phone binary in the chroot
p=$1; shift
Q=$WORK/qemu-aarch64-static; [ "$(od -An -tx1 -j4 -N1 $WORK/r/root$p | tr -d ' ')" = 01 ] && Q=$WORK/qemu-arm-static
exec env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin ANDROID_ROOT=/system ANDROID_DATA=/data ANDROID_RUNTIME_ROOT=/apex/com.android.runtime ANDROID_TZDATA_ROOT=/apex/com.android.tzdata LD_LIBRARY_PATH=$LDP chroot $WORK/r/root $Q $p "$@"
