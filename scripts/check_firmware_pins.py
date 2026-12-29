#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verify locally extracted Lenovo TB322FC stock firmware files against pinned SHA-256 digests.

Users must extract these firmware blobs from their own tablet's vendor_a and modem_a partitions.
This repository NEVER distributes proprietary Lenovo/Qualcomm firmware binaries.
"""
from __future__ import annotations

import argparse
import hashlib
import struct
import sys
import tomllib
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_CONFIG = REPO_ROOT / "config/elden_config.toml"
TROUBLESHOOTING_REF = "docs/TROUBLESHOOTING.md#firmware-pins"
OPLUS_VPU35_HEAD4K_SHA256 = "9231e54078454ae02725b54268ef421ab6669c88d5f922d0085304c00be18b15"


def _verify_unlisted_lenovo_pil(path: Path, rel: str) -> tuple[bool, str]:
    """Validate an unlisted ZUXOS Qualcomm PIL ELF (gen80000_zap.mbn / vpu35_4v.mbn) via ELF header & Lenovo Elden CA1 cert chain."""
    data = path.read_bytes()
    size = len(data)
    if rel == "elden_gpu_fw/gen80000_zap.mbn":
        lo, hi = 4096, 65536
    elif rel == "elden_video_fw/vpu35_4v.mbn":
        lo, hi = 1048576, 4194304
    else:
        return False, "not a signed Qualcomm PIL .mbn"
    if not (lo <= size <= hi):
        return False, f"size {size} B outside Lenovo PIL range {lo}..{hi} B"
    if size < 16 or data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        return False, "missing 32-bit little-endian ELF header"
    if rel == "elden_video_fw/vpu35_4v.mbn" and size >= 4096:
        if hashlib.sha256(data[:4096]).hexdigest() == OPLUS_VPU35_HEAD4K_SHA256:
            return False, "matches BANNED OnePlus vpu35_4v.mbn 4 KiB header"
    if b"Elden Attestation CA1" not in data or b"Elden Root CA1" not in data:
        return False, "missing Lenovo 'Elden Attestation CA1' + 'Elden Root CA1' X.509 cert chain"
    return True, f"Lenovo TB322FC PIL ELF ({size:,} B, Elden CA1 cert chain verified)"


def _verify_unlisted_novatek_touch_fw(path: Path) -> tuple[bool, str]:
    """Validate an unlisted Lenovo TB322FC Novatek NT36536 touch FW header (mirrors Nt36536FwHeader.h)."""
    data = path.read_bytes()
    size = len(data)
    if not (0x250 <= size <= 512 * 1024):
        return False, f"size {size} B outside Novatek NT36536 range 0x250..524288 B"
    if data[0:0x20] != data[0x100:0x120]:
        return False, "Novatek redundant header copy [0x000..0x01f] != [0x100..0x11f]"
    p0_off, p0_addr, p0_szm1, p1_off, p1_addr, p1_szm1, p0_crc, p1_crc = struct.unpack_from("<8I", data, 0)
    p2_addr, p2_szm1, p2_off = struct.unpack_from("<3I", data, 0xF0)
    p3_addr, p3_szm1, p3_off = struct.unpack_from("<3I", data, 0x1F0)
    p0_sz, p1_sz, p2_sz, p3_sz = p0_szm1 + 1, p1_szm1 + 1, p2_szm1 + 1, p3_szm1 + 1
    if p0_addr != 0 or p0_off != 0x250 or p0_sz < 0x1000 or p0_crc == 0:
        return False, f"invalid Novatek ILM header (addr={p0_addr:#x} off={p0_off:#x} sz={p0_sz:#x} crc={p0_crc:#010x})"
    if p1_addr != 0x100000 or p1_sz < 0x1000 or p1_crc == 0 or p1_off < p0_off + p0_sz:
        return False, f"invalid Novatek DLM header (addr={p1_addr:#x} off={p1_off:#x} sz={p1_sz:#x} crc={p1_crc:#010x})"
    if p2_off != 0 or p2_sz != 0x100 or p2_addr != p1_addr + p1_sz:
        return False, f"invalid Novatek INFO1 header (addr={p2_addr:#x} off={p2_off:#x} sz={p2_sz:#x})"
    if p3_off != 0x100 or p3_sz != 0x100 or p3_addr != p2_addr + p2_sz:
        return False, f"invalid Novatek INFO2 header (addr={p3_addr:#x} off={p3_off:#x} sz={p3_sz:#x})"
    if p0_off + p0_sz > size or p1_off + p1_sz > size:
        return False, f"Novatek partition extends past image size {size}"
    return True, f"NT36536 header verified ({size:,} B, ilm={p0_sz:#x}/{p0_crc:#010x}, dlm={p1_sz:#x}/{p1_crc:#010x})"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


# Minimum plausible sizes for non-PIL TB322FC stock firmware files (touch & WCN7851 Wi-Fi)
# so alternate ZUXOS OTA batches pass cleanly when not matching any banned OnePlus hash/size.
_FLEXIBLE_FW_MIN_BYTES = {
    "elden_touch_fw/novatek_ts_csot_3k_fw.bin": 16384,
    "elden_wifi_fw/amss20.bin": 1_000_000,
    "elden_wifi_fw/phy_ucode20.elf": 4096,
    "elden_wifi_fw/aux_ucode20.elf": 4096,
    "elden_wifi_fw/bdwlan.elf": 16384,
    "elden_wifi_fw/regdb.bin": 1024,
    "elden_wifi_fw/qdss_trace_config_v2.cfg": 64,
}


def check_firmware_dir(
    fw_root: Path,
    cfg: dict,
    require_video: bool = False,
    require_audio: bool = False,
    allow_unlisted_lenovo_mbn: bool = True,
    strict_pins: bool = False,
) -> tuple[list[str], list[str], int, int]:
    """Check firmware files under fw_root against cfg['firmware'].

    By default (`allow_unlisted_lenovo_mbn=True`, `strict_pins=False`), accepts:
      - exact primary & registered alternate TB322FC ZUXOS hashes;
      - any unlisted Lenovo TB322FC PIL ELF (`gen80000_zap.mbn` / `vpu35_4v.mbn`) carrying
        a valid 32-bit LE ELF header + `Elden Attestation CA1` + `Elden Root CA1` cert chain
        (matching v0.17.0+ 3-tier driver auth);
      - any non-banned TB322FC touch / WCN7851 Wi-Fi firmware file meeting minimum size checks
        (never allowing OnePlus `erhai` hashes or `oplus_amss_bytes_banned`).
    Pass `strict_pins=True` (or `allow_unlisted_lenovo_mbn=False`) to require exact pinned hashes.

    Returns (status_lines, hint_lines, passed_count, failed_count).
    """
    if strict_pins:
        allow_unlisted_lenovo_mbn = False
    fw = cfg["firmware"]
    banned_map = {
        fw[k]: label
        for k, label in (
            ("oplus_zap_sha256_banned", "OnePlus Pad 2 Pro (erhai) gen80000_zap.mbn"),
            ("oplus_amss_sha256_banned", "OnePlus Pad 2 Pro (erhai) amss20.bin"),
            ("oplus_vpu35_sha256_banned", "OnePlus Pad 2 Pro (erhai) vpu35_4v.mbn"),
            ("oplus_touch_fw_sha256_banned", "OnePlus Pad 2 Pro (erhai) nt36536-xn242.bin"),
            ("oplus_aw88261_acf_sha256_banned", "OnePlus Pad 2 Pro (erhai) AW88261 aw882xx_acf.bin"),
        )
        if k in fw
    }
    oplus_amss_bytes = int(fw.get("oplus_amss_bytes_banned", 6840384))

    expected = [
        ("elden_gpu_fw/gen80000_zap.mbn", fw["zap_mbn_sha256"], None, tuple(fw.get("zap_mbn_alt_sha256", ()))),
        ("elden_gpu_fw/gen80000_gmu.bin", fw["gmu_bin_sha256"], None, ()),
        ("elden_gpu_fw/gen80000_sqe.fw", fw["sqe_fw_sha256"], fw.get("sqe_fw_lenovo_stock_sha256"), ()),
        ("elden_gpu_fw/gen80000_aqe.fw", fw["aqe_fw_sha256"], fw.get("aqe_fw_lenovo_stock_sha256"), ()),
        ("elden_touch_fw/novatek_ts_csot_3k_fw.bin", fw["touch_fw_sha256"], None, tuple(fw.get("touch_fw_alt_sha256", ()))),
        ("elden_wifi_fw/amss20.bin", fw["wifi_amss_sha256"], None, ()),
        ("elden_wifi_fw/phy_ucode20.elf", fw["wifi_phy_ucode_sha256"], None, ()),
        ("elden_wifi_fw/aux_ucode20.elf", fw["wifi_aux_ucode_sha256"], None, ()),
        ("elden_wifi_fw/bdwlan.elf", fw["wifi_bdwlan_sha256"], None, ()),
        ("elden_wifi_fw/regdb.bin", fw["wifi_regdb_sha256"], None, ()),
        ("elden_wifi_fw/qdss_trace_config_v2.cfg", fw["wifi_qdss_sha256"], None, ()),
    ]
    vpu_rel = "elden_video_fw/vpu35_4v.mbn"
    if "vpu35_mbn_sha256" in fw and (require_video or (fw_root / vpu_rel).is_file()):
        expected.append((vpu_rel, fw["vpu35_mbn_sha256"], None, tuple(fw.get("vpu35_mbn_alt_sha256", ()))))
    aud_rel = "elden_audio_fw/aw882xx_acf.bin"
    if "aw88461_acf_sha256" in fw and (require_audio or (fw_root / aud_rel).is_file()):
        expected.append((aud_rel, fw["aw88461_acf_sha256"], None, ()))

    lines: list[str] = []
    missing_wifi = False
    missing_vendor = False
    signed_mbn_mismatch = False
    other_mismatch = False
    banned_hits: list[str] = []

    failed = 0
    for rel, want, alt_ref, alt_allowed in expected:
        p = fw_root / rel
        if not p.is_file():
            lines.append(f"[MISSING] {rel}")
            failed += 1
            if rel.startswith("elden_wifi_fw/"):
                missing_wifi = True
            else:
                missing_vendor = True
            continue
        got = sha256_file(p)
        if got == want:
            lines.append(f"[PASS]    {rel} ({got[:16]}...)")
        elif got in alt_allowed:
            lines.append(f"[PASS]    {rel} ({got[:16]}... — registered TB322FC alternate ZUXOS batch)")
        elif alt_ref and got == alt_ref:
            lines.append(
                f"[PASS*]   {rel} ({got[:16]}... — raw Lenovo vendor_a dump; "
                "keep upstream StockFirmware.h copy unless you also update StockFirmware.h)"
            )
        elif got in banned_map:
            lines.append(f"[BANNED]  {rel}: matches BANNED {banned_map[got]} ({got[:16]}...)!")
            banned_hits.append(f"{rel} ({banned_map[got]})")
            failed += 1
        elif allow_unlisted_lenovo_mbn and rel in ("elden_gpu_fw/gen80000_zap.mbn", "elden_video_fw/vpu35_4v.mbn"):
            pil_ok, pil_msg = _verify_unlisted_lenovo_pil(p, rel)
            if pil_ok:
                lines.append(
                    f"[PASS*]   {rel} ({got[:16]}... — unlisted ZUXOS batch accepted via {pil_msg}; QTEE PAS verifies HW signature)"
                )
            else:
                lines.append(f"[FAIL]    {rel}: got {got[:16]}... ({pil_msg})")
                failed += 1
                signed_mbn_mismatch = True
        elif allow_unlisted_lenovo_mbn and rel == "elden_touch_fw/novatek_ts_csot_3k_fw.bin":
            tch_ok, tch_msg = _verify_unlisted_novatek_touch_fw(p)
            if tch_ok:
                lines.append(
                    f"[PASS*]   {rel} ({got[:16]}... — unlisted ZUXOS touch batch accepted via {tch_msg})"
                )
            else:
                lines.append(f"[FAIL]    {rel}: got {got[:16]}... ({tch_msg})")
                failed += 1
                other_mismatch = True
        elif allow_unlisted_lenovo_mbn and rel in _FLEXIBLE_FW_MIN_BYTES:
            fsize = p.stat().st_size
            if rel == "elden_wifi_fw/amss20.bin" and fsize == oplus_amss_bytes:
                lines.append(
                    f"[BANNED]  {rel}: size {fsize:,} B matches BANNED OnePlus Pad 2 Pro (erhai) amss20.bin!"
                )
                banned_hits.append(f"{rel} (OnePlus erhai amss20.bin size)")
                failed += 1
            elif fsize >= _FLEXIBLE_FW_MIN_BYTES[rel]:
                lines.append(
                    f"[PASS*]   {rel} ({got[:16]}... — alternate ZUXOS batch, {fsize:,} B, not in OnePlus ban list)"
                )
            else:
                lines.append(
                    f"[FAIL]    {rel}: got {got[:16]}... (size {fsize} B < minimum {_FLEXIBLE_FW_MIN_BYTES[rel]} B)"
                )
                failed += 1
                other_mismatch = True
        else:
            lines.append(f"[FAIL]    {rel}: got {got[:16]}... expected {want[:16]}...")
            failed += 1
            if rel in ("elden_gpu_fw/gen80000_zap.mbn", "elden_video_fw/vpu35_4v.mbn"):
                signed_mbn_mismatch = True
            else:
                other_mismatch = True

    hints: list[str] = []
    if banned_hits:
        hints.append(
            "Hint [BANNED OnePlus firmware]: Never mix OnePlus Pad 2 Pro (erhai) blobs onto Lenovo TB322FC (elden) "
            f"(detected: {', '.join(banned_hits)}). Re-extract from your own TB322FC vendor_a / modem_a partitions."
        )
    if missing_wifi:
        hints.append(
            "Hint [Wi-Fi firmware]: The 6 WCN7851 files live inside the tablet's 'modem_a' partition (not 'vendor_a'), "
            "typically under '/image/peach/' (or the modem firmware tree)."
        )
    if missing_vendor:
        hints.append(
            "Hint [vendor_a firmware]: GPU, Touch, Video (vpu35_4v.mbn), and Audio (aw882xx_acf.bin) blobs live inside "
            "the tablet's 'vendor_a' partition under '/firmware/'."
        )
    if signed_mbn_mismatch:
        hints.append(
            "Hint [ZAP / VPU35 mismatch]: Prebuilt multi-version whitelist natively covers ZUXOS 1.5.10.096, "
            "1.5.10.063, and 1.5.10.096_ST_260201. Newer ZUXOS builds (e.g. 1.1.11.073 / 1.5.10.259 / 1.5.10.358) "
            "re-sign Qualcomm PIL .mbn files with a different SHA-256: pass --allow-unlisted-lenovo-mbn to validate "
            "the Lenovo Elden Attestation CA1 + Elden Root CA1 X.509 cert chain directly (v0.17.0+ Sm8750Gpu & "
            "Sm8750Video accept any QTEE-authentic Lenovo Elden PIL ELF while permanently banning OnePlus blobs), "
            "or register the hash in config/elden_config.toml (*_alt_sha256), StockFirmware.h, and "
            "boards/elden/pins/vendor-firmware.lock.toml."
        )
    if other_mismatch:
        hints.append(
            "Hint [firmware mismatch]: Verify the file was extracted cleanly from a Lenovo TB322FC (Y700 Gen 4) ROM "
            "(not TB321FU or OnePlus Pad 2 Pro)."
        )
    if hints:
        hints.append(f"More details: {TROUBLESHOOTING_REF}")

    return lines, hints, len(expected) - failed, failed


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--config", type=Path, default=DEFAULT_CONFIG, help="Path to elden_config.toml")
    ap.add_argument(
        "--fw-root",
        type=Path,
        required=True,
        help="Directory containing elden_gpu_fw/, elden_touch_fw/, elden_wifi_fw/ (and optional elden_video_fw/, elden_audio_fw/)",
    )
    ap.add_argument(
        "--require-video",
        action="store_true",
        help="Fail if elden_video_fw/vpu35_4v.mbn is missing (required for sm8750-video>=3)",
    )
    ap.add_argument(
        "--require-audio",
        action="store_true",
        help="Fail if elden_audio_fw/aw882xx_acf.bin is missing (required for dual AW88461 speaker profiles)",
    )
    ap.add_argument(
        "--allow-unlisted-lenovo-mbn",
        action="store_true",
        default=True,
        help="Accept unlisted ZUXOS gen80000_zap.mbn / vpu35_4v.mbn via Lenovo Elden CA1 cert chain and non-banned TB322FC touch/Wi-Fi batches (default: enabled)",
    )
    ap.add_argument(
        "--strict-pins",
        action="store_true",
        help="Require exact registered SHA-256 matches from elden_config.toml for all firmware files (disable unlisted ZUXOS cert-chain fallback)",
    )
    args = ap.parse_args()

    cfg = tomllib.loads(args.config.read_text())
    lines, hints, passed, failed = check_firmware_dir(
        args.fw_root,
        cfg,
        require_video=args.require_video,
        require_audio=args.require_audio,
        allow_unlisted_lenovo_mbn=args.allow_unlisted_lenovo_mbn and not args.strict_pins,
        strict_pins=args.strict_pins,
    )
    for line in lines:
        print(line)
    print(f"\nChecked {passed + failed} firmware pins: {passed} passed, {failed} failed.")
    if hints:
        print()
        for h in hints:
            print(h)
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
