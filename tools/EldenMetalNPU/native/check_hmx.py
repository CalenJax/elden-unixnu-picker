#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check LLVM #240595 v73_hmx.s encodings after assembler and linker."""
from pathlib import Path
import struct
import sys


def check_loads(image):
    """Accept the V79 layout tested on TB322FC, including the data page."""
    if len(image) < 52 or image[:6] != b"\x7fELF\x01\x01" or struct.unpack_from("<HH", image, 16) != (3, 164):
        raise ValueError("expected a little-endian Hexagon ELF32 shared object")
    start, = struct.unpack_from("<I", image, 28)
    stride, count = struct.unpack_from("<HH", image, 42)
    if stride != 32 or not count or start + stride * count > len(image):
        raise ValueError("invalid program header table")
    flags = []
    end = 0
    for i in range(count):
        kind, off, va, _, size, mem, permissions, align = struct.unpack_from("<8I", image, start + stride*i)
        if kind != 1:
            continue
        if not 0 < size <= mem or off + size > len(image):
            raise ValueError("need a file-backed PT_LOAD")
        if align != 4096 or (off | va) & 4095 or va < end or va + mem > 1 << 32:
            raise ValueError("invalid PT_LOAD alignment or extent")
        end = va + mem
        flags.append(permissions)
    if flags != [4, 5, 6, 6]:
        raise ValueError("unexpected V79 segment permissions")


def check(text, image, *, require_panel=False):
    check_loads(image)
    # Rs is bits 20:16 and Rt is bits 12:8. Check the packet bits too.
    expected = {3: 0xa6e0c013, 4: 0x9200c3fe | 3<<16,
                6: 0x920040e2 | 4<<8, 7: 0x9200e0ef | 1<<16 | 4<<8,
                10: 0xa6e0da10 | 5<<16, 11: 0xa6e0c018 | 2<<16 | 6<<8}
    if require_panel and len(text) != 120:
        raise ValueError("missing HMX panel")
    if len(text) not in (52, 120) or image.count(text) != 1:
        raise ValueError("missing or duplicated HMX tile")
    words = struct.unpack_from("<13I", text)
    if len(text) == 120:
        panel = struct.unpack_from("<14I", text, 64)
        if panel != (0x7064c007, *words[:5], 0x6007c008, *words[6:]):
            raise ValueError("invalid variable-depth HMX panel")
    if any(words[pos]!=enc for pos,enc in expected.items()):
        raise ValueError("wrong HMX packet")
    print("PASS linked HMX tile packets (offline only)")

if __name__=="__main__":
    check(*(Path(p).read_bytes() for p in sys.argv[1:]), require_panel=True)
