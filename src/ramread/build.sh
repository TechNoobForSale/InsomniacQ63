#!/bin/sh -e
: "${NDK:?set NDK to the Android NDK folder}"
cd "$(dirname "$0")"
"$NDK"/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android29 -O2 -Wall -s -o ramread ramread.c
