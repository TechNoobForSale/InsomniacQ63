#!/bin/sh -e
# builds the added code: needs clang, lld and llvm-objcopy/llvm-nm
cd "$(dirname "$0")"
clang --target=armv7a-none-eabi -mcpu=cortex-a53 -mthumb -mno-unaligned-access -mfloat-abi=soft -Os -ffreestanding -fno-builtin -fno-pic -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-jump-tables -Wall -Wextra -Wno-int-to-pointer-cast -c -o q63ram.o q63ram.c
ld.lld -T link.ld -e q63_first -o q63ram.elf q63ram.o
llvm-objcopy -O binary q63ram.elf q63ram.bin
llvm-nm q63ram.elf | grep -i " [td] " > q63ram.sym
ls -l q63ram.bin
