#!/bin/sh -e
: "${NDK:?set NDK to the Android NDK folder}"
cd "$(dirname "$0")"
CC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android29 -mcpu=cortex-a53 -O2 -Wall"
aarch64-linux-gnu-gcc -O2 -static -pthread -march=armv8-a+crc+crypto -s -o cpu/cpulab cpu/cpulab.c -lm     # glibc, linked statically
$CC -s -o gpu/gpulab gpu/gpulab.c -lEGL -lGLESv3 -lm
