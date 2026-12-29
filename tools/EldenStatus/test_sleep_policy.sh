#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eu
cd "$(dirname "$0")"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
sed '/^\/\/ MARK: - Main Loop$/,$d' elden-refreshd.swift > "$tmp/main.swift"
cat >> "$tmp/main.swift" <<'TEST'
var config = SleepSettings()
var policy = SleepPolicy()
var input = SleepSample(time: 1000, uptime: 0, displayOn: true, plugged: false, percent: 60, idle: 0)
func tick(_ t: Double, held: Bool = false) -> SleepDecision {
    input.time = 1000 + t
    input.uptime = t
    return policy.evaluate(config, input, otherSleepHold: { held })
}
let legacy = try JSONDecoder().decode(SleepSettings.self, from: Data(#"{"battery":{"key":2}}"#.utf8))
assert(legacy.battery.key == .lock && legacy.battery.sleepSeconds == -1 && !legacy.protectAudio)
assert(legacy.plugged == SleepProfile())
let encoded = try JSONEncoder().encode(legacy)
let decoded = try JSONDecoder().decode(SleepSettings.self, from: encoded)
assert(decoded == legacy)
assert(tick(0) == SleepDecision(key: .sleep, hold: false))
config.battery.key = .lock
config.battery.idleSeconds = 30
config.plugged.key = .display
config.plugged.sleepSeconds = 0
assert(tick(1).key == .lock)
input.plugged = true
assert(tick(2) == SleepDecision(key: .display, hold: true))
input.plugged = false
config.battery.key = .sleep
config.keepRunning = true
input.idle = 30
input.displayBusy = true
assert(tick(30) == SleepDecision(key: .display, hold: true))
input.displayBusy = false
assert(tick(31).action == .blank)
input.displayOn = false
assert(tick(32).hold && tick(900).action == .none)
config.keepRunning = false
config.battery.sleepSeconds = 60
input.displayOn = true
input.idle = 0
assert(tick(901).action == .none)
config.displayRequest = 1902
assert(tick(902).action == .blank)
assert(tick(903).action == .none)
policy = SleepPolicy(handledDisplay: policy.handledDisplay)
assert(tick(904).action == .none)
input.displayOn = false
assert(tick(905).action == .none)
assert(tick(964).action == .none)
assert(tick(965, held: true).action == .none)
input.keyPending = true
assert(tick(966).action == .none)
input.keyPending = false
assert(tick(967).action == .sleep)
assert(tick(968).action == .none)
policy.sleepRejected(at: 968)
assert(tick(1027).action == .none && tick(1028).action == .sleep)
input.displayOn = true
assert(tick(1030).action == .none)
input.displayOn = false
assert(tick(1040).action == .none)
input.plugged = true
assert(tick(1100).action == .none && tick(1400).hold)
input.plugged = false
assert(tick(1401).action == .none)
input.displayOn = true
assert(tick(1440).action == .none && tick(1700).action == .none)

config.keepRunning = true
config.sleepAt = 2800
assert(tick(1799).action == .none)
assert(tick(1800).action == .blank)
input.displayOn = false
assert(tick(1801).action == .none)
assert(tick(1803) == SleepDecision(key: .display, hold: false, action: .sleep))
assert(tick(1804) == SleepDecision(key: .display, hold: false))
policy = SleepPolicy(handledTimer: policy.handledTimer)
assert(tick(1805).action == .none && tick(1810).action == .none)
config.sleepAt = 2812
input.docked = true
assert(tick(1812).action == .none)
input.docked = false
assert(tick(1813).action == .none)
config.sleepAt = 2814
input.displayOn = true
assert(tick(1814).action == .none)
assert(tick(1819).action == .blank)
input.displayOn = false
assert(tick(1820).action == .none)
input.displayOn = true
assert(tick(1821).action == .none && tick(1830).action == .none)
config.sleepAt = 2831
assert(tick(1831).action == .blank)
input.displayOn = false
config.sleepAt = nil
assert(tick(1832).action == .none && tick(1839).action == .none)
config.sleepAt = 2840
assert(tick(1900).action == .none)
config = SleepSettings()
config.protectTransfers = true
config.protectAudio = true
input.transferring = true
assert(tick(1901) == SleepDecision(key: .display, hold: true))
input.transferring = false
input.playing = true
assert(tick(1902).hold)
input.playing = false
assert(!tick(1903).hold)

var transfers = TransferActivity()
func network(_ read: UInt32, _ written: UInt32, at t: Double) -> Bool {
    transfers.update(["en0": .init(received: read, sent: written)], disks: [:], now: t)
}
assert(!network(.max - 2048, 0, at: 1))
assert(!network(34000, 0, at: 3))
assert(network(68000, 0, at: 5))
for t in stride(from: 7.0, through: 33, by: 2) { assert(network(68000, 0, at: t)) }
assert(!network(68000, 0, at: 35))
assert(network(68000, 200000, at: 37))
assert(!transfers.update([:], disks: [2: 100], now: 50))
assert(!transfers.update([:], disks: [2: 3_000_100], now: 52))
assert(transfers.update([:], disks: [2: 6_000_100], now: 54))

func testCopyReleaseWithBackgroundTraffic() {
    var activity = TransferActivity()
    var rx: UInt32 = 0
    var bytes: UInt64 = 0
    let packets: [UInt32] = [0,18,23,11,6,14,8,22,24,12,16,23,13,25,52,13,24,20,29,20,36,13,32,19,39,20,9,19,6]
    for (index, kib) in packets.enumerated() {
        rx += kib * 1024
        if index == 3 { bytes += 32 * 1024 * 1024 }
        if index == 11 { bytes += 3 * 1024 * 1024 }
        let active = activity.update(["en0": .init(received: rx, sent: 0)], disks: [2: bytes], now: Double(index * 2))
        assert(active == (3..<18).contains(index))
    }
}
testCopyReleaseWithBackgroundTraffic()

assert(!PeripheralActivity.accepts(usage: 6, builtIn: true, transport: "USB"))
assert(!PeripheralActivity.accepts(usage: 4, builtIn: false, transport: "USB"))
assert(PeripheralActivity.accepts(usage: 2, builtIn: false, transport: "Bluetooth Low Energy"))
assert(PeripheralActivity.accepts(usage: 6, builtIn: false, transport: "USB"))
assert(PeripheralActivity.accepts(usage: 6, builtIn: false, transport: "BLE"))
assert(!PeripheralActivity.accepts(usage: 6, builtIn: false, transport: "USB", product: "Elden Virtual Keyboard"))
assert(!PeripheralActivity.accepts(usage: 6, builtIn: false, transport: "USB", vendor: 0x1af4, device: 0x4b42))
var events = PeripheralActivity()
assert(!events.update([21: 1000]) && events.connected)
assert(!events.update([21: 1000, 22: 1200]))
assert(events.update([21: 1010]))
assert(!events.update([:]) && !events.connected)
config.wakeWithKeyboard = true
input.keyboardOrMouse = true
assert(tick(1904).hold)
input.peripheralInput = true
assert(tick(1905).action == .wake)
input.displayOn = true
input.idle = 120
input.playing = true
input.percent = 10
config.saveAtLowCharge = true
config.keepRunning = true
assert(tick(1906).key == .sleep)
assert(tick(1911).action == .blank)
input.displayOn = false
assert(tick(1912).action == .none)
assert(tick(1971).action == .none && tick(1972).action == .sleep)
input.plugged = true
assert(tick(1973).key == .display && tick(1974).hold)

func restart() {
    policy = SleepPolicy(handledTimer: policy.handledTimer, timerState: policy.timerState,
                         handledDisplay: policy.handledDisplay)
}
policy = SleepPolicy()
config = SleepSettings()
input = SleepSample(time: 0, uptime: 0, displayOn: true, plugged: false, percent: 60, idle: 0)
config.displayRequest = 3000.01
assert(tick(2000).action == .none && tick(2001).action == .blank)
config.sleepAt = 3010
assert(tick(2010).action == .blank && policy.timerState == .blanking)
restart()
input.displayOn = false
assert(tick(2011).action == .none && policy.timerState == .dark)
restart()
assert(tick(2012).action == .none && tick(2014).action == .sleep)
assert(policy.timerState == .requested)
restart()
assert(tick(2015).action == .none && tick(2019).action == .none)
input.displayOn = true
assert(tick(2020).action == .none)
config.sleepAt = 3025
assert(tick(2025).action == .blank)
input.displayOn = false
assert(tick(2026).action == .none)
restart()
input.displayOn = true
assert(tick(2027).action == .none && policy.timerState == .interrupted)
config.sleepAt = 3035
assert(tick(2035).action == .blank)
input.docked = true
input.displayOn = false
assert(tick(2036).action == .none && policy.timerState == .docked)
input.docked = false
restart()
assert(tick(2037).action == .none && tick(2040).action == .none)
input.displayOn = true
assert(tick(2041).action == .none)
config.sleepAt = 3050
assert(tick(2050).action == .blank)
assert(tick(2060).action == .none && policy.timerState == .failed)
config.sleepAt = 3061
assert(tick(2100).action == .none && policy.timerState == .expired)
print("PASS sleep profiles, blank, lock, background, delayed and timed sleep, low battery, transfers, peripherals")
TEST
swiftc "$tmp/main.swift" ../EldenKeyboard/FocusPolicy.swift SleepPolicy.swift SleepService.swift -o "$tmp/test"
"$tmp/test"
