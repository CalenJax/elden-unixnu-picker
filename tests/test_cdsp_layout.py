# SPDX-License-Identifier: BSD-2-Clause-Patent
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from scripts.check_cdsp_layout import conflicts

HEADER = """
#define SM8750_DSP_MEMORY_BASE 0x9d200000ull
#define SM8750_DSP_MEMORY_BYTES 0x1900000ull
#define SM8750_DSP_MEMORY_SENSORS 0x9d200000ull
#define SM8750_DSP_MEMORY_SENSORS_BYTES 0x800000ull
#define SM8750_DSP_MEMORY_AUDIO 0x9da00000ull
#define SM8750_DSP_MEMORY_AUDIO_BYTES 0x1000000ull
"""


def synthetic_mdt(addr, memsz):
    data = bytearray(84)
    data[:7] = b"\x7fELF\x01\x01\x01"
    struct.pack_into("<HH", data, 16, 2, 164)
    struct.pack_into("<I", data, 28, 52)
    struct.pack_into("<HH", data, 42, 32, 1)
    # No file payload. A zero-fill segment still occupies its full memory range.
    struct.pack_into("<8I", data, 52, 1, 0, 0, addr, 0, memsz, 0, 0)
    return data


class CdspLayout(unittest.TestCase):
    def test_exclusive_window(self):
        data = synthetic_mdt(0x9D200000, 0x1900000)
        exclusive = HEADER.split("#define SM8750_DSP_MEMORY_SENSORS")[0] + """
#define SM8750_DSP_MEMORY_CDSP_EXCLUSIVE 1
#define SM8750_SENSOR_IOVA 0x60000000u
#define SM8750_SENSOR_IOVA_BYTES 0x800000u
"""
        self.assertFalse(conflicts(data, exclusive))
        for bad in (exclusive.replace("EXCLUSIVE 1", "EXCLUSIVE 0"),
                    exclusive.replace("0x60000000", "0x9d200000"),
                    exclusive.replace("0x800000u", "0x800000u + 4"),
                    exclusive + "#undef SM8750_DSP_MEMORY_CDSP_EXCLUSIVE",
                    exclusive + "#define SM8750_SENSOR_PA 0x9d200000",
                    exclusive + "#define SM8750_DSP_MEMORY_SENSORS 0x9d200000ull",
                    exclusive + "#define SM8750_SENSOR_IOVA 0x60000000u"):
            with self.assertRaises(ValueError):
                conflicts(data, bad)
        with self.assertRaises(ValueError):
            conflicts(synthetic_mdt(0x9D200000, 0x1900001), exclusive)

    def test_sensor_audio_collision(self):
        hits = conflicts(synthetic_mdt(0x9D9FF000, 8192), HEADER)
        self.assertEqual(hits, [
            "SENSORS PT_LOAD[0] [0x9d9ff000, 0x9da00000)",
            "AUDIO PT_LOAD[0] [0x9da00000, 0x9da01000)",
        ])

    def test_boundaries(self):
        self.assertFalse(conflicts(synthetic_mdt(0x9EA00000, 0x100000), HEADER))
        self.assertEqual(len(conflicts(synthetic_mdt(0x9D200000, 0x800000), HEADER)), 1)

    def test_reject_unknown(self):
        data = synthetic_mdt(0x9D200000, 4096)
        for bad in (data[:40], data[:-1], synthetic_mdt(0x9EB00000, 4096), synthetic_mdt(0, 0)):
            with self.assertRaises(ValueError):
                conflicts(bad, HEADER)
        for header in ("", HEADER + HEADER, HEADER.replace("0x1900000", "0x1800000")):
            with self.assertRaises(ValueError):
                conflicts(data, header)
