// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native zero-sudo multi-OS boot switcher for EldenStatus via ErhaiBootMailbox IOKit service.
// Writes one-shot Stage 0 requests ("android" | "linux" | "menu" | "fastboot" | "none")
// directly to PMIC SDAM2 through ErhaiBootMailbox (console user privilege, no sudo required).

import Foundation
import IOKit

enum BootSwitchTarget: String, CaseIterable, Equatable {
    case android = "android"
    case linux = "linux"
    case macos = "macos"
    case menu = "menu"
    case fastboot = "fastboot"
    case none = "none"

    var label: String {
        switch self {
        case .android: return "Android"
        case .linux: return "Linux"
        case .macos: return "macOS"
        case .menu: return "启动菜单"
        case .fastboot: return "Fastboot"
        case .none: return "取消切换"
        }
    }

    var symbol: String {
        switch self {
        case .android: return "candybarphone"
        case .linux: return "terminal"
        case .macos: return "laptopcomputer"
        case .menu: return "square.grid.2x2"
        case .fastboot: return "wrench.and.screwdriver"
        case .none: return "xmark.circle"
        }
    }

    var descriptionText: String {
        switch self {
        case .android: return "原厂 Android (ZUXOS)"
        case .linux: return "Linux (elden-linux)"
        case .macos: return "macOS"
        case .menu: return "UniXNU 多系统启动菜单"
        case .fastboot: return "Fastboot 刷机模式"
        case .none: return "无待切换目标"
        }
    }
}

struct BootSwitchState: Equatable {
    let available: Bool
    let haveAndroid: Bool
    let haveLinux: Bool
    let pendingNext: BootSwitchTarget?

    static let unavailable = BootSwitchState(
        available: false,
        haveAndroid: false,
        haveLinux: false,
        pendingNext: nil
    )

    static func from(properties: [String: Any]?) -> BootSwitchState {
        guard let props = properties else { return .unavailable }
        let haveAndroid = Self.boolValue(props["have-android"])
        let haveLinux = Self.boolValue(props["have-linux"])
        let pendingRaw = (props["pending-next"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        let pending: BootSwitchTarget?
        if let raw = pendingRaw, !raw.isEmpty,
           let parsed = BootSwitchTarget(rawValue: raw),
           parsed != .none {
            pending = parsed
        } else {
            pending = nil
        }
        return BootSwitchState(
            available: true,
            haveAndroid: haveAndroid,
            haveLinux: haveLinux,
            pendingNext: pending
        )
    }

    /// Primary selectable targets shown in the EldenStatus popover.
    /// Always exposes Boot Menu when ErhaiBootMailbox is loaded so users can also reach
    /// Tier 2/3 chainloaded entries (iPadOS / Windows R&D) or recovery tools.
    var primaryTargets: [BootSwitchTarget] {
        guard available else { return [] }
        var out: [BootSwitchTarget] = []
        if haveAndroid { out.append(.android) }
        if haveLinux { out.append(.linux) }
        out.append(.menu)
        return out
    }

    var hasMultiOs: Bool {
        available && (haveAndroid || haveLinux)
    }

    var summaryNote: String {
        guard available else { return "当前内核未启用多系统切换服务" }
        if let pending = pendingNext {
            return "下次重启将进入 \(pending.descriptionText)"
        }
        if haveAndroid && haveLinux {
            return "已就绪：Android · Linux · 启动菜单"
        }
        if haveAndroid {
            return "已就绪：Android · 启动菜单"
        }
        if haveLinux {
            return "已就绪：Linux · 启动菜单"
        }
        return "可一键重启进入 UniXNU 启动菜单"
    }

    func canRequest(_ target: BootSwitchTarget) -> Bool {
        guard available else { return false }
        switch target {
        case .android: return haveAndroid
        case .linux: return haveLinux
        case .macos, .menu, .fastboot, .none: return true
        }
    }

    private static func boolValue(_ raw: Any?) -> Bool {
        if let b = raw as? Bool { return b }
        if let n = raw as? NSNumber { return n.int64Value != 0 }
        return false
    }
}

enum BootSwitchBackend {
    static let serviceClass = "ErhaiBootMailbox"

    static func readState() -> BootSwitchState {
        guard let matching = IOServiceMatching(serviceClass) else { return .unavailable }
        let service = IOServiceGetMatchingService(kIOMainPortDefault, matching)
        guard service != IO_OBJECT_NULL else { return .unavailable }
        defer { IOObjectRelease(service) }
        var propsRef: Unmanaged<CFMutableDictionary>?
        guard IORegistryEntryCreateCFProperties(service, &propsRef, kCFAllocatorDefault, 0) == KERN_SUCCESS,
              let dict = propsRef?.takeRetainedValue() as? [String: Any] else {
            return .unavailable
        }
        return BootSwitchState.from(properties: dict)
    }

    @discardableResult
    static func requestNext(_ target: BootSwitchTarget) -> Bool {
        guard let matching = IOServiceMatching(serviceClass) else { return false }
        let service = IOServiceGetMatchingService(kIOMainPortDefault, matching)
        guard service != IO_OBJECT_NULL else { return false }
        defer { IOObjectRelease(service) }
        let dict: NSDictionary = ["request-next": target.rawValue]
        return IORegistryEntrySetCFProperties(service, dict) == KERN_SUCCESS
    }
}
