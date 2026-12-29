#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Run from the foreground Aqua session on a matching release. This test
# changes system state and always requests OFF on exit.
set -euo pipefail
cd "$(dirname "$0")"
app=/Applications/EldenStatus.app/Contents/MacOS/EldenStatus
[[ "$(id -u)" == "$(stat -f %u /dev/console)" && "$(id -u)" != 0 ]]
[[ "$("$app" --npu-status)" == "NPU=0 "* ]]
tmp=$(mktemp -d)
trap '"$app" --npu-off; rm -f "$tmp/main.swift" "$tmp/uitest"; rmdir "$tmp"' EXIT
cat > "$tmp/main.swift" <<'SWIFT'
import AppKit
import Darwin

@MainActor
func verify() {
    _ = NSApplication.shared
    let control = NPUControl()
    let boot = ProcessInfo.processInfo.systemUptime
    func wait(_ wanted: NSControl.StateValue) {
        let expire = Date().addingTimeInterval(18)
        repeat {
            RunLoop.current.run(until: Date().addingTimeInterval(0.05))
            if control.toggle.isEnabled && control.toggle.state == wanted {
                print("UI", control.note.stringValue, "switch",control.toggle.state.rawValue)
                return
            }
        } while Date() < expire
        print("FAIL UI",control.note.stringValue)
        exit(2)
    }
    control.update()
    wait(.off)
    for _ in 0..<2 {
        for wanted: NSControl.StateValue in [.on, .off] {
            control.toggle.performClick(nil)
            wait(wanted)
        }
    }
    print("PASS UI toggled", ProcessInfo.processInfo.systemUptime-boot)
}
MainActor.assumeIsolated { verify() }
SWIFT
swiftc -O -target arm64-apple-macos15.0 -framework AppKit NPU.swift "$tmp/main.swift" -o "$tmp/uitest"
"$tmp/uitest"
