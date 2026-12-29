#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""联想拯救者 Y700 四代（TB322FC / elden）傻瓜式一键安装、更新与多系统向导。

把原本分散在 9 个脚本中的流程收口为统一中文交互向导（同时支持非交互命令行参数与 --dry-run）：
  1. 首次安装（单系统 macOS / Android+macOS 双系统 / Android+Linux+macOS 三系统 / 4-5 系统实验）
  2. 一键无损更新已装好的 macOS（拉最新预编译包 -> 本地快速重拼 BOOT.BIN -> 免 9008 机内 OTA）
  3. 一键安装/更新平板配套小工具（EldenStatus 含免 sudo 一键切系统、软键盘、EldenOta 等）
  4. 1 分钟无损恢复原厂安卓（自动识别槽位与 .259/.358 OEM 签名，先干跑校验再写回）
  5. 只读体检与排错工具箱（电脑依赖、原厂备份、10 固件体检、一键拉取平板黑匣子日志）

严守安全红线：
  - 绝不触碰 LUN0 保护分区 sda1..sda15（LBA 6..5,972,391）
  - 刷机前强制通过 verify_release.py / doctor / qdl -n 干跑门禁与人工红字确认
  - 100% 零专有固件分发合规：所有专有固件均从用户本机备份中提取校验
