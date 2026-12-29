# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline multi-OS bundle preflight safety auditor (`doctor`) for TB322FC (elden).

Independently verifies every redline invariant across a staged multi-OS bundle:
  1. Primary/Backup LUN0 GPT integrity (`24,576 B` LBA 0..5, `20,480 B` backup,
     CRC32 valid, `sda1..sda15` byte-exact match against `boards/elden/board.toml`).
  2. `macos_esp` `LBA >= 6,000,000` and strict `EF00` uniqueness.
  3. `macos_nvram` exact 8 MiB and exact `7E0056A9-C6BC-4A77-BDBA-D5535F1C827B` GUID.
  4. All `*.xml` qdl flash descriptors: `4096 B` sectors, `file_sector_offset="0"`,
     zero overlap with protected `LBA 6..5,972,391`, and exact LBA parity with GPT.
  5. `unixnu.toml` syntax, Gunyah watchdog `fallback_timeout <= 15`, `Ext4Dxe.efi`
     presence when `linux` is enabled, `PICKER_MAX_OS` guard, and ESP file checks.
  6. Hooked `boot_a` GKI v4 compliance, Pitfall #71 ramoops gate, `STAGE0-META-V1`
     address parity, AVB footer verification, and `have_android == 1` cross-check
     whenever `android` is listed in `unixnu.toml`.
  7. `macos_nvram.img` exact 8 MiB size and `linux_kit/` completeness when `linux`
     is configured.
