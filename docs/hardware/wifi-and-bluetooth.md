<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# Wi-Fi 与蓝牙（WCN7850 / Ath12k + QCA Bluetooth）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| Wi-Fi 2.4 GHz STA 接入与自动连接 | 是 | 是（`wifi-request-dispatch`、`wifi-power-host`） | 是 | 是 | **未验证** | 12-21 `d1c2a75` 实机自动连网取址收发 HTTPS/UDP；12-23 用户确认自动连接稳定 |
| Wi-Fi 5 GHz 监管快照同步（Build `#11`） | 是 | 是（`check-wifi-reg-snapshot-host` 44×2、`check-ath12k-reg-5ghz`） | 是 | 是 | **未验证** | 无实机 5 GHz 复测确认 |
| Wi-Fi WPA3 / 6 GHz / Wi-Fi 6·7 / 长跑吞吐 | 平台硬件支持，驱动侧未完整验收 | 部分（仅 5 GHz 监管规则） | 是 | 是 | **未验收** | 无实机连接与吞吐验收 |
| Wi-Fi AWDL / AirDrop（`awdl0`） | 是（默认冻结关闭，需 `awdl=1`） | 部分（BT ch6 共存与电源门控） | 是（默认不启用） | 是（默认不启用） | **未验证** | 12-15 实机日志证实缺 `awdl0`，AirDrop 不可用 |
| 蓝牙控制器引导与 BLE 扩展扫描/广播 | 是 | 是（`test-native-ios18-bt`） | 是 | 是 | **未验证** | 12-15 实机日志确认 `BTFW.HAMILTON 2.0.0`、`3.2 Mbps`、BLE 扩展扫描/广播（含 AirDrop BLE 发现） |
| 蓝牙 A2DP 音乐 / HFP 通话 / HID 外设 | 暂存 `BTAudioHALPlugin.driver` | 打包校验 | 是 | 是 | **未验收** | 无配对、重连、音频播放或 HID 实机验收 |

---

## 2. 硬件规格、总线、供电与共享资源

- **芯片平台**：Qualcomm WCN7850（Wi-Fi 7 / 蓝牙共存平台），DTS 声明 `wlan`（`qcom,wcn7850`）与 `bluetooth`（`qcom,wcn7850-bt`, `transport-encoding=<1>`, `transport-speed=<3200000>`）。
- **Wi-Fi 固件**：`ath12k/WCN7850/hw2.0/{amss.bin,m3.bin,board-2.bin}`，来自锁定 `linux-firmware` (`a4ce85e9`)，由 `scripts/build-wifi-userspace.py` 拉取（含 GitLab + kernel.org 重试机制）。
- **蓝牙总线与固件**：SM8550 UART14（`Sm8550GeniUart` + `Sm8550QupDma`）；固件 `qca/{hmtbtfw20.tlv,hmtnv20.bin}` 当前来自 `sheng-firmware` (`053da477`)，由 `scripts/stage-bluetooth-firmware.py` 暂存。
- **共享资源与共存**：Wi-Fi 与蓝牙共享 WCN7850 电源域（`WcnPower.h`、`ldob15` 等）与射频共存；`WifiAwdl.cpp` 包含 BT ch6 共存传播逻辑，调试一侧电源或射频时必须兼顾另一侧。

---

## 3. 代码入口与构建接线

- **Wi-Fi 内核与用户态（已编入 `#16`）**：
  - 子模块 `drivers/Ath12kWifi`（`aa9a1b02`，本地工作树未展开，CI 拉取并串行应用 `patches/ath12kwifi/0001–0008`），经 `scripts/build-ath12k-wifi.py` 编译（保留 `_nw_wifi_channels_get` 导出）。
  - 板级代码：`package/WifiProbe.cpp`、`package/WifiNet.cpp`、`package/WifiAwdl.cpp`、`package/MhiBoot.c`、`package/Wifi{Firmware,Link,Protocol,PcieTables,Scan,ScanResult,ScanPolicy}.h`、`package/WcnPower.h`。
  - **Build `#11`（`b9a5689`）5 GHz 监管修复**：`WifiNet.cpp` 改为单次读取驱动 `nw_wifi_channels_get` 监管快照，过滤 `DISABLED` / `NO_20` / `NO_IR` / `RADAR` 与未知标志位，40/80 MHz 按所有组成主信道联合校验，监管过期或关机返回 `EAGAIN`（解决 IOCTL `27/254/207` 监管状态不一致）。
  - 用户态：`scripts/build-wifi-userspace.py` 编译 `wpa_supplicant 2.12` 并组装 `wifi-bin` 与合并 launchd cache；配套 XNU 补丁 `sheng-wifi-launchd-cache.patch`、`sheng-wifi-association-event.patch`。
