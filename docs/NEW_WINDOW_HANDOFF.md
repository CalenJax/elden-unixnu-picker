# UniXNU 启动菜单 UI 美化 · 新窗口交接

> 用途：在新对话粘贴下方 §1 提示词，并把本文件作为附件。§2 起是设备、代码、构建、刷写与验证背景，供新窗口直接查证。

---

## §1 新窗口可直接粘贴的提示词

```
请在此基础上继续做 Y700 四代（TB322FC / elden）的 UniXNU Picker 启动菜单 UI 美化。

目标是 3040×1904 横屏逻辑画面，由 1904×3040 物理 GOP 经软件 90° CCW（90° 逆时针）旋转显示；触控、音量+/- 选择、电源键确认必须继续共存。当前设备已正常工作，已有验证通过的 v2 构建；本轮只做视觉/交互表现层，不改变启动语义、触摸固件校验、确认逻辑、boot guard 或项目语义。

工作基线：
- 设备仓库：<repo-root> (v1.0.1-elden, main HEAD 14fda65；本地分支 work/picker-landscape-input)
- 当前修改集中在 patches/v1.0.0-elden/08-build-tools-and-signing.patch、scripts/multiboot/menu_builder.py、tests/test_multiboot_toolkit.py，还有 out/UniXNU-picker-v2.diff
- 上游固定基线：4c19514fc7847b5dd0d81e6828c0347e28923fb3
- 正式设备当前状态：EFI/UniXNU/UniXNU.efi = 74ba6422...（哈希见 §2）；EFI/UniXNU/UniXNU.prev.efi = 325e5daa...；unixnu.toml: theme = "picker", timeout = 8, default = "macos"
- 不要在设备上直接写盘，除非用户明确指定要再次试机；当前仅做新窗口 UI 美化方案与源码改动。

已确认的硬约束：
1. 物理 GOP 1904×3040，stride 7616，整个 Picker 用 .bss mRotBuf 软件旋转；所有绘制仍通过 Gop->Blt，避免渲染循环 malloc/FreePool。
2. Picker 竖屏适配必须使用 90°CCW 的 picker_rot90_rect/pixel 转换；触摸来自 nt36536_contacts，直接输出物理横屏坐标（当前 Y700 是 1904×3040 传感器轴）；ErhaiTouch 里不得再做第二次旋转。
3. macOS → Android → 工具胶囊 → 语言胶囊等语义和键盘导航保持不变；触摸点击选中/再次点击启动；无输入设备 fallback 倒计时不能超过 30s watchdog，fallback_timeout 保持 1..15。
4. 只能用 PickerAssets.h 中 178 个字形和现有图标，任何新文案/图标都必须改 tools/gen-picker-assets.py 并按确定性输出重新生成；保留 SPDX 和 OFL-1.1 头。
5. 不改 UniXNUUiPicker* 对外名字/签名；条目来自 unixnu.toml，最多 6 张 OS 卡，>6 自动退回 default；BootHandoff 过滤/确认/回退/guard 语义不改。
6. 改动须落到设备仓库的 patch/diff，不要只改临时上游树；先读源码再改。当前 repo 和 _work 都是构建证据，不是可直接推送的目标。

先给我方案摘要（视觉方向、布局、编辑范围、验证路径），然后直接实施最小范围改动并交付：
- 修改文件→改动→原因
- patch/diff
- 真实执行的构建/单测命令与结果
- 风险与真机确认点（未执行真机验证时明确写未执行）
中文。不要引入新依赖。
```

---

## §2 已验证的真机状态与回退链

设备当前（重启真机测试通过）：

