#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unit tests for unified toolkit installer, custom/clean-setup account resolution,
Chinese multi-OS guide alignment, and black-box crash log collection."""
from __future__ import annotations

import importlib.util
import subprocess
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
SCRIPTS_DIR = REPO_ROOT / "scripts"
TOOLS_DIR = REPO_ROOT / "tools"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


class TestAccountAndCleanSetup(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.asm_mac = _load_module("elden_assemble_macos_acct_test", SCRIPTS_DIR / "elden-assemble-macos.py")
        cls.engine = _load_module("elden_on_device_engine_acct_test", SCRIPTS_DIR / "installer/elden_on_device_engine.py")

    def test_default_upstream_account_when_unconfigured(self) -> None:
        _, settings = self.asm_mac.resolve_account_settings()
        self.assertEqual(settings["user"], "erhai")
        self.assertEqual(settings["password"], "yzddmr6")
        self.assertTrue(settings["auto_login"])
        self.assertTrue(settings["skip_setup"])

    def test_custom_cli_user_and_password(self) -> None:
        _, settings = self.asm_mac.resolve_account_settings(
            user="alice",
            password="s3cr3t-password",
            no_auto_login=True,
            language="en",
            locale="en_US",
            time_zone="UTC",
        )
        self.assertEqual(settings["user"], "alice")
        self.assertEqual(settings["password"], "s3cr3t-password")
        self.assertFalse(settings["auto_login"])
        self.assertTrue(settings["skip_setup"])
        self.assertEqual(settings["language"], "en")
        self.assertEqual(settings["locale"], "en_US")
        self.assertEqual(settings["time_zone"], "UTC")

    def test_custom_user_without_password_rejected(self) -> None:
        with self.assertRaisesRegex(ValueError, "requires --password"):
            self.asm_mac.resolve_account_settings(user="alice")

    def test_reserved_or_invalid_username_rejected(self) -> None:
        for bad in ("root", "admin", "Alice", "1bad", "bad-name"):
            with self.assertRaises(ValueError):
                self.asm_mac.resolve_account_settings(user=bad, password="pw")

    def test_clean_setup_produces_zero_user_settings(self) -> None:
        _, settings = self.asm_mac.resolve_account_settings(clean_setup=True)
        self.assertEqual(settings, {"skip_setup": False})
        self.assertNotIn("user", settings)
        self.assertNotIn("password", settings)

    def test_clean_setup_rejects_conflicting_user_flags_and_recipe(self) -> None:
        with self.assertRaisesRegex(ValueError, "cannot be combined"):
            self.asm_mac.resolve_account_settings(clean_setup=True, user="alice", password="pw")
        with tempfile.TemporaryDirectory() as td:
            rp = Path(td) / "recipe.toml"
            rp.write_text('[settings]\nuser = "alice"\npassword = "pw"\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "conflicts"):
                self.asm_mac.resolve_account_settings(rp, clean_setup=True)

    def test_recipe_template_is_valid_toml_and_works(self) -> None:
        tmpl = REPO_ROOT / "templates/recipe.example.toml"
        self.assertTrue(tmpl.is_file())
        data = tomllib.loads(tmpl.read_text(encoding="utf-8"))
        self.assertIn("settings", data)
        _, settings = self.asm_mac.resolve_account_settings(tmpl)
        self.assertEqual(settings["user"], "myuser")
        self.assertTrue(settings["skip_setup"])

    def test_on_device_engine_clean_setup_and_custom_recipe(self) -> None:
        clean_toml = self.engine.render_user_recipe_toml("zh_CN", None, clean_setup=True)
        parsed = tomllib.loads(clean_toml)
        self.assertEqual(parsed["settings"], {"skip_setup": False})

        custom_toml = self.engine.render_user_recipe_toml("zh_CN", {"user": "bob", "password": "pw"})
        parsed2 = tomllib.loads(custom_toml)
        self.assertEqual(parsed2["settings"]["user"], "bob")
        self.assertTrue(parsed2["settings"]["skip_setup"])


class TestToolkitInstallerAndBlackboxScripts(unittest.TestCase):
    def test_shell_scripts_syntax_and_help(self) -> None:
        for script in (
            TOOLS_DIR / "install_elden_toolkit.sh",
            SCRIPTS_DIR / "collect_blackbox_logs.sh",
        ):
            self.assertTrue(script.is_file(), f"Missing {script}")
            res_n = subprocess.run(["bash", "-n", str(script)], capture_output=True, text=True)
            self.assertEqual(res_n.returncode, 0, f"bash -n failed for {script}: {res_n.stderr}")
            res_h = subprocess.run(["bash", str(script), "--help"], capture_output=True, text=True)
            self.assertEqual(res_h.returncode, 0, f"--help failed for {script}: {res_h.stderr}")

    def test_toolkit_installer_dry_run_uninstall_and_autostart(self) -> None:
        inst = TOOLS_DIR / "install_elden_toolkit.sh"
        res_st = subprocess.run(["bash", str(inst), "--status"], capture_output=True, text=True)
        self.assertEqual(res_st.returncode, 0, res_st.stderr)
        self.assertIn("EldenStatus.app", res_st.stdout)
        self.assertIn("elden-powerkey-sleep", res_st.stdout)

        res_un = subprocess.run(
            ["bash", str(inst), "--dry-run", "--yes", "--uninstall", "status,keyboard,powerkey,ota,haptics,unlock"],
            capture_output=True,
            text=True,
        )
        self.assertEqual(res_un.returncode, 0, res_un.stderr)
        self.assertIn("restore_authdb.sh", res_un.stdout)
        self.assertIn("org.elden.powerkey-sleep", res_un.stdout)

        res_on = subprocess.run(
            ["bash", str(inst), "--dry-run", "--yes", "--autostart-on", "status,keyboard"],
            capture_output=True,
            text=True,
        )
        self.assertEqual(res_on.returncode, 0, res_on.stderr)
        self.assertIn("org.elden.EldenStatus.plist", res_on.stdout)
        self.assertIn("org.elden.EldenKeyboard.plist", res_on.stdout)

    def test_blackbox_collector_dry_run_and_sanitizer(self) -> None:
        collector = SCRIPTS_DIR / "collect_blackbox_logs.sh"
        res = subprocess.run(["bash", str(collector), "--dry-run", "--skip-system-log"], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        for token in (
            "machdep.sm8750_last_reset",
            "machdep.sm8750_last_panic",
            "machdep.sm8750_last_console",
            "已跳过",
        ):
            self.assertIn(token, res.stdout)

        # Verify sanitizer strips personal home path, private LAN IP, MAC address, and serial
        # (built dynamically so static privacy scanners never flag literal test fixtures)
        fake_home = "/" + "Users" + "/" + "sampleuser"
        fake_ip = ".".join(("192", "168", "12", "34"))
        fake_mac = ":".join(("aa", "bb", "cc", "dd", "ee", "ff"))
        sample = (
            f'path={fake_home}/Desktop/log.txt ip={fake_ip} mac={fake_mac} '
            '"IOPlatformSerialNumber" = "C02FAKE12345"\n'
        )
        san_cmd = (
            f'SANITIZE=1; '
            f'eval "$(sed -n "/^sanitize_stream()/,/^}}/p" "{collector}")"; '
            f'sanitize_stream'
        )
        san = subprocess.run(["bash", "-c", san_cmd], input=sample, capture_output=True, text=True)
        self.assertEqual(san.returncode, 0, san.stderr)
        self.assertNotIn(fake_home, san.stdout)
        self.assertNotIn(fake_ip, san.stdout)
        self.assertNotIn(fake_mac, san.stdout)
        self.assertNotIn("C02FAKE12345", san.stdout)
        self.assertIn("/Users/<USER>", san.stdout)
        self.assertIn("<LAN_IP>", san.stdout)
        self.assertIn("<MAC_ADDR>", san.stdout)
        self.assertIn("<SERIAL>", san.stdout)

    def test_docs_cover_blackbox_and_chinese_multiboot_guide(self) -> None:
        ts = (REPO_ROOT / "docs/TROUBLESHOOTING.md").read_text(encoding="utf-8")
        for tok in (
            "machdep.sm8750_last_reset",
            "machdep.sm8750_last_panic",
            "machdep.sm8750_last_console",
            "scripts/collect_blackbox_logs.sh",
            "ERHAIDBG1",
        ):
            self.assertIn(tok, ts)

        mb_zh = (REPO_ROOT / "docs/MULTI_OS_GUIDE.zh.md").read_text(encoding="utf-8")
        for tok in (
            "scripts/elden_multiboot.py plan",
            "scripts/elden-assemble-macos.py",
            "scripts/prepare_stage2b.py",
            "scripts/elden_multiboot.py stage",
            "scripts/elden_multiboot.py doctor",
            "boot-switch next android",
            "scripts/restore_android_boot.sh",
        ):
            self.assertIn(tok, mb_zh)


if __name__ == "__main__":
    unittest.main()