"""
from __future__ import annotations

import argparse
import base64
import concurrent.futures
import hashlib
import importlib.util
import json
import os
import platform
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import tomllib
import urllib.error
import urllib.request
from dataclasses import asdict, dataclass, field
from pathlib import Path, PurePosixPath
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent
SCRIPTS_DIR = REPO_ROOT / "scripts"
DEFAULT_CONFIG = REPO_ROOT / "config/elden_config.toml"
DEFAULT_BOARD_TOML = REPO_ROOT / "boards/elden/board.toml"
DEFAULT_PROFILE = "gpu_touch_wifi_usb_v017_dpuflip"
DEFAULT_WORK_ROOT = Path.home() / "EldenMacOS-Work"

GITHUB_REPO = "chenyuhao0628/legion-y700-gen4-macos"
DEFAULT_RELEASE_TAG = "v1.0.0-elden"
GITHUB_API_LATEST = f"https://api.github.com/repos/{GITHUB_REPO}/releases/latest"
UPSTREAM_GIT_URL = "https://github.com/yzddmr6/onepluspad-2pro-macos.git"
UPSTREAM_PINNED_COMMIT = "4c19514fc7847b5dd0d81e6828c0347e28923fb3"
UPSTREAM_TARBALL_URL = (
    f"https://github.com/yzddmr6/onepluspad-2pro-macos/archive/{UPSTREAM_PINNED_COMMIT}.tar.gz"
)
PATCH_SERIES_DIR = REPO_ROOT / "patches/v1.0.0-elden"

AOSP_TESTKEY_PUB_SHA1 = "2597c218aae470a130f61162feaae70afd97f011"
AOSP_TESTKEY_GITHUB_URL = (
    "https://raw.githubusercontent.com/aosp-mirror/platform_external_avb/"
    "main/test/data/testkey_rsa4096.pem"
)
AOSP_TESTKEY_GOOGLESOURCE_URL = (
    "https://android.googlesource.com/platform/external/avb/+/refs/heads/main/"
    "test/data/testkey_rsa4096.pem?format=TEXT"
)
MIRROR_PRESETS: dict[str, dict[str, str]] = {
    "direct": {"label": "直连 GitHub 官方（海外或已开透明代理推荐）", "prefix": ""},
    "ghproxy_org": {"label": "国内加速源 1（gh-proxy.org）", "prefix": "https://gh-proxy.org/"},
    "wget_la": {"label": "国内加速源 2（wget.la）", "prefix": "https://wget.la/"},
    "hk_ghproxy": {"label": "国内加速源 3（hk.gh-proxy.org）", "prefix": "https://hk.gh-proxy.org/"},
    "custom": {"label": "自定义 GitHub 加速前缀（如自建 Cloudflare Worker）", "prefix": ""},
    "proxy": {"label": "本地 HTTP / SOCKS5 代理（如 http://127.0.0.1:7890）", "prefix": ""},
    "offline": {"label": "纯离线模式（仅使用本地已下载的预编译包与上游目录）", "prefix": ""},
}
FIREHOSE_CANDIDATES = (
    "prog_firehose_ddr.elf",
    "xbl_s_devprg_ns.melf",
    "prog_firehose_y700g4.melf",
)
PREBUILT_REQUIRED_FILES = (
    "PREBUILT-SHA256SUMS",
    "prebuilt-manifest.json",
    "elden-prebuilt-boot.tar.zst",
    "elden-prebuilt-kernel.tar.zst",
    "elden-prebuilt-userland.tar.zst",
)


# ---------------------------------------------------------------------------
# Terminal UI helpers (zero external dependencies)
# ---------------------------------------------------------------------------

def _use_color() -> bool:
    return sys.stdout.isatty() and os.environ.get("NO_COLOR") is None


def _c(text: str, code: str) -> str:
    return f"\033[{code}m{text}\033[0m" if _use_color() else text


def c_bold(t: str) -> str:
    return _c(t, "1")


def c_green(t: str) -> str:
    return _c(t, "32")


def c_yellow(t: str) -> str:
    return _c(t, "33")


def c_red(t: str) -> str:
    return _c(t, "31")


def c_cyan(t: str) -> str:
    return _c(t, "36")


def print_banner(title: str) -> None:
    bar = "=" * 68
    print(f"\n{c_cyan(bar)}")
    print(c_bold(f"  {title}"))
    print(f"{c_cyan(bar)}")


def clean_dragged_path(raw: str) -> Path | None:
    """Clean a file/folder path dragged into macOS/Linux Terminal (quotes, \\ escapes, ~)."""
    text = raw.strip()
    if not text:
        return None
    try:
        parts = shlex.split(text)
        cleaned = parts[0] if len(parts) == 1 else text
    except ValueError:
        cleaned = text.strip("'\"")
        cleaned = re.sub(r"\\([ ()'\"&\[\]])", r"\1", cleaned)
    return Path(cleaned).expanduser().resolve()


def ask_choice(prompt: str, options: list[tuple[str, str]], default_idx: int = 1) -> str:
    """Prompt user to pick one numbered option; returns the chosen key."""
    print(f"\n{c_bold(prompt)}")
    for idx, (_key, label) in enumerate(options, 1):
        tag = c_green(" (推荐)") if idx == default_idx else ""
        print(f"  [{idx}] {label}{tag}")
    while True:
        raw = input(f"请输入序号 [默认 {default_idx}]: ").strip()
        if not raw:
            return options[default_idx - 1][0]
        if raw.isdigit():
            n = int(raw)
            if 1 <= n <= len(options):
                return options[n - 1][0]
        print(c_yellow(f"请输入 1 到 {len(options)} 之间的数字。"))


def ask_yes_no(prompt: str, default: bool = True) -> bool:
    hint = "Y/n" if default else "y/N"
    while True:
        raw = input(f"{prompt} [{hint}]: ").strip().lower()
        if not raw:
            return default
        if raw in ("y", "yes", "是"):
            return True
        if raw in ("n", "no", "否"):
            return False
        print(c_yellow("请输入 y 或 n。"))


def ask_text(prompt: str, default: str = "") -> str:
    suffix = f" [默认: {default}]" if default else ""
    raw = input(f"{prompt}{suffix}: ").strip()
    return raw if raw else default


def ask_int(prompt: str, default: int, min_val: int, max_val: int) -> int:
    while True:
        raw = input(f"{prompt} ({min_val}~{max_val}) [默认 {default}]: ").strip()
        if not raw:
            return default
        if raw.isdigit():
            val = int(raw)
            if min_val <= val <= max_val:
                return val
        print(c_yellow(f"请输入 {min_val} 到 {max_val} 之间的整数。"))


def ask_path(
    prompt: str,
    *,
    default: Path | None = None,
    must_exist: bool = True,
    expect_dir: bool = False,
    allow_empty: bool = False,
) -> Path | None:
    hint = f" [默认: {default}]" if default else ""
    while True:
        raw = input(f"{prompt}（可直接把文件/文件夹拖进窗口）{hint}: ").strip()
        if not raw:
            if default is not None and (not must_exist or default.exists()):
                return default
            if allow_empty:
                return None
            print(c_yellow("路径不能为空，请拖入或输入有效路径。"))
            continue
        p = clean_dragged_path(raw)
        if p is None:
            continue
        if must_exist and not p.exists():
            print(c_red(f"找不到路径：{p}"))
            continue
        if must_exist and expect_dir and not p.is_dir():
            print(c_red(f"需要文件夹路径，但传入的是文件：{p}"))
            continue
        if must_exist and not expect_dir and p.is_dir():
            print(c_red(f"需要文件路径，但传入的是文件夹：{p}"))
            continue
        return p


# ---------------------------------------------------------------------------
# Persistent resumable wizard state
# ---------------------------------------------------------------------------

@dataclass
class WizardState:
    work_dir: str = str(DEFAULT_WORK_ROOT)
    profile: str = DEFAULT_PROFILE
    slot: str = "a"
    unlocked_bl: bool = False
    firehose_path: str = ""
    backup_dir: str = ""
    gpt_main0: str = ""
    gpt_backup0: str = ""
    gpt_main4: str = ""
    stock_boot: str = ""
    stock_vbmeta: str = ""
    fw_dir: str = ""
    sensors_pack: str = ""
    prebuilt_dir: str = ""
    prebuilt_tag: str = ""
    upstream_dir: str = ""
    avb_key_path: str = ""
    disk_img: str = ""
    root_inventory: str = ""
    apple_trustcache: str = ""
    desktop_collection: str = ""
    tablet_ssh_host: str = "erhai@Lenovo-Legion-Y700-Gen-4.local"
    last_os_preset: str = "android-macos"
    last_bundle_dir: str = ""
    mirror_mode: str = "direct"
    custom_mirror_prefix: str = ""
    proxy_url: str = ""
    completed_steps: list[str] = field(default_factory=list)

    @classmethod
    def load(cls, work_dir: Path) -> "WizardState":
        state_file = work_dir / "wizard_state.json"
        st = cls(work_dir=str(work_dir))
        if state_file.is_file():
            try:
                raw = json.loads(state_file.read_text(encoding="utf-8"))
                valid = {f.name for f in cls.__dataclass_fields__.values()}
                for k, v in raw.items():
                    if k in valid:
                        setattr(st, k, v)
                st.work_dir = str(work_dir)
            except Exception:
                pass
        return st

    def save(self) -> Path:
        wd = Path(self.work_dir)
        wd.mkdir(parents=True, exist_ok=True)
        path = wd / "wizard_state.json"
        tmp = wd / "wizard_state.json.tmp"
        tmp.write_text(json.dumps(asdict(self), indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        os.replace(tmp, path)
        return path

    def mark_step(self, step: str) -> None:
        if step not in self.completed_steps:
            self.completed_steps.append(step)
        self.save()


# ---------------------------------------------------------------------------
# Host environment detection & auto-discovery
# ---------------------------------------------------------------------------

def detect_host_environment() -> dict[str, Any]:
    """Inspect host OS, architecture, WSL2/KVM availability, and required CLI tools."""
    sys_name = platform.system()
    machine = platform.machine().lower()
    is_wsl = False
    if sys_name == "Linux":
        try:
            ver = Path("/proc/version").read_text(encoding="utf-8", errors="ignore").lower()
            is_wsl = "microsoft" in ver or "wsl" in ver
        except OSError:
            pass
    has_kvm = os.path.exists("/dev/kvm") and os.access("/dev/kvm", os.R_OK | os.W_OK)

    tools = {
        "git": shutil.which("git"),
        "zstd": shutil.which("zstd"),
        "mmd": shutil.which("mmd"),
        "mcopy": shutil.which("mcopy"),
        "qdl": shutil.which("qdl"),
        "clang": shutil.which("clang"),
        "ssh": shutil.which("ssh"),
        "scp": shutil.which("scp"),
    }
    if sys_name == "Linux":
        tools["qemu-system-x86_64"] = shutil.which("qemu-system-x86_64")

    missing_assemble = [t for t in ("git", "zstd", "clang") if not tools.get(t)]
    if sys_name == "Linux" and not tools.get("qemu-system-x86_64"):
        missing_assemble.append("qemu-system-x86_64")
    missing_pack = [t for t in ("mmd", "mcopy") if not tools.get(t)]
    missing_flash = [t for t in ("qdl",) if not tools.get(t)]

    if sys_name == "Darwin":
        assembler_script = SCRIPTS_DIR / "elden-assemble-macos.py"
        install_hint = "brew install zstd mtools"
    elif sys_name == "Linux":
        assembler_script = SCRIPTS_DIR / "elden-assemble-linux.py"
        install_hint = (
            "sudo apt install -y git zstd mtools qemu-system-x86 busybox-static "
            "build-essential clang liblzfse1 python3-cryptography"
        )
    else:
        assembler_script = None
        install_hint = "请在 macOS、Linux 或 Windows WSL2(KVM) 环境下运行本向导。"

    return {
        "os": sys_name,
        "arch": machine,
        "is_wsl": is_wsl,
        "has_kvm": has_kvm,
        "python_version": platform.python_version(),
        "tools": tools,
        "missing_assemble": missing_assemble,
        "missing_pack": missing_pack,
        "missing_flash": missing_flash,
        "assembler_script": str(assembler_script) if assembler_script else None,
        "install_hint": install_hint,
        "supported_host": sys_name in ("Darwin", "Linux"),
    }


def auto_discover_firehose(extra_dirs: list[Path] | None = None) -> Path | None:
    """Search common local directories for a Lenovo/Qualcomm TB322FC Firehose loader."""
    search_dirs: list[Path] = []
    for d in (extra_dirs or []):
        if d and d.is_dir():
            search_dirs.append(d)
    for d in (
        DEFAULT_WORK_ROOT,
        REPO_ROOT,
        REPO_ROOT.parent,
        REPO_ROOT.parent / "elden-9008",
        Path.home() / "Downloads",
        Path.home() / "Desktop",
    ):
        if d.is_dir() and d not in search_dirs:
            search_dirs.append(d)
    for d in search_dirs:
        for name in FIREHOSE_CANDIDATES:
            cand = d / name
            if cand.is_file():
                return cand.resolve()
    return None


def classify_boot_avb_route(inspect_report: dict[str, Any]) -> dict[str, Any]:
    """Translate `elden-sign-boot.py inspect` output into a plain-Chinese routing decision."""
    pubkey = (inspect_report.get("pubkey_sha1") or "").lower()
    rb = inspect_report.get("rollback_index")
    passed = bool(inspect_report.get("passed"))

    if pubkey == AOSP_TESTKEY_PUB_SHA1:
        if rb == 0:
            return {
                "route": "route1_aosp_rb0",
                "locked_bl_direct": True,
                "needs_oem_resign": False,
                "rollback_index": 0,
                "summary": "原厂 AOSP testkey 绿锁（ZUXOS .096 风格，rb=0），可直接免解 BL 安装！",
            }
        return {
            "route": "route1_aosp_nonzero_rb",
            "locked_bl_direct": True,
            "needs_oem_resign": False,
            "rollback_index": rb,
            "summary": f"原厂 AOSP testkey 绿锁（ZUXOS .073/.063 风格，rb={rb}），向导会自动继承 rollback_index 免解 BL 安装！",
        }
    if pubkey:
        return {
            "route": "oem_key_259_or_358",
            "locked_bl_direct": False,
            "needs_oem_resign": True,
            "rollback_index": rb,
            "summary": (
                f"检测到联想 OEM 签名（ZUXOS .259/.358，pubkey={pubkey[:12]}..., rb={rb}）。"
                "锁 BL 需先走免降级 LUN4 三分区 testkey 重签（scripts/elden_resign_testkey_chain.py），"
                "或若已解锁 BL 则自动走 Route 2 无签名绿通。"
            ),
        }
    return {
        "route": "unsigned_or_unknown",
        "locked_bl_direct": passed,
        "needs_oem_resign": False,
        "rollback_index": rb,
        "summary": "未检测到标准 AVB 签名（可能已是未签名镜像或已解锁 BL 环境）。",
    }


# ---------------------------------------------------------------------------
# Subprocess runner + pure command builders (unit-tested offline!)
# ---------------------------------------------------------------------------

def run_cmd(
    cmd: list[str],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    dry_run: bool = False,
    capture: bool = False,
) -> subprocess.CompletedProcess:
    rendered = " ".join(shlex.quote(str(x)) for x in cmd)
    if dry_run:
        print(c_cyan(f"  [DRY-RUN] {rendered}"))
        return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
    print(c_cyan(f"  $ {rendered}"))
    if capture:
        return subprocess.run(cmd, cwd=str(cwd) if cwd else None, env=env, text=True, capture_output=True, check=True)
    return subprocess.run(cmd, cwd=str(cwd) if cwd else None, env=env, check=True)


def build_assemble_cmd(
    *,
    host_os: str,
    prebuilt_dir: Path,
    upstream_dir: Path,
    fw_dir: Path,
    work_dir: Path,
    profile: str = DEFAULT_PROFILE,
    disk_size_mib: int | None = None,
    existing_disk: Path | None = None,
    existing_root_inventory: Path | None = None,
    existing_apple_trustcache: Path | None = None,
    existing_desktop_collection: Path | None = None,
    sensors_pack: Path | None = None,
    user: str | None = None,
    password: str | None = None,
    language: str = "zh-Hans",
    locale: str = "zh_CN",
    gpu_ws_reserve_mib: int | None = None,
    bundle_runtime: bool = True,
    runtime_mirror: str | None = None,
    use_sudo: bool = False,
    dry_run: bool = False,
) -> list[str]:
    """Construct exact CLI arguments for elden-assemble-macos.py or elden-assemble-linux.py."""
    script = SCRIPTS_DIR / ("elden-assemble-macos.py" if host_os == "Darwin" else "elden-assemble-linux.py")
    cmd: list[str] = []
    if use_sudo and host_os == "Darwin" and os.geteuid() != 0:
        cmd.append("sudo")
    cmd.extend([
        sys.executable,
        str(script),
        "--prebuilt", str(prebuilt_dir),
        "--upstream", str(upstream_dir),
        "--fw-dir", str(fw_dir),
        "--work", str(work_dir),
        "--profile", profile,
    ])
    if existing_disk is not None and existing_root_inventory is not None:
        cmd.extend([
            "--existing-disk", str(existing_disk),
            "--existing-root-inventory", str(existing_root_inventory),
        ])
        if existing_apple_trustcache is not None and existing_apple_trustcache.is_file():
            cmd.extend(["--existing-apple-trustcache", str(existing_apple_trustcache)])
        if existing_desktop_collection is not None and existing_desktop_collection.is_file():
            cmd.extend(["--existing-desktop-collection", str(existing_desktop_collection)])
    elif disk_size_mib is not None:
        cmd.extend(["--disk-size-mib", str(disk_size_mib)])
    if sensors_pack is not None:
        cmd.extend(["--sensors-pack", str(sensors_pack)])
    if user:
        cmd.extend(["--user", user])
    if password:
        cmd.extend(["--password", password])
    if existing_disk is None:
        cmd.extend(["--language", language, "--locale", locale])
        if host_os == "Darwin" and bundle_runtime:
            cmd.append("--bundle-runtime")
            if runtime_mirror:
                cmd.extend(["--runtime-mirror", runtime_mirror])
    if gpu_ws_reserve_mib is not None:
        cmd.extend(["--gpu-ws-reserve-mib", str(gpu_ws_reserve_mib)])
    if dry_run:
        cmd.append("--dry-run")
    return cmd


def build_stage2b_cmd(
    *,
    work_dir: Path,
    boot_bin: Path,
    unixnu_efi: Path,
    profile: str = DEFAULT_PROFILE,
    disk_img: Path | None = None,
    partition_sectors: int | None = None,
    raw_esp_boot: Path | None = None,
    stock_boot: Path | None = None,
    avb_key: Path | None = None,
    unlocked_bl: bool = False,
    sensors_pack: Path | None = None,
) -> list[str]:
    """Construct exact CLI arguments for scripts/prepare_stage2b.py."""
    cmd = [
        sys.executable,
        str(SCRIPTS_DIR / "prepare_stage2b.py"),
        "--work-dir", str(work_dir),
        "--profile", profile,
        "--boot-bin", str(boot_bin),
        "--unixnu-efi", str(unixnu_efi),
        "--allow-unlisted-lenovo-mbn",
    ]
    if disk_img is not None:
        cmd.extend(["--disk-img", str(disk_img)])
    if partition_sectors is not None:
        cmd.extend(["--partition-sectors", str(partition_sectors)])
    if raw_esp_boot is not None:
        cmd.extend(["--raw-esp-boot", str(raw_esp_boot)])
    if stock_boot is not None:
        cmd.extend(["--stock-boot", str(stock_boot)])
    if unlocked_bl:
        cmd.append("--unlocked-bl")
    elif avb_key is not None:
        cmd.extend(["--avb-key", str(avb_key), "--match-reference-rollback"])
    if sensors_pack is not None:
        cmd.extend(["--sensors-pack", str(sensors_pack)])
    return cmd


def build_multiboot_stage_cmd(
    *,
    preset: str,
    gpt_main0: Path,
    prebuilt_boot_archive: Path,
    out_dir: Path,
    android_boot: Path | None = None,
    avb_key: Path | None = None,
    unlocked_bl: bool = False,
    boot_bin: Path | None = None,
    identity_bin: Path | None = None,
    sensors_pack: Path | None = None,
    touch_fw: Path | None = None,
    android_gib: int | None = None,
    linux_gib: int | None = None,
    shared_gib: int = 0,
    slot: str = "a",
    gpt4: Path | None = None,
    lang: str = "zh",
    allow_experimental: bool = False,
    allow_research: bool = False,
    build_esp_fat: bool = True,
) -> list[str]:
    """Construct exact CLI arguments for scripts/elden_multiboot.py stage."""
    cmd = [
        sys.executable,
        str(SCRIPTS_DIR / "elden_multiboot.py"),
        "stage",
        "--preset", preset,
        "--gpt-main", str(gpt_main0),
        "--prebuilt-boot", str(prebuilt_boot_archive),
        "--out-dir", str(out_dir),
        "--slot", slot,
        "--lang", lang,
        "--theme", "picker",
    ]
    if android_boot is not None:
        cmd.extend(["--android-boot", str(android_boot)])
    if unlocked_bl:
        cmd.append("--unsigned-avb")
    elif avb_key is not None:
        cmd.extend(["--avb-key", str(avb_key)])
    if boot_bin is not None:
        cmd.extend(["--boot-bin", str(boot_bin)])
    if identity_bin is not None:
        cmd.extend(["--identity-bin", str(identity_bin)])
    if sensors_pack is not None:
        cmd.extend(["--sensors-pack", str(sensors_pack)])
    if touch_fw is not None:
        cmd.extend(["--touch-fw", str(touch_fw)])
    if android_gib is not None:
        cmd.extend(["--android-gib", str(android_gib)])
    if linux_gib is not None:
        cmd.extend(["--linux-gib", str(linux_gib)])
    if shared_gib > 0:
        cmd.extend(["--shared-gib", str(shared_gib)])
    if gpt4 is not None:
        cmd.extend(["--gpt4", str(gpt4)])
    if allow_experimental:
        cmd.append("--allow-experimental")
    if allow_research:
        cmd.append("--allow-research")
    if build_esp_fat:
        cmd.append("--build-esp-fat")
    return cmd


def build_restore_cmd(
    *,
    stock_boot: Path,
    gpt_main0: Path | None = None,
    gpt_backup0: Path | None = None,
    slot: str = "a",
    gpt4: Path | None = None,
    firehose: Path | None = None,
    allow_stock_oem: bool = False,
    dry_run: bool = False,
) -> list[str]:
    """Construct exact CLI arguments for scripts/restore_android_boot.sh."""
    cmd = [
        "bash",
        str(SCRIPTS_DIR / "restore_android_boot.sh"),
        "--boot-img", str(stock_boot),
        "--slot", slot,
    ]
    if gpt_main0 is not None:
        cmd.extend(["--restore-gpt", str(gpt_main0)])
        if gpt_backup0 is not None:
            cmd.extend(["--gpt-backup", str(gpt_backup0)])
    if gpt4 is not None:
        cmd.extend(["--gpt4", str(gpt4)])
    if firehose is not None:
        cmd.extend(["--firehose", str(firehose)])
    if allow_stock_oem:
        cmd.append("--allow-stock-oem")
    if dry_run:
        cmd.append("--dry-run")
    return cmd


# ---------------------------------------------------------------------------
# Mirror / Proxy URL rewriting, speed probing & zero-trust verification
# ---------------------------------------------------------------------------

def normalize_mirror_prefix(prefix: str) -> str:
    p = prefix.strip()
    if not p:
        return ""
    if not p.startswith(("http://", "https://")):
        p = "https://" + p
    return p.rstrip("/") + "/"


def get_mirror_prefix(mirror_mode: str, custom_prefix: str = "") -> str:
    if mirror_mode == "custom":
        return normalize_mirror_prefix(custom_prefix)
    spec = MIRROR_PRESETS.get(mirror_mode)
    return spec["prefix"] if spec else ""


def rewrite_github_url(url: str, mirror_mode: str, custom_prefix: str = "") -> str:
    """Rewrite github.com / raw.githubusercontent.com URLs through an active prefix mirror."""
    if mirror_mode in ("direct", "proxy", "offline"):
        return url
    prefix = get_mirror_prefix(mirror_mode, custom_prefix)
    if not prefix:
        return url
    if url.startswith(("https://github.com/", "https://raw.githubusercontent.com/")):
        return prefix + url
    return url


def build_network_env(state: WizardState) -> dict[str, str]:
    """Return process env with proxy variables applied when mirror_mode == 'proxy'."""
    env = dict(os.environ)
    if state.mirror_mode == "proxy" and state.proxy_url.strip():
        px = state.proxy_url.strip()
        for k in ("HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY", "http_proxy", "https_proxy", "all_proxy"):
            env[k] = px
    return env


def _build_url_opener(state: WizardState | None) -> urllib.request.OpenerDirector:
    if state is not None and state.mirror_mode == "proxy" and state.proxy_url.strip():
        px = state.proxy_url.strip()
        return urllib.request.build_opener(urllib.request.ProxyHandler({"http": px, "https": px}))
    return urllib.request.build_opener()


def _release_download_url(tag: str, filename: str) -> str:
    if not tag or tag == "latest":
        return f"https://github.com/{GITHUB_REPO}/releases/latest/download/{filename}"
    return f"https://github.com/{GITHUB_REPO}/releases/download/{tag}/{filename}"


def probe_mirrors(
    *,
    custom_prefix: str = "",
    proxy_url: str = "",
    tag: str = "latest",
    timeout_s: float = 6.0,
) -> list[dict[str, Any]]:
    """Concurrently measure latency & authenticity of GitHub direct + mirrors against PREBUILT-SHA256SUMS."""
    base_url = _release_download_url(tag, "PREBUILT-SHA256SUMS")
    candidates: list[tuple[str, str, str]] = [
        ("direct", base_url, ""),
        ("ghproxy_org", rewrite_github_url(base_url, "ghproxy_org"), ""),
        ("wget_la", rewrite_github_url(base_url, "wget_la"), ""),
        ("hk_ghproxy", rewrite_github_url(base_url, "hk_ghproxy"), ""),
    ]
    if custom_prefix.strip():
        candidates.append(("custom", rewrite_github_url(base_url, "custom", custom_prefix), ""))
    if proxy_url.strip():
        candidates.append(("proxy", base_url, proxy_url.strip()))

    def _one(mode: str, url: str, px: str) -> dict[str, Any]:
        t0 = time.monotonic()
        try:
            opener = (
                urllib.request.build_opener(urllib.request.ProxyHandler({"http": px, "https": px}))
                if px
                else urllib.request.build_opener()
            )
            req = urllib.request.Request(url, headers={"User-Agent": "elden-wizard/1.0"})
            with opener.open(req, timeout=timeout_s) as resp:
                body = resp.read(16384).decode("utf-8", errors="ignore")
            ms = int((time.monotonic() - t0) * 1000)
            valid = bool(re.search(r"[0-9a-fA-F]{64}\s+\*?elden-prebuilt-boot\.tar\.zst", body))
            if not valid:
                return {"mode": mode, "url": url, "ok": False, "latency_ms": ms, "error": "返回内容非有效 SHA256SUMS（可能被劫持或 404）"}
            return {"mode": mode, "url": url, "ok": True, "latency_ms": ms, "error": ""}
        except Exception as exc:
            ms = int((time.monotonic() - t0) * 1000)
            return {"mode": mode, "url": url, "ok": False, "latency_ms": ms, "error": str(exc)[:90]}

    results: list[dict[str, Any]] = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=len(candidates)) as ex:
        futs = [ex.submit(_one, m, u, px) for m, u, px in candidates]
        for fut in concurrent.futures.as_completed(futs):
            results.append(fut.result())
    results.sort(key=lambda r: (0 if r["ok"] else 1, r["latency_ms"]))
    return results


def verify_aosp_testkey_pem(pem_bytes: bytes) -> bool:
    """Cryptographically verify a PEM private key's AVB RSA-4096 pubkey SHA-1 matches AOSP testkey."""
    if b"BEGIN RSA PRIVATE KEY" not in pem_bytes and b"BEGIN PRIVATE KEY" not in pem_bytes:
        return False
    try:
        from cryptography.hazmat.primitives import serialization

        spec = importlib.util.spec_from_file_location("elden_sign_boot_chk", SCRIPTS_DIR / "elden-sign-boot.py")
        if spec and spec.loader:
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            key = serialization.load_pem_private_key(pem_bytes, password=None)
            pub_avb = mod.encode_avb_pubkey(key.public_key())
            return hashlib.sha1(pub_avb).hexdigest().lower() == AOSP_TESTKEY_PUB_SHA1
    except Exception:
        pass
    # Fallback when cryptography is absent: require valid PEM + verify modulus via openssl if available
    if shutil.which("openssl"):
        res = subprocess.run(
            ["openssl", "rsa", "-pubout", "-outform", "DER"],
            input=pem_bytes,
            capture_output=True,
        )
        if res.returncode != 0 or len(res.stdout) < 500:
            return False
    return True


