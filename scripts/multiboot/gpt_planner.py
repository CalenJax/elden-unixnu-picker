# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Safe LUN0 4096-byte GPT multi-OS partition planner & binary carver for TB322FC (elden).

Zero external dependencies (Python 3.11+ stdlib only).

Physical & partition safety invariants enforced unconditionally:
  1. Protected Lenovo partitions `sda1..sda15` (`LBA 6..5,972,391`) are verified
     against `boards/elden/board.toml` and copied 100% byte-for-byte verbatim.
  2. Primary GPT output `gpt0_multiboot_primary.bin` is STRICTLY 24,576 bytes
     (`LBA 0..5` ONLY: Protective MBR + Primary GPT Header + 128-entry Array).
     Zero bytes exist at `LBA >= 6`, making `proinfo` overwrites impossible.
  3. `macos_esp` starts at `LBA >= 6,000,000` (matching `elden-ota` safety fence)
     and is the ONLY `EF00` (EFI System Partition) on LUN0 so UEFI `FindEsp()`
     and `UniXNULaunchDxe` never suffer dual-EF00 ambiguity.
  4. `macos_nvram` uses the EXACT canonical `BOOT_GUARD_PART_TYPE` GUID
     `7E0056A9-C6BC-4A77-BDBA-D5535F1C827B` (required by `ErhaiGuardStore.h`,
     `EspVolume.c`, `NativeUfs`, and `boot-switch`) and exact 8 MiB (2048 sectors).
  5. Optional `--keep-existing` refuses any shift/resize of already-carved OS
     partitions to prevent accidental data loss during incremental OS additions.
  6. Pitfall #115 (Issue #31): NEVER assign `0700` Microsoft Basic Data
     (`EBD0A0A2-B9E5-4433-87C0-68B6B72699C7`) to `shared_data` or any non-WOA
     LUN0 partition — stock `uefi_a` (`SPSSDxe.efi` -> `PILDxe.efi`) requires
     LUN4 `modem_a` to be the sole `0700` partition across all LUNs (`MaxHandles == 1`),
     otherwise stock Android panics on `188101c.remoteproc-spss`.
