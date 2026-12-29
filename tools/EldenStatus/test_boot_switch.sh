#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Host unit tests for EldenStatus BootSwitch.swift state parsing & multi-OS target gating.
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/main.swift" <<'SWIFT'
import Foundation

func expect(_ cond: Bool, _ msg: String) {
    if !cond {
        fputs("FAIL: \(msg)\n", stderr)
        exit(1)
    }
}

// 1. Unavailable service
let unavail = BootSwitchState.from(properties: nil)
expect(!unavail.available, "nil properties must be unavailable")
expect(unavail.primaryTargets.isEmpty, "unavailable must expose no targets")
expect(!unavail.canRequest(.android), "unavailable cannot request android")
expect(!unavail.canRequest(.menu), "unavailable cannot request menu")

// 2. Single-OS macOS with Stage 0 mailbox (no Android/Linux installed)
let single = BootSwitchState.from(properties: [
    "have-android": false,
    "have-linux": false,
])
expect(single.available, "single-OS mailbox must be available")
expect(!single.hasMultiOs, "single-OS hasMultiOs must be false")
expect(single.primaryTargets == [.menu], "single-OS should expose menu only")
expect(!single.canRequest(.android), "cannot request uninstalled android")
expect(!single.canRequest(.linux), "cannot request uninstalled linux")
expect(single.canRequest(.menu), "can request menu")
expect(single.canRequest(.none), "can clear request")

// 3. Dual-boot Android + macOS
let dual = BootSwitchState.from(properties: [
    "have-android": NSNumber(value: 1),
    "have-linux": NSNumber(value: 0),
])
expect(dual.hasMultiOs, "dual-boot hasMultiOs must be true")
expect(dual.primaryTargets == [.android, .menu], "dual-boot targets must be [android, menu]")
expect(dual.canRequest(.android), "dual-boot can request android")
expect(!dual.canRequest(.linux), "dual-boot cannot request uninstalled linux")

// 4. Triple-boot Android + Linux + macOS with pending-next
let triple = BootSwitchState.from(properties: [
    "have-android": true,
    "have-linux": true,
    "pending-next": "android",
])
expect(triple.primaryTargets == [.android, .linux, .menu], "triple-boot targets must be [android, linux, menu]")
expect(triple.pendingNext == .android, "pending-next must parse 'android'")
expect(triple.summaryNote.contains("Android"), "summaryNote must mention pending Android target")

// 5. Invalid/none pending-next is ignored
let cleared = BootSwitchState.from(properties: [
    "have-android": true,
    "have-linux": false,
    "pending-next": "none",
])
expect(cleared.pendingNext == nil, "'none' must not show as pending target")

print("PASS: BootSwitch.swift unit tests (5/5)")
SWIFT

swiftc -O -framework Foundation -framework IOKit "$DIR/BootSwitch.swift" "$TMP/main.swift" -o "$TMP/test_boot_switch"
"$TMP/test_boot_switch"
