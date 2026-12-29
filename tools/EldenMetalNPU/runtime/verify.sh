#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run from the test binaries directory on a quiet target as the console user
# or root. Never starts, stops or reconfigures the service.
set -euo pipefail
[[ -S /var/run/elden-matrix.sock ]] || { echo 'Matrix service unavailable' >&2; exit 1; }
marker() {
    local result
    result=$(./coreprobe custom.mlmodel cpu)
    grep -qx 'layer_requests=4' <<< "$result"
    grep -q '^PASS CoreML policy=cpu' <<< "$result"
    awk '/^custom HMX seq=/ {
        split($3,field,"=")
        if (++n>1 && field[2]!=prev+1) bad=1
        prev=field[2]
    } END { if (n!=4 || bad) exit 1; print prev }' <<< "$result"
}
# The marker itself accounts for four HMX requests. The tested Metal
# programs have no broker or IOKit dependencies. A competing client can
# invalidate this comparison, so reject a contaminated run.
expect_count() {
    local want=$1 end actual
    shift
    "$@" || exit 1
    end=$(marker)
    actual=$((end-pos-4))
    echo "$* submitted $actual HMX requests (expected $want)"
    [[ $actual == "$want" ]] || exit 1
    pos=$end
}
pos=$(marker)
if [[ ${1:-} == --standard || ${1:-} == --mps ]]; then
    # A login-window session may select a different Core ML backend. This
    # narrower suite explicitly verifies MPS only. Keep --standard strict.
    squares=(mps)
    rectangles=(rect)
    variants=(dense real)
    if [[ $1 == --standard ]]; then
        squares+=(ml)
        rectangles+=(ml-rect)
        variants+=(ml-dense ml-real)
    fi
    for n in 1024 1536 2048; do
        for api in "${squares[@]}"; do
            expect_count 0 ./standardprobe "$api" "$n" 5
        done
        for api in "${rectangles[@]}"; do
            expect_count 0 ./standardprobe "$api" "$n" 5
        done
        for api in "${variants[@]}"; do
            expect_count 0 ./standardprobe "$api" "$n" 5
        done
    done
    expect_count 0 ./standardprobe cpu 1536 1
    expect_count 0 ./standardprobe alpha 1536 1
    expect_count 0 ./standardprobe two 2048 1
    expect_count 0 ./standardprobe outside 2048 1
    expect_count 0 ./standardprobe alpha 1024 1
    expect_count 0 ./standardprobe outside 1024 1
    expect_count 0 ./standardprobe two 1024 1
    if [[ $1 == --standard ]]; then
        echo 'PASS MPS and ML Program retirement checks (no legacy HMX forwarding)'
    else
        echo 'PASS MPS retirement checks (ML Program untested)'
    fi
    exit 0
fi
[[ $# == 0 ]] || exit 64
expect_count 0 ./ordinary metal
expect_count 0 ./ordinary same-name
expect_count 0 ./ordinary two
expect_count 0 ./ordinary outside
expect_count 0 ./rectangular
expect_count 0 ./coreprobe standard.mlmodel all
expect_count 4 ./coreprobe custom.mlmodel all
expect_count 0 ./mpsprobe
expect_count 385 ./batchprobe
sleep 8
pos=$(marker)
expect_count 17 ./matrixprobe hmx
echo 'PASS system Metal, Core ML, MPS, weight isolation and resumption'
