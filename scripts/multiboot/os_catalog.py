# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Machine-readable 5-OS coexistence catalog, maturity tiers, and TB322FC hardware contracts.

Every feasibility tier, GPT Type GUID, and hardware blocker recorded here is
backed by first-hand source verification across:
  - boards/elden/board.toml (LUN0 sda1..sda15 protected LBA 6..5,972,391)
  - onepluspad-2pro-macos (Stage 0, BootHandoff.h, UiPicker.c, uefi-erhai.patch)
  - elden-linux (mainline SM8750 Linux 7.3/7.4+ & UEFI card1/ramoops contracts)
  - unixnu-elden (iPadOS 17.7.11 21H461 experimental UniXNU port on TB322FC)
"""
from __future__ import annotations

from dataclasses import dataclass

# Canonical GPT Type GUIDs (RFC 4122 uppercase strings)
GUID_EFI_SYSTEM = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
GUID_ANDROID_USERDATA = "1B81E7E6-F50D-419B-A739-2AEEF8DA3335"
GUID_LINUX_FS = "0FC63DAF-8483-4772-8E79-3D69D8477DE4"
GUID_APPLE_APFS = "7C3457EF-0000-11AA-AA11-00306543ECAC"
# Exact BOOT_GUARD_PART_TYPE from boot/guard/boot_guard.h & firmware/ufs-loader/EspVolume.c
GUID_MACOS_NVRAM = "7E0056A9-C6BC-4A77-BDBA-D5535F1C827B"
GUID_MS_RESERVED = "E3C9E316-0B5C-4DB8-817D-F92DF00215AE"
# WARNING (Pitfall #115 / Issue #31): Stock TB322FC uefi_a (SPSSDxe.efi::SPSSLib_BuildLoadCfg)
# loads \image\spss via PILDxe.efi::MountFatPartition filtering solely by PartitionType == 0700
# (with empty PartiLabel & PartiRootGuid) and enforcing MaxHandles == 1 (cmp w8, #1).
# Active LUN4 modem_a is the ONLY stock 0700 partition on the tablet; creating ANY 0700 partition
# on LUN0 causes SPSSDxe to fail (EFI_NOT_FOUND) and stock Android to panic with
# `188101c.remoteproc-spss` auth and reset failed. NEVER use GUID_MS_BASIC_DATA for shared_data!
GUID_MS_BASIC_DATA = "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"

TIER_PRODUCTION = "tier1_production"
TIER_EXPERIMENTAL = "tier2_experimental"
TIER_RESEARCH = "tier3_research"

TIER_LABELS = {
    TIER_PRODUCTION: "Tier 1 — Production-Ready (Daily-Drivable, Locked-BL Compatible)",
    TIER_EXPERIMENTAL: "Tier 2 — Experimental / Developer (Boots on TB322FC, Incomplete Peripherals)",
    TIER_RESEARCH: "Tier 3 — Pre-Alpha / Research (Partition/Chainload Ready; Hard Upstream Blockers)",
}

# Canonical display & menu ordering
OS_ORDER = ("macos", "linux", "android", "ipados", "windows")


@dataclass(frozen=True)
class OsTarget:
    id: str
    display_name: str
    tier: str
    boot_mechanism: str
    locked_bl_supported: bool
    min_gib: int
    recommended_gib_512: int
    recommended_gib_256: int
    partition_names: tuple[str, ...]
    gpt_type_guid: str
    unixnu_entry_type: str
    summary: str
    prerequisites: tuple[str, ...]
    known_blockers: tuple[str, ...]


OS_CATALOG: dict[str, OsTarget] = {
    "android": OsTarget(
        id="android",
        display_name="Android (ZUXOS)",
        tier=TIER_PRODUCTION,
        boot_mechanism="Stage 0 in boot_a jumps directly to embedded stock Android GKI v4 kernel",
        locked_bl_supported=True,
        min_gib=16,
        recommended_gib_512=128,
        recommended_gib_256=64,
        partition_names=("userdata",),
        gpt_type_guid=GUID_ANDROID_USERDATA,
        unixnu_entry_type="action",
        summary=(
            "Stock Lenovo ZUXOS 15 (.096/.073) or ZUXOS 16 (.259/.358 with LUN4 testkey chain). "
            "Preserves off-mode charger, recovery, and one-shot SDAM2 switching."
        ),
        prerequisites=(
            "Stock TB322FC boot_a.img (34.77 MiB GKI v4 uncompressed ARM64 Image) for Stage 0 hooking",
            "Format/wipe shrunken userdata in Android Recovery once after initial GPT carve (FBE footer moves)",
        ),
        known_blockers=(),
    ),
    "macos": OsTarget(
        id="macos",
        display_name="macOS 27.3",
        tier=TIER_PRODUCTION,
        boot_mechanism="UniXNU.efi -> linked DarwinLoader -> /EFI/DARWIN/BOOT.BIN (+ BOOT.PREV.BIN guard)",
        locked_bl_supported=True,
        min_gib=64,
        recommended_gib_512=200,
        recommended_gib_256=128,
        partition_names=("macos",),
        gpt_type_guid=GUID_APPLE_APFS,
        unixnu_entry_type="xnu",
        summary=(
            "Native EL1 4K-page XNU macOS 27.3 (Mac17,11) with Adreno 830 TurnipMetal, "
            "60-165 Hz DPU UBWC, NT36536 touch/AP501U pen, WCN7851 Wi-Fi 6/BT 6, dual AW88461 audio, "
            "dual cameras, DP Alt-Mode, and s2idle state=3."
        ),
        prerequisites=(
            "10 locally extracted TB322FC stock firmware files (vendor_a + modem_a)",
            "macos_esp (1 GiB EF00 FAT32) + macos_nvram (8 MiB 7E0056A9-...) + macos (>= 64 GiB APFS)",
        ),
        known_blockers=(),
    ),
    "linux": OsTarget(
        id="linux",
        display_name="Linux (elden-linux)",
        tier=TIER_PRODUCTION,
        boot_mechanism="UniXNU.efi + Ext4Dxe.efi -> Linux EFI Stub + ABL FDT transplant (/boot/elden/*)",
        locked_bl_supported=True,
        min_gib=32,
        recommended_gib_512=96,
        recommended_gib_256=56,
        partition_names=("linux_rootfs",),
        gpt_type_guid=GUID_LINUX_FS,
        unixnu_entry_type="linux",
        summary=(
            "Mainline Linux 7.3/7.4+ (Debian/Ubuntu/Phosh/ArmadaOS arm64) with Freedreno/Mesa Adreno 830, "
            "Wi-Fi/BT, AudioReach, sensors, and Waydroid/droidloom. Booting via UniXNU EFI Stub works on "
            "Route 1 locked BL without burning slot _b."
        ),
        prerequisites=(
            "Mainline SM8750/elden kernel built with CONFIG_EFI=y + CONFIG_EFI_STUB=y and pstore-initrd guard",
            "All 4 files present on linux_rootfs: /boot/elden/{vmlinuz,initrd.img,dtb,cmdline}",
            "Install elden-linux-boot-healthy.service (runs boot-switch clear-attempts) to satisfy macos_nvram guard",
        ),
        known_blockers=(
            "Under UEFI boot, efifb claims /dev/dri/card0 so drm/msm binds as /dev/dri/card1 (avoid hardcoding card0)",
            "Gunyah hypervisor holds EL2 (no KVM); virtualization relies on containers/FEX/Box64 rather than KVM",
        ),
    ),
    "ipados": OsTarget(
        id="ipados",
        display_name="iPadOS (UniXNU-elden)",
        tier=TIER_EXPERIMENTAL,
        boot_mechanism="UniXNU.efi -> type='efi' chainload -> /EFI/IPADOS/UniXNU-iPadOS.efi (DarwinBoot.efi)",
        locked_bl_supported=True,
        min_gib=32,
        recommended_gib_512=64,
        recommended_gib_256=48,
        partition_names=("ipados",),
        gpt_type_guid=GUID_APPLE_APFS,
        unixnu_entry_type="efi",
        summary=(
            "Experimental bare-metal iPadOS 17.7.11 (21H461) / UniXNU iPadOS 26/27 bring-up (refs/unixnu-elden). "
            "Isolated on its own LUN0 partition and chainloaded via UEFI so it cannot collide with macOS BOOT.BIN."
        ),
        prerequisites=(
            "Locally assembled UniXNU-elden iPadOS EFI loader & unpacked sidecars under /EFI/IPADOS/",
            "User-supplied iPadOS IPSW/system root & locally extracted TB322FC firmware",
        ),
        known_blockers=(
            "Experimental maturity: full GPU GUI display publication, speakers, and s2idle are not daily-driver ready",
            "unixnu-elden Stage 3 persistent Data driver must be pointed at the carved 'ipados' partition LBA/label",
            "BootHandoff.h intentionally excludes custom IDs from automatic fallback boot (manual selection required)",
        ),
    ),
    "windows": OsTarget(
        id="windows",
        display_name="Windows 11 ARM64 (WOA)",
        tier=TIER_RESEARCH,
        boot_mechanism="UniXNU.efi -> type='efi' chainload -> ACPI-enabled UEFI / EFI/Microsoft/Boot/bootmgfw.efi",
        locked_bl_supported=False,
        min_gib=64,
        recommended_gib_512=96,
        recommended_gib_256=64,
        partition_names=("windows_msr", "windows"),
        gpt_type_guid=GUID_MS_BASIC_DATA,
        unixnu_entry_type="efi",
        summary=(
            "Research/pre-alpha slot reservation & UEFI chainload scaffolding for Windows 11 ARM64 (WOA) on SM8750. "
            "NOT daily-drivable today; use Wine/CrossOver on macOS or FEX/Box64+Proton on Linux for Windows apps."
        ),
        prerequisites=(
            "Dedicated ACPI-enabled SM8750 Project Mu / Silicium UEFI FD (AcpiTableDxe + TB322FC DSDT/MADT/GTDT/FADT)",
            "Unsigned driver test-signing (bcdedit /set testsigning on) and SM8750 Windows drivers (PEP/UFS/WDDM)",
        ),
        known_blockers=(
            "HARD BLOCKER #1: Current erhai-esp.fd comments out AcpiTableDxe.inf/AcpiPlatformDxe.inf/AcpiTables.inf "
            "(uefi-erhai.patch:1300-1302); Windows ARM64 strictly requires UEFI ACPI and cannot boot from DTB",
            "HARD BLOCKER #2: No public Qualcomm SM8750 mobile Windows PEP (power engine -> idle crash/watchdog reset), "
            "Adreno 830 mobile WDDM GPU driver, UFS+SMMU under Gunyah EL2, NT36536 touch, WCN7851 Wi-Fi, or AW88461 audio drivers",
            "HARD BLOCKER #3: Community SM8750 WOA efforts (Project-Silicium/Mu-Aloha/SunUEFI) are currently pre-shell / WinPE R&D only",
            "HARD BLOCKER #4 (Pitfall #115 / Issue #31): Assigning 0700 (EBD0A0A2-...) to a LUN0 Windows partition duplicates active LUN4 modem_a's unique 0700 Type GUID, causing stock uefi_a SPSSDxe/PILDxe (MaxHandles==1) to fail and stock Android to panic on 188101c.remoteproc-spss",
        ),
    ),
}

# Predefined multi-OS combinations (presets)
PRESETS: dict[str, dict] = {
    "android-macos": {
        "systems": ("macos", "android"),
        "default": "macos",
        "description": "Production dual-boot: macOS 27.3 + Stock Android (ZUXOS) on locked or unlocked BL",
    },
    "linux-macos": {
        "systems": ("macos", "linux"),
        "default": "macos",
        "description": "Production dual-boot: macOS 27.3 + Mainline Linux (elden-linux) via UniXNU + Ext4Dxe",
    },
    "android-linux": {
        "systems": ("linux", "android"),
        "default": "linux",
        "description": "Production dual-boot: Mainline Linux (elden-linux) + Stock Android without burning slot _b",
    },
    "android-linux-macos": {
        "systems": ("macos", "linux", "android"),
        "default": "macos",
        "description": "Recommended production triple-boot: macOS 27.3 + Mainline Linux + Stock Android (Locked-BL safe)",
    },
    "android-linux-macos-ipados": {
        "systems": ("macos", "linux", "android", "ipados"),
        "default": "macos",
        "description": "Developer quad-boot: Tier-1 triple-boot + experimental UniXNU-elden iPadOS slot",
    },
    "all-5os-lab": {
        "systems": ("macos", "linux", "android", "ipados", "windows"),
        "default": "macos",
        "description": "5-OS R&D lab layout (512 GB recommended): Tier-1 triple-boot + iPadOS (Tier 2) + WOA slot (Tier 3)",
    },
}


def normalize_systems(
    systems: list[str] | tuple[str, ...],
    *,
    allow_experimental: bool = False,
    allow_research: bool = False,
) -> tuple[str, ...]:
    """Validate, deduplicate, tier-gate, and canonically order requested OS IDs."""
    seen: set[str] = set()
    for raw in systems:
        sid = raw.strip().lower()
        if sid == "ubuntu":
            sid = "linux"
        elif sid in ("win", "win11", "woa"):
            sid = "windows"
        elif sid == "ios":
            sid = "ipados"
        if sid not in OS_CATALOG:
            raise ValueError(f"Unknown OS target {raw!r}; supported: {', '.join(OS_ORDER)}")
        if sid in seen:
            raise ValueError(f"Duplicate OS target {sid!r}")
        target = OS_CATALOG[sid]
        if target.tier == TIER_EXPERIMENTAL and not allow_experimental:
            raise ValueError(
                f"OS target '{sid}' is {TIER_LABELS[TIER_EXPERIMENTAL]}. "
                "Pass --allow-experimental to explicitly opt in."
            )
        if target.tier == TIER_RESEARCH and not allow_research:
            raise ValueError(
                f"OS target '{sid}' is {TIER_LABELS[TIER_RESEARCH]} with hard upstream blockers "
                f"({target.known_blockers[0]}). Pass --allow-research to reserve partition & chainload scaffolding."
            )
        seen.add(sid)
    if not seen:
        raise ValueError("At least one OS target must be selected")
    return tuple(s for s in OS_ORDER if s in seen)


def format_matrix_markdown() -> str:
    """Render a concise human-readable feasibility summary table."""
    lines = [
        "TB322FC (Lenovo Legion Y700 Gen 4 / SM8750P) 5-OS Coexistence Matrix",
        "====================================================================",
        "",
        f"{'OS':<24} {'Tier':<16} {'Locked-BL':<10} {'Min GiB':<8} {'GPT Partition(s)'}",
        "-" * 88,
    ]
    short_tier = {
        TIER_PRODUCTION: "Tier 1 (Prod)",
        TIER_EXPERIMENTAL: "Tier 2 (Exp)",
        TIER_RESEARCH: "Tier 3 (R&D)",
    }
    for sid in OS_ORDER:
        t = OS_CATALOG[sid]
        parts = ", ".join(t.partition_names)
        lbl = "YES" if t.locked_bl_supported else "NO*"
        lines.append(f"{t.display_name:<24} {short_tier[t.tier]:<16} {lbl:<10} {t.min_gib:<8} {parts}")
    lines.append("")
    lines.append("* Windows 11 ARM64 has hard upstream blockers (no AcpiTableDxe in erhai-esp.fd; no SM8750 PEP/WDDM drivers).")
    lines.append("  All Tier 1 combinations (Android + macOS + Mainline Linux) share a single 96 MiB GKI v4 boot_a on Locked BL.")
    return "\n".join(lines)
