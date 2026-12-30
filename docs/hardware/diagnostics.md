<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 诊断、持久日志与实机取证体系

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| `BootLog`（SHLOG001 持久环 + panic 快照） | 是（509 slots ≈ 30 分钟，含 `panic_text[2048]`） | 是（format/行宽静态与 C 单测） | 是 | 是 | **未验证** | 多次 22G100（及早期 iOS 27）实机导出 SHLOG001 用于根因定位 |
| `BootDiagExport` 只读/控制 `sysctl` | 是 | 是（`boot_diag_host`） | 是 | 是 | **未验证** | 12-26/27 `f5257e3`/`db9736a` 实机通过 `kern.unixnu_als_diag` 获取传感器/基带/温控遥测 |
| `NuwaRootShell`（`unixnu-shd` + `sysctl -b64`） | 是（8 MiB 流式 base64 零写盘导出） | 是（`nuwa_root_shell_host` 202 项） | 是 | 是 | **未验证** | 12-26/27/28 实机通过 `unixnu-shd` 只读查询 `sysctl`；`sysctl -b64` 导出待 `#16`/复现验证 |
| `fuxi-logdump` & `symbolicate.yml` | 是（`qcom-usb-debug=1` 门控） | 是（脚本与编译门禁） | 是 | 是 | **未验证** | 备选调试抓取与符号化流程 |

---

## 2. 硬件限制与日志载体架构

- **无物理串口**：Xiaomi 13 Pro（`nuwa`）未引出物理有线 UART，**严禁在 `board.toml` 中添加 `serial=3`**，否则会在早期引导探空总线。
- **双路径持久日志**：
  1. **块尾持久环（`SHLOG001`）**：由 `package/BootLog.c` 定期刷新到 `cust` 分区尾部 16 MiB raw log 区（509 个槽位 ≈ 30 分钟，v5 兼容头 `sizeof=2216`，内嵌 `panic_text[2048]`）；下次启动前将上一轮日志保留在内存中供 `kern.unixnu_prev_log` 只读导出。
  2. **屏幕 Panic 文本**：`board.toml` 设置 `payload.panic_screen = true`，`patches/xnu-11417/nuwa-msgbuf-16m.patch` 支持最高 16 MiB 动态 `msgbuf=` 上限。
  3. **USB 调试备选**：`xnu-usb-debug` 启动项启用 `QcomXnuUsbDebug` CDC-ACM 串口、控制与截屏通道。

---

## 3. 代码入口与构建接线

- **内核（已编入 `#16`）**：
  - `package/BootLog.c`：汇总所有弱引用子系统统计行（零强依赖、避免 `DYLD_CHAINED_IMPORT`）。
  - `package/BootDiagExport.c`：导出只读与 root 门控 `sysctl`。
  - `package/NuwaStage1Stubs.cpp`：为未编译或条件编译的弱引用诊断数组提供强默认零定义，确保 `ld -fixup_chains` 零未解析导入。
- **用户态（已编入 `#16`）**：
  - `package/NuwaRootShell.c` + `package/NuwaRootShellCore.h` → 编译为 `unixnu-shd`（`org.unixnu.shell`），通过 `usbmux` loopback 端口提供只读 `sysctl`（文本上限 256 KiB）与 `sysctl -b64 <name>`（8 MiB 流式 base64 输出，零写盘，用于直接提取完整二进制 `kern.unixnu_prev_log`）。
  - `package/fuxi-logdump.m`（门控于 `qcom-usb-debug=1`）。
  - 离线符号化工作流：`.github/workflows/symbolicate.yml`（针对 `ios-18.6.2-22G100` `dyld_shared_cache`）。

---

## 4. 关键 `sysctl` 与 `BootLog` 观测索引

### 4.1 常用 `sysctl` 节点（`package/BootDiagExport.c`）

