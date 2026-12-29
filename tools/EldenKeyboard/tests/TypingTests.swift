// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run from tools/EldenKeyboard with bash tests/run.sh.
import Foundation

@main
struct TypingTests {
    static func checkFocus() {
        for args in [[], ["--background"], ["--input-status"], ["--background", "--input-status"]] {
            var f = FocusPolicy<String>()
            precondition(f.launch(auto: true, trusted: true, arguments: args) == .none)
            precondition(f.update("A", visible: false) == .show)
            precondition(f.update(nil, visible: true) == .none)
            precondition(f.update("B", visible: true) == .none)
            f.manualHide()
            precondition(f.update("B", visible: false) == .none)
            precondition(f.update(nil, visible: false) == .none)
            precondition(f.update("B", visible: false) == .show)
            precondition(f.update(nil, visible: true) == .none)
            precondition(f.update(nil, visible: true) == .hide)
        }
        for bus in ["Bluetooth", "Bluetooth Low Energy", "USB"] {
            precondition(isExternalKeyboard(transport: bus, product: "Keyboard", vendor: 1, device: 2))
        }
        precondition(!isExternalKeyboard(transport: "USB", product: "", vendor: 0x1af4, device: 0x4b42))
        precondition(!isExternalKeyboard(transport: "USB", product: "Elden Virtual Keyboard", vendor: 1, device: 2))
        precondition(!isExternalKeyboard(transport: "SPMI", product: "Buttons", vendor: 0, device: 0))
        precondition(isExternalKeyboard(transport: "Virtual", product: "", vendor: 0x22d9, device: 0x3869))

        // Connecting an external keyboard hides an auto-opened panel, then restores auto-show on disconnect.
        var external = FocusPolicy<Int>()
        precondition(external.update(1, visible: false) == .show)
        precondition(external.suspendAutomatic() == .hide)
        precondition(external.update(1, visible: false) == .show)

        // Connecting and disconnecting an external keyboard preserves a manual dismissal for the same editor.
        var dismissed = FocusPolicy<Int>()
        precondition(dismissed.update(1, visible: false) == .show)
        dismissed.manualHide()
        precondition(dismissed.suspendAutomatic() == .none)
        precondition(dismissed.update(1, visible: false) == .none)
        precondition(dismissed.update(2, visible: false) == .show)

        var pinned = FocusPolicy<Int>()
        precondition(pinned.launch(auto: true, trusted: true, arguments: ["--show"], external: true) == .show)
        precondition(pinned.update(1, visible: true) == .none)
        precondition(pinned.update(nil, visible: true) == .none)
        precondition(pinned.update(nil, visible: true) == .none)
        precondition(pinned.suspendAutomatic() == .none)
        precondition(pinned.reset() == .none)

        // Manual mode (!auto) still opens on launch even when an external keyboard is connected.
        var manualLaunch = FocusPolicy<Int>()
        precondition(manualLaunch.launch(auto: false, trusted: true, arguments: [], external: true) == .show)
        precondition(manualLaunch.launch(auto: false, trusted: true, arguments: ["--background"], external: false) == .none)

        // Automatic fallback before Accessibility trust is suppressed when an external keyboard is connected.
        var suppressedFallback = FocusPolicy<Int>()
        precondition(suppressedFallback.launch(auto: true, trusted: false, arguments: [], external: true) == .none)

        var fallback = FocusPolicy<Int>()
        precondition(fallback.launch(auto: true, trusted: false, arguments: [], external: false) == .show)
        precondition(fallback.suspendAutomatic() == .hide)
        precondition(fallback.launch(auto: true, trusted: false, arguments: [], external: false) == .show)
        precondition(fallback.update(nil, visible: true) == .none)
        precondition(fallback.update(nil, visible: true) == .hide)

        // Lock-screen auto-open is hidden if an external keyboard connects while locked,
        // while a panel opened manually via the lock pill stays visible.
        var lockAuto = LockPanelPolicy()
        precondition(!lockAuto.lock(external: true, visible: false))
        precondition(lockAuto.lock(external: false, visible: false))
        precondition(lockAuto.externalConnected(locked: true))
        precondition(!lockAuto.externalConnected(locked: true))
        precondition(lockAuto.unlock())

        var lockManual = LockPanelPolicy()
        precondition(!lockManual.lock(external: true, visible: false))
        lockManual.manualTap()
        precondition(!lockManual.externalConnected(locked: true))
        precondition(lockManual.unlock())

        var lockAutoThenDismiss = LockPanelPolicy()
        precondition(lockAutoThenDismiss.lock(external: false, visible: false))
        lockAutoThenDismiss.hide()
        precondition(!lockAutoThenDismiss.externalConnected(locked: true))
        precondition(lockAutoThenDismiss.unlock())
        print("PASS focus policy")
    }

