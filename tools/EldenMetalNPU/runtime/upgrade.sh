#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Target only. Change the offline one-shot service and its driver pin after
# elden-ota has verified the next boot. Never touch the ESP or a live session.
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
umask 077
die() { echo "$*" >&2; exit 1; }
check_owner() {
    [[ ! -L "$1" && "$(stat -f %u "$1")" == 0 ]] || die "Unexpected owner of $1"
    local mode
    mode=$(stat -f %Lp "$1")
    (( (8#$mode & 022) == 0 )) || die "Writable by non-root $1"
}
check_file() {
    check_owner "$1"
    [[ -f "$1" && $(stat -f %l "$1") == 1 ]] || die "Expected an unlinked regular file at $1"
    [[ $(sha256sum "$1" | cut -c1-64) == "$2" ]] || die "Unexpected digest of $1"
}
[[ $EUID == 0 && $# == 6 ]] || die "usage: upgrade.sh oldDriver oldDaemon newDriver newDaemon plistSHA nextBootSHA"
for hash in "$@"; do [[ "$hash" =~ ^[0-9a-f]{64}$ ]] || die "Bad digest"; done
ioreg -rc Sm8750Gpu -d1 | grep 'Sm8750Gpu' >/dev/null || die "Expected Elden tablet"
cd -P "$(dirname "$0")"
app="/Library/Application Support/EldenMatrix"
bin="$app/elden-matrixd"
plist=/Library/LaunchDaemons/org.elden.matrixd.plist
enable=/private/var/db/org.elden.matrixd.enabled
guard=/private/var/db/org.elden.matrixd.pending
socket=/var/run/elden-matrix.sock
offline() {
    [[ ! -e "$guard" && ! -L "$guard" && ! -e "$socket" && ! -L "$socket" ]] || die "Active or unclean session"
    if pgrep -x elden-matrixd >/dev/null; then die "Stop the verified service first"; fi
}
offline
check_owner .
check_owner "$app"
check_owner "$enable"
[[ -f "$enable" && $(stat -f '%Lp %l %z' "$enable") == '600 1 65' && $(cat "$enable") == "$1" ]] || die "Unexpected installed pin"
check_file "$bin" "$2"
check_file elden-matrixd "$4"
check_file "$plist" "$5"
status=$(/usr/local/bin/elden-ota status)
grep -Eq "BOOT[.]BIN +: [0-9]+ B [|] sha256=$6" <<< "$status" || die "Unexpected next boot"
grep -q 'LOCKED RO' <<< "$status" || die "Unsealed ESP"
grep -q 'ErhaiBootMailbox=UP | healthy-agent=INSTALLED' <<< "$status" || die "Missing boot protection"
work=$(mktemp -d "$app/.upgrade.XXXXXXXX")
pin=
cleanup() {
    if [[ -e "$work/previous" && ! -e "$work/new" && -n "$pin" && -e "$pin" ]]; then
        mv -f "$work/previous" "$bin" || return
    fi
    if [[ -n "$pin" && -e "$pin" ]]; then rm "$pin"; fi
    rm -f "$work/new" "$work/previous"
    rmdir "$work"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
pin=$(mktemp /private/var/db/.elden-matrix.XXXXXXXX)
install -o root -g wheel -m 755 "$bin" "$work/previous"
install -o root -g wheel -m 755 elden-matrixd "$work/new"
check_file "$work/previous" "$2"
check_file "$work/new" "$4"
printf '%s\n' "$3" > "$pin"
chown root:wheel "$pin"
chmod 600 "$pin"
[[ "$(cat "$pin")" == "$3" && $(stat -f %z "$pin") == 65 ]]
offline
# Rename the executable first. On interruption the old pin cannot arm a
# mismatched driver. On a failed final rename the EXIT trap restores the binary.
mv -f "$work/new" "$bin"
mv -f "$pin" "$enable"
sync
check_file "$bin" "$4"
[[ "$(cat "$enable")" == "$3" ]]
echo "Verified service for next boot"