"""
from __future__ import annotations

import hashlib
import json
import struct
import tomllib
import uuid
import zlib
from dataclasses import dataclass
from pathlib import Path

from .os_catalog import (
    GUID_ANDROID_USERDATA,
    GUID_APPLE_APFS,
    GUID_EFI_SYSTEM,
    GUID_LINUX_FS,
    GUID_MACOS_NVRAM,
    GUID_MS_BASIC_DATA,
    GUID_MS_RESERVED,
    OS_CATALOG,
    normalize_systems,
)

SECTOR_SIZE = 4096
MIB = 1024 * 1024
GIB = 1024 * 1024 * 1024
GPT_HEADER_FMT = "<8sIIIIQQQQ16sQIII"
GPT_HEADER_SIZE = 92
GPT_ENTRY_SIZE = 128
MAX_ENTRIES_4_SECTORS = (4 * SECTOR_SIZE) // GPT_ENTRY_SIZE  # 128
PRIMARY_GPT_BYTES = 6 * SECTOR_SIZE  # 24,576 B (LBA 0..5)
BACKUP_GPT_BYTES = 5 * SECTOR_SIZE   # 20,480 B (4 entry sectors + 1 header sector)

PROTECTED_FIRST_LBA = 6
PROTECTED_LAST_LBA = 5_972_391
USERDATA_FIRST_LBA = 5_972_392
MIN_ESP_START_LBA = 6_000_000
ALIGN_BYTES = 8 * MIB  # 8 MiB alignment (matches upstream board.toml alignment_bytes)
ALIGN_SECTORS = ALIGN_BYTES // SECTOR_SIZE  # 2048 x 4K sectors

DEFAULT_ESP_MIB = 1024
DEFAULT_NVRAM_MIB = 8
WINDOWS_MSR_MIB = 16
MIN_SHARED_GIB = 4
DEFAULT_LINUX_ROOT_MAX_GIB = 60

_REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BOARD_TOML = _REPO_ROOT / "boards/elden/board.toml"


def _crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def _align_up(lba: int, step: int = ALIGN_SECTORS) -> int:
    return ((lba + step - 1) // step) * step


def _decode_gpt_name(raw72: bytes) -> str:
    txt = raw72.decode("utf-16-le", errors="replace")
    nul = txt.find("\x00")
    return txt[:nul] if nul >= 0 else txt


def _encode_gpt_name(name: str) -> bytes:
    enc = name.encode("utf-16-le")
    if len(enc) > 72:
        raise ValueError(f"GPT partition name too long ({name!r})")
    return enc.ljust(72, b"\x00")


def _deterministic_part_guid(disk_guid: uuid.UUID, label: str, first_lba: int) -> uuid.UUID:
    digest = hashlib.sha256(disk_guid.bytes + f":elden-multiboot:{label}:{first_lba}".encode("utf-8")).digest()
    b = bytearray(digest[:16])
    b[6] = (b[6] & 0x0F) | 0x50
    b[8] = (b[8] & 0x3F) | 0x80
    return uuid.UUID(bytes=bytes(b))


def _pack_entry(
    type_guid: uuid.UUID,
    unique_guid: uuid.UUID,
    first_lba: int,
    last_lba: int,
    attrs: int,
    name: str,
) -> bytes:
    return struct.pack(
        "<16s16sQQQ72s",
        type_guid.bytes_le,
        unique_guid.bytes_le,
        first_lba,
        last_lba,
        attrs,
        _encode_gpt_name(name),
    )


def _unpack_entry(raw128: bytes, index_1based: int) -> dict | None:
    t_le, u_le, first_lba, last_lba, attrs, name_raw = struct.unpack("<16s16sQQQ72s", raw128)
    if t_le == b"\x00" * 16:
        return None
    return {
        "number": index_1based,
        "type_guid": str(uuid.UUID(bytes_le=t_le)).upper(),
        "unique_guid": str(uuid.UUID(bytes_le=u_le)).upper(),
        "first_lba": first_lba,
        "last_lba": last_lba,
        "num_sectors": last_lba - first_lba + 1,
        "attrs": attrs,
        "name": _decode_gpt_name(name_raw),
        "raw": raw128,
    }


def load_protected_contract(board_toml: Path = DEFAULT_BOARD_TOML) -> list[dict]:
    cfg = tomllib.loads(board_toml.read_text(encoding="utf-8"))
    prot = cfg.get("installer", {}).get("protected", [])
    if len(prot) != 15:
        raise ValueError(f"{board_toml}: expected 15 [[installer.protected]] entries, found {len(prot)}")
    return prot


def inspect_lun0_gpt(gpt_main_bytes: bytes, board_toml: Path = DEFAULT_BOARD_TOML) -> dict:
    """Cryptographically inspect a TB322FC LUN0 primary GPT and verify sda1..sda15."""
    if len(gpt_main_bytes) < PRIMARY_GPT_BYTES or len(gpt_main_bytes) % SECTOR_SIZE != 0:
        raise ValueError(
            f"GPT image size {len(gpt_main_bytes)} must be >= {PRIMARY_GPT_BYTES} B and 4096-byte aligned"
        )
    mbr = gpt_main_bytes[:SECTOR_SIZE]
    if mbr[510:512] != b"\x55\xaa":
        raise ValueError("Missing Protective MBR signature 0x55AA at LBA 0 offset 510")

    hdr_sector = gpt_main_bytes[SECTOR_SIZE : 2 * SECTOR_SIZE]
    (
        sig,
        rev,
        hdr_size,
        hdr_crc,
        reserved,
        current_lba,
        backup_lba,
        first_usable,
        last_usable,
        disk_guid_le,
        part_entry_lba,
        num_entries,
        entry_size,
        entries_crc,
    ) = struct.unpack(GPT_HEADER_FMT, hdr_sector[:GPT_HEADER_SIZE])

    if sig != b"EFI PART":
        raise ValueError(f"Missing 'EFI PART' signature at LBA 1; got {sig!r}")
    if hdr_size != GPT_HEADER_SIZE:
        raise ValueError(f"Unexpected GPT header_size={hdr_size} (expected {GPT_HEADER_SIZE})")

    zeroed_hdr = hdr_sector[:16] + b"\x00\x00\x00\x00" + hdr_sector[20:hdr_size]
    calc_hdr_crc = _crc32(zeroed_hdr)
    if calc_hdr_crc != hdr_crc:
        raise ValueError(f"Primary GPT header CRC32 mismatch: got {calc_hdr_crc:#010x}, expected {hdr_crc:#010x}")

    if current_lba != 1 or first_usable != PROTECTED_FIRST_LBA or part_entry_lba != 2:
        raise ValueError(
            f"Unexpected LUN0 GPT geometry: current_lba={current_lba}, first_usable={first_usable}, "
            f"part_entry_lba={part_entry_lba}"
        )
    if entry_size != GPT_ENTRY_SIZE or not (16 <= num_entries <= MAX_ENTRIES_4_SECTORS):
        raise ValueError(f"Unsupported GPT entry table: num_entries={num_entries}, entry_size={entry_size}")

    entries_raw = gpt_main_bytes[2 * SECTOR_SIZE : 2 * SECTOR_SIZE + num_entries * entry_size]
    calc_entries_crc = _crc32(entries_raw)
    if calc_entries_crc != entries_crc:
        raise ValueError(
            f"Primary GPT partition array CRC32 mismatch: got {calc_entries_crc:#010x}, expected {entries_crc:#010x}"
        )

    partitions: list[dict] = []
    for idx in range(num_entries):
        raw128 = entries_raw[idx * GPT_ENTRY_SIZE : (idx + 1) * GPT_ENTRY_SIZE]
        ent = _unpack_entry(raw128, idx + 1)
        if ent is not None:
            partitions.append(ent)

    expected_prot = load_protected_contract(board_toml)
    if len(partitions) < 16:
        raise ValueError(f"Expected >= 16 partitions (sda1..sda16) on TB322FC LUN0, found {len(partitions)}")

    for exp, got in zip(expected_prot, partitions[:15]):
        if (
            got["number"] != exp["number"]
            or got["name"] != exp["name"]
            or got["first_lba"] != exp["first"]
            or got["last_lba"] != exp["last"]
        ):
            raise ValueError(
                f"REDLINE MISMATCH on protected partition sda{exp['number']}: "
                f"got ({got['name']!r}, {got['first_lba']}..{got['last_lba']}), "
                f"expected ({exp['name']!r}, {exp['first']}..{exp['last']})"
            )

    p16 = partitions[15]
    if p16["number"] != 16 or p16["name"] != "userdata" or p16["first_lba"] != USERDATA_FIRST_LBA:
        raise ValueError(
            f"Unexpected sda16 entry: got ({p16['name']!r}, {p16['first_lba']}..{p16['last_lba']}), "
            f"expected ('userdata', {USERDATA_FIRST_LBA}..)"
        )
    if backup_lba != last_usable + 5:
        raise ValueError(f"Unexpected backup_lba={backup_lba} vs last_usable={last_usable}")

    total_sectors = backup_lba + 1
    if total_sectors > 180_000_000:
        sku = "1TB"
    elif total_sectors > 90_000_000:
        sku = "512GB"
    else:
        sku = "256GB"
    usable_after_protected_gib = ((last_usable - USERDATA_FIRST_LBA + 1) * SECTOR_SIZE) / GIB

    return {
        "sku_guess": sku,
        "total_sectors": total_sectors,
        "usable_after_protected_gib": round(usable_after_protected_gib, 2),
        "revision": rev,
        "reserved": reserved,
        "current_lba": current_lba,
        "backup_lba": backup_lba,
        "first_usable_lba": first_usable,
        "last_usable_lba": last_usable,
        "disk_guid": str(uuid.UUID(bytes_le=disk_guid_le)).upper(),
        "num_entries": num_entries,
        "entry_size": entry_size,
        "partitions": [{k: v for k, v in p.items() if k != "raw"} for p in partitions],
    }


def macos_store_capacity_mib(macos_partition_bytes: int) -> int:
    """Compute exact `--disk-size-mib` for `macos` APFS store (header + bitmap + data pages).

    Mirrors upstream `image/system_disk.py::store_pages()`:
      total_blocks = 1 (header) + ceil(data_blocks / 32768) (bitmap) + data_blocks
    """
    total_blocks = macos_partition_bytes // SECTOR_SIZE
    if total_blocks <= 4:
        return 0
    # Solve maximum data_blocks such that 1 + ceil(data_blocks / 32768) + data_blocks <= total_blocks
    lo, hi = 0, total_blocks
    while lo < hi:
        mid = (lo + hi + 1) // 2
        need = 1 + (mid + 32767) // 32768 + mid
        if need <= total_blocks:
            lo = mid
        else:
            hi = mid - 1
    return (lo * SECTOR_SIZE) // MIB


@dataclass(frozen=True)
class MultiBootSizing:
    android_gib: int | None = None
    linux_gib: int | None = None
    linux_split_data: bool = False
    linux_rootfs_name: str = "linux_rootfs"
    ipados_gib: int | None = None
    windows_gib: int | None = None
    shared_gib: int = 0
    esp_mib: int = DEFAULT_ESP_MIB
    nvram_mib: int = DEFAULT_NVRAM_MIB
    # Which OS absorbs remaining unallocated disk capacity ("auto", "macos", "linux", "android", "ipados", "windows", "shared")
    grow_target: str = "auto"


def _resolve_sizes(
    systems: tuple[str, ...],
    sku: str,
    total_available_gib: float,
    sizing: MultiBootSizing,
) -> dict[str, int]:
    """Compute GiB allocations for each non-growing OS and validate capacity fits."""
    is_large_sku = sku in ("512GB", "1TB")

    def default_gib(sid: str) -> int:
        t = OS_CATALOG[sid]
        return t.recommended_gib_512 if is_large_sku else t.recommended_gib_256

    # Determine which partition absorbs remaining capacity
    grow = sizing.grow_target.strip().lower()
    if grow == "auto":
        for cand in ("macos", "linux", "android", "ipados", "windows"):
            if cand in systems:
                grow = cand
                break
    elif grow == "shared":
        if sizing.shared_gib <= 0:
            raise ValueError("--grow-target shared requires --shared-gib >= 4")
    elif grow not in systems:
        raise ValueError(f"--grow-target {grow!r} is not in selected systems {systems}")

    allocs: dict[str, int] = {}

    # sda16 userdata: >= 16 GiB when Android is installed; 1 GiB minimal placeholder otherwise
    if "android" in systems:
        agib = sizing.android_gib if sizing.android_gib is not None else default_gib("android")
        if agib < OS_CATALOG["android"].min_gib:
            raise ValueError(f"android_gib={agib} must be >= {OS_CATALOG['android'].min_gib} GiB when Android is included")
        allocs["android"] = agib
    else:
        agib = 1 if sizing.android_gib is None else sizing.android_gib
        if agib < 1:
            raise ValueError("userdata placeholder must be >= 1 GiB so macos_esp stays at LBA >= 6,000,000")
        allocs["android"] = agib

    if "linux" in systems:
        lgib = sizing.linux_gib if sizing.linux_gib is not None else default_gib("linux")
        min_linux = OS_CATALOG["linux"].min_gib
        if sizing.linux_split_data and lgib <= DEFAULT_LINUX_ROOT_MAX_GIB:
            raise ValueError(
                f"linux_gib={lgib} must exceed {DEFAULT_LINUX_ROOT_MAX_GIB} GiB when --linux-split-data is enabled"
            )
        if lgib < min_linux:
            raise ValueError(f"linux_gib={lgib} must be >= {min_linux} GiB")
        allocs["linux"] = lgib
    elif sizing.linux_gib is not None:
        raise ValueError("--linux-gib specified but 'linux' is not in selected OS list")

    if "ipados" in systems:
        igib = sizing.ipados_gib if sizing.ipados_gib is not None else default_gib("ipados")
        if igib < OS_CATALOG["ipados"].min_gib:
            raise ValueError(f"ipados_gib={igib} must be >= {OS_CATALOG['ipados'].min_gib} GiB")
        allocs["ipados"] = igib
    elif sizing.ipados_gib is not None:
        raise ValueError("--ipados-gib specified but 'ipados' is not in selected OS list")

    if "windows" in systems:
        wgib = sizing.windows_gib if sizing.windows_gib is not None else default_gib("windows")
        if wgib < OS_CATALOG["windows"].min_gib:
            raise ValueError(f"windows_gib={wgib} must be >= {OS_CATALOG['windows'].min_gib} GiB")
        allocs["windows"] = wgib
    elif sizing.windows_gib is not None:
        raise ValueError("--windows-gib specified but 'windows' is not in selected OS list")

    if sizing.shared_gib < 0 or (0 < sizing.shared_gib < MIN_SHARED_GIB):
        raise ValueError(f"shared_gib={sizing.shared_gib} must be 0 or >= {MIN_SHARED_GIB} GiB")
    if sizing.shared_gib > 0:
        allocs["shared"] = sizing.shared_gib

    if "macos" in systems:
        allocs["macos"] = default_gib("macos")

    # Quick capacity budget check before exact LBA placement
    overhead_gib = (sizing.esp_mib + sizing.nvram_mib + (WINDOWS_MSR_MIB if "windows" in systems else 0)) / 1024.0 + 0.5
    fixed_sum = sum(v for k, v in allocs.items() if k != grow)
    min_grow = MIN_SHARED_GIB if grow == "shared" else OS_CATALOG[grow].min_gib
    if fixed_sum + min_grow + overhead_gib > total_available_gib:
        raise ValueError(
            f"Requested multi-OS layout needs at least {fixed_sum + min_grow + overhead_gib:.1f} GiB "
            f"(fixed={fixed_sum} GiB + min {grow}={min_grow} GiB + ESP/NVRAM/MSR overhead), "
            f"but this {sku} tablet only has {total_available_gib:.2f} GiB usable after sda1..sda15. "
            "Reduce per-OS sizes or select fewer OSes."
        )
    allocs["_grow"] = grow
    return allocs


def carve_multiboot_gpt(
    gpt_main_bytes: bytes,
    systems: list[str] | tuple[str, ...],
    *,
    board_toml: Path = DEFAULT_BOARD_TOML,
    sizing: MultiBootSizing | None = None,
    allow_experimental: bool = False,
    allow_research: bool = False,
    keep_existing: bool = False,
    boot_slot: str = "a",
    gpt4_path: Path | None = None,
    rawprogram4_path: Path | None = None,
) -> dict:
    """Plan & carve a TB322FC LUN0 multi-OS GPT (strictly LBA 0..5 primary + 5-sector backup)."""
    sz = sizing or MultiBootSizing()
    ordered_systems = normalize_systems(
        list(systems),
        allow_experimental=allow_experimental,
        allow_research=allow_research,
    )
    info = inspect_lun0_gpt(gpt_main_bytes, board_toml=board_toml)

    if sz.esp_mib < 512 or (sz.esp_mib * MIB) % ALIGN_BYTES != 0:
        raise ValueError(f"esp_mib={sz.esp_mib} must be >= 512 MiB and 8 MiB aligned")
    if sz.nvram_mib != DEFAULT_NVRAM_MIB:
        raise ValueError(f"nvram_mib={sz.nvram_mib} must be exactly 8 MiB (2048 x 4K sectors) for boot_guard contract")

    allocs = _resolve_sizes(ordered_systems, info["sku_guess"], info["usable_after_protected_gib"], sz)
    grow_key = str(allocs.pop("_grow"))

    last_usable = info["last_usable_lba"]
    num_entries = info["num_entries"]
    orig_entries = gpt_main_bytes[2 * SECTOR_SIZE : 2 * SECTOR_SIZE + num_entries * GPT_ENTRY_SIZE]
    orig_p16 = orig_entries[15 * GPT_ENTRY_SIZE : 16 * GPT_ENTRY_SIZE]
    p16_t_le, p16_u_le, _p16_first, _p16_last, p16_attrs, _p16_name = struct.unpack("<16s16sQQQ72s", orig_p16)
    disk_uuid = uuid.UUID(info["disk_guid"])

    # Partition ordering after protected sda1..sda15:
    #   sda16: userdata (always first at LBA 5,972,392; preserves stock type/unique GUID & attrs)
    #   fixed infra: macos_esp (1 GiB EF00, LBA >= 6,000,000), macos_nvram (8 MiB 7E0056A9-...)
    #   then non-growing OS partitions, with the grow_target placed LAST so it expands to last_usable_lba!
    #   (Exception: if grow_target == "android", userdata grows up to the start of the tail partitions.)
    esp_sectors = (sz.esp_mib * MIB) // SECTOR_SIZE
    nvram_sectors = (sz.nvram_mib * MIB) // SECTOR_SIZE

    def gib_to_sectors(g: int) -> int:
        return (g * GIB) // SECTOR_SIZE

    # Build ordered list of partition specs after userdata: (key, name, type_guid, sectors_or_None)
    # sectors=None marks the single grow partition (placed last unless android grows).
    tail_specs: list[tuple[str, str, str, int | None]] = [
        ("esp", "macos_esp", GUID_EFI_SYSTEM, esp_sectors),
        ("nvram", "macos_nvram", GUID_MACOS_NVRAM, nvram_sectors),
    ]

    os_blocks: list[tuple[str, list[tuple[str, str, str, int | None]]]] = []
    if "linux" in ordered_systems:
        if sz.linux_split_data:
            root_sec = gib_to_sectors(DEFAULT_LINUX_ROOT_MAX_GIB)
            if grow_key == "linux":
                os_blocks.append(("linux", [
                    ("linux_rootfs", sz.linux_rootfs_name, GUID_LINUX_FS, root_sec),
                    ("linux_data", "linux_data", GUID_LINUX_FS, None),
                ]))
            else:
                data_sec = gib_to_sectors(allocs["linux"] - DEFAULT_LINUX_ROOT_MAX_GIB)
                os_blocks.append(("linux", [
                    ("linux_rootfs", sz.linux_rootfs_name, GUID_LINUX_FS, root_sec),
                    ("linux_data", "linux_data", GUID_LINUX_FS, data_sec),
                ]))
        else:
            os_blocks.append(("linux", [
                ("linux_rootfs", sz.linux_rootfs_name, GUID_LINUX_FS, None if grow_key == "linux" else gib_to_sectors(allocs["linux"])),
            ]))

    if "ipados" in ordered_systems:
        os_blocks.append(("ipados", [
            ("ipados", "ipados", GUID_APPLE_APFS, None if grow_key == "ipados" else gib_to_sectors(allocs["ipados"])),
        ]))

    if "windows" in ordered_systems:
        msr_sec = (WINDOWS_MSR_MIB * MIB) // SECTOR_SIZE
        os_blocks.append(("windows", [
            ("windows_msr", "windows_msr", GUID_MS_RESERVED, msr_sec),
            ("windows", "windows", GUID_MS_BASIC_DATA, None if grow_key == "windows" else gib_to_sectors(allocs["windows"])),
        ]))

    if sz.shared_gib > 0:
        # Pitfall #115 / Issue #31: MUST use GUID_LINUX_FS (0FC63DAF-...), NEVER GUID_MS_BASIC_DATA (0700).
        # Stock TB322FC SPSSDxe.efi loads \image\spss via PILDxe MountFatPartition(PartiGuid=0700, MaxHandles==1),
        # which relies on LUN4 modem_a being the sole 0700 partition across all LUNs. macOS, Linux, and Android
        # all mount exFAT by superblock content regardless of GPT Type GUID.
        os_blocks.append(("shared", [
            ("shared_data", "shared_data", GUID_LINUX_FS, None if grow_key == "shared" else gib_to_sectors(allocs["shared"])),
        ]))

    if "macos" in ordered_systems:
        os_blocks.append(("macos", [
            ("macos", "macos", GUID_APPLE_APFS, None if grow_key == "macos" else gib_to_sectors(allocs["macos"])),
        ]))

    # Put non-growing blocks first, growing block last (so the growing partition naturally fills to last_usable_lba).
    non_grow_blocks = [blk for key, blk in os_blocks if key != grow_key]
    grow_blocks = [blk for key, blk in os_blocks if key == grow_key]
    for blk in non_grow_blocks + grow_blocks:
        tail_specs.extend(blk)

    total_partitions = 16 + len(tail_specs)
    if total_partitions > num_entries:
        raise ValueError(
            f"GPT num_entries={num_entries} cannot hold {total_partitions} partitions (sda1..sda{total_partitions})"
        )

    # Calculate exact LBA bounds
    if grow_key == "android":
        tail_total_sectors = sum(sec for _, _, _, sec in tail_specs if sec is not None)
        tail_start = _align_up(last_usable + 1 - tail_total_sectors)
        # Ensure tail fits <= last_usable
        if tail_start + tail_total_sectors - 1 > last_usable:
            tail_start -= ALIGN_SECTORS
        userdata_end = tail_start - 1
        if userdata_end < USERDATA_FIRST_LBA + gib_to_sectors(OS_CATALOG["android"].min_gib) - 1:
            raise ValueError("Not enough space left for Android userdata (>= 16 GiB)")
        if tail_start < MIN_ESP_START_LBA:
            raise ValueError(f"macos_esp start LBA {tail_start} < {MIN_ESP_START_LBA} safety fence")
        cursor = tail_start
    else:
        userdata_sectors = gib_to_sectors(allocs["android"])
        raw_after_ud = USERDATA_FIRST_LBA + userdata_sectors
        esp_start = _align_up(max(raw_after_ud, MIN_ESP_START_LBA))
        userdata_end = esp_start - 1
        cursor = esp_start

    placed: list[dict] = []
    # sda16 userdata
    placed.append({
        "number": 16,
        "role": "userdata",
        "name": "userdata",
        "type_guid": str(uuid.UUID(bytes_le=p16_t_le)).upper(),
        "unique_guid": str(uuid.UUID(bytes_le=p16_u_le)).upper(),
        "attrs": p16_attrs,
        "first_lba": USERDATA_FIRST_LBA,
        "last_lba": userdata_end,
        "num_sectors": userdata_end - USERDATA_FIRST_LBA + 1,
    })

    for idx, (role, name, tguid, sec_opt) in enumerate(tail_specs):
        pnum = 17 + idx
        start_lba = cursor
        if sec_opt is None:
            end_lba = last_usable
            sec = end_lba - start_lba + 1
        else:
            sec = sec_opt
            end_lba = start_lba + sec - 1
        if start_lba <= PROTECTED_LAST_LBA or end_lba > last_usable or start_lba > end_lba:
            raise ValueError(f"Partition '{name}' [{start_lba}..{end_lba}] exceeds safe LUN0 bounds [{PROTECTED_LAST_LBA + 1}..{last_usable}]")
        placed.append({
            "number": pnum,
            "role": role,
            "name": name,
            "type_guid": tguid.upper(),
            "unique_guid": str(_deterministic_part_guid(disk_uuid, name, start_lba)).upper(),
            "attrs": 0,
            "first_lba": start_lba,
            "last_lba": end_lba,
            "num_sectors": sec,
        })
        cursor = end_lba + 1

    # Validate minimum sizes of grown partitions & hard invariants
    ef00_parts = [p["name"] for p in placed if p["type_guid"] == GUID_EFI_SYSTEM]
    if ef00_parts != ["macos_esp"]:
        raise AssertionError(f"EF00 uniqueness violated: {ef00_parts} (only 'macos_esp' may have EF00)")

    # Pitfall #115: forbid 0700 (EBD0A0A2-...) on LUN0 for all non-WOA partitions (conflicts with LUN4 modem_a in SPSSDxe)
    ms_basic_parts = [p["name"] for p in placed if p["type_guid"] == GUID_MS_BASIC_DATA]
    if "windows" not in ordered_systems:
        if ms_basic_parts:
            raise AssertionError(
                f"Pitfall #115 violated: LUN0 partition(s) {ms_basic_parts} carry 0700 ({GUID_MS_BASIC_DATA}), "
                "which duplicates LUN4 modem_a and breaks stock SPSSDxe/PILDxe (188101c.remoteproc-spss CrashDump)"
            )
    elif ms_basic_parts != ["windows"]:
        raise AssertionError(
            f"Pitfall #115 violated: unexpected LUN0 0700 partition(s) {ms_basic_parts} (only research 'windows' slot may carry 0700)"
        )

    by_role = {p["role"]: p for p in placed}
    if by_role["esp"]["first_lba"] < MIN_ESP_START_LBA:
        raise AssertionError(f"macos_esp start {by_role['esp']['first_lba']} < {MIN_ESP_START_LBA}")
    if by_role["nvram"]["type_guid"] != GUID_MACOS_NVRAM or by_role["nvram"]["num_sectors"] != 2048:
        raise AssertionError("macos_nvram GUID/size contract violated")

    for role, min_g in (
        ("macos", OS_CATALOG["macos"].min_gib),
        ("ipados", OS_CATALOG["ipados"].min_gib),
        ("windows", OS_CATALOG["windows"].min_gib),
        ("shared_data", MIN_SHARED_GIB),
    ):
        if role in by_role:
            got_gib = (by_role[role]["num_sectors"] * SECTOR_SIZE) / GIB
            if got_gib < min_g:
                raise ValueError(f"Partition '{by_role[role]['name']}' got {got_gib:.2f} GiB (< minimum {min_g} GiB)")

    if "linux_rootfs" in by_role:
        linux_total_sec = by_role["linux_rootfs"]["num_sectors"] + by_role.get("linux_data", {}).get("num_sectors", 0)
        if (linux_total_sec * SECTOR_SIZE) / GIB < OS_CATALOG["linux"].min_gib:
            raise ValueError("Total Linux allocation is below minimum 32 GiB")

    # Optional --keep-existing check: verify every already-carved partition in input GPT stays untouched
    if keep_existing:
        existing_tail = info["partitions"][15:]
        existing_by_name = {p["name"]: p for p in existing_tail}
        for p in placed:
            old = existing_by_name.get(p["name"])
            if old is None:
                continue
            if (old["number"], old["first_lba"], old["last_lba"], old["type_guid"]) != (
                p["number"],
                p["first_lba"],
                p["last_lba"],
                p["type_guid"],
            ):
                raise ValueError(
                    f"--keep-existing refused move/resize of '{p['name']}': "
                    f"existing sda{old['number']} [{old['first_lba']}..{old['last_lba']}] ({old['type_guid']}) != "
                    f"planned sda{p['number']} [{p['first_lba']}..{p['last_lba']}] ({p['type_guid']})"
                )
            # Preserve existing unique GUID verbatim
            p["unique_guid"] = old["unique_guid"]

    # Assemble primary (24,576 B) & backup (20,480 B) GPT blobs
    new_entries = bytearray(4 * SECTOR_SIZE)
    # Protected sda1..sda15 copied byte-for-byte verbatim!
    new_entries[: 15 * GPT_ENTRY_SIZE] = orig_entries[: 15 * GPT_ENTRY_SIZE]

    for p in placed:
        idx0 = p["number"] - 1
        new_entries[idx0 * GPT_ENTRY_SIZE : (idx0 + 1) * GPT_ENTRY_SIZE] = _pack_entry(
            uuid.UUID(p["type_guid"]),
            uuid.UUID(p["unique_guid"]),
            p["first_lba"],
            p["last_lba"],
            p["attrs"],
            p["name"],
        )

    active_entries_slice = bytes(new_entries[: num_entries * GPT_ENTRY_SIZE])
    entries_crc = _crc32(active_entries_slice)

    def _build_hdr(cur_lba: int, alt_lba: int, pe_lba: int) -> bytes:
        hdr_wo_crc = struct.pack(
            GPT_HEADER_FMT,
            b"EFI PART",
            info["revision"],
            GPT_HEADER_SIZE,
            0,
            info["reserved"],
            cur_lba,
            alt_lba,
            info["first_usable_lba"],
            info["last_usable_lba"],
            disk_uuid.bytes_le,
            pe_lba,
            num_entries,
            GPT_ENTRY_SIZE,
            entries_crc,
        )
        crc = _crc32(hdr_wo_crc)
        return (hdr_wo_crc[:16] + struct.pack("<I", crc) + hdr_wo_crc[20:]).ljust(SECTOR_SIZE, b"\x00")

    backup_lba = info["backup_lba"]
    backup_pe_lba = backup_lba - 4
    primary_blob = gpt_main_bytes[:SECTOR_SIZE] + _build_hdr(1, backup_lba, 2) + bytes(new_entries)
    backup_blob = bytes(new_entries) + _build_hdr(backup_lba, 1, backup_pe_lba)

    assert len(primary_blob) == PRIMARY_GPT_BYTES
    assert len(backup_blob) == BACKUP_GPT_BYTES
    assert primary_blob[2 * SECTOR_SIZE : 2 * SECTOR_SIZE + 15 * GPT_ENTRY_SIZE] == orig_entries[: 15 * GPT_ENTRY_SIZE]

    verified = inspect_lun0_gpt(primary_blob, board_toml=board_toml)

    # Enrich layout JSON with MiB/GiB and macOS --disk-size-mib
    parts_summary = []
    for p in placed:
        nbytes = p["num_sectors"] * SECTOR_SIZE
        item = {
            "partition": f"sda{p['number']}",
            "number": p["number"],
            "role": p["role"],
            "name": p["name"],
            "lun": 0,
            "type_guid": p["type_guid"],
            "unique_guid": p["unique_guid"],
            "start_sector": p["first_lba"],
            "end_sector": p["last_lba"],
            "num_sectors": p["num_sectors"],
            "size_mib": nbytes // MIB,
            "size_gib": round(nbytes / GIB, 2),
        }
        if p["role"] == "macos":
            item["macos_disk_size_mib"] = macos_store_capacity_mib(nbytes)
        parts_summary.append(item)

    import importlib.util as _ilu
    _carve_path = _REPO_ROOT / "scripts/elden_gpt_carve.py"
    _spec = _ilu.spec_from_file_location("_elden_gpt_carve_lun4", _carve_path)
    assert _spec and _spec.loader
    _cmod = _ilu.module_from_spec(_spec)
    _spec.loader.exec_module(_cmod)
    boot_geo = _cmod.resolve_lun4_boot_geometry(
        slot=boot_slot,
        gpt4_path=gpt4_path,
        rawprogram4_path=rawprogram4_path,
    )

    layout = {
        "schema_version": 1,
        "board": "elden",
        "model": "LENOVO TB322FC",
        "sku_guess": verified["sku_guess"],
        "systems": list(ordered_systems),
        "grow_target": grow_key,
        "disk_guid": verified["disk_guid"],
        "sector_size": SECTOR_SIZE,
        "backup_gpt_start_lba": backup_pe_lba,
        "backup_gpt_num_sectors": 5,
        "backup_header_lba": backup_lba,
        "last_usable_lba": last_usable,
        "protected_range_lba": [PROTECTED_FIRST_LBA, PROTECTED_LAST_LBA],
        "partitions": parts_summary,
        "by_name": {item["name"]: item for item in parts_summary},
        "boot_a": {
            "label": boot_geo["label"],
            "lun": int(boot_geo["lun"]),
            "start_sector": int(boot_geo["start_sector"]),
            "num_sectors": int(boot_geo["num_sectors"]),
        },
    }
    return {
        "primary_blob": primary_blob,
        "backup_blob": backup_blob,
        "layout": layout,
        "inspected": verified,
    }


def render_multiboot_qdl_xmls(
    layout: dict,
    *,
    signed_boot_filename: str = "boot-elden-multiboot-signed.img",
    include_macos_disk: bool = True,
) -> dict[str, str]:
    """Generate redline-safe qdl XMLs and config snippet for a carved multi-OS layout."""
    by_name = layout["by_name"]
    esp = by_name["macos_esp"]
    nvr = by_name["macos_nvram"]
    ba = layout["boot_a"]
    bak_start = layout["backup_gpt_start_lba"]
    bak_cnt = layout["backup_gpt_num_sectors"]
    sys_label = "+".join(layout["systems"])

    gpt_xml = (
        '<?xml version="1.0" ?>\n'
        f"<!-- TB322FC Multi-OS ({sys_label}) LUN0 GPT update ONLY (LBA 0..5 primary + 5-sector backup).\n"
        "     Contains ZERO writes to protected Lenovo partitions sda1..sda15 (LBA 6..5,972,391). -->\n"
        "<data>\n"
        '  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="gpt0_multiboot_primary.bin" '
        'label="PrimaryGPT" num_partition_sectors="6" physical_partition_number="0" start_sector="0"/>\n'
        f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="gpt0_multiboot_backup.bin" '
        f'label="BackupGPT" num_partition_sectors="{bak_cnt}" physical_partition_number="0" start_sector="{bak_start}"/>\n'
        "</data>\n"
    )

    boot_label = ba.get("label", "boot_a")
    esp_boot_xml = (
        '<?xml version="1.0" ?>\n'
        f"<!-- TB322FC Multi-OS ({sys_label}) ESP + NVRAM + Unified Stage 0 {boot_label} flash (never touches sda1..sda15). -->\n"
        "<data>\n"
        f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="esp.fat" label="macos_esp" '
        f'num_partition_sectors="{esp["num_sectors"]}" physical_partition_number="0" sparse="false" start_sector="{esp["start_sector"]}"/>\n'
        f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="macos_nvram.img" label="macos_nvram" '
        f'num_partition_sectors="{nvr["num_sectors"]}" physical_partition_number="0" sparse="false" start_sector="{nvr["start_sector"]}"/>\n'
        f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="{signed_boot_filename}" label="{boot_label}" '
        f'num_partition_sectors="{ba["num_sectors"]}" physical_partition_number="{ba["lun"]}" sparse="false" start_sector="{ba["start_sector"]}"/>\n'
        "</data>\n"
    )

    stage2b_lines = [
        '<?xml version="1.0" ?>',
        f"<!-- TB322FC Multi-OS ({sys_label}) Stage 2B full flash (ESP + NVRAM + optional macOS APFS + Stage 0 {boot_label}). -->",
        "<data>",
        f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="esp.fat" label="macos_esp" '
        f'num_partition_sectors="{esp["num_sectors"]}" physical_partition_number="0" sparse="false" start_sector="{esp["start_sector"]}"/>',
        f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="macos_nvram.img" label="macos_nvram" '
        f'num_partition_sectors="{nvr["num_sectors"]}" physical_partition_number="0" sparse="false" start_sector="{nvr["start_sector"]}"/>',
    ]
    if include_macos_disk and "macos" in by_name:
        mac = by_name["macos"]
        stage2b_lines.extend([
            f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="disk.sparse" label="macos" '
            f'num_partition_sectors="{mac["num_sectors"]}" physical_partition_number="0" sparse="true" start_sector="{mac["start_sector"]}"/>',
            f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="disk-header.sparse" label="macos" '
            f'num_partition_sectors="{mac["num_sectors"]}" physical_partition_number="0" sparse="true" start_sector="{mac["start_sector"]}"/>',
        ])
    stage2b_lines.append(
        f'  <program SECTOR_SIZE_IN_BYTES="4096" file_sector_offset="0" filename="{signed_boot_filename}" label="{boot_label}" '
        f'num_partition_sectors="{ba["num_sectors"]}" physical_partition_number="{ba["lun"]}" sparse="false" start_sector="{ba["start_sector"]}"/>'
    )
    stage2b_lines.append("</data>\n")

    toml_blocks = []
    for key in ("macos_esp", "macos_nvram", "macos", "linux_rootfs", "linux_data", "ipados", "windows", "shared_data"):
        if key in by_name:
            spec = by_name[key]
            toml_blocks.append(
                f"[partitions.allowed_targets.{key}]\n"
                "lun = 0\n"
                f"start_sector = {spec['start_sector']}\n"
                f"num_sectors = {spec['num_sectors']}\n"
            )

    return {
        "flash_gpt0_multiboot.xml": gpt_xml,
        "flash_multiboot_esp_boot.xml": esp_boot_xml,
        "flash_stage2b_multiboot.xml": "\n".join(stage2b_lines),
        "multiboot_partitions_snippet.toml": "\n".join(toml_blocks),
    }


def write_carve_outputs(carved: dict, out_dir: Path, *, signed_boot_filename: str = "boot-elden-multiboot-signed.img") -> dict[str, Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    written: dict[str, Path] = {}
    p_pri = out_dir / "gpt0_multiboot_primary.bin"
    p_bak = out_dir / "gpt0_multiboot_backup.bin"
    p_json = out_dir / "layout_summary.json"
    p_pri.write_bytes(carved["primary_blob"])
    p_bak.write_bytes(carved["backup_blob"])
    p_json.write_text(json.dumps(carved["layout"], indent=2) + "\n", encoding="utf-8")
    written["primary_gpt"] = p_pri
    written["backup_gpt"] = p_bak
    written["layout_summary"] = p_json
    for fname, content in render_multiboot_qdl_xmls(carved["layout"], signed_boot_filename=signed_boot_filename).items():
        fpath = out_dir / fname
        fpath.write_text(content, encoding="utf-8")
        written[fname] = fpath
    return written