    static func main() throws {
        checkFocus()
        checkSpotlight()
        try checkWebFocus()
        let fixture = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try "ni 泥 1\nni 你 100\nhao 好 90\n".write(to: fixture, atomically: true, encoding: .utf8)
        defer { try? FileManager.default.removeItem(at: fixture) }
        let unordered = try Lexicon(url: fixture)
        precondition(unordered.lookup("nihao", rules: [], traditional: false).first?.text == "你好")
        let lexicon = try Lexicon(url: URL(fileURLWithPath: "Pinyin.txt"))
        func lookup(_ code: String, _ rules: Set<String> = [], traditional: Bool = false) -> [Suggestion] {
            lexicon.lookup(code, rules: rules, traditional: traditional)
        }
        precondition(lookup("").isEmpty)
        precondition(lookup("nihao").first == Suggestion(text: "你好", consumed: 5))
        precondition(lookup("nihao").contains(Suggestion(text: "你", consumed: 2)))
        precondition(lookup("zhongguo", traditional: true).first?.text == "中國")
        precondition(lookup("jintiantianqi").first?.text == "今天天气")
        precondition(lookup("wei").first?.text == "为")
        precondition(lookup("weinihao").first?.text == "为你好")
        precondition(!lookup("zongguo").contains { $0.text == "中国" })
        precondition(lookup("zongguo", ["zh/z"]).contains { $0.text == "中国" })
        precondition(lookup("lin", ["n/l"]).contains { $0.text == "您" })
        precondition(lookup("pin", ["in/ing"]).contains { $0.text == "平" })
        precondition(lookup("shi").count > 5)
        var keyboard = [Character: CGPoint]()
        for (y, row) in ["qwertyuiop", "asdfghjkl", "zxcvbnm"].enumerated() {
            for (x, key) in row.enumerated() {
                keyboard[key] = CGPoint(x: x * 50 + y * 13, y: y * 44)
            }
        }
        for (word, chinese) in [("hello", false), ("nihao", true)] {
            let points = word.compactMap { keyboard[$0] }
            let results = lexicon.glide(
                path: points, ends: String(word.first!) + String(word.last!),
                centers: keyboard, chinese: chinese)
            precondition(results.first == word)
        }
        let wide = CGSize(width: 89, height: 31)
        precondition(GlideGesture.started(from: .zero, to: CGPoint(x: 4, y: 33), key: wide))
        precondition(!GlideGesture.started(from: .zero, to: CGPoint(x: 6, y: 4), key: wide))
        precondition(GlideGesture.endpoint(CGPoint(x: 46, y: 0), centers: ["n": .zero], key: wide) == "n")
        precondition(GlideGesture.endpoint(CGPoint(x: 46, y: 65), centers: ["n": .zero], key: wide) == nil)
        let screen = CGSize(width: 800, height: 600)
        precondition(
            KeyboardGeometry.fit(CGSize(width: 638, height: 372), in: screen) == CGSize(width: 638, height: 372))
        precondition(
            KeyboardGeometry.fit(CGSize(width: 1050, height: 200), in: screen) == CGSize(width: 800, height: 240))
        let display = CGRect(x: -800, y: 30, width: 800, height: 600)
        for y in [40, 200, 360] {
            let keyboard = CGRect(x: -752, y: y, width: 630, height: 240)
            let grip = KeyboardGeometry.gripFrame(for: keyboard, in: display)
            precondition(display.contains(grip) && grip.midX == keyboard.midX)
            precondition(y <= 200 ? grip.minY == keyboard.maxY : grip.maxY == keyboard.minY)
        }
        let start = CGRect(x: -730, y: 150, width: 600, height: 320)
        for corner in KeyboardGeometry.Corner.allCases {
            for d in [-500, -30, 0, 30, 500] {
                let delta = CGPoint(x: corner.left ? -d : d, y: corner.top ? d : -d)
                let rect = KeyboardGeometry.resized(start, corner: corner, delta: delta, in: display)
                precondition(display.contains(rect))
                precondition(rect.width >= 530 && rect.height >= 240)
                precondition(corner.left ? rect.maxX == start.maxX : rect.minX == start.minX)
                precondition(corner.top ? rect.minY == start.minY : rect.maxY == start.maxY)
                if abs(d) <= 30 {
                    precondition(rect.width == 600 + CGFloat(d) && rect.height == 320 + CGFloat(d))
                }
            }
        }
        var prefs = Preferences()
        precondition(TypingMode.resolve(id: "com.apple.inputmethod.SCIM.ITABC", language: "zh-Hans") == .pinyin)
        precondition(TypingMode.resolve(id: "com.apple.keylayout.ABC", language: "en") == .english)
        precondition(TypingMode.resolve(id: "com.apple.inputmethod.SCIM.Wubi", language: "zh-Hans") == .system)
        prefs.board = .touch
        precondition(prefs.supportsGlide)
        prefs.board = .digits
        precondition(!prefs.supportsGlide && prefs.letters == .touch)
        prefs.board = .full
        precondition(prefs.supportsGlide)
        let shortcut = Shortcut(name: "另存", key: "S", shift: true)
        prefs.shortcuts.append(shortcut)
        prefs.order.insert(shortcut.id, at: 0)
        let data = try JSONEncoder().encode(prefs)
        let copy = try JSONDecoder().decode(Preferences.self, from: data)
        precondition(copy == prefs && copy.shortcuts.first?.flags == [.maskCommand, .maskShift])

        // CapsLockTracker (iDroid #5458): drop held/repeated downs, sync system Caps Lock, avoid double-Shift.
        var caps = CapsLockTracker()
        precondition(!caps.effectiveOn)
        precondition(caps.pressDown(isRepeat: false) && caps.virtualOn && caps.effectiveOn)
        precondition(!caps.pressDown(isRepeat: true) && caps.virtualOn)   // held repeat dropped
        precondition(!caps.pressDown(isRepeat: false) && caps.virtualOn)  // duplicate down before release dropped
        caps.release()
        precondition(caps.shouldInsertShiftForLetter(explicitShift: false, hasShortcutModifier: false))
        precondition(!caps.shouldInsertShiftForLetter(explicitShift: true, hasShortcutModifier: false))
        precondition(!caps.shouldInsertShiftForLetter(explicitShift: false, hasShortcutModifier: true))
        // Physical keyboard turns system Caps Lock ON: do NOT double-insert Shift.
        _ = caps.syncSystemCapsLock(true)
        precondition(caps.effectiveOn && !caps.shouldInsertShiftForLetter(explicitShift: false, hasShortcutModifier: false))
        // Physical keyboard turns system Caps Lock OFF: clears latch cleanly so LED turns off.
        precondition(caps.syncSystemCapsLock(false) && !caps.effectiveOn && !caps.virtualOn)

        // UnicodeTextChunker (iDroid #2850/#5291): CRLF normalization, 16-unit chunking, surrogate pair safety.
        precondition(UnicodeTextChunker.chunks(of: "").isEmpty)
        let crlf = UnicodeTextChunker.chunks(of: "a\r\nb\r\n")
        precondition(crlf.count == 1 && String(utf16CodeUnits: crlf[0], count: crlf[0].count) == "a\nb\n")
        let emojiRun = String(repeating: "😀", count: 10) // 20 UTF-16 code units (10 surrogate pairs)
        let emojiChunks = UnicodeTextChunker.chunks(of: emojiRun, maxUnits: 5) // odd limit must not split pair!
        precondition(emojiChunks.allSatisfy { $0.count == 4 }) // 2 emojis = 4 units per chunk
        let rebuilt = emojiChunks.map { String(utf16CodeUnits: $0, count: $0.count) }.joined()
        precondition(rebuilt == emojiRun)
        print("PASS: composition, fuzzy input, script, glide, layout, preferences, CapsLockTracker, and UnicodeTextChunker")
    }
}
