<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# nuwa（小米 13 Pro / SM8550）UniXNU 技术文档总览

本套文档基于本仓库 `a-track-ios18` 分支代码基线（提交 `6e93e6f685d7bd3236bbeffd123dcdebc49dd11a`）、Bitrise `#16` 离线核验结果，以及经核对的历史实机证据编写。

> **2027-01-01 更正**：D64AP #32–35 请求 16 KiB，但独立与打包内核均为 **4 KiB**。配置、组件摘要、预链接和栈大小不证明原生页模式。见[五包页表复核](status/native-pages.md)。
> **历史快照**：其余硬件文档以 2026-12-29 的 `6e93e6f` / `#16` 为基准；当时的 4 KiB 证据不能用于 16 KiB 验收。
> **公开仓入口**：仓库主页见 [README.md](../README.md)，结构化移植记录见 [porting.toml](../porting.toml)，安全披露规则见 [SECURITY.md](../SECURITY.md)，简明速查见 [GitHub Wiki](https://github.com/pubglite55/UniXNU-nuwa/wiki)。

---

## 一、证据六态口径（全套文档强制准则）

全套文档**禁止使用单一完成百分比**，每项硬件与系统能力必须按以下 6 个独立维度如实标注：

| 状态维度 | 严格定义 | 不能推导的结论 |
| --- | --- | --- |
| **已实现** | 源码已入仓；须进一步写明「生产路径默认启用」「opt-in 门控默认关闭」或「仅 host scaffold 未接入内核」 | 不代表能通过编译、不代表硬件可用 |
| **宿主测试通过** | 在 Windows/Linux/macOS 宿主上通过 C/C++/Python 单元测试、静态门禁或补丁串行应用检查 | 不代表 arm64e 交叉编译或真机行为正确 |
| **已编译** | 经目标构建清单（`package.manifest.json` / `prelink.log` / `runtime.log`）实证已编入当前版本（`#16` / `6e93e6f`）内核或用户态产物 | 不代表已写入设备或真机能正常启动 |
| **已刷入** | 经刷机收据（`flash-6e93e6f-receipt.json`）确认已写入指定分区并完成槽位回读 | 不代表系统成功引导进入桌面 |
| **实机验证通过** | 在目标设备实机运行**该具体版本**后获得日志与/或用户实际体验双重确认；**当前 `#16` 全项为未验证**，历史实机结论必须单列日期、提交与 OS 且不得冒充 `#16` 验收 | 历史 iOS 27 或旧版 iOS 18 证据不能替代 `#16`；单次探针/服务启动不能替代端到端功能验收 |
| **未适配** | 无驱动/无框架集成/缺少安全硬件或外部依赖阻塞 | 严禁以相近能力推断（例如前摄 ≠ Face ID，独立手电筒 ≠ 拍照同步闪光） |

---

## 二、文档导航

### 1. 状态与验收（先读这里）

- [status/native-pages.md](status/native-pages.md) — 22G100 请求、编译、成品与运行时证据；#30 对照和 #32–35 反例
- [status/d93ap.md](status/d93ap.md) — iPhone17,1 独立预检与仍缺的卷、驱动及实机证据
- [status/current-status.md](status/current-status.md) — 当前代码、Bitrise `#16` 构建、刷机边界、系统级开放问题与恢复接手顺序
- [status/hardware-matrix.md](status/hardware-matrix.md) — 整机 27 项硬件六态总览矩阵、明确未适配清单与恢复后实机验收空表
- [status/evidence-index.md](status/evidence-index.md) — 构建栈回溯（`#11`–`#16`）与按时间排序的历史实机证据索引

### 2. 系统架构与构建基线

- [architecture/boot-and-storage.md](architecture/boot-and-storage.md) — ABL v3、UEFI、DarwinBoot、双系统分区布局（`boot_b`+`cust`+`unixnu`）、SHNGROOT v2 与 UFS
- [architecture/memory-cpu-scheduling.md](architecture/memory-cpu-scheduling.md) — 8 GiB 软件内存窗口、Device-GRE、SM8550 3E+5P 拓扑、CPUFreq、Prime 隔离、PSCI 空闲与 Jetsam
- [architecture/build-ci-flash.md](architecture/build-ci-flash.md) — `board.toml` 与 `PE_builtin_boot_args` 参数预算、XNU 补丁顺序、Bitrise/Actions、prelink 0/0、APFS 1 字节补丁与刷机红线
- [architecture/firmware-and-submodules.md](architecture/firmware-and-submodules.md) — 固件来源清单（`proprietary-files.txt`）、Git Submodule 与 Feed 锁定、ODM/Vendor Blob 隔离规范

### 3. 硬件子系统（15 篇）

| 文档 | 覆盖硬件与关键组件 |
| --- | --- |
| [hardware/display-dpu-ltpo-backlight.md](hardware/display-dpu-ltpo-backlight.md) | Samsung E6 AMOLED、`GopFramebuffer`/`NativeLegacyDisplay`、120Hz LTPO、`AppleARMBacklight`、DPU9 缺口 |
| [hardware/gpu-native-metal.md](hardware/gpu-native-metal.md) | Adreno 740、`NativeMetal`（0001–0007）、GPU DCVS/IFPC/LLCC、YCbCr/Poster/洋红横带 |
| [hardware/camera.md](hardware/camera.md) | 四摄（IMX989 / OV32C / S5KJN1×2）、`QcomCamera` CAMSS、`H16ISP.mediacapture` ABI v2、5s 快门超时 |
| [hardware/wifi-and-bluetooth.md](hardware/wifi-and-bluetooth.md) | WCN7850 `Ath12kWifi`（2.4/5GHz 监管快照、AWDL 冻结）、`QcaBluetooth`（UART14、`BTAudioHALPlugin`） |
| [hardware/audio.md](hardware/audio.md) | WCD9385 + 双 CS35L41、GENI I2C 时序、48kHz 定点 DSP、EINT 降级、副麦/听筒/FSA4480/UAC 缺口 |
| [hardware/sensors-ssc.md](hardware/sensors-ssc.md) | ADSP QSH/SSC、QRTR/QMI `0x190`、FastRPC、9 路 HID、100B v2 指南针、22G100 `IOHIDEventDriver` ABI |
| [hardware/touch-buttons.md](hardware/touch-buttons.md) | ST FTM5（SPI4）、PON/GPIO 实体按键、`NuwaTapToWakeCore`（默认关） |
| [hardware/power-battery-thermal-sleep.md](hardware/power-battery-thermal-sleep.md) | PM8550/PM8550B 电池与 Battmgr、温控降频策略、PMK8550 RTC 偏移持久化、整机休眠门禁、快充/无线充缺口 |
| [hardware/haptics-flash.md](hardware/haptics-flash.md) | PM8550B HAP525_HV 线性马达（130Hz / 2200mV / 3600mV）、PM8550 4 通道 LED 手电筒、SPMI 并发锁 |
| [hardware/baseband-gnss.md](hardware/baseband-gnss.md) | Snapdragon X70 MPSS/IPA/SMMU/CommCenter Stage 1B 探针、Stage 3/4 默认关闭门控、GNSS 缺口 |
| [hardware/usb.md](hardware/usb.md) | SM8550 DWC3（`NUWA_USB2_ONLY=1`）、PS5169 门控、usbmux、USB PM/热插拔、OTG/UAC 缺口 |
| [hardware/ir-and-nfc.md](hardware/ir-and-nfc.md) | GENI SPI 红外发射（`nuwa-ir=3`）、NXP SN-NCI NFC 探测（`nuwa-nfc=2`）、与 Apple NFC/SE 边界 |
| [hardware/video-iris.md](hardware/video-iris.md) | QcomIris VPU30（`vpu30_4v.mbn`）、`VtHost`/`VtParavirt`、与相机共享 MM 电源轨（`NuwaMmRails`） |
| [hardware/diagnostics.md](hardware/diagnostics.md) | `BootLog`（SHLOG001）、`BootDiagExport`、`NuwaRootShell`（`sysctl -b64`）、`fuxi-logdump` 与故障取证流程 |
| [hardware/fuxi-ios-xnu-reference.md](hardware/fuxi-ios-xnu-reference.md) | 只读参考：yinli155/fuxi-ios-xnu（iOS 16.5/XNU 8796）基带、OV32C、vdec、GPU/显示做法与证据强弱对照，及与 16 KiB 迁移的关系 |

### 4. 系统服务与跨硬件兼容层（3 篇）

- [system/appleid-icloud-appstore.md](system/appleid-icloud-appstore.md) — `FuxiAppleID`、`fuxi-anisetted`、`redwood_nacd`、`fuxi-sapd`、`redwood_fpd`、FairPlay、iCloud/APNs 与当前开放缺陷
- [system/sandbox-security-compat.md](system/sandbox-security-compat.md) — MiniMAC 原厂对齐、`NuwaAppSync`、22G100 `text_fixups`（听写风暴与 VirtualAudio）、`BootWatchdogPolicy`（`lite_jobs`）
- [system/ios27-override-history.md](system/ios27-override-history.md) — iOS 27.0.1（`24A446` / D94AP）历史覆盖配置与不混用边界