| 项 | 当前值 / SHA-256 |
|---|---|
| `EFI/UniXNU/UniXNU.efi`（v2） | `74ba64226e65a24eeabc7ea6c71977eac7c79e194e9c72978d9b294bd458612b` |
| `EFI/UniXNU/UniXNU.prev.efi`（v1） | `325e5daa198b1be08ca93f1a133eb48bbb52b9e78c7a2cdd6014bc22b2103341` |
| `EFI/BOOT/BOOTAA64.EFI` | 与 v2 相同 `74ba6422...` |
| 原厂 / 初始 EFI | `c18fadf0b66665de1b77bb0e43a5f79ac43fa882b0a69a0d894d07270ea44253` |
| `EFI/UniXNU/unixnu.toml` | `theme = "picker"`, `timeout = 8`, `default = "macos"`, `fallback_timeout = 15` |
| `EFI/DARWIN/BOOT.BIN` | `739ea75740a95a56f9975c2d924faed5ce25611ba15b28210c313c7808bf2ecc` |
| `EFI/DARWIN/BOOT.PREV.BIN` | `c3b184583ef41fcd55f856c6d6a91c19d086ba56b29ee337d7a6682acd5381bb` |
| `EFI/DARWIN/IDENTITY.BIN` | `e15f5f074f43210a223e49db39275074d505c4d88d6985bb23edc408417549b4` |

回滚链（保持不动）：

- `UniXNULaunchDxe.c` 连续两次无法启动 `UniXNU.efi` 后改用 `EFI/UniXNU/UniXNU.prev.efi`；两次失败的计数存于 `macos_nvram` 的 boot guard，并依赖 `ErhaiBootMailbox=UP` 与已安装的 `org.elden.boot-healthy` LaunchAgent 清零。
- 当前 `UniXNU.prev.efi` 是上一版 v1；初始原版 EFI（`c18fadf0...`）仍保管在 `<recovery-dir>/20261229-before-picker-flash/`。
- macOS 侧 `DarwinBoot`/`DarwinLoader` 在 `BOOT.BIN` 连续失败两次后自动改用 `BOOT.PREV.BIN`；`IDENTITY.BIN` 保留。
- 每轮写盘前：先用 `/usr/local/bin/elden-ota clear-attempts`，再对 ESP 原子改名更新；本轮最终栈已做 `fsck_msdos -n`、回读 SHA-256，并保留旧版 `UniXNU.prev.efi`。

---

## §3 当前已经完成的功能改动（不要无意回退）

### 3.1 方向（相对 v1 翻转 180°）

`firmware/boot-manager/PickerLogic.h` → `picker_rot90_rect`、`picker_rot90_touch_from_portrait`、`picker_is_portrait_rotatable`：

- v2 从 90° CW 改成 90° CCW（从旧输出整体翻转 180°）。
- 物理面板 1904×3040：`picker_rot90_rect(lx,ly,lw,lh,phys_w)` = `(px=phys_w-(ly+lh), py=lx, pw=lh, ph=lw)`。
- 触摸逆：`lx=cy, ly=phys_w-1-cx`；在 `UiPicker.c` 的 `FillRect` / `BlitPixels` 传入 `mPhysW`，像素缓冲 `mRotBuf[rx*H+(H-1-ry)]` 同步反转。

### 3.2 触摸

`firmware/boot-manager/ErhaiTouch.c`：

- `nt36536_contacts(Report, mWide, ERHAI_PANEL_WIDTH, ERHAI_PANEL_HEIGHT, Contacts)` 已输出 3040×1904 横屏坐标，**不要再调用 `picker_rot90_touch_from_portrait`**；否则会变成二次旋转并导致坐标越界。
- 非竖屏（横向面板）仍保留原有 `ERHAI_PANEL_HEIGHT, ERHAI_PANEL_WIDTH` 分支。
- `test_menu_watchdog.py` 的回归断言已锁定禁止 `picker_rot90_touch_from_portrait (` 以及旧错误式 `(ERHAI_PANEL_WIDTH - 1U) - Contacts[0].y`。

### 3.3 倒计时

- 当前设备 EFI/UniXNU/unixnu.toml：`timeout = 8`；`fallback_timeout = 15` 不变。
- 设备仓库 `scripts/multiboot/menu_builder.py`：`DEFAULT_MULTI_TIMEOUT = 8`。
- `tests/test_multiboot_toolkit.py` 断言生成结果的 `timeout == 8`。
- Picker 自身 `timeout` 仍由 Menu.c 的 `timeout*1000` 控制，`default = "macos"`，fallback 倒计时依靠 `fallback_timeout=15` 满足 Gunyah 30s 看门狗约束。

