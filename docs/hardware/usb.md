<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# USB 子系统（SM8550 DWC3）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| USB 2.0 设备模式（`AppleUSBXDCI` / `usbmux` / `lockdownd`） | 是（`NUWA_USB2_ONLY=1`） | 是（`smmu/ucsi/pm_host`、`check-usb-audio-0004`、`check-usb-hotplug-host`） | 是 | 是 | **未验证** | 22G100 多次刷机后 45–65s 内通过 `usbmux` 枚举 `iPhone14,3 / 18.6.2 / 22G100` 并连 `unixnu-shd` |
| PS5169 Retimer 冲突门控 | 是（nuwa 上显式跳过） | 是（`NuwaUsbRetimerCore.h` 门控测试） | 是 | 是 | **未验证** | 避免误写 `i2c@a80000@0x28`（NFC）与 GPIO7（SBU UART） |
| USB 调试串口模式（`QcomXnuUsbDebug`） | 是（独立启动项 `xnu-usb-debug`） | 是（`board.toml` 预算与构建检查） | 是 | 是（默认不启） | **未验证** | 作为内核早期排错备选菜单项 |
| USB 3.x SuperSpeed / USB Host (OTG) / USB-C UAC 音频 | **未适配 / 未验收** | `AppleUSBXHCI` 仅完成 ABI 绑定编译 | `QcomDwc3Xhci` 随 `QcomDwc3` 编译，但固定 `NUWA_USB2_ONLY=1`；无 UAC kext | — | **未适配/未验收** | 无主机外设、OTG 存储/键鼠或 USB-C 音频实机验收 |

---

## 2. 硬件规格、总线、供电与共享资源

- **控制器**：Qualcomm SM8550 Synopsys DWC3 USB 控制器，22G100 绑定 `AppleUSBXDCI`（设备模式，私有偏移 `XDCI_OFF_VA = 0x240`）与 `AppleUSBXHCI`（主机模式）。
- **为什么锁定 `NUWA_USB2_ONLY=1` 且跳过 PS5169 Retimer（`package/NuwaUsbRetimerCore.h`）**：
  - Xiaomi 13 Pro（`nuwa`）没有 `sheng` 的 PS5169 SuperSpeed retimer；
  - `i2c@a80000` 地址 `0x28` 在 nuwa 上是 **NXP SN-NCI NFC**（`qcom,sn-nci`），而非 PS5169；
  - TLMM **GPIO7** 在 nuwa 上是 Type-C 音频 `sbu_uart_en`，而非 retimer reset。
  - 门控按优先级拒绝：`usb2Only` → `usb-retimer=0` → `boardNuwa` → `hasNfcAt0x28` → `hasSbuUartGpio7`。
- **PM 重试与 UCSI 防抖**：
  - 针对 `kIOPMNotYetInitialized`（返回值 `8`），每次进入设备角色最多执行 1 次初始 `cable(true)` + 20 次间隔 ≥500 ms 的有界重试；离开设备角色立即取消。
  - `0006-ucsi-role-debounce.patch`：每 100 ms 采样 UCSI 角色，需连续 3 次同角色且跨度 ≥200 ms 才切换，过滤瞬态断连。
  - `0010-nuwa-ucsi-mipps.patch`：将 `QcomUcsi.h` 对齐 SharkyWoA UCSI 1.2/2.0 状态机（EnableMin → GetCapability → GetConnCap → GetInitStatus → EnableAll、分离 ACK_CC/ACK_CI、忙时 CANCEL、陈旧 CC 清理、MiPPS 的 SET_UOR data-host），并同步 `tests/ucsi_host.cpp` 的 PPM 模型；仅在宿主模型验证，未在真机 PMIC GLINK 上验证。
  - `QcomDwc3.cpp` 固定写 `configuration-string=standardMuxOnly`（固定版 `d4e96f3` 与 N 的 `patches/qcomdwc3/` 都没有切换；保持该值，除非真机 `lockdownd` 证据要求改变）。

---

## 3. 代码入口与构建接线