- **蓝牙内核与用户态（已编入 `#16`）**：
  - 嵌入组件 `drivers/QcaBluetooth`（`f61266ce`，`scripts/build-qca-bluetooth.py` 产出 7 个 `.o`）+ `package/BluetoothProbe.cpp` + `BluetoothFirmware.{c,h}` + `BluetoothHciTrace.h`（编译定义 `-DNUWA_QCA_BLUETOOTH=1`）。
  - 用户态：`scripts/build-bluetooth-userspace.py` 打包 `BlueTool`、补丁版 `bluetoothd`、`QcaBTType0.dylib`；`board.toml` 暂存 `BTAudioHALPlugin.driver`；XNU 补丁 `sheng-bluetooth-runtime.patch`、`sheng-bluetooth-exit-diagnostic.patch`。

---

## 4. 启动参数与默认行为

| 参数 | `#16` 有效值 | 来源 | 说明 |
| --- | --- | --- | --- |
| `wifi` | `5` | `board.toml` | 启用 WCN7850 / Ath12k Wi-Fi 驱动与网络接口 `en0` |
| `wifi-aspm` | `1` | `PE_builtin_boot_args` | PCIe ASPM 电源管理 |
| `awdl` | **未设置（默认关）** | `WifiAwdl.cpp:539–541` | 仅显式传入 `awdl=1` 才初始化 `awdl0` |
| `bluetooth` | `1` | `board.toml` | 启动 UART.SK 控制器并挂载 22G100 蓝牙用户态适配层 |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-21 / `22G100` | `d1c2a75` / CI `50732677552` | Wi-Fi 自动连接与 IOCTL `207/481/483` | `-3903` 报错归零；开机自动连接拿到 IPv4 地址并收发 HTTPS/UDP | 实机 syslog（历史开发与实机归档） | 5 GHz、WPA3、6 GHz、`#16` |
| 2026-12-23 / `22G100` | `2868920` 前序 | 日常 Wi-Fi 自动重连 | 用户确认自动连接正常 | 用户反馈（历史开发与实机归档） | `#16` 复测 |
| 2026-12-15 / `22G100` | `1241e0c` | 蓝牙引导、BLE 扫描与 AirDrop 诊断 | `BTFW.HAMILTON 2.0.0` `3.2 Mbps` + BLE 扩展扫描/广播正常；实证缺 `awdl0` 致 AirDrop 失败 | 实机日志（历史开发与实机归档） | A2DP、HFP、HID、B-P0-1、`#16` |
| 2026-12-28 / Host | `b9a5689`（含于 `#16`） | 5 GHz 监管快照与 dispatch 宿主门禁 | `wifi-dispatch` 240×2、`wifi-snapshot` 44×2、`ath12k-reg-5ghz` PASS | 宿主单测（历史开发与实机归档） | 非实机射频与联网验收 |

---

## 6. 已知缺口与风险

1. **Wi-Fi**：Build `#11` 5 GHz 监管快照修复尚未实机复测；WPA3、6 GHz、Wi-Fi 6/7 模式、DFS/423 许可、长时高吞吐及休眠恢复均未验收；AWDL/AirDrop 处于冻结状态。
2. **蓝牙**：BLE 扫描不等于 A2DP/HFP/HID 可用；蓝牙 B-P0-1 项待实机验证；`check-bluetooth-22G100-sites.py` 需提取实机 `bluetoothd` 镜像才能在本地跑全量位点校验。
3. **固件来源**：蓝牙固件当前借用 `sheng-firmware`，与 nuwa 原厂 NV 参数差异尚未实机专项比对。

---

## 7. 诊断观测项

- `BootLog` 行：`[bluetooth]`；`log-wifi=1`（可选参数）记录关联失败证据；`wifi-net: regulatory stale` 用于追踪 5 GHz 快照过期。
- 系统日志：`wifid`、`wifip2pd`、`bluetoothd`、`BTAudioHALPlugin`、`audiomxd`。

---

## 8. 实机验收标准与反例

- **通过条件**：分别在 2.4 GHz 与 5 GHz（WPA2/WPA3）完成扫描、关联、DHCP、公网下载与息屏重连并记录吞吐；蓝牙分别完成设备配对、A2DP 连续播放、HID 键鼠输入、断连重连及与 Wi-Fi 并发流量测试。
- **反例**：扫描列表出现 SSID、看到固件版本号或打开开关不等于可联网/可播放音频；硬件属于 Wi-Fi 7 平台不代表驱动已支持 6 GHz/MLO。