---

## §4 源码地图与编辑规则

临时已补丁上游树：`<work-dir>/fw-native-v101/`，是构建检查用；设备仓库是交付源。

| 文件 | 作用 |
|---|---|
| `firmware/boot-manager/UiPicker.c` | GOP Blt + 2-bit alpha RLE + Picker 绘制；`FillRect`/`BlitPixels`/`DrawRoundBox`/`DrawText`/`DrawBand`/`DrawBanner`；所有接口 `UniXNUUiPickerInit/IsActive/DrawFrame/DrawEntry/DrawStatus/DrawCountdown/ToggleLang/HitTest/Width/Height/CancelStr` |
| `firmware/boot-manager/PickerLogic.h` | 纯 C layout、hit-test、confirm、旋转、缩放 |
| `firmware/boot-manager/ErhaiTouch.c` | NT36536 初始化、触摸报告、绝对指针协议；resident `/EFI/UniXNU/touch.bin` |
| `firmware/boot-manager/BootHandoff.h` | boot guard/过滤/confirm/notice 语义 |
| `firmware/boot-manager/generated/PickerAssets.h` ← `tools/gen-picker-assets.py` | 自动生成资产，禁止手改；固定字形数 178、Noto Sans CJK SC Regular 44px 子集；字体 SHA-256 `b76b0433...` |
| `firmware/boot-manager/tests/test_boot_manager.c` | layout/旋转/命中/资产/确认/缩放等 host 测试 |
| `firmware/boot-manager/tests/test_menu_watchdog.py` | boot manager 全部 WaitForEvent 必须经 `MenuWait` 喂狗 + 触摸方向回归 |
| `firmware/boot-manager/tests/test_touch.c` | 触摸模型和控制器 host 测试；横向默认板用例 |
| `scripts/multiboot/menu_builder.py` | unixnu.toml 生成/校验/默认 timeout=8 |

UI 美化注意：

- 仅修改 `UiPicker.c` / `PickerLogic.h` / assets/generator 和对应测试；除非明确要求，不改 BootHandoff、ErhaiBootBridge、UniXNUUiPicker* 签名或设备仓库其他验证。
- 布局必须适配 1..6 OS 卡、工具/语言胶囊、标题栏、notice、3 行状态脚、倒计时；保留 1600×900、3040×1904、3392×2400 的布局不重叠断言。
- 使用 PickerAssets.h 固定字形（178 个），中英双语文本走 UI_STRINGS/NOTICE_MAP + 生成器；生成器必须确定性并保留 SPDX + OFL-1.1 字体版权头。
- 禁止渲染循环反复 malloc/FreePool；保持局部重绘；UEFI 30s Gunyah watchdog 不超时；枚举新字符串必须有限。
- `unixnu.toml` 条目来自启动器，最多 6 OS；Tools/Exit 只能由 util 胶囊动作，不改变 `BootHandoff` 语义。

---

## §5 构建方法（不需要系统上重装 Docker）

### 5.1 上游标准路线（有 Docker/Linux x86_64 时）

```bash
git clone https://github.com/yzddmr6/onepluspad-2pro-macos.git
cd onepluspad-2pro-macos
git checkout 4c19514fc7847b5dd0d81e6828c0347e28923fb3
git apply <device-repo>/patches/v1.0.0-elden/*.patch
cp -r <device-repo>/boards/elden boards/
export ERHAI_BOARD=elden
./tools/build firmware --inputs "$INPUTS" --output "$OUT" --esp
```

生成 `$OUT/UniXNU.efi`、`$OUT/Ext4Dxe.efi`、`$OUT/erhai-esp.fd`。只构建固件不需要 XNU/KDK/IPSW。仓库的 `tools/build` 强制 x86_64 Linux + 固定 Docker 镜像 `erhai-macos-build:72bd104aabefd5bd`（`tools/build-support/Dockerfile`）。

