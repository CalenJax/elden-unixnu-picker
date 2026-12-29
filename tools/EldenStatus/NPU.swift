// SPDX-License-Identifier: BSD-2-Clause-Patent
import AppKit
import Darwin

// The daemon is authoritative. No preference survives restart or arms a
// device at login. A missing or older system component is a normal state.
struct NPUState: Sendable {
    let code: String
    let panels: UInt32
    var enabled: Bool { code == "1" }
    var available: Bool { ["0", "1", "E"].contains(code) }
    var detail: String {
        switch code {
        case "1": return "已开启 · \(panels) 次计算"
        case "0": return "已关闭"
        case "E": return "启动或计算失败，已关闭"
        case "X": return "系统不支持或未就绪"
        default: return "服务未连接"
        }
    }

    static func request(_ action: String) -> Self {
        let unknown = Self(code: "-", panels: 0)
        guard ["?", "0", "1"].contains(action), var op = action.utf8.first else { return unknown }
        let fd = socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else { return unknown }
        defer { close(fd) }
        var timeout = timeval(tv_sec: 12, tv_usec: 0)
        var flag: Int32 = 1
        guard setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &flag, socklen_t(MemoryLayout.size(ofValue: flag))) == 0,
              setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, socklen_t(MemoryLayout.size(ofValue: timeout))) == 0,
              setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, socklen_t(MemoryLayout.size(ofValue: timeout))) == 0 else { return unknown }
        var addr = sockaddr_un()
        addr.sun_len = UInt8(MemoryLayout<sockaddr_un>.size)
        addr.sun_family = sa_family_t(AF_UNIX)
        let path = "/var/run/elden-npu-control-v1.sock".utf8
        withUnsafeMutableBytes(of: &addr.sun_path) { $0.copyBytes(from: path) }
        let connected = withUnsafePointer(to: &addr) { p in
            p.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
        }
        var uid: uid_t = 1
        var gid: gid_t = 1
        guard connected == 0, getpeereid(fd, &uid, &gid) == 0, uid == 0,
              send(fd, &op, 1, 0) == 1 else { return unknown }
        var line = [UInt8]()
        var byte: UInt8 = 0
        while line.count < 32 && recv(fd, &byte, 1, 0) == 1 {
            if byte == 10 {
                let fields = String(decoding: line, as: UTF8.self).split(separator: " ")
                guard fields.count == 2, let count = UInt32(fields[1]) else { return unknown }
                return Self(code: String(fields[0]), panels: count)
            }
            line.append(byte)
        }
        return unknown
    }
}

@MainActor
final class NPUControl: NSObject {
    let toggle = NSSwitch()
    let note = NSTextField(labelWithString: "正在检查…")
    private var busy = false
    private var pending: String?

    override init() {
        super.init()
        toggle.isEnabled = false
        toggle.setAccessibilityLabel("实验性 NPU 加速")
        toggle.toolTip = "仅支持部分 Metal 矩阵运算。重启后默认关闭。"
        toggle.target = self
        toggle.action = #selector(changed)
        note.font = .systemFont(ofSize: 11.5)
        note.textColor = .secondaryLabelColor
        note.lineBreakMode = .byTruncatingTail
        note.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
    }

    @objc private func changed() {
        update(toggle.state == .on ? "1" : "0")
    }

    func update(_ action: String = "?") {
        if busy {
            if action != "?" { pending = action; toggle.isEnabled = false }
            return
        }
        busy = true
        if action != "?" {
            toggle.isEnabled = false
            note.stringValue = action == "1" ? "正在自检…" : "正在结束计算…"
        }
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let state = NPUState.request(action)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.toggle.state = state.enabled ? .on : .off
                self.toggle.isEnabled = state.available
                self.note.stringValue = state.detail
                self.busy = false
                if let next = self.pending {
                    self.pending = nil
                    self.update(next)
                }
            }
        }
    }
}
