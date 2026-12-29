#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""平板本机脱离电脑一键自更新工具（elden-self-update）。

直接运行在平板的原生 macOS 27.3 上，无需连接电脑、无需 9008、无需 21 GB disk.img：
  1. 自动从本机已挂载的 /Library/Firmware/ 读取 10 个 TB322FC 专有固件（零重新提取）；
  2. 自动从 macos_esp 只读导出 EFI/DARWIN/scan/{disk.json,root-inventory.json,apple.trustcache}
     （或复用本地缓存 ~/Library/Caches/EldenSelfUpdate/scan/）；
  3. 自动通过国内镜像源 / 代理 / 直连拉取最新 Release 预编译包（~14 MB）并跑合规门禁；
  4. 调用 scripts/elden-assemble-macos.py --existing-disk-json 无盘本地重拼新 BOOT.BIN（约 30 秒）；
  5. 调用 sudo elden-ota apply（及可选 apply-uefi 同步升级 3K 触控选单）原子写入并保留
     BOOT.PREV.BIN 自动回滚槽位。
"""
from __future__ import annotations

import os
import shutil
import sys
from pathlib import Path

# Auto-add built-in / Homebrew bin paths and transparently re-exec with built-in Python 3.14
# (bundles stdlib tomllib + compression.zstd, ZERO Homebrew / ZERO zstd CLI / ZERO Xcode CLT!).
_EXTRA_BINS = ("/opt/elden/bin", "/opt/elden/python/bin", "/opt/homebrew/bin", "/usr/local/bin")
_CUR_PATH = os.environ.get("PATH", "").split(":")
for _b in reversed(_EXTRA_BINS):
    if os.path.isdir(_b) and _b not in _CUR_PATH:
        _CUR_PATH.insert(0, _b)
os.environ["PATH"] = ":".join(_CUR_PATH)


def _peek_cli_opt(argv: list, flag: str, default: str = "") -> str:
    for i, tok in enumerate(argv):
        if tok == flag and i + 1 < len(argv):
            return argv[i + 1]
        if tok.startswith(flag + "="):
            return tok.split("=", 1)[1]
    return default


def _bootstrap_builtin_python_if_needed() -> None:
    if os.environ.get("ELDEN_SKIP_RUNTIME_BOOTSTRAP") == "1":
        return
    need_tomllib = sys.version_info < (3, 11)
    has_zstd_cli = shutil.which("zstd") is not None
    has_stdlib_zstd = False
    if not has_zstd_cli:
        try:
            import compression.zstd  # type: ignore[import-not-found]  # noqa: F401
            has_stdlib_zstd = True
        except Exception:
            has_stdlib_zstd = False
    if not need_tomllib and (has_zstd_cli or has_stdlib_zstd):
        return

    env_repo = os.environ.get("ELDEN_REPO_ROOT")
    repo_root = Path(env_repo).resolve() if env_repo else Path(__file__).resolve().parents[2]
    scripts_dir = str(repo_root / "scripts")
    if scripts_dir not in sys.path:
        sys.path.insert(0, scripts_dir)
    import elden_runtime  # noqa: E402

    mirror_mode = _peek_cli_opt(sys.argv[1:], "--mirror", "ghproxy_org")
    custom_mirror = _peek_cli_opt(sys.argv[1:], "--custom-mirror", "")
    proxy_url = _peek_cli_opt(sys.argv[1:], "--proxy", "")
    rt_archive_raw = _peek_cli_opt(sys.argv[1:], "--runtime-archive", "")
    rt_archive = Path(rt_archive_raw) if rt_archive_raw else None

    target_py = elden_runtime.ensure_builtin_python_for_exec(
        mirror_mode=mirror_mode,
        custom_mirror_prefix=custom_mirror,
        proxy_url=proxy_url,
        local_archive=rt_archive,
        require_zstd=True,
    )
    if os.path.realpath(str(target_py)) != os.path.realpath(sys.executable):
        os.environ["ELDEN_SKIP_RUNTIME_BOOTSTRAP"] = "1"
        os.execv(str(target_py), [str(target_py), *sys.argv])


_bootstrap_builtin_python_if_needed()

import argparse
import hashlib
import json
import subprocess
import urllib.request
from typing import Any

SCRIPT_PATH = Path(__file__).resolve()
_ENV_REPO = os.environ.get("ELDEN_REPO_ROOT")
REPO_ROOT = Path(_ENV_REPO).resolve() if _ENV_REPO else SCRIPT_PATH.parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

import elden as wiz  # noqa: E402

DEFAULT_CACHE_ROOT = Path.home() / "Library/Caches/EldenSelfUpdate"
TABLET_FIRMWARE_ROOT = Path("/Library/Firmware")
ELDEN_OTA_BIN = Path("/usr/local/bin/elden-ota")

# Expected relative paths inside macOS tablet /Library/Firmware/
TABLET_FW_LAYOUT: dict[str, tuple[str, ...]] = {
    "gen80000_zap.mbn": ("Adreno830/gen80000_zap.mbn", "gen80000_zap.mbn"),
    "vpu35_4v.mbn": ("Sm8750Video-elden/vpu35_4v.mbn", "vpu35_4v.mbn"),
    "novatek_ts_csot_3k_fw.bin": ("novatek/novatek_ts_csot_3k_fw.bin", "novatek_ts_csot_3k_fw.bin"),
    "aw882xx_acf.bin": ("EldenAudio/aw882xx_acf.bin", "aw882xx_acf.bin"),
    "amss20.bin": ("WCN7860/amss20.bin", "amss20.bin"),
    "phy_ucode20.elf": ("WCN7860/phy_ucode20.elf", "phy_ucode20.elf"),
    "aux_ucode20.elf": ("WCN7860/aux_ucode20.elf", "aux_ucode20.elf"),
    "bdwlan.elf": ("WCN7860/bdwlan.elf", "bdwlan.elf"),
    "regdb.bin": ("WCN7860/regdb.bin", "regdb.bin"),
    "qdss_trace_config_v2.cfg": ("WCN7860/qdss_trace_config_v2.cfg", "qdss_trace_config_v2.cfg"),
}


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def collect_local_tablet_firmware(fw_root: Path, out_dir: Path) -> dict[str, Path]:
    """Copy the 10 TB322FC vendor firmware files from live /Library/Firmware (or custom dir) into a flat staging dir."""
    out_dir.mkdir(parents=True, exist_ok=True)
    found: dict[str, Path] = {}
    missing: list[str] = []
    for fname, rels in TABLET_FW_LAYOUT.items():
        hit: Path | None = None
        for rel in rels:
            cand = fw_root / rel
            if cand.is_file():
                hit = cand
                break
        if hit is None:
            for cand in fw_root.rglob(fname):
                if cand.is_file():
                    hit = cand
                    break
        if hit is None:
            missing.append(fname)
            continue
        dst = out_dir / fname
        if not dst.is_file() or dst.stat().st_size != hit.stat().st_size or sha256_file(dst) != sha256_file(hit):
            shutil.copy2(hit, dst)
        found[fname] = dst
    if missing:
        raise FileNotFoundError(
            f"在 {fw_root} 中未找齐本机 10 个专有固件（缺少: {', '.join(missing)}）；"
            "请确认运行在 Y700 四代原生 macOS 上或传入 --fw-dir。"
        )
    return found


def resolve_scan_anchor_dir(
    *,
    explicit_scan_dir: Path | None,
    cache_scan_dir: Path,
    ota_bin: Path = ELDEN_OTA_BIN,
    dry_run: bool = False,
) -> Path:
    """Ensure disk.json + root-inventory.json (+ optional apple.trustcache) exist locally."""
    required = ("disk.json", "root-inventory.json")
    for cand in (explicit_scan_dir, cache_scan_dir):
        if cand is not None and cand.is_dir() and all((cand / f).is_file() for f in required):
            return cand.resolve()

    if ota_bin.is_file():
        cache_scan_dir.mkdir(parents=True, exist_ok=True)
        cmd = ["sudo", str(ota_bin), "export-scan", str(cache_scan_dir)] if os.geteuid() != 0 else [str(ota_bin), "export-scan", str(cache_scan_dir)]
        wiz.run_cmd(cmd, dry_run=dry_run)
        if dry_run or all((cache_scan_dir / f).is_file() for f in required):
            return cache_scan_dir.resolve()

    raise FileNotFoundError(
        "未在 macos_esp:/EFI/DARWIN/scan/ 或本地缓存中找到 disk.json 与 root-inventory.json。\n"
        "老版本装机用户只需在电脑上一次性把组装时的 volumes/{disk.json,root-inventory.json,apple.trustcache} "
        "传到平板并运行一次 `sudo elden-ota save-scan <目录>`，以后即可永久脱离电脑机内一键更新！"
    )


def check_remote_release(state: wiz.WizardState, *, tag: str | None = None) -> dict[str, Any]:
    """Query available release tag & PREBUILT-SHA256SUMS digest through the active mirror (/releases/latest/download/)."""
    rel_tag = tag or "latest"
    if tag is None and state.mirror_mode in ("direct", "proxy"):
        try:
            opener = wiz._build_url_opener(state)
            req = urllib.request.Request(
                wiz.GITHUB_API_LATEST,
                headers={"User-Agent": "elden-self-update/1.0", "Accept": "application/vnd.github+json"},
            )
            with opener.open(req, timeout=10) as resp:
                rel = json.loads(resp.read().decode("utf-8"))
            if rel.get("tag_name"):
                rel_tag = rel["tag_name"]
        except Exception:
            pass

    sums_url = wiz.rewrite_github_url(
        wiz._release_download_url(rel_tag, "PREBUILT-SHA256SUMS"),
        state.mirror_mode,
        state.custom_mirror_prefix,
    )
    opener = wiz._build_url_opener(state)
    req = urllib.request.Request(sums_url, headers={"User-Agent": "elden-self-update/1.0"})
    with opener.open(req, timeout=15) as resp:
        body = resp.read(32768).decode("utf-8", errors="ignore")
    sums_sha = hashlib.sha256(body.encode("utf-8")).hexdigest()
    local_sums_sha: str | None = None
    if state.prebuilt_dir:
        local_sums = Path(state.prebuilt_dir) / "PREBUILT-SHA256SUMS"
        if local_sums.is_file():
            local_sums_sha = hashlib.sha256(local_sums.read_bytes()).hexdigest()
    return {
        "release_tag": rel_tag,
        "mirror_mode": state.mirror_mode,
        "sums_url": sums_url,
        "sums_sha256": sums_sha,
        "installed_tag": state.prebuilt_tag or None,
        "installed_sums_sha256": local_sums_sha,
        "update_available": (local_sums_sha != sums_sha),
    }


def build_diskless_assemble_cmd(
    *,
    prebuilt_dir: Path,
    upstream_dir: Path,
    fw_dir: Path,
    work_dir: Path,
    scan_dir: Path,
    apple_cache: Path,
    profile: str = wiz.DEFAULT_PROFILE,
    desktop_collection: Path | None = None,
    dry_run: bool = False,
) -> list[str]:
    """Construct rootless diskless elden-assemble-macos.py command for on-tablet BOOT.BIN rebuild."""
    cmd = [
        sys.executable,
        str(REPO_ROOT / "scripts/elden-assemble-macos.py"),
        "--prebuilt", str(prebuilt_dir),
        "--upstream", str(upstream_dir),
        "--fw-dir", str(fw_dir),
        "--work", str(work_dir),
        "--profile", profile,
        "--apple-cache", str(apple_cache),
        "--existing-disk-json", str(scan_dir / "disk.json"),
        "--existing-root-inventory", str(scan_dir / "root-inventory.json"),
    ]
    atc = scan_dir / "apple.trustcache"
    if atc.is_file():
        cmd.extend(["--existing-apple-trustcache", str(atc)])
    if desktop_collection is not None and desktop_collection.is_file():
        cmd.extend(["--existing-desktop-collection", str(desktop_collection)])
    if dry_run:
        cmd.append("--dry-run")
    return cmd


def run_self_update(args: argparse.Namespace) -> int:
    work_root = args.work_dir.expanduser().resolve()
    state = wiz.WizardState.load(work_root)
    if args.mirror:
        state.mirror_mode = args.mirror
        if args.custom_mirror:
            state.custom_mirror_prefix = wiz.normalize_mirror_prefix(args.custom_mirror)
        if args.proxy:
            state.proxy_url = args.proxy.strip()
        state.save()

    if args.probe_mirrors:
        res = wiz.probe_mirrors(custom_prefix=state.custom_mirror_prefix, proxy_url=state.proxy_url)
        print(json.dumps(res, indent=2, ensure_ascii=False))
        return 0 if any(r["ok"] for r in res) else 1

    if args.check_only:
        info = check_remote_release(state, tag=args.release_tag)
        print(json.dumps(info, indent=2, ensure_ascii=False))
        return 0

    wiz.print_banner("Y700 四代 · 平板本机一键自更新（免电脑 · 免 9008 · 自动回滚）")
    print(f"  镜像源   : {wiz.mirror_status_label(state)}")
    print(f"  缓存目录 : {work_root}")

    # 1. Gather local 10 TB322FC firmware files (from /Library/Firmware or --fw-dir)
    fw_stage = work_root / "fw-staged"
    fw_src = args.fw_dir.expanduser().resolve() if args.fw_dir else TABLET_FIRMWARE_ROOT
    if args.dry_run and not fw_src.is_dir():
        print(wiz.c_cyan(f"  [DRY-RUN] 将从 {fw_src} 收集本机 10 个专有固件 -> {fw_stage}"))
        fw_files: dict[str, Path] = {}
    else:
        fw_files = collect_local_tablet_firmware(fw_src, fw_stage)
        print(wiz.c_green(f"  [1/5] 已自动收集本机 10 个专有固件（来源：{fw_src}）"))

    # 2. Resolve scan anchor (disk.json + root-inventory.json + apple.trustcache)
    cache_scan = work_root / "scan"
    scan_dir = resolve_scan_anchor_dir(
        explicit_scan_dir=args.scan_dir.expanduser().resolve() if args.scan_dir else None,
        cache_scan_dir=cache_scan,
        dry_run=args.dry_run,
    )
    print(wiz.c_green(f"  [2/5] 已就绪无盘系统锚点：{scan_dir}"))

    # 3. Prepare verified prebuilt archives & patched upstream (via active mirror/proxy or local offline dir)
    prebuilt_dir = wiz.ensure_prebuilt_archives(
        state,
        tag=args.release_tag,
        local_dir=args.prebuilt_dir.expanduser().resolve() if args.prebuilt_dir else None,
        dry_run=args.dry_run,
    )
    if args.upstream_dir:
        state.upstream_dir = str(args.upstream_dir.expanduser().resolve())
        state.save()
        upstream_dir = args.upstream_dir.expanduser().resolve()
    else:
        upstream_dir = wiz.ensure_patched_upstream(state, dry_run=args.dry_run)
    print(wiz.c_green("  [3/5] 预编译包与上游驱动补丁校验通过"))

    # 4. Diskless native macOS BOOT.BIN assembly (~30 s, zero 21 GiB disk.img!)
    asm_work = work_root / "assemble"
    apple_cache = work_root / "apple-cache"
    dc_cache = work_root / "desktop_collection.bin"
    if args.desktop_collection and args.desktop_collection.is_file():
        dc_arg = args.desktop_collection.resolve()
    elif dc_cache.is_file():
        dc_arg = dc_cache
    else:
        dc_arg = None

    asm_cmd = build_diskless_assemble_cmd(
        prebuilt_dir=prebuilt_dir,
        upstream_dir=upstream_dir,
        fw_dir=fw_stage,
        work_dir=asm_work,
        scan_dir=scan_dir,
        apple_cache=apple_cache,
        profile=args.profile,
        desktop_collection=dc_arg,
        dry_run=args.dry_run,
    )
    wiz.run_cmd(asm_cmd, env=wiz.build_network_env(state), dry_run=args.dry_run)

    # Persist decompressed desktop_collection.bin once so future updates need ZERO Apple CDN fetches!
    hydrated_dc = asm_work / "out/driver-inputs/desktop_collection.bin"
    if not args.dry_run and hydrated_dc.is_file() and not dc_cache.is_file():
        shutil.copy2(hydrated_dc, dc_cache)

    boot_bin = asm_work / "release/BOOT.BIN"
    unixnu_efi = asm_work / "out/UniXNU.efi"
    print(wiz.c_green(f"  [4/5] 无盘组装并通过 verify_release 硬门禁：{boot_bin}"))

    if args.stage_only:
        print(wiz.c_green(f"PASS ✅ --stage-only 完成（未写入 ESP）：{boot_bin}"))
        return 0

    # 5. Apply atomically via elden-ota (BOOT.BIN + optional UniXNU.efi & touch.bin)
    ota_prefix = ["sudo", str(ELDEN_OTA_BIN)] if os.geteuid() != 0 else [str(ELDEN_OTA_BIN)]
    boot_sha = sha256_file(boot_bin) if (not args.dry_run and boot_bin.is_file()) else "dryrun"
    apply_cmd = [*ota_prefix, "apply", str(boot_bin), "--expected-sha256", boot_sha]
    if args.reboot:
        apply_cmd.append("--reboot")
    if args.force_battery:
        apply_cmd.append("--force-battery")

    if args.update_uefi and (args.dry_run or unixnu_efi.is_file()):
        efi_sha = sha256_file(unixnu_efi) if (not args.dry_run and unixnu_efi.is_file()) else "dryrun"
        uefi_cmd = [*ota_prefix, "apply-uefi", str(unixnu_efi), "--expected-sha256", efi_sha]
        touch_bin = fw_files.get("novatek_ts_csot_3k_fw.bin")
        if touch_bin and touch_bin.is_file():
            uefi_cmd.extend(["--touch-fw", str(touch_bin)])
        if args.force_battery:
            uefi_cmd.append("--force-battery")
        wiz.run_cmd(uefi_cmd, dry_run=args.dry_run)

    wiz.run_cmd(apply_cmd, dry_run=args.dry_run)
    print(wiz.c_green("  [5/5] PASS ✅ 平板本机自更新完成（已自动保留 BOOT.PREV.BIN 回滚槽位）！"))
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--work-dir", type=Path, default=DEFAULT_CACHE_ROOT, help="本地缓存与组装目录")
    ap.add_argument("--profile", default=wiz.DEFAULT_PROFILE)
    ap.add_argument("--release-tag", default=None, help="指定 Release 标签（默认最新）")
    ap.add_argument("--mirror", choices=tuple(wiz.MIRROR_PRESETS), default=None, help="切换镜像源模式")
    ap.add_argument("--custom-mirror", default=None, help="自定义 GitHub 加速前缀")
    ap.add_argument("--proxy", default=None, help="本地代理地址")
    ap.add_argument("--probe-mirrors", action="store_true", help="并发测速所有镜像源并退出")
    ap.add_argument("--check-only", action="store_true", help="仅检查远端最新版本 JSON 并退出")
    ap.add_argument("--fw-dir", type=Path, default=None, help="可选覆盖固件源目录（默认自动读取 /Library/Firmware）")
    ap.add_argument("--scan-dir", type=Path, default=None, help="可选指定含 disk.json + root-inventory.json 的目录")
    ap.add_argument("--prebuilt-dir", type=Path, default=None, help="可选本地预编译包目录（离线用）")
    ap.add_argument("--upstream-dir", type=Path, default=None, help="可选本地已打补丁上游目录")
    ap.add_argument("--desktop-collection", type=Path, default=None, help="可选本地缓存的 desktop_collection.bin")
    ap.add_argument("--runtime-archive", type=Path, default=None, help="可选本地 python-build-standalone 3.14 .tar.gz（离线自举内置 Python）")
    ap.add_argument("--update-uefi", action="store_true", help="同步原子更新 UniXNU.efi 与 3K 触控固件 touch.bin")
    ap.add_argument("--reboot", action="store_true", help="更新写入校验通过后自动重启")
    ap.add_argument("--force-battery", action="store_true", help="透传 --force-battery 给 elden-ota")
    ap.add_argument("--stage-only", action="store_true", help="仅组装并校验 BOOT.BIN，不调用 elden-ota 写入 ESP")
    ap.add_argument("--dry-run", action="store_true", help="仅预演命令不执行写入")
    args = ap.parse_args(argv)
    try:
        return run_self_update(args)
    except Exception as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