"""
from __future__ import annotations

import hashlib
import json
import xml.etree.ElementTree as ET
from pathlib import Path

from .boot_hook_elden import DEFAULT_BOARD_TOML, inspect_elden_boot_image
from .esp_packager import MIN_LENOVO_TOUCH_FW_BYTES, OPLUS_TOUCH_FW_SHA256_BANNED
from .gpt_planner import (
    BACKUP_GPT_BYTES,
    MIN_ESP_START_LBA,
    PRIMARY_GPT_BYTES,
    PROTECTED_FIRST_LBA,
    PROTECTED_LAST_LBA,
    SECTOR_SIZE,
    inspect_lun0_gpt,
)
from .menu_builder import validate_unixnu_toml
from .os_catalog import GUID_EFI_SYSTEM, GUID_MACOS_NVRAM, GUID_MS_BASIC_DATA

# User-supplied local payloads that may legitimately be added in a later step when staging a template bundle
USER_SUPPLIED_ESP_PATHS = frozenset({
    "/EFI/DARWIN/BOOT.BIN",
    "/EFI/IPADOS/UniXNU-iPadOS.efi",
    "/EFI/Microsoft/Boot/bootmgfw.efi",
    "/EFI/elden-installer/Image",
    "/EFI/elden-installer/initramfs.img",
    "/EFI/elden-installer/elden.dtb",
    "/EFI/elden-installer/cmdline",
})


def _audit_qdl_xml(xml_path: Path, layout: dict) -> list[str]:
    errs: list[str] = []
    try:
        root = ET.parse(xml_path).getroot()
    except ET.ParseError as exc:
        return [f"{xml_path.name}: XML parse error: {exc}"]

    by_name = layout.get("by_name", {})
    ba = layout.get("boot_a", {})
    bak_start = layout.get("backup_gpt_start_lba")
    bak_cnt = layout.get("backup_gpt_num_sectors")

    progs = root.findall("program")
    if not progs:
        return [f"{xml_path.name}: contains no <program> elements"]

    for idx, elem in enumerate(progs, 1):
        a = elem.attrib
        label = a.get("label", "")
        lun = int(a.get("physical_partition_number", "-1"))
        start = int(a.get("start_sector", "-1"))
        count = int(a.get("num_partition_sectors", "0"))
        sec_sz = int(a.get("SECTOR_SIZE_IN_BYTES", "0"))
        fso = a.get("file_sector_offset")
        end_incl = start + count - 1

        if sec_sz != SECTOR_SIZE:
            errs.append(f"{xml_path.name} #{idx} ({label}): SECTOR_SIZE_IN_BYTES={sec_sz} != {SECTOR_SIZE}")
        if fso is None:
            errs.append(f"{xml_path.name} #{idx} ({label}): missing file_sector_offset attribute")
        if lun == 0 and count > 0 and not (end_incl < PROTECTED_FIRST_LBA or start > PROTECTED_LAST_LBA):
            errs.append(
                f"REDLINE VIOLATION in {xml_path.name} #{idx} ({label}): writes LUN0 [{start}..{end_incl}] "
                f"overlapping protected sda1..sda15 [{PROTECTED_FIRST_LBA}..{PROTECTED_LAST_LBA}]"
            )
        if label == "PrimaryGPT":
            if lun != 0 or start != 0 or count != 6:
                errs.append(f"{xml_path.name} #{idx}: PrimaryGPT must be LUN0 0+6 (got LUN{lun} {start}+{count})")
        elif label == "BackupGPT":
            if lun != 0 or start != bak_start or count != bak_cnt:
                errs.append(
                    f"{xml_path.name} #{idx}: BackupGPT mismatch (got LUN{lun} {start}+{count}, expected LUN0 {bak_start}+{bak_cnt})"
                )
        elif label in ("boot_a", "boot_b"):
            expected_boot_lbl = ba.get("label", "boot_a")
            if label != expected_boot_lbl or lun != ba.get("lun") or start != ba.get("start_sector") or count != ba.get("num_sectors"):
                errs.append(f"{xml_path.name} #{idx}: {label} LBA mismatch")
        elif label in by_name:
            spec = by_name[label]
            if lun != spec.get("lun", 0) or start != spec["start_sector"] or count != spec["num_sectors"]:
                errs.append(
                    f"{xml_path.name} #{idx} ({label}): mismatch LUN{lun} {start}+{count} != "
                    f"layout LUN{spec.get('lun', 0)} {spec['start_sector']}+{spec['num_sectors']}"
                )
        else:
            errs.append(f"{xml_path.name} #{idx}: target label '{label}' not in carved layout_summary.json")
    return errs


def audit_multiboot_bundle(
    bundle_dir: Path,
    *,
    board_toml: Path = DEFAULT_BOARD_TOML,
    gop_toml: Path | None = None,
    require_user_payloads: bool = False,
) -> dict:
    """Run all offline safety and consistency checks on a staged multi-OS bundle directory."""
    errors: list[str] = []
    warnings: list[str] = []
    checks: list[dict] = []

    def record(name: str, ok: bool, detail: str) -> None:
        checks.append({"check": name, "passed": ok, "detail": detail})
        if not ok:
            errors.append(f"[{name}] {detail}")

    # 1. layout_summary.json
    layout_path = bundle_dir / "layout_summary.json"
    layout: dict | None = None
    if not layout_path.is_file():
        record("layout_summary", False, f"Missing {layout_path}")
    else:
        try:
            layout = json.loads(layout_path.read_text(encoding="utf-8"))
            record("layout_summary", True, f"systems={layout.get('systems')} sku={layout.get('sku_guess')}")
        except Exception as exc:
            record("layout_summary", False, f"Invalid JSON: {exc}")

    # 2. Primary & Backup GPT
    pri_path = bundle_dir / "gpt0_multiboot_primary.bin"
    bak_path = bundle_dir / "gpt0_multiboot_backup.bin"
    if not pri_path.is_file():
        record("gpt_primary", False, f"Missing {pri_path}")
    else:
        pri_bytes = pri_path.read_bytes()
        if len(pri_bytes) != PRIMARY_GPT_BYTES:
            record("gpt_primary_size", False, f"{len(pri_bytes)} B != exact {PRIMARY_GPT_BYTES} B (LBA 0..5)")
        else:
            try:
                ginfo = inspect_lun0_gpt(pri_bytes, board_toml=board_toml)
                ef00 = [p["name"] for p in ginfo["partitions"] if p["type_guid"] == GUID_EFI_SYSTEM]
                if ef00 != ["macos_esp"]:
                    record("gpt_ef00_unique", False, f"EF00 partitions={ef00} (must be ['macos_esp'] only)")
                else:
                    record("gpt_ef00_unique", True, "Single EF00 partition = macos_esp")
                by_n = {p["name"]: p for p in ginfo["partitions"]}
                esp = by_n.get("macos_esp")
                nvr = by_n.get("macos_nvram")
                if not esp or esp["first_lba"] < MIN_ESP_START_LBA:
                    record("gpt_esp_fence", False, f"macos_esp start {esp['first_lba'] if esp else None} < {MIN_ESP_START_LBA}")
                else:
                    record("gpt_esp_fence", True, f"macos_esp starts at LBA {esp['first_lba']} (>= {MIN_ESP_START_LBA})")
                if not nvr or nvr["type_guid"] != GUID_MACOS_NVRAM or nvr["num_sectors"] != 2048:
                    record("gpt_nvram_contract", False, f"macos_nvram contract invalid: {nvr}")
                else:
                    record("gpt_nvram_contract", True, f"macos_nvram GUID={GUID_MACOS_NVRAM} 8 MiB")
                # Pitfall #115 (Issue #31): stock SPSSDxe.efi -> PILDxe.efi requires LUN4 modem_a to be the ONLY 0700 partition
                ms_basic = [p["name"] for p in ginfo["partitions"] if p["type_guid"] == GUID_MS_BASIC_DATA]
                systems_in_layout = set(layout.get("systems", [])) if layout else set()
                if not ms_basic:
                    record(
                        "gpt_no_0700_spss_conflict",
                        True,
                        "Zero LUN0 0700 (EBD0A0A2) partitions (preserves unique LUN4 modem_a for stock SPSSDxe; Pitfall #115)",
                    )
                elif ms_basic == ["windows"] and "windows" in systems_in_layout:
                    record(
                        "gpt_no_0700_spss_conflict",
                        True,
                        "Research-only 'windows' slot carries 0700 (see Android SPSSDxe coexistence warning)",
                    )
                    if "android" in systems_in_layout:
                        warnings.append(
                            "PITFALL #115 WARNING: Research 'windows' partition uses 0700 (EBD0A0A2-...), which duplicates "
                            "LUN4 modem_a and causes stock Android to panic on 188101c.remoteproc-spss (SPSSDxe/PILDxe "
                            "MaxHandles==1). Do not use 'all-5os-lab' if you need stock Android to boot!"
                        )
                else:
                    record(
                        "gpt_no_0700_spss_conflict",
                        False,
                        f"PITFALL #115: LUN0 partition(s) {ms_basic} use 0700 ({GUID_MS_BASIC_DATA}), duplicating LUN4 "
                        "modem_a and breaking stock uefi_a SPSSDxe/PILDxe (Android 188101c.remoteproc-spss CrashDump). "
                        "Use Linux Filesystem Data (0FC63DAF-8483-4772-8E79-3D69D8477DE4) for shared_data instead.",
                    )
            except ValueError as exc:
                record("gpt_primary_verify", False, str(exc))

    if not bak_path.is_file():
        record("gpt_backup", False, f"Missing {bak_path}")
    elif bak_path.stat().st_size != BACKUP_GPT_BYTES:
        record("gpt_backup", False, f"{bak_path.stat().st_size} B != exact {BACKUP_GPT_BYTES} B")
    else:
        record("gpt_backup", True, f"Exact {BACKUP_GPT_BYTES} B backup GPT")

    # 3. qdl XMLs
    xmls = sorted(bundle_dir.glob("*.xml"))
    if not xmls:
        record("qdl_xmls", False, "No qdl XML files found in bundle")
    elif layout is not None:
        xml_errs: list[str] = []
        for xp in xmls:
            xml_errs.extend(_audit_qdl_xml(xp, layout))
        if xml_errs:
            for e in xml_errs:
                record("qdl_xml", False, e)
        else:
            record("qdl_xmls", True, f"{len(xmls)} XML files verified against protected redlines & layout LBAs")

    # 4. unixnu.toml & ESP files
    esp_root = bundle_dir / "esp_root"
    toml_path = esp_root / "EFI/UniXNU/unixnu.toml"
    menu_res: dict | None = None
    if not toml_path.is_file():
        record("unixnu_toml", False, f"Missing {toml_path}")
    else:
        menu_res = validate_unixnu_toml(toml_path.read_text(encoding="utf-8"))
        warnings.extend(menu_res.get("warnings", []))
        if not menu_res["passed"]:
            for e in menu_res["errors"]:
                record("unixnu_toml", False, e)
        else:
            record("unixnu_toml", True, f"Valid multi-OS menu: os_ids={menu_res['summary']['os_ids']}")
            for req_rel in ("/EFI/BOOT/BOOTAA64.EFI", "/EFI/UniXNU/UniXNU.efi"):
                if not (esp_root / req_rel.lstrip("/")).is_file():
                    warnings.append(f"ESP missing {req_rel} (pass --prebuilt-boot or --unixnu-efi to populate)")
            for ref_path in menu_res["summary"].get("esp_referenced_paths", []):
                target = esp_root / ref_path.lstrip("/")
                if not target.is_file():
                    if ref_path in USER_SUPPLIED_ESP_PATHS and not require_user_payloads:
                        warnings.append(f"Pending user-supplied ESP payload: {ref_path}")
                    else:
                        record("esp_file_present", False, f"unixnu.toml references missing ESP file: {ref_path}")
            touch_bin = esp_root / "EFI/UniXNU/touch.bin"
            if touch_bin.is_file():
                tdata = touch_bin.read_bytes()
                tdig = hashlib.sha256(tdata).hexdigest()
                if tdig == OPLUS_TOUCH_FW_SHA256_BANNED:
                    record("esp_touch_fw", False, "EFI/UniXNU/touch.bin matches BANNED OnePlus touch firmware!")
                elif len(tdata) < MIN_LENOVO_TOUCH_FW_BYTES or len(tdata) > 524288:
                    record("esp_touch_fw", False, f"EFI/UniXNU/touch.bin size {len(tdata)} B out of TB322FC bounds")
                else:
                    record("esp_touch_fw", True, f"EFI/UniXNU/touch.bin staged ({len(tdata)} B, sha256={tdig[:12]}...)")
            elif menu_res["summary"].get("theme") == "picker":
                warnings.append("EFI/UniXNU/touch.bin not staged (boot picker will use Vol+/Vol-/Power keys; pass --touch-fw for touch)")

    # 5. macos_nvram.img
    nvram_img = bundle_dir / "macos_nvram.img"
    if nvram_img.is_file():
        if nvram_img.stat().st_size == 8 * 1024 * 1024:
            record("macos_nvram_img", True, "Exact 8 MiB zeroed/initialized NVRAM image")
        else:
            record("macos_nvram_img", False, f"macos_nvram.img is {nvram_img.stat().st_size} B (expected 8,388,608 B)")
    else:
        warnings.append("macos_nvram.img not present in bundle")

    # 6. Hooked boot_a inspection & Android cross-check
    boot_candidates = sorted(bundle_dir.glob("boot-elden-multiboot*.img"))
    if boot_candidates:
        bp = boot_candidates[0]
        brep = inspect_elden_boot_image(bp.read_bytes(), board_toml=board_toml, gop_toml=gop_toml)
        warnings.extend(brep.get("warnings", []))
        if not brep["passed"]:
            for e in brep["errors"]:
                record("boot_a_verify", False, f"{bp.name}: {e}")
        else:
            record(
                "boot_a_verify",
                True,
                f"{bp.name}: GKI v4 Stage 0 valid (have_android={brep['have_android']}, payload={brep['payload_bytes']} B)",
            )
            if menu_res and "android" in menu_res.get("summary", {}).get("os_ids", []) and not brep["have_android"]:
                record(
                    "boot_a_android_parity",
                    False,
                    f"unixnu.toml includes 'android' but {bp.name} has have_android=0 (re-hook with --android <stock_boot_a.img>)",
                )
            elif menu_res and "android" in menu_res.get("summary", {}).get("os_ids", []):
                record("boot_a_android_parity", True, "Android menu entry matches Stage 0 have_android=1")
    else:
        warnings.append("No hooked boot-elden-multiboot*.img found in bundle (stage with --prebuilt-boot to build it)")

    # 7. Linux kit check
    if layout and "linux" in layout.get("systems", []):
        lkit = bundle_dir / "linux_kit"
        missing = [
            f for f in ("elden-linux-prepare-boot.sh", "elden-linux-boot-healthy.service", "install-linux-boot-guard.sh")
            if not (lkit / f).is_file()
        ]
        if missing:
            record("linux_kit", False, f"Linux enabled but missing linux_kit files: {missing}")
        else:
            record("linux_kit", True, "Linux /boot/elden staging + boot-guard systemd kit present")

    return {
        "bundle_dir": str(bundle_dir),
        "passed": len(errors) == 0,
        "error_count": len(errors),
        "warning_count": len(warnings),
        "errors": errors,
        "warnings": warnings,
        "checks": checks,
    }
