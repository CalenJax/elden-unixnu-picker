#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run on the target from the root-owned staging directory. Never edits the ESP.
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
umask 077
die() { echo "$*" >&2; exit 1; }
absent() { [[ ! -e "$1" && ! -L "$1" ]] || die "Refusing to overwrite $1"; }
owned() {
    [[ ! -L "$1" && "$(stat -f %u "$1")" == 0 ]] || die "Expected root owner for $1"
    local mode
    mode=$(stat -f %Lp "$1")
    (( (8#$mode & 022) == 0 )) || die "Unsafe permissions on $1"
}
digest() { sha256sum "$1" | cut -c1-64; }
[[ $EUID == 0 && $# == 4 ]] || die "usage: install.sh pilot|persist|remove driverSHA256 daemonSHA256 plistSHA256"
for hash in "$2" "$3" "$4"; do [[ "$hash" =~ ^[0-9a-f]{64}$ ]] || die "Invalid digest"; done
ioreg -rc Sm8750Gpu -d1 | grep 'Sm8750Gpu' >/dev/null || die "Expected Elden tablet"
cd -P "$(dirname "$0")"
owned .
label=org.elden.matrixd
app="/Library/Application Support/EldenMatrix"
bin="$app/elden-matrixd"
plist="/Library/LaunchDaemons/$label.plist"
enable=/private/var/db/$label.enabled
guard=/private/var/db/$label.pending
driver=/System/Library/Extensions/TurnipMetal.bundle/Contents/MacOS/TurnipMetal
if [[ $1 != remove ]]; then
    for path in "$driver" elden-matrixd "$label.plist"; do owned "$path"; done
    [[ "$(digest "$driver")" == "$2" && "$(digest elden-matrixd)" == "$3" &&
       "$(digest "$label.plist")" == "$4" ]] || die "Build mismatch"
    plutil -lint "$label.plist"
fi
case $1 in
pilot)
    for path in "$app" "$plist" "$enable" "$guard" /var/run/elden-matrix.sock; do absent "$path"; done
    if launchctl print "system/$label" >/dev/null 2>&1; then die "Already registered"; fi
    mkdir -m 755 "$app"
    chown root:wheel "$app"
    install -m 755 -o root -g wheel elden-matrixd "$bin"
    [[ "$(digest "$bin")" == "$3" ]]
    (set -C; printf '%s\n' "$2" > "$enable")
    # Load for the current session only. No LaunchDaemons file until qualified.
    if ! launchctl bootstrap system "$PWD/$label.plist"; then
        rm "$enable"
        if [[ ! -e "$guard" ]]; then rm "$bin"; rmdir "$app"; fi
        die "Pilot registration failed"
    fi
    ;;
persist)
    absent "$plist"
    owned "$app"; owned "$bin"; owned "$enable"; owned "$guard"
    [[ "$(digest "$bin")" == "$3" && "$(cat "$enable")" == "$2" && -S /var/run/elden-matrix.sock ]]
    launchctl print "system/$label" | grep 'state = running' >/dev/null
    "$bin" --check | grep -Fx 'sensors=ready enabled=1 match=1 guard=1'
    install -m 644 -o root -g wheel "$label.plist" "$plist"
    [[ "$(digest "$plist")" == "$4" ]]
    ;;
remove)
    owned "$app"; owned "$bin"
    [[ "$(digest "$bin")" == "$3" ]] || die "Unrecognized binary"
    if [[ -e "$plist" ]]; then
        owned "$plist"; [[ "$(digest "$plist")" == "$4" ]] || die "Unrecognized plist"
    fi
    if [[ -e "$enable" ]]; then
        owned "$enable"; [[ "$(cat "$enable")" == "$2" ]] || die "Unrecognized driver"
        rm "$enable"
    fi
    if launchctl print "system/$label" >/dev/null 2>&1; then launchctl bootout "system/$label"; fi
    for ((i=0;i<30;i++)); do
        [[ -S /var/run/elden-matrix.sock || -e "$guard" ]] || break
        sleep 1
    done
    absent /var/run/elden-matrix.sock
    [[ ! -e "$plist" ]] || rm "$plist"
    rm "$bin"
    rmdir "$app"
    [[ ! -e "$guard" ]] || die "Pending marker preserved for investigation"
    ;;
*) die "Unknown operation";;
esac
sync
echo "$1 completed"