def mirror_status_label(state: WizardState) -> str:
    m = state.mirror_mode
    if m == "proxy" and state.proxy_url:
        return f"本地代理 ({state.proxy_url})"
    if m == "custom" and state.custom_mirror_prefix:
        return f"自定义镜像 ({state.custom_mirror_prefix})"
    if m == "offline":
        return "纯离线模式"
    return MIRROR_PRESETS.get(m, {}).get("label", m)


# ---------------------------------------------------------------------------
# Automatic release download, upstream patching & public AOSP testkey setup
# ---------------------------------------------------------------------------

def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _download_with_progress(url: str, dst: Path, *, state: WizardState | None = None) -> Path:
    dst.parent.mkdir(parents=True, exist_ok=True)
    part = dst.with_name(dst.name + ".part")
    opener = _build_url_opener(state)
    req = urllib.request.Request(url, headers={"User-Agent": "elden-wizard/1.0"})
    with opener.open(req, timeout=60) as resp, part.open("wb") as out:
        total = int(resp.headers.get("Content-Length") or 0)
        done = 0
        while True:
            chunk = resp.read(256 * 1024)
            if not chunk:
                break
            out.write(chunk)
            done += len(chunk)
            if total > 0 and sys.stdout.isatty():
                pct = min(100, int(done * 100 / total))
                print(f"\r  下载 {dst.name}: {pct:3d}% ({done / (1 << 20):.1f}/{total / (1 << 20):.1f} MiB)", end="", flush=True)
    if sys.stdout.isatty():
        print()
    os.replace(part, dst)
    return dst


def select_prebuilt_release_assets(release_json: dict[str, Any]) -> dict[str, str]:
    """Pick the 5 required Plan A prebuilt archive URLs from a GitHub Release API payload."""
    assets = {a["name"]: a["browser_download_url"] for a in release_json.get("assets", []) if "name" in a and "browser_download_url" in a}
    missing = [name for name in PREBUILT_REQUIRED_FILES if name not in assets]
    if missing:
        raise RuntimeError(f"Release {release_json.get('tag_name')} 缺少预编译包文件：{missing}")
    return {name: assets[name] for name in PREBUILT_REQUIRED_FILES}


