## Elden UniXNU Picker v3

For Lenovo Legion Y700 Gen 4 (TB322FC / elden). Built from the source in this repository.

### 主要改动

- **默认中文**：`[ui].lang` 缺省 `zh`（`Config.c` 同步改为 `zh`）；保留中英文切换胶囊。
- **记住上一次启动的系统**：macOS / Android / Linux 启动前写入 `macos_nvram` 独立 4 KiB 槽位（偏移 8192，独立于 boot guard 计数）；下次菜单默认选中并倒计时到该系统，一次性 Stage 0 handoff 仍可覆盖。
- **Recovery / EDL 9008**：新增两个工具胶囊。Recovery 向 PMIC reboot-reason 写 mode `0x01` 后冷重启；EDL 9008 确认 `0x1FD9000` 所在 TCSR MMIO 已映射，写 `0x10` 并读回校验后冷重启。
- **作者署名**：Picker 右上角显示 `UniXNU X CalenJax`。
- **六胶囊布局**：5 个工具（reset/shutdown/fastboot/recovery/edl）+ 语言；1600 px 宽度自动折成两行（每行 `ceil(n/2)`），其余平板分辨率保持单行。
- **配置生成器**：`menu_builder.py` 默认 `lang = "zh"`，生成五个工具条目；CLI / `esp_packager.py` 默认同步改为 `zh`。

### Included

- `UniXNU.efi`
- `Ext4Dxe.efi`
- `UniXNULaunchDxe.efi`
- `SILICIUM_UEFI.fd`
- `unixnu.toml`（`theme = "picker"`, `lang = "zh"`, `timeout = 8`, `fallback_timeout = 15`）
- `SHA256SUMS` and the bundled ZIP (`elden-unixnu-picker-v3.zip`)

### Verified

- `UniXNU.efi` SHA-256: `575c7e1f5a20eb850c2a7e0101e6cf51352771277c679324fc9a26fa30841c31`
- AArch64 CLANGPDB build: PASS (`BUILD_RC=0`)
- `scripts/verify_release.py --unixnu-efi`: PASS (1904×3040 FB, SDAM2, Android cold reset)
- Upstream host tests: **146/146 suites passed** (ASan+UBSan)
- Targeted tests: `test_boot_manager.c`, `test_menu_watchdog.py`, `boot/menu/test_config.py`, `tests/test_multiboot_toolkit.py`, `gen-picker-assets.py --check` — all passed
- 真机测试：撤销/上次启动系统记忆/Recovery/EDL 9008 尚未在设备上完成重启验证（`未执行`）

### Important notes

These are built binaries for this community project. It is not an official Lenovo, Apple, Qualcomm, or upstream device-repository release. Before writing to a device, follow the installation/rollback process and retain the previous `UniXNU.prev.efi` and macOS `BOOT.PREV.BIN`; preserve the documented rollback chain. EDL 9008 / Recovery register writes were built from stock UEFI configuration references but are not yet device-validated.
