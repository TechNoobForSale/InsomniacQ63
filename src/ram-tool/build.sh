#!/bin/sh -e
# builds the phone side for Android 10, 64 bit. NDK = path of an Android NDK (made with r27c)
: "${NDK:?set NDK to the Android NDK folder}"
cd "$(dirname "$0")"
"$NDK"/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android29 -mcpu=cortex-a53 -O2 -Wall -Wextra -s -o q63ram q63ram.c -lEGL -lGLESv3 -lm
# the speed change and sleep test, glibc linked statically
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -mcpu=cortex-a53 -s -pthread -o q63hop q63hop.c
