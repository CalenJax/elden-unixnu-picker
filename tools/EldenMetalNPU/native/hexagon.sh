#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
llvm=${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}
linker=${HEXAGON_LD:-/opt/homebrew/opt/lld@20/bin/ld.lld}
flags=(--target=hexagon -mcpu=hexagonv79 -mhvx -mhvx-length=128B -ffreestanding -fPIC -std=c11 -Wall -Wextra -Werror -O3)
units=(mix.c)
allow=(qurt_hvx_try_lock qurt_hvx_unlock HAP_perf_get_time_us)
if [[ ${1:-} == --hmx || ${1:-} == --queue ]]; then
  flags+=(-DELDEN_HMX_ENABLED)
  units+=(matrix.c hmx.S)
  if [[ ${1:-} == --queue ]]; then
    flags+=(-DELDEN_RESIDENT_QUEUE)
    allow+=(qurt_mem_cache_clean)
  fi
  allow+=(HAP_power_set compute_resource_acquire compute_resource_attr_get_vtcm_ptr
          compute_resource_attr_init compute_resource_attr_set_hmx_param compute_resource_attr_set_vtcm_param
          compute_resource_hmx_lock compute_resource_hmx_unlock compute_resource_release memset)
fi
objects=()
for unit in "${units[@]}"; do
  "$llvm/clang" "${flags[@]}" -c "native/$unit" -o "build/${unit%.*}.o"
  objects+=("build/${unit%.*}.o")
done
"$linker" -shared -z now -z separate-code -z max-page-size=4096 -soname libelden_mix_skel.so \
  "${objects[@]}" -o build/libelden_mix_skel.so
imports=$("$llvm/llvm-nm" --undefined-only --format=just-symbols build/libelden_mix_skel.so | LC_ALL=C sort)
test "$imports" = "$(printf '%s\n' "${allow[@]}" | LC_ALL=C sort)"
if [[ ${1:-} == --hmx || ${1:-} == --queue ]]; then
  "$llvm/llvm-objcopy" --dump-section .text=build/hmx.text build/hmx.o
  python3 native/check_hmx.py build/hmx.text build/libelden_mix_skel.so
fi
"$llvm/llvm-readelf" -h --dyn-syms build/libelden_mix_skel.so
"$llvm/llvm-objdump" -d --mcpu=hexagonv79 --mattr=+hvxv79,+hvx-length128b \
  build/libelden_mix_skel.so > build/mix.dis
if [[ ${1:-} == --queue ]]; then
  grep -q '<vectorLocked>:' build/mix.dis
  grep -Eq 'vrmpy\(v[0-9]+\.b,v[0-9]+\.b' build/mix.dis
fi
grep -Eq 'vadd\(v[0-9]+\.h,' build/mix.dis
grep -Eq 'vsub\(v[0-9]+\.h,' build/mix.dis
grep -Eq 'vavg\(v[0-9]+\.uh,' build/mix.dis
echo 'PASS V79 HVX code generation only'
