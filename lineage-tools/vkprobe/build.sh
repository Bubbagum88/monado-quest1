#!/bin/sh
# Build vkprobe as an arm64 bionic executable without the NDK (clang + lld).
# stubs/ only give the linker the symbol names; on the headset /system/bin/linker64 binds them to
# the real bionic libc.so and libdl.so.
set -e
cd "$(dirname "$0")"
T=--target=aarch64-linux-android29
mkdir -p out
for l in c dl; do
	clang $T -fPIC -shared -nostdlib -fno-builtin -w -fuse-ld=lld -Wl,-soname,lib$l.so -o out/lib$l.so stubs/lib$l.c
done
clang $T -std=gnu11 -O2 -Wall -Wextra -ffreestanding -fPIE -pie -nostdlib -nostartfiles \
	-fno-stack-protector -I hdr/vh/include -fuse-ld=lld \
	-Wl,--dynamic-linker=/system/bin/linker64 -Wl,-z,now -Wl,--no-undefined -Wl,--hash-style=both \
	-o out/vkprobe vkprobe.c out/libc.so out/libdl.so
ls -la out/vkprobe