### 5.2 本机已安装好的 arm64 macOS 原生路线

不需要 Docker。固定 LLVM 21.1.8 macOS 包 + Mu_Basecore 已缓存在：

- LLVM：`<work-dir>/llvm/extracted/bin`（CLANGPDB 需要：`clang`、`lld-link`、`llvm-lib`、`llvm-rc`、`llvm-ar`）
- 已编译 EDK BaseTools：`<work-dir>/edk2-src/BaseTools/Source/C/bin`
- 固定源码：`_work/src-uefisheng`、`_work/src-unixnu`、`_work/edk2-src`、`_work/src-muplus`、`_work/src-muoem`、`_work/src-edk2plat`
- 固定源码提交：`uefi-sheng 66421cb`、`Mu_Basecore cfb9372`、`mu_plus b8d46c7`、`mu_oem_sample b70b4b7`、`UniXNU 4765758`、`ext4 107b4f8`
- 上游基线（已按最终源码暂存）：`<work-dir>/uefi-stage/`
- 产物：`_work/uefi-stage/Build/erhaiPkg/DEBUG_CLANGPDB/AARCH64/UniXNU.efi`（最终 `74ba6422...`）及 `FV/SILICIUM_UEFI.fd`

重新生成临时树用（顺序重要）：

1. 从 pinned 提交导出 `uefi-sheng` 到 `uefi-stage/`，`Mu_Basecore/`，`Common/Mu`，`Common/Mu_OEM_Sample`；给 `Mu_Basecore` 拷贝 `edk2-src` 的 4 个 submodule：`MdePkg/Library/BaseFdtLib/libfdt`、`MdePkg/Library/MipiSysTLib/mipisyst`、`MdeModulePkg/Library/BrotliCustomDecompressLib/brotli`、`BaseTools/Source/C/BrotliCompress/brotli`。
2. 应用 `fw-native-v101/firmware/erhai/uefi-erhai.patch` 和 `fw-native-v101/boards/elden/uefi.patch` 到 `uefi-stage`。
3. 从 `src-unixnu` 导出 `package/UniXNUPkg`，以 `fuzz=0` 应用 `fw-native-v101/firmware/boot-manager/unixnu-boot-manager.patch`。
4. 运行 `fw-native-v101/tools/fw-stage-profile.py uefi-stage fw-native-v101/firmware/diagnostic fw-native-v101/firmware/vendor/erhai/SecParti.cfg`（该阶段动态生成 `Diagnostic/`、`BootManager/` 等），再运行 `boot-stage-darwin.py uefi-stage --board-config fw-native-v101/boards/elden/board.toml --esp-name macos_esp` 和 `uefi-ufs-stage.py --tree uefi-stage --esp-name macos_esp --linux-rootfs-name linux_rootfs`。
5. 用 `src-edk2plat` pinned 107b4f8 导出 `Features/Ext4Pkg/Ext4Dxe` 到 `uefi-stage` 并核对 `pins/firmware.lock.toml` 的 n 个 SHA-256。
6. 本机适配临时 Mu_Basecore 副本：拷贝 `edk2-src/BaseTools/Source/C/bin` 到 `uefi-stage/Mu_Basecore/BaseTools/Source/C/`；把 `BaseTools/BinWrappers/PosixLike/GenericShellWrapper` 第 3 行 `BASH_SOURCE[-1]` 临时替换为 `BASH_SOURCE[${#BASH_SOURCE[@]}-1]`（macOS Bash 3.2 兼容，不改上游源码）。这些只是临时副本修改，不属于仓库补丁。
7. EDK build：

