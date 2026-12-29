# SPDX-License-Identifier: BSD-2-Clause-Patent
"""No tablet, firmware or Apple SDK is required for the ELF and driver checks."""
from pathlib import Path
import hashlib
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.EldenMetalNPU.native import stage as native
from tools.EldenMetalNPU.native.check_hmx import check, check_loads
from tools.EldenMetalNPU.runtime.adreno import UNIT, build as rebuild_adreno
from tools.EldenMetalNPU.runtime.driver import stage


def synthetic_module():
    image = bytearray(0x3010)
    image[:6] = b"\x7fELF\x01\x01"
    struct.pack_into("<HH", image, 16, 3, 164)
    struct.pack_into("<I", image, 28, 52)
    struct.pack_into("<HH", image, 42, 32, 4)
    for i, (va, mode) in enumerate([(0, 4), (4096, 5), (8192, 6), (16384, 6)]):
        struct.pack_into("<8I", image, 52 + 32*i, 1, i*4096, va, 0, 16 if i == 3 else 512, 4096, mode, 4096)
    return image


class EldenHMX(unittest.TestCase):
    def test_v79_data_load(self):
        image = synthetic_module()
        check_loads(image)
        for word, value in [(1, 0x20b8), (2, 0x30b8), (4, 0), (4, 17), (6, 7), (7, 128)]:
            with self.subTest(word=word, value=value):
                malformed = image.copy()
                struct.pack_into("<I", malformed, 52 + 3*32 + word*4, value)
                with self.assertRaises(ValueError):
                    check_loads(malformed)

    def test_hmx_packets(self):
        image = synthetic_module()
        tile = struct.pack("<13I", 0, 0, 0, 0xa6e0c013, 0x9203c3fe, 0,
                           0x920044e2, 0x9201e4ef, 0, 0, 0xa6e5da10, 0xa6e2c618, 0)
        image[4096:4096+len(tile)] = tile
        check(tile, image)
        with self.assertRaises(ValueError):
            check(tile, image + tile)
        image[4096 + 6*4] ^= 1
        with self.assertRaises(ValueError):
            check(image[4096:4096+len(tile)], image)

    def test_hmx_panel_packets(self):
        image = synthetic_module()
        tile = (0, 0, 0, 0xa6e0c013, 0x9203c3fe, 0, 0x920044e2, 0x9201e4ef,
                0, 0, 0xa6e5da10, 0xa6e2c618, 0)
        panel = (0x7064c007, *tile[:5], 0x6007c008, *tile[6:])
        code = struct.pack("<13I12x14I", *tile, *panel)
        image[4096:4096+len(code)] = code
        check(code, image, require_panel=True)
        with self.assertRaisesRegex(ValueError, "missing HMX panel"):
            check(code[:52], image, require_panel=True)
        for i in range(14):
            with self.subTest(word=i):
                damaged = image.copy()
                damaged[4096 + 64 + 4*i] ^= 1
                with self.assertRaisesRegex(ValueError, "variable-depth"):
                    check(damaged[4096:4096+len(code)], damaged, require_panel=True)

    def test_adreno_requires_isolated_matching_build(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td).resolve()
            src, build = root/"src", root/"build"
            unit = src/UNIT
            unit.parent.mkdir(parents=True)
            unit.write_text("unmatched")
            lib = build/"libadreno.a"
            for target in (src/"out", build/"out", root):
                with self.assertRaisesRegex(ValueError, "outside"):
                    rebuild_adreno(src, build, lib, target, "unused-ar")
            with self.assertRaisesRegex(ValueError, "matching Darwin"):
                rebuild_adreno(src, build, lib, root/"out", "unused-ar")
            self.assertFalse((root/"out").exists())
            self.assertEqual(unit.read_text(), "unmatched")

    def test_bundled_cdsp_sources(self):
        for name, digest in (("cdsp-support.patch", native.SUPPORT), ("CdspHardware.inc", native.HARDWARE)):
            with self.subTest(name=name):
                data = (native.HERE / name).read_bytes()
                self.assertEqual(hashlib.sha256(data).hexdigest(), digest)
        diff = (native.HERE / "cdsp-support.patch").read_text()
        self.assertIn("Sm8750CdspWire.h", diff)
        self.assertNotIn("ErhaiNpu.cpp", diff)
        self.assertNotIn("Sm8750Cdsp.cpp", diff)

    def test_native_rejects_unpinned_diff_before_staging(self):
        with tempfile.TemporaryDirectory() as td:
            src, out, diff = Path(td)/"src", Path(td)/"out", Path(td)/"510.diff"
            src.mkdir()
            diff.write_bytes(b"unexpected")
            with self.assertRaisesRegex(ValueError, "diff digest"):
                native.stage(src, diff, out, False, queue=True)
            with self.assertRaisesRegex(ValueError, "outside"):
                native.stage(src, None, src/"out", False, queue=True)
            self.assertFalse(out.exists())
            self.assertEqual(list(src.iterdir()), [])

    def test_driver_rejects_drift_before_copy(self):
        with tempfile.TemporaryDirectory() as td:
            src, out = Path(td)/"src", Path(td)/"out"
            driver = src/"driver"
            driver.mkdir(parents=True)
            (driver/"Pipeline.mm").write_text("unmatched")
            with self.assertRaisesRegex(ValueError, "need TurnipMetal"):
                stage(src, out)
            self.assertFalse(out.exists())
            with self.assertRaisesRegex(ValueError, "outside"):
                stage(src, src/"out")
            with self.assertRaisesRegex(ValueError, "reference must stay isolated"):
                stage(src, out, isolated=False, reference=True)


if __name__ == "__main__":
    unittest.main()
