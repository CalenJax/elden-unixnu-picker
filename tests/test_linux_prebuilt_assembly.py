#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for scripts/elden-assemble-linux.py (zero-Docker / zero-Xcode / zero-KDK Linux prebuilt assembler)."""
from __future__ import annotations

import hashlib
import importlib.util
import json
from pathlib import Path
import struct
import sys
import tempfile
import tomllib
import unittest
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[1]
CFG_PATH = REPO_ROOT / "config/elden_config.toml"


def _load(name: str, rel: str):
    p = REPO_ROOT / rel
    spec = importlib.util.spec_from_file_location(name, p)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


LINUX_ASM = _load("elden_assemble_linux", "scripts/elden-assemble-linux.py")
MACOS_ASM = _load("elden_assemble_macos_for_linux_test", "scripts/elden-assemble-macos.py")


class TestLinuxPrebuiltAssembler(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.cfg = tomllib.loads(CFG_PATH.read_text(encoding="utf-8"))

    def test_rejects_non_linux_platform_with_macos_hint(self) -> None:
        issues = LINUX_ASM.check_linux_host_prerequisites(platform_name="darwin")
        self.assertEqual(len(issues), 1)
        self.assertIn("elden-assemble-macos.py", issues[0])

    def test_kvm_prerequisite_check_reports_missing_tools_and_apt_hint(self) -> None:
        with (
            mock.patch.object(LINUX_ASM.shutil, "which", return_value=None),
            mock.patch.object(LINUX_ASM, "_has_liblzfse", return_value=False),
            mock.patch.object(LINUX_ASM, "_has_cryptography", return_value=False),
            mock.patch.object(LINUX_ASM.Path, "exists", return_value=False),
        ):
            issues = LINUX_ASM.check_linux_host_prerequisites(platform_name="linux")
        joined = "\n".join(issues)
        self.assertIn("zstd", joined)
        self.assertIn("liblzfse.so.1", joined)
        self.assertIn("cryptography", joined)
        self.assertIn("qemu-system-x86_64", joined)
        self.assertIn("busybox", joined)
        self.assertIn("/dev/kvm", joined)
        self.assertIn("sudo apt install", joined)

    def test_kvm_prerequisite_check_passes_when_prebuilt_dir_and_tools_present(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            pdir = Path(td)
            (pdir / "host-tools.json").write_text("{}\n", encoding="utf-8")
            (pdir / "macho-inventory").write_bytes(b"\x7fELF")
            with (
                mock.patch.object(LINUX_ASM.shutil, "which", side_effect=lambda x: f"/usr/bin/{x}" if x in ("zstd", "qemu-system-x86_64", "busybox") else None),
                mock.patch.object(LINUX_ASM, "_has_liblzfse", return_value=True),
                mock.patch.object(LINUX_ASM, "_has_cryptography", return_value=True),
                mock.patch.object(LINUX_ASM.Path, "exists", return_value=True),
                mock.patch.object(LINUX_ASM.os, "access", return_value=True),
            ):
                issues = LINUX_ASM.check_linux_host_prerequisites(
                    apfs_prebuilt_dir=pdir,
                    platform_name="linux",
                )
        self.assertEqual(issues, [])

    def test_apfs_local_prerequisite_check_requires_root_ko_and_bins(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            ko = root / "apfs.ko"
            ko.write_bytes(b"KO")
            bins = root / "bin"
            bins.mkdir()
            (bins / "mkapfs").write_bytes(b"MK")
            (bins / "apfsck").write_bytes(b"CK")
            (bins / "macho-inventory").write_bytes(b"MI")

            with (
                mock.patch.object(LINUX_ASM.os, "geteuid", return_value=1000),
                mock.patch.object(LINUX_ASM.shutil, "which", return_value="/usr/bin/ok"),
                mock.patch.object(LINUX_ASM, "_has_liblzfse", return_value=True),
                mock.patch.object(LINUX_ASM, "_has_cryptography", return_value=True),
            ):
                issues = LINUX_ASM.check_linux_host_prerequisites(
                    apfs_local=True,
                    apfs_ko=ko,
                    apfs_bin_dir=bins,
                    platform_name="linux",
                )
            self.assertTrue(any("sudo" in i for i in issues), issues)

            with (
                mock.patch.object(LINUX_ASM.os, "geteuid", return_value=0),
                mock.patch.object(LINUX_ASM.shutil, "which", return_value="/usr/bin/ok"),
                mock.patch.object(LINUX_ASM, "_has_liblzfse", return_value=True),
                mock.patch.object(LINUX_ASM, "_has_cryptography", return_value=True),
            ):
                issues_ok = LINUX_ASM.check_linux_host_prerequisites(
                    apfs_local=True,
                    apfs_ko=ko,
                    apfs_bin_dir=bins,
                    platform_name="linux",
                )
            self.assertEqual(issues_ok, [])

    def test_order_modules_for_elden_places_thermal_before_ufs(self) -> None:
        mods = list(self.cfg["profiles"]["gpu_touch_wifi_usb_v017_dpuflip"]["modules"])
        ordered = LINUX_ASM.order_modules_for_elden(mods, REPO_ROOT)
        self.assertEqual(set(ordered), set(mods))
        self.assertLess(ordered.index("Sm8750Thermal"), ordered.index("NativeUfs"))

    def test_compile_host_macho_inventory_prefers_verified_prebuilt(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            up = root / "up"
            (up / "image").mkdir(parents=True)
            src = up / "image/macho_inventory.c"
            src.write_text("int main(void){return 0;}\n", encoding="utf-8")
            pdir = root / "prebuilt-tools"
            pdir.mkdir()
            scanner = pdir / "macho-inventory"
            scanner.write_bytes(b"\x7fELFSCANNER")
            meta = {
                "macho_inventory_sha256": hashlib.sha256(src.read_bytes()).hexdigest(),
                "files": {"macho-inventory": hashlib.sha256(scanner.read_bytes()).hexdigest()},
            }
            (pdir / "host-tools.json").write_text(json.dumps(meta), encoding="utf-8")
            got = LINUX_ASM.compile_host_macho_inventory(up, root / "work", prebuilt_dir=pdir)
            self.assertEqual(got, scanner)

    def test_decompress_im4p_kernelcache_linux_fat_and_sha_check(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            macho = struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 12, 0, 0, 0, 0) + b"\x00" * 64
            # Wrap inside a 1-slice FAT archive (0xCAFEBABE)
            fat_hdr = struct.pack(">II5I", 0xCAFEBABE, 1, 0x0100000C, 2, 64, len(macho), 14)
            fat = fat_hdr.ljust(64, b"\x00") + macho

            def _tlv(tag: int, body: bytes) -> bytes:
                assert len(body) < 128
                return bytes([tag, len(body)]) + body

            im4p_body = _tlv(0x16, b"IM4P") + _tlv(0x16, b"krnl") + _tlv(0x16, b"desc") + _tlv(0x04, b"FAKE_LZFSE")
            im4p = _tlv(0x30, im4p_body)
            im4p_p = root / "kernelcache.im4p"
            im4p_p.write_bytes(im4p)
            out_p = root / "desktop_collection.bin"
            want_sha = hashlib.sha256(macho).hexdigest()

            with mock.patch.object(LINUX_ASM, "decode_lzfse_linux", return_value=fat):
                res = LINUX_ASM.decompress_im4p_kernelcache_linux(im4p_p, out_p, want_sha)
            self.assertEqual(res, out_p)
            self.assertEqual(out_p.read_bytes(), macho)

    def test_guest_safe_scanner_context_remaps_tmp_scanner_for_kvm(self) -> None:
        captured: dict = {}

        class FakeLocal:
            pass

        class FakeVm:
            Local = FakeLocal

            @staticmethod
            def q(v):
                return f"'{v}'"

            @staticmethod
            def job(tools, name, script, disks, log, *args, **kwargs):
                captured["script"] = script
                captured["binaries"] = kwargs.get("binaries")
                return "OK"

        scanner = Path("/tmp/elden-linux-work/macho-inventory-linux")
        with LINUX_ASM.guest_safe_scanner_context(FakeVm, scanner):
            FakeVm.job(object(), "macho-inventory", f"'{scanner}' /image/Project > /dev/vdb", [], Path("/tmp/a.log"))
        self.assertIn("/usr/bin/macho-inventory", captured["script"])
        self.assertNotIn("/tmp/elden-linux-work/macho-inventory-linux", captured["script"])
        self.assertEqual(captured["binaries"], {"/usr/bin/macho-inventory": scanner})

    def test_dry_run_end_to_end_with_mocked_linux_prereqs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            up = root / "up"
            (up / "tools/build-support").mkdir(parents=True)
            (up / "tools/build-support/collection.py").write_text("# stub\n", encoding="utf-8")
            fw_dir = root / "fw"
            fw_dir.mkdir()
            prebuilt_dir = root / "prebuilt"
            prebuilt_dir.mkdir()

            cfg_copy = json.loads(json.dumps(self.cfg))
            for sha_key, fname, _rel, size_key, alt_key in MACOS_ASM.TEN_FIRMWARE_SPECS:
                data = f"linux-test-{fname}".encode()
                (fw_dir / fname).write_bytes(data)
                h = hashlib.sha256(data).hexdigest()
                cfg_copy["firmware"][sha_key] = h
                if size_key:
                    cfg_copy["firmware"][size_key] = len(data)
                if alt_key:
                    cfg_copy["firmware"][alt_key] = []
            for fname, key in (
                ("gen80000_sqe.fw", "sqe_fw_sha256"),
                ("gen80000_aqe.fw", "aqe_fw_sha256"),
                ("gen80000_gmu.bin", "gmu_bin_sha256"),
            ):
                data = f"linux-test-{fname}".encode()
                (fw_dir / fname).write_bytes(data)
                cfg_copy["firmware"][key] = hashlib.sha256(data).hexdigest()

            fake_prebuilt_mod = mock.MagicMock()
            fake_prebuilt_mod.verify_prebuilt_dist.return_value = []
            real_load = LINUX_ASM.load_module

            def _fake_load(name: str, path: Path):
                if name == "elden_pack_prebuilt":
                    return fake_prebuilt_mod
                return real_load(name, path)

            with (
                mock.patch.object(LINUX_ASM, "check_linux_host_prerequisites", return_value=[]),
                mock.patch.object(LINUX_ASM, "load_module", side_effect=_fake_load),
                mock.patch.object(LINUX_ASM.tomllib, "loads", return_value=cfg_copy),
            ):
                rc = LINUX_ASM.main(
                    [
                        "--prebuilt", str(prebuilt_dir),
                        "--upstream", str(up),
                        "--fw-dir", str(fw_dir),
                        "--work", str(root / "work"),
                        "--dry-run",
                    ]
                )
            self.assertEqual(rc, 0)


if __name__ == "__main__":
    unittest.main()
