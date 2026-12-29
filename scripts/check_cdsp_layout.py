#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compare stock CDSP ELF32 load addresses with the board and DSP driver allocations.

Read-only offline diagnostic. No relocation, authentication, device access or loader.
Exit 2 on an overlap, 1 for unknown/inconsistent input, 0 for no overlap at these addresses.
"""
import argparse
import re
import struct
import sys
import tomllib
from pathlib import Path

BOARD = Path(__file__).resolve().parents[1] / "boards/elden/board.toml"


def loads(mdt: bytes) -> list[tuple[int, int, int]]:
    if len(mdt) < 52 or mdt[:7] != b"\x7fELF\x01\x01\x01" or struct.unpack_from("<HH", mdt, 16) != (2, 164):
        raise ValueError("expected little-endian ELF32 Hexagon executable")
    offset, = struct.unpack_from("<I", mdt, 28)
    stride, count = struct.unpack_from("<HH", mdt, 42)
    if stride != 32 or offset < 52 or offset + stride * count > len(mdt):
        raise ValueError("bad program header table")
    spans = []
    for i in range(count):
        kind, _, _, addr, filesz, memsz, flags, _ = struct.unpack_from("<8I", mdt, offset + i * stride)
        if kind != 1 or (flags >> 24) & 7 == 2:  # Qualcomm hash segment (QcomMdt.h)
            continue
        if filesz > memsz or addr + memsz > 2**32:
            raise ValueError(f"invalid PT_LOAD {i}")
        if memsz:
            spans.append((i, addr, addr + memsz))
    if not spans:
        raise ValueError("no nonempty PT_LOAD segments")
    return spans


def conflicts(mdt: bytes, header: str, board: Path = BOARD) -> list[str]:
    reserved = tomllib.loads(board.read_text())["sensors"]["reserved"]
    [(base, size)] = [(a, n) for name, a, n in reserved if name == "cdsp"]

    clean = re.sub(r"/\*.*?\*/|//[^\n]*", "", header, flags=re.S)
    definitions = {}
    for line in clean.splitlines():
        line = line.strip()
        if line in ("", "#ifndef SM8750_DSP_MEMORY_H", "#endif"):
            continue
        directive = re.fullmatch(r"#\s*define[ \t]+(SM8750_\w+)\b(.*)", line)
        if not directive:
            raise ValueError("unsupported DSP header directive")
        name, value = directive.groups()
        if name in definitions:
            raise ValueError(f"duplicate definition {name}")
        definitions[name] = value.strip()

    def number(name, prefix="SM8750_DSP_MEMORY_"):
        value = definitions.get(prefix + name, "")
        match = re.fullmatch(r"(0[xX][\da-fA-F]+|0|[1-9][0-9]*)(?:[uU](?:ll|LL)?|ll|LL)?", value)
        if not match:
            raise ValueError(f"missing or ambiguous DSP allocation {name}")
        return int(match[1], 0)

    if (base, size) != (number("BASE"), number("BYTES")):
        raise ValueError("CDSP reservation differs between driver and board")
    segments = loads(mdt)
    if any(lo < base or hi > base + size for _, lo, hi in segments):
        raise ValueError("load address outside board CDSP reservation")
    if "SM8750_DSP_MEMORY_CDSP_EXCLUSIVE" in definitions:
        expected = {"SM8750_DSP_MEMORY_" + key for key in ("H", "BASE", "BYTES", "CDSP_EXCLUSIVE")}
        expected.update({"SM8750_SENSOR_IOVA", "SM8750_SENSOR_IOVA_BYTES"})
        if (number("CDSP_EXCLUSIVE") != 1 or
                set(definitions) - expected or
                (number("IOVA", "SM8750_SENSOR_"), number("IOVA_BYTES", "SM8750_SENSOR_"))
                != (0x60000000, 0x800000)):
            raise ValueError("inconsistent exclusive CDSP and sensor declarations")
        return []
    hits = []
    for owner in ("SENSORS", "AUDIO"):
        start, length = number(owner), number(owner + "_BYTES")
        if not length or start + length > 2**32:
            raise ValueError(f"invalid {owner} range")
        for i, lo, hi in segments:
            left, right = max(start, lo), min(start + length, hi)
            if left < right:
                hits.append(f"{owner} PT_LOAD[{i}] [{left:#x}, {right:#x})")
    return hits


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mdt", type=Path)
    parser.add_argument("driver_header", type=Path, help="drivers/common/include/Sm8750DspMemory.h")
    args = parser.parse_args()
    try:
        hits = conflicts(args.mdt.read_bytes(), args.driver_header.read_text())
    except (ValueError, OSError, KeyError, TypeError) as error:
        print(f"UNKNOWN: {error}", file=sys.stderr)
        return 1
    for hit in hits:
        print(hit)
    print("BLOCKED: overlapping allocations" if hits else "No overlap at recorded addresses. Boot safety unverified.")
    return 2 if hits else 0


if __name__ == "__main__":
    sys.exit(main())