```bash
WORKSPACE=$PWD/uefi-stage
EDK_TOOLS_PATH=$WORKSPACE/Mu_Basecore/BaseTools
PACKAGES_PATH=$WORKSPACE/Platforms/OnePlus:$WORKSPACE/Mu_Basecore:$WORKSPACE/Common/Mu:$WORKSPACE/Common/Mu_OEM_Sample:$WORKSPACE/Silicon/Qualcomm:$WORKSPACE/Silicon/Silicium:$WORKSPACE:$WORKSPACE/package:$WORKSPACE/Features
CONF_PATH=$WORKSPACE/Build/Conf
PYTHON_COMMAND=<python3.12>
CLANG_BIN=$PWD/llvm/extracted/bin/
CLANG_HOST_BIN=/usr/bin/
PATH=$CLANG_BIN:$WORKSPACE/Mu_Basecore/BaseTools/BinWrappers/PosixLike:$WORKSPACE/Mu_Basecore/BaseTools/Source/C/bin:$PATH
build -p Platforms/OnePlus/erhaiPkg/erhai.dsc -a AARCH64 -b DEBUG -t CLANGPDB -n 6 \
  -D FD_BASE=0xA7000000 -D FD_SIZE=0x2A8000 -D FD_BLOCKS=0x2A8 \
  -D ENABLE_SECUREBOOT=0 -D MEMORY_PROTECTION=TRUE -D SHIP_MODE=FALSE
```

构建耗时本机约 20-30 秒。改 `UiPicker.c`/`PickerLogic.h`/资产后需重新把相应源文件拷到 `uefi-stage/package/UniXNUPkg/Library/UniXNULib/` 和生成头（如改资产，先重生成 `generated/PickerAssets.h`），再执行 build。**不要只依赖增量 build 判断源码是否刷新；核对 staged 源文件 SHA-256 与源树一致。**

---

## §6 验证与已取得证据

### 6.1 单测与门禁

- `PATH=<python3.12>:/usr/bin:/bin:/usr/sbin:/sbin bash scripts/run_upstream_host_tests.sh --keep-workdir --jobs 4`：全部 `8 patches applied cleanly (0 fuzz)`，**146/146 test suites passed, 0 failed**，ASan+UBSan，clang++。保留 workdir `/var/folders/0z/dzxvsx6j233cksrhsbh0cmqh0000gn/T/elden-host-tests.bEUAif`。
- `scripts/verify_release.py --unixnu-efi <v2 UniXNU.efi>`：`PASS — fb=[1904,2400,3040,7616], cold_reset=True`。
- `tests/test_menu_watchdog.py`：4 tests OK，包含触摸映射回归。
- `tests.test_multiboot_toolkit.TestMenuBuilder.test_triple_boot_and_5os_menu_invariants`：OK，验证默认 timeout=8 及 picker 布局/5OS。
- `git diff --check`：clean。
- 真机重启后用户确认“没问题了，测试通过”：方向、8 秒自动启动、触摸/按键均按预期。

### 6.2 资产检查的已知环境限制

- 初版因本机系统缺少 `/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc`，后临时下载精确 SHA `b76b0433...` 的字体到 `_work/NotoSansCJK-Regular.ttc`。
- 本机原 Pillow 13.0.0 重算 PickerAssets 时与已提交的 `generated/PickerAssets.h` 字节不同（FreeType/Pillow 栅格化差异），不是字体/文案变更；本轮没有改资产。保留 `tools/gen-picker-assets.py --check` 作为改文案/改图标后需要重新运行的门禁，不能手改 `PickerAssets.h`。
- 官方路线 CI/host 测试包含 `gen-picker-assets.py --check`（在固定字体 SHA 与 PIL 条件下）。新窗口 UI 美化若改字体/文案/图标，务必重建 `PickerAssets.h` 并做 `--check`。

### 6.3 真机构建/写入命令摘要

原生构建用 §5.2。写盘前先 `elden-ota status`、`elden-ota clear-attempts`，`sysctl -n machdep.elden_esp_rw_lease` 为 0 时需 root 写租约；本机用 `osascript ... with administrator privileges` 调用 `delivery/uefi-picker-v2/install.sh`。安装脚本做：

