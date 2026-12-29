# Y700 二代（`TB320FC` / `asphalt`）原生 macOS 可行性档案

[返回跨代总览](README.md) ｜ [交互式看板](index.html#gen2) ｜ [跨机型源码对比](COMPARISON.md) ｜ [原始评估](https://github.com/chenyuhao0628/legion-y700-gen4-macos/issues/7#issuecomment-8094880146) ｜ [M0 实机只读数据](https://github.com/chenyuhao0628/legion-y700-gen4-macos/issues/7#issuecomment-8114103164)

> **更新时间**：2026-12-27 ｜ **当前阶段**：**M0 实机只读锚点已齐备，可进 M1 `asphaltPkg` 准备**（不写盘、不跨代复用四代脚本）  
> **实机体检来源**：`@kapbale`（`TB320FC` 16+512 · 国行 PRC `ZUI 15.0.774_ST_240306` · 已解锁 BL + KernelSU Root · 100% 只读采集）

---

## 1. 一句话判定

| 项目 | 结论 | 关键事实依据 |
| --- | --- | --- |
| **底层能否跑 macOS 27.3** | 🟢 **Conditional Go（有条件可推进）** | `[同 SoC 上游验证]` 同平台 `SM8475` / Adreno 730 已有实机跑通桌面版 macOS 27.3（16 KiB 混合页表 + NativeMetal V2）的公开先例（[`a414339491-source/xiaomi-pad6max-macos`](https://github.com/a414339491-source/xiaomi-pad6max-macos)，MIT，`v1.0-ultimate-16k`）；`[本仓核实]` `Chengdong-Yu/UniXNU-pong` 也已推进至 SM8475 macOS 27.3；`[同机型实测]` `TB320FC / asphalt` 已有主线 Linux 7.3.11 完整硬件契约（[`Lik-Msj/y700-2023-mainline-linux`](https://github.com/Lik-Msj/y700-2023-mainline-linux)）。 |
| **今天能否直接开刷** | 🔴 **暂不可刷（No-Go）** | 精确同机型 `TB320FC` 尚无公开 UniXNU 仓与 `asphaltPkg` UEFI 板级包，也尚无点屏实测；须先在 M0 阶段用 ADB + Root / 9008 只读补齐本机 `dtbo`、`vendor_boot`、`gpt_main0.bin` 与专有固件哈希，再进入 M1 `fastboot boot` 内存试启。 |
| **当前引导模式** | 🟡 **标准解锁 BL + Header v4 三镜像** | `[机主确认]` 本机已解锁 BL + Root；二代**没有**四代式的免解 BL 绿锁路线，且采用 **Header v4 三镜像启动**（`boot` + `vendor_boot` + `dtbo`，stock `dtbo` 施加 Gunyah HypOverlay），仅刷单个 `boot.img` 会卡 Logo。 |

---

## 2. 二代硬件契约与四代关键差异（严禁跨代复用驱动或 LBA）

- **SoC / 页表 / GPU** `[同 SoC 上游验证]`：`SM8475`（1×Cortex-X2 + 3×A710 + 4×A510，`ID_AA64MMFR0_EL1.TGran16=0b0001`，支持 16 KiB CPU + 4 KiB GPU 混合页表）+ Adreno 730（最高 900 MHz `TURBO_L1`）。
- **核心外设拓扑** `[同机型实测]`：
  - **显示与背光**：8.8" `2560×1600` 144Hz IPS LCD，`panel-novatek-nt36523` + `ktz8866` 背光（非四代 CSOT + `AW99706`）。
  - **触控与主动笔**：`novatek-nt36523n-spi`（TDDI，支持 4096 压感主动笔，SPI `0x7b 0x01`）。
  - **音频与马达**：双 `cs35l45` SmartPA（**强依赖 `persist` 每台出厂阻抗校准**）+ `wcd938x` 麦克风 + 双 `fsa4480` Type-C 音频开关；双 `aw86927` 线性马达。
  - **无线与多媒体**：`WCN6855`（`ath11k_pci` Wi-Fi 6E + `hci_qca` BT 5.3）、`vpu20_4v.mbn`（VPU20 编解码，128 px 宽度对齐）、三摄 `hi1339`/`s5k4h7`/`sc202cs` + `dw9768` VCM。
  - **双 Type-C 与电源/RTC**：长边 USB 3.1 + DP Alt-Mode + MicroSD；短边 USB 2.0 经 `TLMM GPIO 88` 切换、`eusb2_repeater@4f` + Southchip `SC2150`（VCONN 已知问题）；PMIC GLINK UCSI + `wl2864c`；`pmk8350_sdam_2@0x74` 可写 RTC。
- **防砖红线分区** `[同机型实测]`：A/B 分区含 `super` 与独立 `recovery`、无 `init_boot`。**`persist`（含扬声器出厂阻抗校准与设备信息）为最高优先级永久禁写分区**，`modemst1/2`、`fsc/fsg`、`fpinfo`、`proinfo`、`lenovolock`、`misc` 同属禁写区。

---

## 3. 阶段 M0 实机只读采集成果（2026-12-27 `@kapbale` 实测补齐）

以下全部数据由 `@kapbale` 通过有线 ADB + KernelSU `su 0` 全程只读采集并核验，未写任何分区、未上传专有二进制：

- [x] **1. 本机系统与启动身份**：
  - `ro.product.device = TB320FC` · `ro.board.platform = taro` · `ro.build.display.id = TB320FC_CN_OPEN_USER_Q00031.0_T_ZUI_15.0.774_ST_240306`
  - `ro.boot.verifiedbootstate = orange` · `ro.boot.flash.locked = 0` · `ro.boot.slot_suffix = _b`
- [x] **2. GPT 4K LBA 精确表**（高通 UFS 4 KiB 逻辑扇区，与 `blockdev --getsize64` 全吻合；**严禁套用四代 LBA**）：
  - **LUN0 (`sda`)**：`persist` `8..8199`（32 MiB，**永久禁写**）、`lenovolock` `8200..8327`（0.5 MiB，**禁写**）、`misc` `89480..89735`（1 MiB，**禁写**）、`super` `89992..3235719`（12 GiB）、`vbmeta_system_a` `3235720..3235735`（64 KiB）、`vbmeta_system_b` `3235736..3235751`（64 KiB）、`userdata` `3272616..121268218`（≈450 GiB）
  - **Boot LUN (`sde`)**：`boot_a` `108422..132997`（96 MiB）、`boot_b` `374511..399086`（96 MiB）、`vendor_boot_a` `207663..232238`（96 MiB）、`vendor_boot_b` `473752..498327`（96 MiB）、`dtbo_a` `133066..139209`（24 MiB）、`dtbo_b` `399155..405298`（24 MiB）、`vbmeta_a` `133050..133065`（64 KiB）、`vbmeta_b` `399139..399154`（64 KiB）、`recovery_a` `239983..265582`（100 MiB）、`recovery_b` `498392..523991`（100 MiB）
- [x] **3. AVB 实机结构解析**（实证二代**无**四代式 AOSP `testkey` 免解绿锁，必须走解 BL 路线）：
  - `vbmeta_a`：`SHA256_RSA4096`，联想私有 OEM 公钥 `SHA1 = c4208b6bbaa2a69766120db130c0fc59a5703704`（非 AOSP `2597c218...`），`rollback_index = 0`，`flags = 0x0`，`chain: recovery(loc=1032)、vbmeta_system(loc=520)`，安全补丁 `2023-05-05`。
  - `boot_a`（`original_size = 48,705,536`）与 `vendor_boot_a`（`original_size = 16,814,080`）：均含 AVB footer v1.0，内嵌 `vbmeta algorithm = NONE`、`rollback_index = 0`（带 HASH 描述符）。
- [x] **4. 设备树锚点**（`vendor_boot_a` 主 DTB 3019 节点 + `dtbo_a` 72 overlay）：
  - **`reserved-memory` 实测基址/大小**：`hyp_region@80000000` (6 MiB)、`smem_region@80900000` (2 MiB)、`video_region@85700000` (7 MiB)、`adsp_region@85e00000` (33 MiB)、`slpi_region@88000000` (25 MiB)、`cdsp_region@89900000` (32 MiB)、`mpss_region@8bc00000` (306 MiB)、`qheebsp_reserved@e0000000` (6 MiB)、`cpusys_vm@e0600000` (4 MiB)、`hyp_reserved@e0a00000` (1 MiB)、`trust_ui_vm@e0b00000` (≈74.9 MiB)、`qtee@e9b00000` (5 MiB)、`ramoops_region`（`shared-dma-pool` 动态保留；本机无 `gunyah-hyp` / `cont-splash` 命名节点，Hyp 对应 `hyp_region@80000000` + `hyp_reserved@e0a00000` + `cpusys_vm@e0600000`）。
  - **高危外设实锤**：面板 `qcom,mdss_dsi_nt36523n_fhd_plus_cphy_144hz_vid`（144Hz DSC）；背光 `kinetic,ktz8866_bkl` @ I2C `0x11`（blob#14）；触控/主动笔 `novatek-nt36523n-spi`；双 `cirrus,cs35l45` @ I2C `0x30`/`0x31`、`qcom,wcd938x-codec`、`fsa4480` @ `0x42`；双 SMB139x 电荷泵（PMK8350 vadc `0x906/0x918/0x919`、`0xb06/0xb18/0xb19`）与双 UCSI；PMK8350 RTC `@0x6100,0x6200`、SDAM `@0x7400(0x74)`、`pon_hlos@1300`。
- [x] **5. 专有固件指纹清单（`/vendor/firmware`，关键子系统 SHA-256）**：
  - **Adreno 730 ZAP / GPU**：`a730_zap.elf` (12,088 B, `350967b8...`)、`a730_zap.mbn` (12,088 B, `f5277b9e...`)、`a730_zap.mdt` (4,044 B, `db649b03...`)、`a730_zap.b00/.b01/.b02`、`a730_sqe.fw` (74,484 B, `8df3e5ab...`)、`gmu_gen70000.bin` (57,272 B, `b2d3f0e2...`)
  - **VPU20**：`vpu20_4v.mbn` (2,024,040 B, `834e8299...`)、`vpu20_1v.mbn` (2,019,944 B, `150df3dd...`)、`venus.mbn` (1,849,524 B, `009fa3b8...`)
  - **触控（Novatek）**：`novatek_spi_fw.bin` (139,264 B, `b32283d2...`)、`novatek_ts_fw.bin` (196,608 B, `d08d4844...`)、`novatek_ts_ultra_fw.bin` (196,608 B, `094d9367...`)
  - **音频（CS35L45 校准/保护，依赖 `persist`）**：`spk1/2-cs35l45-dsp1-spk-cali.bin` (2,656 B, `b99961ad...` / `299c97f5...`)、`spk1/2-cs35l45-dsp1-spk-prot.bin` (5,192 B, `c9a13fdb...` / `2f23655d...`)
  - **WCN6855（`qca6490`）**：`/vendor/firmware/wlan/qca_cld/qca6490/` 为配置（`wlan_mac.bin` + `WCNSS_qcom_cfg.ini`），`/vendor/firmware/wlanmdsp.otaupdate` 为 34 B 占位（完整 264 项清单已由机主本地归档；WCN6855 运行时固件位于 `modem` 分区侧，后续 M2 Wi-Fi 阶段再只读核对 `modem_a/b` 对应文件即可）。
- [ ] **进入 M1 前最后一项机主侧安全前提**：备妥对应版本官方 9008 救砖包并确认本机 `persist` / `boot_b` / `vendor_boot_b` / `dtbo_b` / `gpt_main0.bin` 已有离线冷备份，再开始构建 `asphaltPkg` 做零写盘 `fastboot boot` 内存试启。

---

## 4. 上游仓库核验与安全红线

- **同 SoC 桌面 macOS 标杆**（本仓已核实）：
  - [`a414339491-source/xiaomi-pad6max-macos`](https://github.com/a414339491-source/xiaomi-pad6max-macos)（MIT，`SM8475` 小米平板 6 Max 14 `yudi`，`v1.0-ultimate-16k` 实机跑通 16 KiB macOS 27.3 + 120Hz DPU + Adreno 730 NativeMetal）。
  - [`Chengdong-Yu/UniXNU-pong`](https://github.com/Chengdong-Yu/UniXNU-pong)（`SM8475` Nothing Phone (2)，2026-12-26 已推进至 macOS 27.3）。
  - [`TunJinshou050608/UniXNU-liuqin`](https://github.com/TunJinshou050608/UniXNU-liuqin)（`SM8475` 小米平板 6 Pro，早期框架）。
- **精确同机型 Linux / Recovery 参考**（本仓已核实）：
  - [`Lik-Msj/y700-2023-mainline-linux`](https://github.com/Lik-Msj/y700-2023-mainline-linux)（`TB320FC / asphalt` 主线 Linux 7.3.11 DTS、30–144Hz、VPU20、可写 RTC、GPU 900 MHz、1.3%/h 深睡）。
  - [`polygraphene/android_device_lenovo_TB320FC`](https://github.com/polygraphene/android_device_lenovo_TB320FC)（TB320FC TWRP 设备树）。
- **绝对安全红线**：① 严禁跨代套用四代 `TB322FC` 的 `board.toml`、96 MiB `boot_a`、绿锁脚本或 `AW88461` / `AW99706` / `WL2868C` 驱动（I2C/SPMI 错配可烧硬件）；② `persist` 永久禁写；③ 国行 PRC 2024-04 后批次注意区域锁与防回滚，未备妥官方 9008 恢复手段前严禁乱刷分区。
