#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# macOS host test only. No socket or tablet connection required.
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/check" "$tmp/wave"; rmdir "$tmp"' EXIT
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all test_panels.cpp -o "$tmp/check"
"$tmp/check"
xcrun clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all test_wave.cpp -o "$tmp/wave"
"$tmp/wave"
