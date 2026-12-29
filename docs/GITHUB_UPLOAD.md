# GitHub 源码与产物上传规范

本规范用于本仓库以及后续从这个仓库分出的新对话。目标是让源码可追溯、可审查，构建产物可复现、可下载，并且不把机器私有状态带进公共仓库。

仓库：`https://github.com/CalenJax/elden-unixnu-picker`

## 1. 两条发布通道

| 内容 | 存放位置 | 方式 |
|---|---|---|
| 源码、补丁、脚本、生成器、README/规范、测试 | GitHub 仓库 `main` | Git commit + push |
| 编译产物、验证包、安装配置与校验清单 | GitHub Releases | `gh release create` 或 `gh release upload` |

**不要在 Git 中提交 `.efi`、`.fd`、`.img`、`.bin`、`.dmg`、`BOOT.BIN`、供应商固件、Apple 系统镜像、密钥或安装后备份。**

## 2. 源码上传流程

每次一轮功能修改（Picker UI、触摸、启动逻辑、脚本、文档等）完成后：

1. 在设备仓库或当前分支确认实际改动：

   ```bash
   git status --short
   git diff --check
   git diff
   ```

2. 只把本仓库应保留的源码和文档放入工作树：

   - 修改文件：对应路径下的源码/补丁/脚本/测试/README/规范；
   - 不提交构建目录 `_work/uefi-stage/Build/`、本地恢复备份或本机绝对路径；
   - 不提交凭据、Cookie、`.git-credentials`、浏览器会话、设备身份或用户数据。

3. 做最小验证：

   - 改动 C host 逻辑：执行对应测试或 `scripts/run_upstream_host_tests.sh`；
   - 改 unixnu.toml/菜单生成器：执行相关 Python 单测和 `scripts/verify_release.py`；
   - 改文案/图标/字体：用 `tools/gen-picker-assets.py` 重新生成并按仓库条件执行 `--check`；
   - 无网络时明确写“未执行”，不要伪造测试结果。

4. 生成供设备仓库引用的变更文件（如有）：

   ```bash
   git diff --binary > out/UniXNU-picker-<feature>.diff
   ```

5. 本地提交并推送到新仓库的 `main`（不是原作者设备仓库）：

   ```bash
   git remote -v
   git push origin main
   ```

6. 推送后回读：

   ```bash
   git ls-remote origin refs/heads/main
   gh repo view CalenJax/elden-unixnu-picker --json nameWithOwner,visibility,defaultBranchRef,isEmpty
   ```

提交信息建议：`Add UniXNU Picker CCW rotation, touch fix, and 8s timeout`、`Remove handoff doc`、`docs: describe GitHub upload workflow` 等，写清做了什么，不写“final/fix”。

## 3. 编译产物上传流程（Releases）

### 3.1 产物定位

只在完成真实构建和验证后上传。当前本机可使用固定版本的 LLVM、Mu Basecore、EDK2 执行原生 CLANGPDB 固件构建，不需要 Docker、XNU 或 macOS IPSW。构建输出的典型位置是：

```text
_work/uefi-stage/Build/erhaiPkg/DEBUG_CLANGPDB/AARCH64/UniXNU.efi
_work/uefi-stage/Build/erhaiPkg/DEBUG_CLANGPDB/AARCH64/Ext4Dxe.efi
_work/uefi-stage/Build/erhaiPkg/DEBUG_CLANGPDB/AARCH64/UniXNULaunchDxe.efi
_work/uefi-stage/Build/erhaiPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd
```

不要把本机 `install.sh`（硬编码 `/dev/disk2`、只在特定版本间升级）上传到 Releases。公共 Release 附件应是纯构建结果或可移植源码/配置。

### 3.2 上传前必须做的检查

```bash
file UniXNU.efi
shasum -a 256 UniXNU.efi Ext4Dxe.efi UniXNULaunchDxe.efi SILICIUM_UEFI.fd unixnu.toml
python3 scripts/verify_release.py --unixnu-efi UniXNU.efi
```

- `UniXNU.efi` 应为 AArch64 MS-DOS PE32+ EFI application；
- `verify_release.py` 应输出 PASS（包括 framebuffer、SDAM2 与 Android cold-reset 门禁）；
- 若产物在真机验证，记录实测结论；
- 上传前再核对：没有把 `.prev.efi`、系统 BOOT.BIN、`IDENTITY.BIN`、`touch.bin` 私有提取文件或原设备备份误选为附件。

### 3.3 附件命名和 Release 版本

