#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# On the tablet, from the private test directory. Only the launched process
# gets the alternate driver. "stock" uses the installed system driver.
set -euo pipefail
[[ $# -ge 2 && $# -le 5 ]] || { echo "usage: bash bench.sh {stock|gpu|audit|serial|fixed|parallel} MODEL [PROMPT] [REPEATS] [GENERATE]" >&2; exit 64; }
mode=$1
model=$2
prompt=${3:-512}
repeats=${4:-1}
generate=${5:-0}
count='^(0|[1-9][0-9]{0,4})$'
[[ $prompt =~ $count && $generate =~ $count && $repeats =~ ^[1-9][0-9]?$ ]] || exit 64
((prompt || generate)) || exit 64
[[ -x stock/llama-bench && -r $model && -r hashes ]] || exit 66
if [[ ${ELDEN_SHARED_DMA:-0} == 1 ]]; then
    # Diagnostic kernel only. Require a trusted lab bundle, including
    # the model and the manifest. Do not elevate the calling user.
    [[ $EUID == 0 && $model != */* ]] || exit 77
    for path in . stock stock/* hashes select.dylib trialdriver "$model"; do
        [[ ! -L $path && -O $path ]] || exit 77
        perm=$(stat -f %Lp "$path")
        (( (8#$perm & 022) == 0 )) || exit 77
    done
else
    [[ $EUID -ge 501 && $EUID == "$(stat -f %u /dev/console)" ]] || exit 77
fi
sha256sum -c hashes >&2
profile=("DYLD_LIBRARY_PATH=$PWD/stock")
case "$mode" in
    stock) ;;
    gpu|audit|serial|fixed|parallel)
        [[ -r trialdriver && -r select.dylib ]] || exit 66
        profile+=("DYLD_INSERT_LIBRARIES=$PWD/select.dylib" "ELDEN_COMPUTE_PROFILE=$mode")
        ;;
    *) exit 64 ;;
esac
env "${profile[@]}" ./stock/llama-bench -m "$model" -t 4 -ngl 99 -o jsonl -fa 0 -p "$prompt" -n "$generate" -r "$repeats"