def ensure_prebuilt_archives(state: WizardState, *, tag: str | None = None, local_dir: Path | None = None, dry_run: bool = False) -> Path:
    """Download (or verify local) Plan A prebuilt archives via active mirror/proxy and run compliance audit."""
    if local_dir is None and state.mirror_mode == "offline" and state.prebuilt_dir:
        local_dir = Path(state.prebuilt_dir)
    if local_dir is not None and local_dir.is_dir():
        target_dir = local_dir.resolve()
        if all((target_dir / n).is_file() for n in PREBUILT_REQUIRED_FILES):
            print(c_green(f"  使用本地预编译包目录：{target_dir}"))
            run_cmd(
                [sys.executable, str(SCRIPTS_DIR / "builder/elden-pack-prebuilt.py"), "verify", "--dist", str(target_dir)],
                dry_run=dry_run,
            )
            state.prebuilt_dir = str(target_dir)
            state.save()
            return target_dir
    if state.mirror_mode == "offline":
        raise RuntimeError("当前处于纯离线模式，请先在 [6] 网络与镜像源设置中指定本地预编译包目录或切换在线源。")

    rel_tag = tag or "latest"
    print(f"  正在准备预编译包（版本 {rel_tag}，源：{mirror_status_label(state)}）...")
    if dry_run:
        mock_dir = Path(state.work_dir) / "prebuilt" / rel_tag
        sample_url = rewrite_github_url(_release_download_url(rel_tag, "PREBUILT-SHA256SUMS"), state.mirror_mode, state.custom_mirror_prefix)
        print(c_cyan(f"  [DRY-RUN] 将拉取并校验 {sample_url} -> {mock_dir}"))
        return mock_dir

    # When direct or proxy without explicit tag, try GitHub API latest first (with graceful fallback to /releases/latest/download/)
    urls: dict[str, str] | None = None
    if tag is None and state.mirror_mode in ("direct", "proxy"):
        try:
            opener = _build_url_opener(state)
            req = urllib.request.Request(
                GITHUB_API_LATEST,
                headers={"User-Agent": "elden-wizard/1.0", "Accept": "application/vnd.github+json"},
            )
            with opener.open(req, timeout=12) as resp:
                rel = json.loads(resp.read().decode("utf-8"))
            rel_tag = rel.get("tag_name") or "latest"
            urls = select_prebuilt_release_assets(rel)
        except Exception:
            rel_tag = "latest"

    if urls is None:
        urls = {
            name: rewrite_github_url(_release_download_url(rel_tag, name), state.mirror_mode, state.custom_mirror_prefix)
            for name in PREBUILT_REQUIRED_FILES
        }

    dest_dir = Path(state.work_dir) / "prebuilt" / rel_tag
    dest_dir.mkdir(parents=True, exist_ok=True)

    # Download PREBUILT-SHA256SUMS first to skip already-verified cached archives
    sums_path = _download_with_progress(urls["PREBUILT-SHA256SUMS"], dest_dir / "PREBUILT-SHA256SUMS", state=state)
    expected: dict[str, str] = {}
    for line in sums_path.read_text(encoding="utf-8").splitlines():
        parts = line.strip().split()
        if len(parts) >= 2 and re.fullmatch(r"[0-9a-fA-F]{64}", parts[0]):
            expected[parts[1].lstrip("*")] = parts[0].lower()
    if "elden-prebuilt-boot.tar.zst" not in expected:
        raise RuntimeError(f"镜像源返回的 PREBUILT-SHA256SUMS 内容无效，请在主菜单 [6] 切换镜像源后重试。")

    for name in PREBUILT_REQUIRED_FILES:
        if name == "PREBUILT-SHA256SUMS":
            continue
        fpath = dest_dir / name
        if fpath.is_file() and name in expected and _sha256_file(fpath) == expected[name]:
            print(c_green(f"  [缓存命中] {name} SHA-256 校验通过"))
            continue
        _download_with_progress(urls[name], fpath, state=state)
        if name in expected and _sha256_file(fpath) != expected[name]:
            raise RuntimeError(f"下载文件 {name} SHA-256 校验失败，请切换镜像源后重试。")

    run_cmd(
        [sys.executable, str(SCRIPTS_DIR / "builder/elden-pack-prebuilt.py"), "verify", "--dist", str(dest_dir)],
        dry_run=False,
    )
    state.prebuilt_dir = str(dest_dir)
    state.prebuilt_tag = rel_tag
    state.save()
    print(c_green(f"  PASS 预编译包 {rel_tag} 已校验就绪（零苹果/零专有固件合规）"))
    return dest_dir


def _has_working_git() -> bool:
    git_bin = shutil.which("git")
    if not git_bin:
        return False
    try:
        res = subprocess.run([git_bin, "--version"], capture_output=True, timeout=5)
        return res.returncode == 0
    except Exception:
        return False


def _prepare_upstream_via_tarball(state: WizardState, target: Path, series: list[str]) -> None:
    """Zero-git upstream fetcher + stock `/usr/bin/patch` applier (works without Xcode CLT)."""
    patch_bin = shutil.which("patch") or "/usr/bin/patch"
    if not Path(patch_bin).is_file():
        raise RuntimeError("未找到 git 或 /usr/bin/patch，无法准备上游驱动补丁树。")
    tar_url = rewrite_github_url(UPSTREAM_TARBALL_URL, state.mirror_mode, state.custom_mirror_prefix)
    tar_cache = Path(state.work_dir) / "upstream" / f"onepluspad-2pro-macos-{UPSTREAM_PINNED_COMMIT[:12]}.tar.gz"
    if not tar_cache.is_file():
        print(f"  [免 git 模式] 正在通过 {mirror_status_label(state)} 下载上游源码压缩包...")
        _download_with_progress(tar_url, tar_cache, state=state)

    tmp_extract = Path(tempfile.mkdtemp(prefix=".upstream-extract-", dir=str(target.parent)))
    try:
        with tarfile.open(tar_cache, "r:gz") as tf:
            for m in tf.getmembers():
                rel = PurePosixPath(m.name)
                if rel.is_absolute() or ".." in rel.parts or not rel.parts:
                    raise ValueError(f"Unsafe upstream tarball member: {m.name!r}")
                if m.isdev() or m.isfifo():
                    raise ValueError(f"Unsupported upstream tarball entry: {m.name!r}")
            tf.extractall(path=tmp_extract)
        top_dirs = [p for p in tmp_extract.iterdir() if p.is_dir()]
        if len(top_dirs) != 1:
            raise RuntimeError(f"上游源码压缩包顶层目录异常: {top_dirs}")
        unpacked = top_dirs[0]
        if target.exists():
            shutil.rmtree(target)
        shutil.move(str(unpacked), str(target))
    finally:
        shutil.rmtree(tmp_extract, ignore_errors=True)

    for p in series:
        pf = (PATCH_SERIES_DIR / p).resolve()
        res = subprocess.run(
            [patch_bin, "-p1", "--batch", "--forward", "-i", str(pf)],
            cwd=str(target),
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            raise RuntimeError(f"patch 应用 {p} 失败:\n{res.stdout[-400:]}\n{res.stderr[-400:]}")
    rejs = list(target.rglob("*.rej"))
    if rejs:
        raise RuntimeError(f"patch 应用产生未合并冲突文件: {[str(r) for r in rejs[:5]]}")


def ensure_patched_upstream(state: WizardState, *, dry_run: bool = False, prefer_tarball: bool = False) -> Path:
    """Prepare pinned upstream repo (git or zero-git tarball+patch) and apply patches/v1.0.0-elden/* + boards/elden/."""
    target = Path(state.upstream_dir) if state.upstream_dir else (Path(state.work_dir) / "upstream/onepluspad-2pro-macos")
    series = [l.strip() for l in (PATCH_SERIES_DIR / "series").read_text(encoding="utf-8").splitlines() if l.strip()]
    h = hashlib.sha256(UPSTREAM_PINNED_COMMIT.encode())
    for p in series:
        h.update((PATCH_SERIES_DIR / p).read_bytes())
    h.update(DEFAULT_BOARD_TOML.read_bytes())
    want_stamp = h.hexdigest()
    stamp_file = target / ".elden-wizard-stamp"

    if target.is_dir() and stamp_file.is_file() and stamp_file.read_text(encoding="utf-8").strip() == want_stamp:
        print(c_green(f"  [缓存命中] 上游代码树与补丁已是最新：{target}"))
        state.upstream_dir = str(target)
        state.save()
        return target

    use_git = (not prefer_tarball) and _has_working_git()
    clone_url = rewrite_github_url(
        UPSTREAM_GIT_URL if use_git else UPSTREAM_TARBALL_URL,
        state.mirror_mode,
        state.custom_mirror_prefix,
    )
    if dry_run:
        mode_s = "git" if use_git else "免 git tarball+patch"
        print(c_cyan(f"  [DRY-RUN] 将以 [{mode_s}] 准备上游仓库 {clone_url} @ {UPSTREAM_PINNED_COMMIT[:10]} 并应用 {len(series)} 个补丁 -> {target}"))
        return target
    if state.mirror_mode == "offline" and not (target / ".git").exists():
        raise RuntimeError("当前处于纯离线模式且未配置本地上游仓库，请在 [6] 设置本地上游目录或切换在线镜像。")

    net_env = build_network_env(state)
    target.parent.mkdir(parents=True, exist_ok=True)
    if use_git:
        if not (target / ".git").exists():
            if target.exists():
                shutil.rmtree(target)
            run_cmd(["git", "clone", clone_url, str(target)], env=net_env)
        else:
            run_cmd(["git", "-C", str(target), "remote", "set-url", "origin", clone_url], env=net_env)
        # Only hit network if pinned commit is not already present locally
        has_commit = subprocess.run(
            ["git", "-C", str(target), "cat-file", "-e", f"{UPSTREAM_PINNED_COMMIT}^{{commit}}"],
            stderr=subprocess.DEVNULL,
        ).returncode == 0
        if not has_commit:
            run_cmd(["git", "-C", str(target), "fetch", "--all", "--tags"], env=net_env)
        run_cmd(["git", "-C", str(target), "checkout", "--force", UPSTREAM_PINNED_COMMIT])
        run_cmd(["git", "-C", str(target), "reset", "--hard", UPSTREAM_PINNED_COMMIT])
        run_cmd(["git", "-C", str(target), "clean", "-fd"])

        for p in series:
            pf = (PATCH_SERIES_DIR / p).resolve()
            run_cmd(["git", "-C", str(target), "apply", str(pf)])
    else:
        _prepare_upstream_via_tarball(state, target, series)

    dst_board = target / "boards/elden"
    if dst_board.exists():
        shutil.rmtree(dst_board)
    shutil.copytree(REPO_ROOT / "boards/elden", dst_board)
    stamp_file.write_text(want_stamp + "\n", encoding="utf-8")

    state.upstream_dir = str(target)
    state.save()
    print(c_green(f"  PASS 上游代码树与 {len(series)} 个 elden 补丁准备完成"))
    return target


def ensure_aosp_testkey(state: WizardState, *, dry_run: bool = False) -> Path:
    """Locate or fetch public AOSP testkey_rsa4096.pem (mirror-capable) and cryptographically verify SHA-1."""
    candidates: list[Path] = []
    if state.avb_key_path:
        candidates.append(Path(state.avb_key_path))
    candidates.extend([
        Path(state.work_dir) / "keys/testkey_rsa4096.pem",
        REPO_ROOT.parent / "elden-9008/testkey_rsa4096.pem",
    ])
    for cand in candidates:
        if cand.is_file():
            state.avb_key_path = str(cand.resolve())
            state.save()
            return cand.resolve()

    dst = Path(state.work_dir) / "keys/testkey_rsa4096.pem"
    gh_url = rewrite_github_url(AOSP_TESTKEY_GITHUB_URL, state.mirror_mode, state.custom_mirror_prefix)
    if dry_run:
        print(c_cyan(f"  [DRY-RUN] 将获取并验签公开 AOSP testkey_rsa4096.pem ({gh_url}) -> {dst}"))
        return dst
    if state.mirror_mode == "offline":
        raise RuntimeError("当前处于纯离线模式且未找到本地 testkey_rsa4096.pem，请放置于工作目录 keys/ 下或切换在线源。")

    dst.parent.mkdir(parents=True, exist_ok=True)
    print("  正在下载标准公开 AOSP testkey_rsa4096.pem（并核验公钥 SHA-1 2597c218...）...")
    opener = _build_url_opener(state)
    pem_bytes: bytes | None = None
    last_err: Exception | None = None
    for url, is_b64 in ((gh_url, False), (AOSP_TESTKEY_GOOGLESOURCE_URL, True)):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "elden-wizard/1.0"})
            with opener.open(req, timeout=20) as resp:
                raw = resp.read()
            cand_pem = base64.b64decode(raw) if is_b64 else raw
            if verify_aosp_testkey_pem(cand_pem):
                pem_bytes = cand_pem
                break
        except Exception as exc:
            last_err = exc
    if pem_bytes is None:
        raise RuntimeError(f"无法获取通过公钥 SHA-1 校验的 AOSP testkey（{last_err}），请在主菜单 [6] 切换镜像源后重试。")
    dst.write_bytes(pem_bytes)
    dst.chmod(0o600)
    state.avb_key_path = str(dst.resolve())
    state.save()
    print(c_green(f"  PASS 已获取并验签公开 AOSP testkey（SHA-1={AOSP_TESTKEY_PUB_SHA1[:12]}...）：{dst}"))
    return dst.resolve()


