#!/bin/sh
# Run as: sh build.sh. Static aarch64 build, no NDK: needs gcc-aarch64-linux-gnu. Output ./ovrstub
set -e
cd "$(dirname "$0")"
aarch64-linux-gnu-gcc -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -static -o ovrstub ovrstub.c
ls -la ovrstub