1. 校验当前 ESP EFI 是 v1（`325e5daa...`）和 `BOOT.PREV.BIN` 存在；
2. 保存 v1 为 `EFI/UniXNU/UniXNU.prev.efi`；
3. 暂存新 v2 `UniXNU.efi`、`BOOTAA64.EFI`、`unixnu.toml` 到 `.tmp`，fsync 并 SHA-256 核对后 rename；
4. 卸载并 `fsck_msdos -n /dev/rdisk2`；租约归零；保留 macOS `BOOT.BIN`/`BOOT.PREV.BIN`/`IDENTITY.BIN` 不写。

（该脚本末尾 `fsck` / 清理可能让 osascript 返回 206，但随后只读回读确认所有目标哈希一致且 ESP 正常；不要将 osascript 206 直接视为写入失败。）

---

## §7 交付物与保留文件

- 设备仓库当前 diff：`out/UniXNU-picker-v2.diff`
- 本地验证时的 v2 产物与安装物料：`<delivery-dir>/uefi-picker-v2/`（本公开仓库不分发二进制）（`UniXNU.efi`、`BOOTAA64.EFI`、`UniXNU.prev.efi`、`unixnu.toml`、`install.sh`）
- 本地验证时的 v1 前次产物/备份：`<delivery-dir>/uefi-picker/`
- 本地初始恢复备份：`<recovery-dir>/20261229-before-picker-flash/`（含 SHA256SUMS、原 EFI、macOS BOOT/BOOT.PREV、IDENTITY、touch.bin、unixnu.toml）
- 最终 EFI FD（若需整机刷写/排查）：`_work/uefi-stage/Build/erhaiPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd`
- 临时源码/构建工具：`_work/`（含已固定版本 LLVM、EDK2、uefi-sheng、UniXNU 等）

---

## §8 新窗口 UI 美化最小建议顺序

1. 先读 `UiPicker.c`、`PickerLogic.h`、`gcd`/`menu_builder.py` 的布局/测试与 `PickerAssets.h` 现有能力，别动语义。
2. 视觉改动集中在 `UiPicker.c` 常量、绘制 helper、布局参数；如需新文案，走 `UI_STRINGS`/`NOTICE_MAP` + 生成器。
3. 当前固定字形子集为 178 个；新增文案必须按 `UI_STRINGS`/`NOTICE_MAP` 规则严格验证字形覆盖并重新生成 `PickerAssets.h`，不要超过生成器所支持的子集。
4. 改完把 v2 源复制到设备仓库对应 patch 文件，生成新 diff；重新从 fresh staged 源编译并跑 `scripts/run_upstream_host_tests.sh`、`verify_release.py --unixnu-efi`，不要只在本机临时树改完就号称可刷。
5. 用 `elden-ota clear-attempts` + v2/v3 写盘流程保留上一 EFI 作 `UniXNU.prev.efi`，重启做真机视觉/触摸/音量键/倒计时验证；未执行的验证如实标注。

---

## §9 需要新窗口记得的兼容性细节

- 切换“方向翻转”时，必须同时检查 **矩形绘制、像素缓冲、触摸坐标** 三处，三者一致才会命中。
- v2 触摸是 `nt36536_contacts` 直接输出，不能恢复 v1 的额外 `picker_rot90_touch_from_portrait`；`picker_rot90_touch_from_portrait` 仍可供逻辑回环断言，但正式 ErhaiTouch 不使用它。
- `UiPicker.c` 中的状态全局变量 `mRotated/mPhysW/mPhysH` 必须在 `UniXNUUiPickerInit` 初始化并在 fallback/default 模式不启用；`Ui->Portrait` 且 `picker_is_portrait_rotatable` 不满足，必须回到 UniXNU 默认 UI，不能黑屏。
- 保持 `UniXNUUiPickerWidth/Height` 与触控缩放一致；`Menu.c` 使用 Picker 逻辑宽高做 `picker_scale_coord`。
- 保持 `DEFAULT_MULTI_TIMEOUT=8` 是默认多 OS 超时；单个仅 macOS 且 installer 未启用时 timeout 仍为 0，保持原语义，但当前设备的 `unixnu.toml` 明确 `timeout=8`。
- `fallback_timeout=15` 不可超 15s（Gunyah 30s bark）；不要在渲染循环里反复 malloc。