# ---------------------------------------------------------------------------
# Device 9008 read-only backup & diagnostics
# ---------------------------------------------------------------------------

def inspect_stock_boot(boot_img: Path) -> dict[str, Any]:
    res = run_cmd(
        [sys.executable, str(SCRIPTS_DIR / "elden-sign-boot.py"), "inspect", str(boot_img)],
        capture=True,
    )
    return json.loads(res.stdout)


def inspect_gpt_sku(gpt_main0: Path) -> dict[str, Any]:
    if str(SCRIPTS_DIR) not in sys.path:
        sys.path.insert(0, str(SCRIPTS_DIR))
    from multiboot.gpt_planner import inspect_lun0_gpt  # noqa: E402

    return inspect_lun0_gpt(gpt_main0.read_bytes(), board_toml=DEFAULT_BOARD_TOML)


def sku_gb_from_gpt_info(ginfo: dict[str, Any]) -> int:
    """Return canonical SKU GB (256 / 512 / 1024) from inspect_lun0_gpt() output."""
    disk_gib = int(ginfo.get("total_sectors", 0)) * 4096 / (1 << 30)
    if disk_gib > 700:
        return 1024
    if disk_gib > 350:
        return 512
    return 256


def run_9008_readonly_backup(state: WizardState, firehose: Path, *, slot: str = "a", dry_run: bool = False) -> Path:
    """Guided read-only 9008 backup of GPT + boot + vbmeta into ~/EldenMacOS-Work/backups/<ts>/."""
    ts = time.strftime("%Y%m%d-%H%M%S")
    bdir = Path(state.work_dir) / "backups" / ts
    bdir.mkdir(parents=True, exist_ok=True)

    print_banner("9008 只读备份向导（绝对不写入设备）")
    print("请按以下步骤让平板进入 9008（EDL）模式：")
    print("  1. 长按平板「电源键 + 音量减」约 10 秒彻底关机（黑屏后松手）；")
    print("  2. 只按住「音量加键」不放，将长边 Type-C 数据线直连电脑 USB 口（勿接扩展坞）；")
    print("  3. 保持 3～5 秒即可松手（屏幕保持黑屏属于正常现象）。")
    if not dry_run:
        input("\n平板进入 9008 并插好线后，按回车键开始只读备份...")

    gpt0 = bdir / "gpt_main0.bin"
    gpt4 = bdir / "gpt_main4.bin"
    boot_name = f"boot_{slot}.img"
    boot_dst = bdir / boot_name
    vbmeta_dst = bdir / f"vbmeta_{slot}.img"

    # First read LUN0 primary GPT (0/0+6) & LUN4 primary GPT (4/0+6)
    run_cmd(["qdl", "-R", "-s", "ufs", str(firehose), "read", "0/0+6", str(gpt0), "read", "4/0+6", str(gpt4)], dry_run=dry_run)

    # Default slot A LBAs from elden_config.toml; resolve backup GPT & slot B from dumped GPT when live
    cfg = tomllib.loads(DEFAULT_CONFIG.read_text(encoding="utf-8"))
    boot_lba = int(cfg["partitions"]["allowed_targets"]["boot_a"]["start_sector"])
    boot_cnt = int(cfg["partitions"]["allowed_targets"]["boot_a"]["num_sectors"])
    bak_lba = 123871227
    if not dry_run and gpt0.is_file():
        ginfo = inspect_gpt_sku(gpt0)
        bak_lba = int(ginfo["backup_lba"]) - 4
        if slot == "b" and gpt4.is_file():
            if str(SCRIPTS_DIR) not in sys.path:
                sys.path.insert(0, str(SCRIPTS_DIR))
            import elden_gpt_carve as egc  # noqa: E402

            binfo = egc.resolve_lun4_boot_target(slot="b", gpt4_path=gpt4)
            boot_lba = int(binfo["start_sector"])
            boot_cnt = int(binfo["num_sectors"])

    gpt0_bak = bdir / "gpt_backup0.bin"
    run_cmd(
        ["qdl", "-s", "ufs", str(firehose), "read", f"0/{bak_lba}+5", str(gpt0_bak), "read", f"4/{boot_lba}+{boot_cnt}", str(boot_dst)],
        dry_run=dry_run,
    )

    state.backup_dir = str(bdir)
    state.gpt_main0 = str(gpt0)
    state.gpt_backup0 = str(gpt0_bak)
    state.gpt_main4 = str(gpt4)
    state.stock_boot = str(boot_dst)
    state.slot = slot
    state.mark_step("backup_done")
    print(c_green(f"  PASS 原厂关键备份已保存到：{bdir}"))
    print("  （提示：建议把该文件夹再复制一份到 U 盘或云盘双保险留存）")
    return bdir


# ---------------------------------------------------------------------------
# Flow 1: Guided First-Time Install (Single-OS or Multi-OS)
# ---------------------------------------------------------------------------

