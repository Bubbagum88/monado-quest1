#!/bin/sh
# PC test of the Quest 1 boundary engine (no Monado build needed).
set -e
cd "$(dirname "$0")/../.."
out=${TMPDIR:-/tmp}/q1g_test
cc -std=c11 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -o "$out" tests/quest1/test_guardian.c src/xrt/drivers/quest1/quest1_guardian.c -lm
"$out"