- **已编入 `#16` 内核（`scripts/build-nuwa-legacy-display-27.py`）**：
  - Git 子模块 `drivers/QcomDwc3`（本地工作树未展开，CI 拉取并应用 `patches/qcomdwc3/` 9 个补丁：`0001`–`0004`、`0006`–`0010`，无 `0005`），以 `-DNUWA_USB2_ONLY=1` 编译 `QcomDwc3.cpp`（`.late.o`）。
  - 板级文件：`package/UsbProbe.cpp`、`package/NuwaUsbRetimerCore.h`、`package/NuwaUsbHotplugCore.h`、`kits/Sm8550Platform/Sm8550Gcc.c`。
  - 调试串口：`feeds.toml` 锁定 `QcomXnuUsbDebug@de6d7548`，经 `build-nuwa-usb-debug.py` 与 `patches/xnu-11417/nuwa-qcom-usb-debug.patch` 编入。
  - Prelink roots 包含 `IOUSBDeviceFamily`、`AppleUSBXDCI`、`AppleUSBDeviceMux`、`IOUSBHostFamily`、`AppleUSBXHCI`、`AppleUSBHub`、`IOUSBMassStorageDriver` 等（**不含 USB Audio Class kext**）。
  - 注：`package/NuwaAppSync.m` 是 App 签名/安装兼容代码，不是 USB 驱动。

---

## 4. 启动参数与默认行为

| 启动项 / 参数 | `#16` 有效值 | 说明 |
| --- | --- | --- |
| 默认项 `usb` | `2`（`board.toml`） | 常规 iOS USB2 设备模式（`usbmux` / 充电 / 数据） |
| 备选菜单 `xnu-usb-debug` | 去 `usb`/`log-gpu`/`wallpaper-freeze`，加 `qcom-usb-debug=1 qcom-usb-ctl=1` | 启用 CDC-ACM 调试串口与截屏通道 |
| `usb-retimer` | 未设置（被 `NUWA_USB2_ONLY=1` 与板型门控禁止） | nuwa 不可开启 PS5169 写入 |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-22–27 / `22G100` | `212e711` / `2868920` / `2b4482b` / `f5257e3` / `db9736a` | 开机 45–65s 内 USB 设备枚举 | `pymobiledevice3 usbmux list` 成功枚举 `iPhone14,3 / 18.6.2 / 22G100`，`unixnu-shd` 可交互 | 历史实机记录（历史开发与实机归档） | `#16` 枚举、热插拔循环、大容量传输稳定性 |
| 2026-12-22–28 / Host | `6e93e6f` 前序 | `smmu/ucsi/pm_host`、`check-usb-audio-0004`、`check-usb-hotplug-host` | 全绿 PASS | 宿主单测 | 非真实 USB 控制器或 PM 初始化验收 |
| 2027-01-01 / Host | r4 | `0001`–`0010` 补丁栈 + `tests/ucsi_host.cpp` | 补丁全部干净应用，`ucsi_host` PASS（宿主 g++）；`check-usb-audio-0004.py` PASS（修正 712 B 断言后） | 宿主单测 | 非真实 USB 控制器或 PMIC GLINK UCSI 验收 |

---

## 6. 已知缺口与未适配项

1. **USB Host / OTG 未验收**：虽已编译 `QcomDwc3Xhci` ABI 绑定并包含部分 Host prelink roots，但无真实 OTG U 盘、键鼠或外接设备实测证据。
2. **USB 3.x SuperSpeed 未适配**：nuwa 固定 `NUWA_USB2_ONLY=1`。
3. **USB-C 音频（模拟/UAC）未适配**：见 [audio.md](audio.md)。
4. **长跑与共存**：反复热插拔、边充电边传输、与基带/高负载共存下的 USB 稳定性待实测；`usb-pm-audio-i2c-0004.md` 明确指出 PM 补丁仅为诊断与有界重试，不等于已证明无 PM 问题。
5. **UCSI 1.2/2.0 与 MiPPS data-host 仅在宿主模型验证**：`0010` 只证明状态机在 `tests/ucsi_host.cpp` 的 PPM 模型下通过；真机 GLINK 上的 UCSI 版本、能力、SET_UOR 与充电认证链路未验证。

---

## 7. 诊断观测项

- `BootLog` 行：`[usb pm]`（`native_usb_pm[8]`，含 `ret`/`calls`/`state`/`props`/`retries`/`pending`/`connected`/`entries`）、`[usb ss]`（`role-suppressed=`）、`[usb apsd]`（`native_usb_apsd[8]`）、`[usb mtbf]`（`native_charger_mtbf[12]`）。
- 注意：`[usb pm] props` 位仅证明属性存在，不代表 `PMinit` 已完成。

---

## 8. 实机验收标准与反例

- **通过条件**：`#16` 开机后确认 `usbmux` 稳定枚举、连续插拔 10 次以上自动重连、大数据文件读写与 `unixnu-shd` 会话不断线；如测试 Host 模式，需单独记录外设供电、识别与读写结果。
- **反例**：单次枚举成功、未报错或 `[usb pm] props` 非零不等于热插拔/传输/OTG 稳定；未见 ADB 不等于 iOS 未启动。