| `sysctl` 名称 | 权限 / 类型 | 用途与调用要点 |
| --- | --- | --- |
| `kern.unixnu_als_diag` | 只读文本（≤2048 B） | 一次性输出传感器（ALS/Prox/IMU）、HID 桥、QRTR、温控及 `baseband:`/`baseband-probe:` 两行；在 `unixnu-shd` 中调用 `sysctl kern.unixnu_als_diag`（**不加 `-n`**） |
| `kern.unixnu_prev_log` | 只读二进制 | 读取上次启动（含硬重启/panic）保留的完整 `SHLOG001`；通过 `unixnu-shd` 执行 `sysctl -b64 kern.unixnu_prev_log` 流式导出 |
| `kern.unixnu_aks_diag` | 只读文本 | AppleKeyStoreState 诊断 |
| `hw.nuwa_fp_stats` | 只读文本 | FairPlay 核内页解密器统计（`enabled`/`hook`/`reg`/`hit`/`miss`/`dec`） |
| `hw.unixnu_dpu_ubwc_scanout` | 读/写 | DPU UBWC 4.0 直接扫描开关 |
| `hw.unixnu_console_log` | root 写 | 向内核 msgbuf 追加诊断标记行 |
| `kern.unixnu_ufs_ah8` / `kern.unixnu_ufs_readv` | 只读/控制 | UFS 自动休眠与 4 MiB readv 统计 |

### 4.2 各子系统 `BootLog` 关键行与内核数组

| 子系统 | `BootLog` 行 / 日志前缀 | 对应数组/符号 |
| --- | --- | --- |
| 相机 | `[camera]`、`[nuwa-camera]`、`[nuwa-camera-hal]` | `native_camera_stats[24]`、`NuwaCameraStreaming` |
| 红外 / NFC | `[ir]`、`[nfc]` | `native_ir_stats[16]`、`native_nfc_stats[16]` |
| 音频 | `[audio-clock]`、`[audio-i2c-clock]`、`[audio-i2c]`、`[audio-i2c-amp]`、`[audio-i2c-first]`、`[audio-pd]`、`[audio-route]`、`[audio-mix]` | `native_audio_clock[4]`、`native_audio_i2c_clock[16]`、`native_audio_i2c[16]`、`native_audio_i2c_amp[6][24]` |
| 马达 / 手电筒 | `[haptics]`、`[flash]` | `native_haptics_stats[10]`、`native_ahs_notifier_state` |
| USB | `[usb pm]`、`[usb ss]`、`[usb apsd]`、`[usb mtbf]` | `native_usb_pm[8]`、`native_usb_apsd[8]`、`native_charger_mtbf[12]` |
| 基带 | `baseband:`、`baseband-probe:` | `native_sdx70_boot_stats[16]`、`native_nuwa_baseband_stats[8]` |
| 显示 / CPU / 视频 | `[nuwa refresh]`、`[swap rejected]`、`[cpu psci]`、`[video]`、`[timebase]`、`[staged placeholders]` | `vt_host_trace[8][112]`、`ml_timebase_user_fixups` |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-27 / `22G100` | `db9736a` | `unixnu-shd` 读取 `kern.unixnu_als_diag` 与 `kern.osversion` | 正常返回 9 路传感器与基带 Stage 1B 摘要 | 实机记录（历史开发与实机归档） | `#16`、`sysctl -b64` 导重启日志 |
| 2026-12-28 / Host | `610c31e`（含于 `#16`） | `nuwa_root_shell_host` 202 项（含 base64 与分词） | PASS | 宿主单测（历史开发与实机归档） | 真机 8 MiB 流式导出复测 |

---

## 6. 实机取证纪律与隐私红线

1. **先取证后定因，绝不先重刷**：发生硬重启或卡死后，恢复启动第一时间通过只读 `sysctl -b64 kern.unixnu_prev_log` 保存上一启动周期完整 `SHLOG001`，避免二次重启覆盖现场。
2. **区分版本与启动周期**：仅见 `kern.osversion=22G100` 不足以区分 `#15` 与 `#16`，必须交叉核对内核构建特征/符号与启动周期 ID，禁止将不同重启周期的日志混为一谈。
3. **严格脱敏**：所有公开文档与 Git 提交中严禁保留原始 `syslog`、Apple ID 邮箱/Token、设备序列号/UDID 或个人账户标识。