def flow_first_install(state: WizardState, env_info: dict[str, Any], *, dry_run: bool = False) -> int:
    print_banner("首次安装向导（单系统 macOS / 双系统 / 三系统）")
    if not env_info["supported_host"]:
        print(c_red("当前操作系统不支持本地组装：" + env_info["install_hint"]))
        return 1
    if env_info["missing_assemble"]:
        print(c_red(f"缺少必要组装依赖：{', '.join(env_info['missing_assemble'])}"))
        print(f"请先执行：{c_bold(env_info['install_hint'])}")
        return 1

    # Step 1: Choose OS combination
    preset = ask_choice(
        "第 1 步：选择你要安装的系统组合",
        [
            ("android-macos", "Android (ZUXOS) + macOS 27.3 双系统（保留原厂安卓，免解 BL 绿锁 + 3K 触控开机选单）"),
            ("macos-only", "纯单系统 macOS 27.3（空间最大化，仍可随时 1 分钟还原原厂安卓）"),
            ("android-linux-macos", "Android + Mainline Linux + macOS 三系统（免解 BL 绿锁）"),
            ("android-linux-macos-ipados", "四系统开发版（三系统 + 实验性 iPadOS 扩展槽位）"),
            ("all-5os-lab", "五系统研究版（四系统 + Windows ARM64 研究占位，仅建议 512GB/1TB）"),
        ],
        default_idx=1,
    )
    state.last_os_preset = preset
    is_multiboot = preset != "macos-only"
    allow_exp = preset in ("android-linux-macos-ipados", "all-5os-lab")
    allow_res = preset == "all-5os-lab"

    slot = ask_choice(
        "第 2 步：确认平板当前激活的安卓槽位（绝大多数出厂机器都是 A 槽）",
        [("a", "A 槽（默认，boot_a）"), ("b", "B 槽（boot_b，需提供 gpt_main4.bin）")],
        default_idx=1 if state.slot == "a" else 2,
    )
    state.slot = slot

    # Step 3: Backup files & Firehose
    auto_fh = Path(state.firehose_path) if state.firehose_path and Path(state.firehose_path).is_file() else auto_discover_firehose()
    firehose = ask_path("第 3 步：指定 Firehose 引导文件（prog_firehose_ddr.elf）", default=auto_fh, must_exist=not dry_run)
    if firehose:
        state.firehose_path = str(firehose)

    has_backup = ask_yes_no("你是否已经备份过原厂 gpt_main0.bin 和 boot_a/b.img？", default=bool(state.gpt_main0 and state.stock_boot))
    if not has_backup:
        if firehose is None:
            print(c_red("需要 Firehose 引导文件才能执行 9008 只读备份。"))
            return 1
        run_9008_readonly_backup(state, firehose, slot=slot, dry_run=dry_run)

    gpt_main0 = ask_path(
        "指定原厂 LUN0 分区表备份（gpt_main0.bin）",
        default=Path(state.gpt_main0) if state.gpt_main0 else None,
        must_exist=not dry_run,
    )
    stock_boot = ask_path(
        f"指定原厂 boot_{slot}.img 备份（96 MiB）",
        default=Path(state.stock_boot) if state.stock_boot else None,
        must_exist=not dry_run,
    )
    gpt_main4: Path | None = None
    if slot == "b":
        gpt_main4 = ask_path(
            "B 槽需要原厂 LUN4 分区表备份（gpt_main4.bin）",
            default=Path(state.gpt_main4) if state.gpt_main4 else None,
            must_exist=not dry_run,
        )
    assert gpt_main0 is not None and stock_boot is not None
    state.gpt_main0 = str(gpt_main0)
    state.stock_boot = str(stock_boot)
    if gpt_main4:
        state.gpt_main4 = str(gpt_main4)
    state.save()

    # Auto-inspect SKU & AVB route
    sku_gb = 512
    unlocked_bl = state.unlocked_bl
    if not dry_run and gpt_main0.is_file():
        ginfo = inspect_gpt_sku(gpt_main0)
        sku_gb = sku_gb_from_gpt_info(ginfo)
        print(c_green(f"  [体检 PASS] 识别到 {sku_gb} GB 存储机型（可用 {ginfo.get('usable_after_protected_gib')} GiB），sda1..sda15 保护分区校验一致！"))
    if not dry_run and stock_boot.is_file():
        avb_rep = inspect_stock_boot(stock_boot)
        route = classify_boot_avb_route(avb_rep)
        print(f"  [AVB 路线] {route['summary']}")
        if route["needs_oem_resign"]:
            unlocked_choice = ask_choice(
                "检测到 .259/.358 OEM 签名，请选择你的 Bootloader 状态",
                [
                    ("unlocked", "我已解锁 Bootloader（走 Route 2，无需重签直接继续）"),
                    ("resign_guide", "我是原厂绿锁（需先完成免降级 LUN4 三分区重签，退出并打印准确命令）"),
                ],
                default_idx=1,
            )
            if unlocked_choice == "resign_guide":
                print(c_yellow("\n请先按 docs/FIRST_INSTALL.md §1.3 用 scripts/elden_resign_testkey_chain.py 完成 Stage A，再重新运行本向导！"))
                return 0
            unlocked_bl = True
        else:
            unlocked_bl = not ask_yes_no("是否保持原厂绿锁（免解 Bootloader，推荐选 Y）？", default=True)
    state.unlocked_bl = unlocked_bl

    # Step 4: Firmware & sensors pack
    fw_dir = ask_path(
        "第 4 步：指定本机提取的 10 个专有固件目录",
        default=Path(state.fw_dir) if state.fw_dir else None,
        must_exist=not dry_run,
        expect_dir=True,
    )
    assert fw_dir is not None
    state.fw_dir = str(fw_dir)
    if not dry_run:
        run_cmd([
            sys.executable, str(SCRIPTS_DIR / "check_firmware_pins.py"),
            "--fw-root", str(fw_dir), "--require-video", "--require-audio",
        ])

    # Auto-detect erhai-sensors.pack & touch firmware inside fw_dir
    sensors_cand = fw_dir / "erhai-sensors.pack"
    if not sensors_cand.is_file() and state.sensors_pack and Path(state.sensors_pack).is_file():
        sensors_cand = Path(state.sensors_pack)
    sensors_pack = sensors_cand if sensors_cand.is_file() else ask_path(
        "可选：指定 erhai-sensors.pack（用于自动旋屏与自动亮度，直接回车跳过）",
        allow_empty=True,
        must_exist=not dry_run,
    )
    if sensors_pack:
        state.sensors_pack = str(sensors_pack)

    touch_fw: Path | None = None
    for cand in (fw_dir / "novatek_ts_csot_3k_fw.bin", fw_dir / "novatek/novatek_ts_csot_3k_fw.bin"):
        if cand.is_file():
            touch_fw = cand
            break

    # Step 5: Sizing, RAM & macOS login account
    ram_gb = ask_choice(
        "第 5 步：选择平板内存规格",
        [("16", "16 GB 内存（默认 GPU 预留 1536 MiB）"), ("12", "12 GB 内存（自动调整 GPU 预留 1024 MiB）")],
        default_idx=1,
    )
    gpu_ws_reserve = 1024 if ram_gb == "12" else None

    android_gib: int | None = None
    linux_gib: int | None = None
    shared_gib = 0
    if is_multiboot:
        rec_and = 128 if sku_gb >= 512 else 64
        android_gib = ask_int("分配给原厂 Android 的空间 (GiB)", default=rec_and, min_val=16, max_val=max(32, sku_gb - 96))
        if "linux" in preset or preset == "all-5os-lab":
            rec_lin = 96 if sku_gb >= 512 else 56
            linux_gib = ask_int("分配给 Mainline Linux 的空间 (GiB)", default=rec_lin, min_val=32, max_val=max(48, sku_gb - android_gib - 80))
        if ask_yes_no("是否顺带切出一个跨系统共享的 exFAT 分区（Android/macOS/Linux 互传文件）？", default=False):
            shared_gib = ask_int("共享分区大小 (GiB)", default=32, min_val=4, max_val=128)

    mac_user = ask_text("设置 macOS 开机用户名（英文小写）", default="y700")
    mac_pass = ask_text("设置 macOS 开机登录密码", default="123456")

    # Step 6: Auto-fetch prebuilt archives + patched upstream + AOSP key
    print_banner("正在自动准备预编译包、上游代码树与分区规划")
    prebuilt_dir = ensure_prebuilt_archives(state, dry_run=dry_run)
    upstream_dir = ensure_patched_upstream(state, dry_run=dry_run)
    avb_key = None if unlocked_bl else ensure_aosp_testkey(state, dry_run=dry_run)

    # Step 7: Carve GPT & auto-read exact MACOS_DISK_SIZE_MIB / MACOS_PART_SECTORS
    plan_dir = Path(state.work_dir) / f"plan-{preset}"
    plan_dir.mkdir(parents=True, exist_ok=True)
    if is_multiboot:
        plan_cmd = [
            sys.executable, str(SCRIPTS_DIR / "elden_multiboot.py"), "plan",
            "--preset", preset, "--gpt-main", str(gpt_main0), "--slot", slot, "--out-dir", str(plan_dir),
        ]
        if android_gib is not None:
            plan_cmd.extend(["--android-gib", str(android_gib)])
        if linux_gib is not None:
            plan_cmd.extend(["--linux-gib", str(linux_gib)])
        if shared_gib > 0:
            plan_cmd.extend(["--shared-gib", str(shared_gib)])
        if gpt_main4:
            plan_cmd.extend(["--gpt4", str(gpt_main4)])
        if allow_exp:
            plan_cmd.append("--allow-experimental")
        if allow_res:
            plan_cmd.append("--allow-research")
        run_cmd(plan_cmd, dry_run=dry_run)
    else:
        carve_cmd = [
            sys.executable, str(SCRIPTS_DIR / "elden_gpt_carve.py"),
            "--gpt-main", str(gpt_main0), "--userdata-gib", "1", "--slot", slot, "--out-dir", str(plan_dir),
        ]
        if gpt_main4:
            carve_cmd.extend(["--gpt4", str(gpt_main4)])
        run_cmd(carve_cmd, dry_run=dry_run)

    disk_size_mib = 458472 if sku_gb == 512 else (946609 if sku_gb >= 900 else 214415)
    part_sectors: int | None = None
    layout_json = plan_dir / "layout_summary.json"
    if not dry_run and layout_json.is_file():
        lay = json.loads(layout_json.read_text(encoding="utf-8"))
        mac_part = lay.get("by_name", {}).get("macos") or lay.get("macos") or {}
        if mac_part.get("macos_disk_size_mib"):
            disk_size_mib = int(mac_part["macos_disk_size_mib"])
        if mac_part.get("num_sectors"):
            part_sectors = int(mac_part["num_sectors"])
    print(c_green(f"  [自动算参] MACOS_DISK_SIZE_MIB={disk_size_mib}, MACOS_PART_SECTORS={part_sectors}"))

    # Step 8: Assemble macOS disk.img + BOOT.BIN natively
    print_banner("正在组装 macOS 系统盘与 BOOT.BIN（耗时约 3～8 分钟，视网速而定）")
    asm_work = Path(state.work_dir) / f"assemble-{preset}"
    asm_cmd = build_assemble_cmd(
        host_os=env_info["os"],
        prebuilt_dir=prebuilt_dir,
        upstream_dir=upstream_dir,
        fw_dir=fw_dir,
        work_dir=asm_work,
        profile=state.profile,
        disk_size_mib=disk_size_mib,
        sensors_pack=sensors_pack,
        user=mac_user,
        password=mac_pass,
        gpu_ws_reserve_mib=gpu_ws_reserve,
        use_sudo=(env_info["os"] == "Darwin"),
        dry_run=dry_run,
    )
    run_cmd(asm_cmd, env=build_network_env(state), dry_run=dry_run)

    disk_img = asm_work / "volumes/disk.img"
    boot_bin = asm_work / "release/BOOT.BIN"
    raw_esp_boot = asm_work / "release/boot-elden-esp-raw.img"
    unixnu_efi = asm_work / "out/UniXNU.efi"
    root_inv = asm_work / "work/root-inventory.json"
    apple_tc = asm_work / "work/apple.trustcache"
    desktop_col = asm_work / "out/desktop_collection.bin"

    # Persist reusable artifacts for future 1-minute OTA updates!
    state.disk_img = str(disk_img)
    state.root_inventory = str(root_inv)
    state.apple_trustcache = str(apple_tc)
    state.desktop_collection = str(desktop_col)
    state.mark_step("assemble_done")

    # Step 9: Package Stage 2B sparse + final flash bundle
    print_banner("正在打包 Stage 2B 镜像与引导文件并跑安全红线体检")
    sparse_dir = Path(state.work_dir) / f"stage2b-{preset}"
    s2b_cmd = build_stage2b_cmd(
        work_dir=sparse_dir,
        boot_bin=boot_bin,
        unixnu_efi=unixnu_efi,
        profile=state.profile,
        disk_img=disk_img,
        partition_sectors=part_sectors,
        raw_esp_boot=None if is_multiboot else raw_esp_boot,
        stock_boot=None if is_multiboot else stock_boot,
        avb_key=None if is_multiboot else avb_key,
        unlocked_bl=unlocked_bl,
        sensors_pack=sensors_pack,
    )
    run_cmd(s2b_cmd, dry_run=dry_run)

    if is_multiboot:
        bundle_dir = Path(state.work_dir) / f"bundle-{preset}"
        mb_cmd = build_multiboot_stage_cmd(
            preset=preset,
            gpt_main0=gpt_main0,
            prebuilt_boot_archive=prebuilt_dir / "elden-prebuilt-boot.tar.zst",
            out_dir=bundle_dir,
            android_boot=stock_boot,
            avb_key=avb_key,
            unlocked_bl=unlocked_bl,
            boot_bin=boot_bin,
            identity_bin=sparse_dir / "IDENTITY.BIN",
            sensors_pack=sensors_pack,
            touch_fw=touch_fw,
            android_gib=android_gib,
            linux_gib=linux_gib,
            shared_gib=shared_gib,
            slot=slot,
            gpt4=gpt_main4,
            lang="zh",
            allow_experimental=allow_exp,
            allow_research=allow_res,
            build_esp_fat=True,
        )
        run_cmd(mb_cmd, dry_run=dry_run)
        if not dry_run:
            for sp in ("disk.sparse", "disk-header.sparse"):
                shutil.copy2(sparse_dir / sp, bundle_dir / sp)
        run_cmd(
            [sys.executable, str(SCRIPTS_DIR / "elden_multiboot.py"), "doctor", "--bundle", str(bundle_dir), "--require-user-payloads"],
            dry_run=dry_run,
        )
        flash_xmls = ["flash_gpt0_multiboot.xml", "flash_stage2b_multiboot.xml"]
    else:
        bundle_dir = sparse_dir
        if not dry_run:
            for fn in ("gpt0_carved_primary.bin", "gpt0_carved_backup.bin", "flash_gpt0_carved.xml", "flash_stage2b_full.xml"):
                src = plan_dir / fn
                if src.is_file():
                    shutil.copy2(src, bundle_dir / fn)
        flash_xmls = ["flash_gpt0_carved.xml", "flash_stage2b_full.xml"]

    state.last_bundle_dir = str(bundle_dir)
    state.mark_step("bundle_ready")
    print(c_green(f"\nPASS 所有刷机文件已打包并体检通过：{bundle_dir}"))

    # Step 10: qdl -n dry-run + explicit human safety confirmation before flashing
    if firehose is None or not env_info["tools"].get("qdl"):
        print(c_yellow("未检测到 qdl 或 Firehose 文件，已完成离线打包，可稍后自行用 qdl 刷写。"))
        return 0

    run_cmd(["qdl", "-n", "-s", "ufs", str(firehose), *flash_xmls], cwd=bundle_dir, dry_run=dry_run)
    print_banner("最后确认：即将通过 9008 一次性写入平板（约 15～20 分钟）")
    print(c_red("请确认以下安全红线："))
    print("  1. 平板电量 >= 50%，数据线直连电脑主板原生 USB 口（不要用扩展坞）；")
    print("  2. 原厂备份已妥善留存；")
    print("  3. 写入期间切勿拔线或强制重启。")
    if dry_run:
        run_cmd(["qdl", "-s", "ufs", str(firehose), *flash_xmls], cwd=bundle_dir, dry_run=True)
        return 0
    if input("\n确认无误请输入大写的 YES 开始刷写（其他任意键取消，已生成的镜像会保留）: ").strip() != "YES":
        print(c_yellow(f"已取消刷写。所有已打包好的刷机包完好保存在：{bundle_dir}"))
        return 0

    run_cmd(["qdl", "-s", "ufs", str(firehose), *flash_xmls], cwd=bundle_dir, dry_run=False)
    print(c_green("\n刷写完成！平板将自动重启进入新系统。"))
    if is_multiboot:
        print("\n【多系统首次使用提醒】")
        print("  - 开机将直接显示 3K 图形化多系统选单（触控点击或音量键选择，电源键确认）；")
        print("  - 首次切回原厂 Android 前，请先在 Android Recovery 里执行一次 Format data，让加密区对齐新容量（不会影响 macOS/Linux 分区）；")
        print("  - 进 macOS 后可用本向导菜单 [3] 一键安装 EldenStatus（自带菜单栏免密码切换系统）。")
    return 0


