#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Usage: bash native/check.sh STAGED_ROOT [DIR_WITH_SPLIT_STOCK_FIRMWARE]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "${1:?Pass the staged tree}" && pwd)
d="$root/drivers"
soc="$d/soc"
power="$soc/power/Sm8750Power"
sensor="$soc/sensors/Sm8750Sensors"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
flags=(-Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all)
cxx=("${CXX:-c++}" -std=c++17 "${flags[@]}" -I"$tmp" -I"$d/common/smmu" -I"$d/common/include" -I"$sensor" -I"$power")
cc=("${CC:-cc}" -std=c11 "${flags[@]}")
python3 "$soc/sensors/board-header.py" "$root/boards/elden/board.toml" "$tmp/ErhaiSensorsBoard.h"
"${cxx[@]}" "$here/test_window.cpp" -o "$tmp/window"
"$tmp/window"
"${cxx[@]}" "$power/tests/cdsp_host.cpp" -o "$tmp/wire"
"$tmp/wire"
"${cc[@]}" -DELDEN_TEST_LOOPBACK -c "$here/mix.c" -o "$tmp/mix.o"
"${cxx[@]}" "$here/test_query.cpp" "$tmp/mix.o" -o "$tmp/query"
"$tmp/query"
"${cxx[@]}" "$here/test_pd.cpp" -o "$tmp/pd"
"$tmp/pd"
"${cxx[@]}" -DELDEN_HMX_ENABLED "$here/test_pd.cpp" -o "$tmp/matrix"
"$tmp/matrix"
"${cxx[@]}" -DELDEN_HMX_ENABLED -DELDEN_SHARED_DMA "$here/test_pd.cpp" -o "$tmp/shared"
"$tmp/shared"
"${cxx[@]}" "$here/test_ring.cpp" -o "$tmp/ring"
"$tmp/ring"
if [[ -n "${2:-}" ]]; then
  python3 "$here/../../../scripts/check_cdsp_layout.py" "$2/cdsp.mdt" "$d/common/include/Sm8750DspMemory.h"
  "${cc[@]}" -I"$d/common/mdt" "$d/common/mdt/QcomMdt.c" "$here/check_firmware.c" -o "$tmp/fw"
  (cd "$2" && "$tmp/fw")
fi
python3 "$sensor/tests/run-host-tests.py"
