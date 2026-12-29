#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
staged=${1:?Pass the absolute path to the isolated staged driver tree}
power="$staged/drivers/soc/power/Sm8750Power"
flags=(-arch arm64 -mmacosx-version-min=14.4 -Os -Wall -Wextra -Werror)
xcrun clang "${flags[@]}" -std=c11 -DELDEN_TEST_LOOPBACK -c native/mix.c -o build/loopback.o
xcrun clang++ "${flags[@]}" -std=c++17 -fobjc-arc -I"$power" probe.mm build/loopback.o \
  -framework Foundation -framework Metal -framework IOKit -o build/probe