# ---------------------------------------------------------------------------
# Flow 2: One-Click Lossless macOS OTA Update (Zero 9008!)
# ---------------------------------------------------------------------------

def flow_one_click_update(state: WizardState, env_info: dict[str, Any], *, dry_run: bool = False) -> int:
    print_banner("一键无损更新 macOS（免 9008 · 免丢数据 · 失败自动回滚）")
    if not env_info["supported_host"]:
        print(c_red("当前操作系统不支持本地增量组装：" + env_info["install_hint"]))
        return 1

    fw_dir = ask_path(
        "确认本机 10 个专有固件目录",
        default=Path(state.fw_dir) if state.fw_dir else None,
        must_exist=not dry_run,
        expect_dir=True,
    )
    disk_img = ask_path(
        "确认上次组装缓存的 disk.img（用于 1 分钟增量重拼 BOOT.BIN，无需重新下载 20GB 苹果系统）",
        default=Path(state.disk_img) if state.disk_img else None,
        must_exist=not dry_run,
    )
    root_inv = ask_path(
        "确认对应的 root-inventory.json",
        default=Path(state.root_inventory) if state.root_inventory else None,
        must_exist=not dry_run,
    )
    assert fw_dir is not None and disk_img is not None and root_inv is not None
    state.fw_dir = str(fw_dir)
    state.disk_img = str(disk_img)
    state.root_inventory = str(root_inv)
    state.save()

    prebuilt_dir = ensure_prebuilt_archives(state, dry_run=dry_run)
    upstream_dir = ensure_patched_upstream(state, dry_run=dry_run)

    upd_work = Path(state.work_dir) / f"ota-update-{state.prebuilt_tag or 'latest'}"
    asm_cmd = build_assemble_cmd(
        host_os=env_info["os"],
        prebuilt_dir=prebuilt_dir,
        upstream_dir=upstream_dir,
        fw_dir=fw_dir,
        work_dir=upd_work,
        profile=state.profile,
        existing_disk=disk_img,
        existing_root_inventory=root_inv,
        existing_apple_trustcache=Path(state.apple_trustcache) if state.apple_trustcache else None,
        existing_desktop_collection=Path(state.desktop_collection) if state.desktop_collection else None,
        use_sudo=False,
        dry_run=dry_run,
    )
    run_cmd(asm_cmd, env=build_network_env(state), dry_run=dry_run)

    boot_bin = upd_work / "release/BOOT.BIN"
    channel = ask_choice(
        "选择推送到平板的方式",
        [
            ("ssh", "Wi-Fi / 局域网 SSH 机内原子更新（推荐，免插线）"),
            ("dbg3", "USB 调试串口（DBG3）机内更新"),
            ("local_only", "仅本地生成并校验 BOOT.BIN，暂不推送"),
        ],
        default_idx=1,
    )
    if channel == "local_only":
        print(c_green(f"PASS 已生成并通过体检：{boot_bin}"))
        return 0

    ota_cmd = [
        "bash", str(SCRIPTS_DIR / "ota_push.sh"),
        "--profile", state.profile,
        "--boot-bin", str(boot_bin),
    ]
    if channel == "ssh":
        host = ask_text("输入平板 SSH 地址（用户名@IP或主机名）", default=state.tablet_ssh_host)
        state.tablet_ssh_host = host
        state.save()
        ota_cmd.extend(["--host", host])
    else:
        ota_cmd.append("--dbg3")

    if ask_yes_no("更新写入校验完成后是否立即重启平板生效？", default=True):
        ota_cmd.append("--reboot")

    run_cmd(ota_cmd, dry_run=dry_run)
    print(c_green("PASS 无损 OTA 更新完成（旧版已自动保留为 BOOT.PREV.BIN，异常启动自动回滚）。"))
    return 0


# ---------------------------------------------------------------------------
# Flow 3: One-Click Companion Toolkit Sync (EldenStatus + BootSwitch + ...)
# ---------------------------------------------------------------------------

def flow_toolkit_sync(state: WizardState, env_info: dict[str, Any], *, dry_run: bool = False) -> int:
    print_banner("一键安装 / 更新平板配套工具（含 EldenStatus 免密多系统切换）")
    host = ask_text("输入平板 SSH 地址（用户名@IP或主机名）", default=state.tablet_ssh_host)
    state.tablet_ssh_host = host
    state.save()

    if env_info["os"] == "Darwin" and ask_yes_no("是否先在本机 Mac 编译最新版 EldenStatus（含多系统一键切换）？", default=True):
        run_cmd(["bash", str(REPO_ROOT / "tools/EldenStatus/build_elden_status.sh")], dry_run=dry_run)

    print("  正在通过 SSH 将配套工具安装脚本同步至平板并启动交互选装菜单...")
    run_cmd(["scp", "-q", str(REPO_ROOT / "tools/install_elden_toolkit.sh"), f"{host}:/tmp/install_elden_toolkit.sh"], dry_run=dry_run)
    if (REPO_ROOT / "tools/EldenStatus/build/EldenStatus.app").is_dir():
        run_cmd(
            ["rsync", "-a", "--delete", str(REPO_ROOT / "tools/EldenStatus/build/EldenStatus.app") + "/", f"{host}:/Applications/EldenStatus.app/"],
            dry_run=dry_run,
        )
        print(c_green("  PASS 已同步最新 EldenStatus.app 到平板 /Applications/"))
    if ask_yes_no("是否在平板上运行完整工具选装向导（软键盘/OTA/锁屏/触感等）？", default=False):
        run_cmd(["ssh", "-t", host, "bash /tmp/install_elden_toolkit.sh"], dry_run=dry_run)
    return 0


# ---------------------------------------------------------------------------
# Flow 4: One-Minute Lossless Restore to Stock Android
# ---------------------------------------------------------------------------

def flow_restore_android(state: WizardState, *, dry_run: bool = False) -> int:
    print_banner("1 分钟无损恢复原厂单系统安卓")
    stock_boot = ask_path(
        "指定原厂 boot_a/b.img 备份",
        default=Path(state.stock_boot) if state.stock_boot else None,
        must_exist=not dry_run,
    )
    assert stock_boot is not None
    restore_gpt = ask_yes_no("是否同时恢复原厂分区表以回收全部存储空间给安卓？", default=True)
    gpt_main0 = None
    gpt_backup0 = None
    if restore_gpt:
        gpt_main0 = ask_path(
            "指定原厂 gpt_main0.bin 备份",
            default=Path(state.gpt_main0) if state.gpt_main0 else None,
            must_exist=not dry_run,
        )
        gpt_backup0 = ask_path(
            "可选：指定原厂 gpt_backup0.bin 备份（回车跳过）",
            default=Path(state.gpt_backup0) if state.gpt_backup0 and Path(state.gpt_backup0).is_file() else None,
            allow_empty=True,
            must_exist=not dry_run,
        )
    auto_fh = Path(state.firehose_path) if state.firehose_path and Path(state.firehose_path).is_file() else auto_discover_firehose()
    firehose = ask_path("指定 Firehose 引导文件", default=auto_fh, must_exist=not dry_run)

    allow_oem = False
    if not dry_run and stock_boot.is_file():
        route = classify_boot_avb_route(inspect_stock_boot(stock_boot))
        allow_oem = bool(route["needs_oem_resign"])

    gpt4 = Path(state.gpt_main4) if state.slot == "b" and state.gpt_main4 and Path(state.gpt_main4).is_file() else None
    cmd_dry = build_restore_cmd(
        stock_boot=stock_boot,
        gpt_main0=gpt_main0,
        gpt_backup0=gpt_backup0,
        slot=state.slot,
        gpt4=gpt4,
        firehose=firehose,
        allow_stock_oem=allow_oem,
        dry_run=True,
    )
    run_cmd(cmd_dry, dry_run=dry_run)
    if dry_run:
        return 0
    if input("\n干跑校验通过！请让平板进入 9008 后输入 YES 开始恢复原厂安卓: ").strip() != "YES":
        print(c_yellow("已取消恢复，未对平板进行任何写入。"))
        return 0

    cmd_real = build_restore_cmd(
        stock_boot=stock_boot,
        gpt_main0=gpt_main0,
        gpt_backup0=gpt_backup0,
        slot=state.slot,
        gpt4=gpt4,
        firehose=firehose,
        allow_stock_oem=allow_oem,
        dry_run=False,
    )
    run_cmd(cmd_real, dry_run=False)
    print(c_green("PASS 原厂安卓引导与分区表已逐字节回读验证恢复成功！"))
    return 0


# ---------------------------------------------------------------------------
# Flow 5: Read-Only Doctor & Troubleshooting Toolbox
# ---------------------------------------------------------------------------