推荐标签：`v2.0.0`（修复版本）或 `v3.0.0`（UI 美化版本）；标签必须与 GitHub tag 同名。不要复用已发布标签来暗示替换同名二进制；若 Release 可变的现有仓库允许，先确认原资产后再更新。

最小附件集合：

```text
UniXNU.efi
Ext4Dxe.efi
UniXNULaunchDxe.efi
SILICIUM_UEFI.fd
unixnu.toml
SHA256SUMS
elden-unixnu-picker-<version>.zip
```

`SHA256SUMS` 用 `shasum -a 256` 或 `sha256sum` 生成，列出每个附件的摘要。ZIP 只打包上述公开附件。

### 3.4 创建和上传 Release

```bash
gh release create v3.0.0 \
  --repo CalenJax/elden-unixnu-picker \
  --target main \
  --title 'Elden UniXNU Picker v3' \
  --notes-file out/release-notes.md \
  out/release-v3/UniXNU.efi \
  out/release-v3/Ext4Dxe.efi \
  out/release-v3/UniXNULaunchDxe.efi \
  out/release-v3/SILICIUM_UEFI.fd \
  out/release-v3/unixnu.toml \
  out/release-v3/SHA256SUMS \
  out/elden-unixnu-picker-v3.zip
```

如果 Release 已存在而需要补充新附件，用：

```bash
gh release upload v3.0.0 out/release-v3/SHA256SUMS \
  --repo CalenJax/elden-unixnu-picker
```

不要在既有 Release 已发布后静默覆盖资产；先确认该 Release 是否允许修改，并写清版本变化。

### 3.5 Release 后回读

```bash
gh release view v3.0.0 \
  --repo CalenJax/elden-unixnu-picker \
  --json tagName,name,isDraft,isPrerelease,publishedAt,url,assets
git ls-remote origin refs/tags/v3.0.0 refs/heads/main
```

必须确认：

- `isDraft=false`、`isPrerelease=false`；
- 附件名和大小均在；
- `v3.0.0` tag 指向本次源码提交；
- 下载一个关键附件并做 SHA-256 对比（如 `UniXNU.efi`）；
- 若删除或更新旧文档，检查远端旧 URL 返回 404。

## 4. 新对话通用开头（必用）

在新对话中复制以下内容作为首条任务约束，并按需追加本轮 UI 需求：

```text
仓库：https://github.com/CalenJax/elden-unixnu-picker
本地源码工作树：<repo-root>

本轮完成后必须按仓库 docs/GITHUB_UPLOAD.md 执行：
1. 源码、补丁、脚本、测试和必需的 md 文档提交到 main 并 push；
2. 实际构建出的 UEFI 产物上传到 GitHub Releases，打新版本 tag，附带 SHA256SUMS 与压缩包；
3. 上传前跑真实测试与 verify_release 门禁，禁止伪造产物或测试结果；
4. 不提交 .efi/.fd/.img/.bin/BOOT.BIN、供应商固件、Apple 系统镜像、密钥、Cookie 或本机备份；
5. 完成后回读 GitHub main、Release 页面和关键附件哈希，确认可见且内容匹配；
6. 不把本机硬编码的 install.sh 放进公共 Release；如确需部署脚本，适配多设备路径与版本后再单独评审。

本轮 UI 任务：<填写视觉/交互要求>
```

## 5. 违禁与例外

- **禁止**提交 Apple macOS 镜像、供应商闭源固件、Firehose programmer、设备 `BOOT.BIN`/`esp.fat`、个人身份密钥、本机磁盘路径/序列号/SN。
- `out/UniXNU-picker-*.diff` 属于源码变更，可以在源码仓库提交；它不是 Release 二进制。
- 典型只允许在本地保留的东西：`_work/uefi-stage/Build/`、`recovery/`（原厂恢复备份）、`delivery/` 的本机路径脚本、未修正的设备身份信息。
- Release 必须遵循上游 `NOTICE`/`LICENSE`；不要在 Release 描述中声称官方维护者、Lenovo、Apple、Qualcomm 或 OnePlus 背书。

## 6. 每次上传的最终交付清单

交付给用户时只列必要事实：

- 源码 commit SHA：`<sha>`
- GitHub Repo URL：`https://github.com/CalenJax/elden-unixnu-picker`
- GitHub Release URL：`https://github.com/CalenJax/elden-unixnu-picker/releases/tag/<version>`
- Release 附件列表
- 关键产物 SHA-256
- 已验证测试命令与结果；未执行项明确写“未执行”

---

本规范与 README、LICENSE、NOTICE 一起构成仓库发布基线。后续修改若改变仓库结构、版本命名或发布流程，必须同步更新本文件与 README。
