#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# macOS 双击启动器：直接双击打开终端并进入联想拯救者 Y700 四代原生 macOS & 多系统一键向导。
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$REPO_ROOT"

if ! command -v python3 >/dev/null 2>&1; then
  echo "未检测到 python3，请先安装 Xcode Command Line Tools：xcode-select --install"
  read -r -p "按回车键退出..."
  exit 1
fi

python3 "$REPO_ROOT/elden.py" "$@"
rc=$?
echo ""
read -r -p "按回车键关闭窗口..."
exit "$rc"