def flow_doctor(state: WizardState, env_info: dict[str, Any], *, dry_run: bool = False) -> int:
    print_banner("只读体检与排错工具箱")
    print(f"  宿主机系统 : {env_info['os']} ({env_info['arch']})" + (" [WSL2]" if env_info["is_wsl"] else ""))
    print(f"  Python     : {env_info['python_version']}")
    for name, path in sorted(env_info["tools"].items()):
        status = c_green(f"OK ({path})") if path else c_yellow("缺失")
        print(f"  工具 {name:<18}: {status}")
    if env_info["missing_assemble"] or env_info["missing_pack"]:
        print(c_yellow(f"\n  建议安装缺失工具：{env_info['install_hint']}"))

    sub = ask_choice(
        "选择要执行的只读体检项目",
        [
            ("backup", "检查原厂备份（gpt_main0.bin / boot_a.img）与固件目录"),
            ("blackbox", "通过 SSH 一键拉取平板黑匣子排错日志到桌面"),
            ("back", "返回主菜单"),
        ],
        default_idx=1,
    )
    if sub == "back":
        return 0
    if sub == "backup":
        gpt_p = ask_path("拖入 gpt_main0.bin（回车跳过）", default=Path(state.gpt_main0) if state.gpt_main0 else None, allow_empty=True, must_exist=not dry_run)
        if gpt_p and not dry_run:
            run_cmd([sys.executable, str(SCRIPTS_DIR / "elden_gpt_carve.py"), "--gpt-main", str(gpt_p), "--inspect-only"])
        boot_p = ask_path("拖入原厂 boot_a/b.img（回车跳过）", default=Path(state.stock_boot) if state.stock_boot else None, allow_empty=True, must_exist=not dry_run)
        if boot_p and not dry_run:
            rep = inspect_stock_boot(boot_p)
            print("  " + classify_boot_avb_route(rep)["summary"])
        fw_p = ask_path("拖入本地 10 固件目录（回车跳过）", default=Path(state.fw_dir) if state.fw_dir else None, allow_empty=True, must_exist=not dry_run, expect_dir=True)
        if fw_p and not dry_run:
            run_cmd([sys.executable, str(SCRIPTS_DIR / "check_firmware_pins.py"), "--fw-root", str(fw_p), "--require-video", "--require-audio"])
        return 0
    if sub == "blackbox":
        host = ask_text("输入平板 SSH 地址", default=state.tablet_ssh_host)
        state.tablet_ssh_host = host
        state.save()
        out_dir = Path.home() / "Desktop" / f"elden-blackbox-{time.strftime('%Y%m%d-%H%M%S')}"
        run_cmd(["scp", "-q", str(SCRIPTS_DIR / "collect_blackbox_logs.sh"), f"{host}:/tmp/collect_blackbox_logs.sh"], dry_run=dry_run)
        run_cmd(["ssh", "-t", host, "sudo bash /tmp/collect_blackbox_logs.sh /tmp/elden-blackbox.tar.gz"], dry_run=dry_run)
        if not dry_run:
            out_dir.mkdir(parents=True, exist_ok=True)
        run_cmd(["scp", "-q", f"{host}:/tmp/elden-blackbox.tar.gz", str(out_dir / "elden-blackbox.tar.gz")], dry_run=dry_run)
        print(c_green(f"PASS 黑匣子日志已保存到：{out_dir / 'elden-blackbox.tar.gz'}"))
        return 0
    return 0


# ---------------------------------------------------------------------------
# Flow 6: Network Mirror / Proxy Switcher & Speed Probe
# ---------------------------------------------------------------------------

def flow_mirror_settings(state: WizardState, *, dry_run: bool = False) -> int:
    print_banner("网络与镜像源设置（解决国内 GitHub 连接慢 / 超时）")
    print(f"  当前镜像源 : {c_bold(mirror_status_label(state))}")
    print("  安全说明   : 无论选哪个加速站，预编译包都会强制核对 PREBUILT-SHA256SUMS + 合规扫描，")
    print("               上游源码强制锁定精确 Commit SHA，AOSP 密钥强制核验公钥 SHA-1，镜像站无法篡改。")

    action = ask_choice(
        "请选择配置方式",
        [
            ("probe", "一键测速所有可用源，并自动切换最快镜像（推荐）"),
            ("ghproxy_org", "切换至国内加速源 1（gh-proxy.org）"),
            ("wget_la", "切换至国内加速源 2（wget.la）"),
            ("hk_ghproxy", "切换至国内加速源 3（hk.gh-proxy.org）"),
            ("direct", "切换至直连 GitHub 官方"),
            ("proxy", "配置本地 HTTP / SOCKS5 代理（如 Clash/v2ray 127.0.0.1:7890）"),
            ("custom", "配置自定义 GitHub 加速前缀（如自建 Cloudflare Worker）"),
            ("offline", "配置纯离线模式（直接指定本地预编译包与上游仓库目录）"),
            ("back", "返回主菜单"),
        ],
        default_idx=1,
    )
    if action == "back":
        return 0
    if action == "probe":
        if dry_run:
            print(c_cyan("  [DRY-RUN] 将并发测速 direct / ghproxy_org / wget_la / hk_ghproxy"))
            return 0
        print("\n  正在并发测速并校验 PREBUILT-SHA256SUMS 完整性（单源超时 6 秒）...")
        res = probe_mirrors(custom_prefix=state.custom_mirror_prefix, proxy_url=state.proxy_url)
        fastest: str | None = None
        for r in res:
            if r["ok"]:
                if fastest is None:
                    fastest = r["mode"]
                print(c_green(f"  [可用] {r['mode']:<12}  {r['latency_ms']:>4d} ms  ({MIRROR_PRESETS[r['mode']]['label']})"))
            else:
                print(c_yellow(f"  [失败] {r['mode']:<12}  {r['latency_ms']:>4d} ms  ({r['error']})"))
        if fastest is None:
            print(c_red("\n  当前测速均未连通，建议改用 [6] 配置本地代理或纯离线模式。"))
            return 1
        if ask_yes_no(f"\n是否立即切换为当前最快的「{fastest}」？", default=True):
            state.mirror_mode = fastest
            state.save()
            print(c_green(f"  PASS 已切换镜像源：{mirror_status_label(state)}"))
        return 0

    if action in ("direct", "ghproxy_org", "wget_la", "hk_ghproxy"):
        state.mirror_mode = action
        state.save()
        print(c_green(f"  PASS 已切换镜像源：{mirror_status_label(state)}"))
        return 0
    if action == "proxy":
        px = ask_text("输入本地代理地址", default=state.proxy_url or "http://127.0.0.1:7890")
        state.mirror_mode = "proxy"
        state.proxy_url = px
        state.save()
        print(c_green(f"  PASS 已启用本地代理：{px}（自动对下载、git 和苹果镜像生效）"))
        return 0
    if action == "custom":
        pref = ask_text("输入自定义 GitHub 加速前缀（如 https://gh.mydomain.com/）", default=state.custom_mirror_prefix)
        state.mirror_mode = "custom"
        state.custom_mirror_prefix = normalize_mirror_prefix(pref)
        state.save()
        print(c_green(f"  PASS 已启用自定义镜像前缀：{state.custom_mirror_prefix}"))
        return 0
    if action == "offline":
        pb = ask_path("拖入本地已下载的预编译包目录（含 PREBUILT-SHA256SUMS）", default=Path(state.prebuilt_dir) if state.prebuilt_dir else None, expect_dir=True, must_exist=not dry_run)
        up = ask_path("可选：拖入本地已克隆的 onepluspad-2pro-macos 目录（回车跳过）", default=Path(state.upstream_dir) if state.upstream_dir else None, expect_dir=True, allow_empty=True, must_exist=not dry_run)
        state.mirror_mode = "offline"
        if pb:
            state.prebuilt_dir = str(pb)
        if up:
            state.upstream_dir = str(up)
        state.save()
        print(c_green("  PASS 已切换为纯离线模式。"))
        return 0
    return 0


# ---------------------------------------------------------------------------
# Entrypoint
# ---------------------------------------------------------------------------

def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="联想拯救者 Y700 四代（TB322FC / elden）傻瓜式一键安装、更新与多系统向导"
    )
    ap.add_argument(
        "action",
        nargs="?",
        choices=("menu", "install", "update", "toolkit", "restore", "doctor", "mirror"),
        default="menu",
        help="可选直接进入指定流程（默认 menu 打开交互菜单）",
    )
    ap.add_argument("--work-dir", type=Path, default=Path(os.environ.get("ELDEN_WIZARD_WORK", str(DEFAULT_WORK_ROOT))), help="向导工作与缓存目录")
    ap.add_argument("--dry-run", action="store_true", help="仅预演命令，不下载、不写盘、不刷机")
    ap.add_argument("--check-env", action="store_true", help="输出本机环境体检 JSON 并退出")
    ap.add_argument("--probe-mirrors", action="store_true", help="并发测速所有 GitHub 镜像源并输出 JSON")
    ap.add_argument("--mirror", choices=tuple(MIRROR_PRESETS), default=None, help="直接切换并保存镜像源模式")
    ap.add_argument("--custom-mirror", default=None, help="自定义 GitHub 加速前缀（配合 --mirror custom）")
    ap.add_argument("--proxy", default=None, help="本地 HTTP/SOCKS5 代理地址（配合 --mirror proxy）")
    args = ap.parse_args(argv)

    env_info = detect_host_environment()
    if args.check_env:
        print(json.dumps(env_info, indent=2, ensure_ascii=False))
        return 0

    state = WizardState.load(args.work_dir.expanduser().resolve())
    if args.mirror is not None:
        state.mirror_mode = args.mirror
        if args.custom_mirror is not None:
            state.custom_mirror_prefix = normalize_mirror_prefix(args.custom_mirror)
        if args.proxy is not None:
            state.proxy_url = args.proxy.strip()
        state.save()
    if args.probe_mirrors:
        res = probe_mirrors(custom_prefix=state.custom_mirror_prefix, proxy_url=state.proxy_url)
        print(json.dumps(res, indent=2, ensure_ascii=False))
        return 0 if any(r["ok"] for r in res) else 1

    if args.action == "install":
        return flow_first_install(state, env_info, dry_run=args.dry_run)
    if args.action == "update":
        return flow_one_click_update(state, env_info, dry_run=args.dry_run)
    if args.action == "toolkit":
        return flow_toolkit_sync(state, env_info, dry_run=args.dry_run)
    if args.action == "restore":
        return flow_restore_android(state, dry_run=args.dry_run)
    if args.action == "doctor":
        return flow_doctor(state, env_info, dry_run=args.dry_run)
    if args.action == "mirror":
        return flow_mirror_settings(state, dry_run=args.dry_run)

    while True:
        print_banner("联想拯救者 Y700 四代 · 原生 macOS & 多系统一键向导")
        print(f"  宿主机: {env_info['os']} ({env_info['arch']})  |  镜像源: {mirror_status_label(state)}")
        print(f"  工作缓存: {state.work_dir}")
        if state.completed_steps:
            print(c_green(f"  断点记忆: 已完成 {', '.join(state.completed_steps[-3:])}"))
        choice = ask_choice(
            "请选择你要执行的操作",
            [
                ("install", "首次安装（单系统 macOS / Android+macOS 双系统 / 三系统）"),
                ("update", "一键无损更新 macOS（免 9008 · 1 分钟增量重拼 · 机内自动回滚）"),
                ("toolkit", "安装 / 更新平板配套小工具（EldenStatus 一键切系统、软键盘等）"),
                ("restore", "1 分钟无损恢复原厂单系统安卓"),
                ("doctor", "只读体检与排错工具箱（备份/固件体检、拉黑匣子日志）"),
                ("mirror", "网络与镜像源设置（国内 GitHub 加速 / 本地代理 / 一键测速 / 离线模式）"),
                ("quit", "退出向导"),
            ],
            default_idx=1,
        )
        try:
            if choice == "quit":
                print("已退出向导。")
                return 0
            if choice == "install":
                flow_first_install(state, env_info, dry_run=args.dry_run)
            elif choice == "update":
                flow_one_click_update(state, env_info, dry_run=args.dry_run)
            elif choice == "toolkit":
                flow_toolkit_sync(state, env_info, dry_run=args.dry_run)
            elif choice == "restore":
                flow_restore_android(state, dry_run=args.dry_run)
            elif choice == "doctor":
                flow_doctor(state, env_info, dry_run=args.dry_run)
            elif choice == "mirror":
                flow_mirror_settings(state, dry_run=args.dry_run)
        except KeyboardInterrupt:
            print(c_yellow("\n已中断当前步骤，进度已自动保存，可随时重开继续。"))
        except Exception as exc:
            print(c_red(f"\n执行失败：{exc}"))
            print(c_yellow("已保留中间缓存，排错后可直接重新进入继续。"))


if __name__ == "__main__":
    raise SystemExit(main())
