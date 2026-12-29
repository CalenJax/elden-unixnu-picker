#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Gated qdl flasher for macos_esp + macos_nvram ONLY (never touches sda1..sda15, macOS system partition sda19, or boot_a).
# Usage:
#   ELDEN_WORKDIR=/path/to/work ./scripts/flash_esp.sh --profile gpu_touch_wifi_usb_v017_dpuflip --dry-run
#   ELDEN_WORKDIR=/path/to/work [ELDEN_FIREHOSE=/path/to/xbl_s_devprg_ns.melf] [ELDEN_EDL_SERIAL=<serial>] ./scripts/flash_esp.sh --profile gpu_touch_wifi_usb_v017_dpuflip [--custom-gpt]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKDIR="${ELDEN_WORKDIR:-$REPO_ROOT/work}"
STAGE2B="$WORKDIR/stage2b"
VERIFY="$SCRIPT_DIR/verify_release.py"
CONFIG="${ELDEN_CONFIG:-$REPO_ROOT/config/elden_config.toml}"

PROFILE="gpu_touch_wifi_usb_v017_dpuflip"
DRY_RUN=0
CUSTOM_GPT=0
ALLOW_UNLISTED_MBN=0
XML="$REPO_ROOT/templates/qdl/flash_esp.xml"
BOOT_BIN="$STAGE2B/BOOT.BIN"
ESP_FAT="$STAGE2B/esp.fat"
EDL_SERIAL="${ELDEN_EDL_SERIAL:-}"
FIREHOSE="${ELDEN_FIREHOSE:-}"

need_arg() { [[ $# -ge 2 ]] || { echo "ERROR: $1 requires an argument" >&2; exit 2; }; }

resolve_abs_file() {
  local target="$1"
  local dir base
  dir="$(cd "$(dirname "$target")" && pwd)"
  base="$(basename "$target")"
  printf '%s/%s\n' "$dir" "$base"
}

resolve_firehose() {
  if [[ -n "$FIREHOSE" ]]; then
    if [[ -f "$FIREHOSE" ]]; then
      FIREHOSE="$(resolve_abs_file "$FIREHOSE")"
      return 0
    elif [[ -f "$WORKDIR/$FIREHOSE" ]]; then
      FIREHOSE="$(resolve_abs_file "$WORKDIR/$FIREHOSE")"
      return 0
    fi
    echo "ERROR: Firehose loader not found: $FIREHOSE" >&2
    exit 1
  fi
  local cand
  for cand in prog_firehose_ddr.elf xbl_s_devprg_ns.melf prog_firehose_y700g4.melf; do
    if [[ -f "$WORKDIR/$cand" ]]; then
      FIREHOSE="$(resolve_abs_file "$WORKDIR/$cand")"
      return 0
    fi
  done
  echo "ERROR: Firehose loader not found in $WORKDIR (expected one of: prog_firehose_ddr.elf, xbl_s_devprg_ns.melf, prog_firehose_y700g4.melf; or pass --firehose <path> / ELDEN_FIREHOSE)." >&2
  exit 1
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) need_arg "$@"; PROFILE="$2"; shift 2 ;;
    --workdir) need_arg "$@"; WORKDIR="$2"; STAGE2B="$WORKDIR/stage2b"; BOOT_BIN="$STAGE2B/BOOT.BIN"; ESP_FAT="$STAGE2B/esp.fat"; shift 2 ;;
    --xml) need_arg "$@"; XML="$2"; shift 2 ;;
    --boot-bin) need_arg "$@"; BOOT_BIN="$2"; shift 2 ;;
    --esp-fat) need_arg "$@"; ESP_FAT="$2"; shift 2 ;;
    --firehose) need_arg "$@"; FIREHOSE="$2"; shift 2 ;;
    --serial) need_arg "$@"; EDL_SERIAL="$2"; shift 2 ;;
    --custom-gpt) CUSTOM_GPT=1; shift ;;
    --allow-unlisted-lenovo-mbn) ALLOW_UNLISTED_MBN=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h|--help)
      sed -n '3,6p' "$0"
      exit 0
      ;;
    *) echo "Unknown arg: $1" >&2; exit 2 ;;
  esac
done

resolve_firehose

echo "[1/3] Running pre-flash hard gate (BOOT.BIN + esp.fat payload match + XML partition whitelist)..."
EXTRA_VERIFY_ARGS=()
if [[ -f "$STAGE2B/releases/KNOWN_GOOD.BOOT.BIN" ]]; then
  EXTRA_VERIFY_ARGS+=(--diff-against "$STAGE2B/releases/KNOWN_GOOD.BOOT.BIN")
fi
if [[ "$CUSTOM_GPT" -eq 1 ]]; then
  EXTRA_VERIFY_ARGS+=(--custom-gpt)
fi
if [[ "$ALLOW_UNLISTED_MBN" -eq 1 ]]; then
  EXTRA_VERIFY_ARGS+=(--allow-unlisted-lenovo-mbn)
fi
python3 "$VERIFY" --config "$CONFIG" --boot-bin "$BOOT_BIN" --esp-fat "$ESP_FAT" --profile "$PROFILE" --xml "$XML" ${EXTRA_VERIFY_ARGS[@]+"${EXTRA_VERIFY_ARGS[@]}"}

echo "[2/3] Running qdl -n dry-run against $XML (loader: $(basename "$FIREHOSE"))..."
(cd "$WORKDIR" && qdl -n -s ufs "$FIREHOSE" "$XML")

if [[ "$DRY_RUN" -eq 1 ]]; then
  echo "[DRY-RUN PASS] Gate & qdl -n dry-run passed. No device write performed."
  exit 0
fi

SERIAL_ARGS=()
if [[ -n "$EDL_SERIAL" ]]; then
  SERIAL_ARGS=(-S "$EDL_SERIAL")
fi

echo "[3/3] Starting live qdl (hold ONLY Vol+ while plugging long-edge USB-C)..."
cd "$WORKDIR"
exec qdl -s ufs "${SERIAL_ARGS[@]}" "$FIREHOSE" "$XML"
