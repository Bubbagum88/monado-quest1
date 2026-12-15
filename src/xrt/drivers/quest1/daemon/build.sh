#!/bin/sh
# Build q1posed for Android arm64 with the NDK. Usage: ANDROID_NDK=/path/to/ndk sh build.sh
set -e
cd "$(dirname "$0")"
: "${ANDROID_NDK:?set ANDROID_NDK}"
CC="$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang"
"$CC" -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -o q1posed q1posed.c -ldl
ls -la q1posed
