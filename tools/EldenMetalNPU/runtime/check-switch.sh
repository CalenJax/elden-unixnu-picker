#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# On a booted release, run as the console user (or root) with the build
# directory as $1. The client retains its Metal device, pipelines and queue.
set -euo pipefail
cd "${1:?path to built probes}"
app=/Applications/EldenStatus.app/Contents/MacOS/EldenStatus
work=$(mktemp -d)
mkfifo "$work/in"
trap 'exec 3>&-; "$app" --npu-off; rm -f "$work/in" "$work/log"; rmdir "$work"' EXIT
unset DYLD_INSERT_LIBRARIES DYLD_LIBRARY_PATH
./gridprobe --step <"$work/in" >"$work/log" &
pid=$!
exec 3>"$work/in"
start=$(sysctl -n kern.boottime)
count=0
round=0
for mode in status on off on off; do
    state=0
    if [[ $mode == on ]]; then state=1; fi
    got=$("$app" --npu-"$mode")
    echo "$mode $got"
    [[ $got == "NPU=$state panels="* ]]
    old=$(awk -F'[= ]' '{print $4}' <<< "$got")
    if (( round )); then [[ $old == "$count" ]]; fi
    for _ in 1 2 3; do
        printf + >&3
        for ((i=0;i<300;i++)); do
            grep -q "^PASS grid round=$round " "$work/log" && break
            kill -0 "$pid"
            sleep 0.1
        done
        grep "^PASS grid round=$round " "$work/log"
        round=$((round+1))
    done
    got=$("$app" --npu-status)
    echo "$got"
    [[ $got == "NPU=$state panels="* ]]
    count=$(awk -F'[= ]' '{print $4}' <<< "$got")
    if (( state )); then (( count > old )); else (( count == old )); fi
done
exec 3>&-
wait "$pid"
[[ $(sysctl -n kern.boottime) == "$start" ]]
echo "PASS same Metal process pid=$pid, two on/off cycles without reboot"
