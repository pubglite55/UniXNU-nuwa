<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 触控、实体按键与息屏轻触唤醒（ST FTM5 / PON·GPIO）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| ST FTM5 多点触控（SPI4） | 是 | 是（`nuwa_ftm5_host`、`TouchBoardTests`） | 是 | 是 | **未验证** | 22G100（及早期 iOS 27 `ff754ba`）实机验证多指触控、解锁与桌面导航正常 |
| 实体按键（电源键 / 音量上下） | 是 | 是（宿主语法与构建检查） | 是 | 是 | **未验证** | 12-15 实机确认 `[nuwa-buttons] armed: pon_apid=560 gpio_apid=583`，音量滑块与实体音量/电源键正常 |
| 息屏轻触唤醒（Tap-to-Wake） | 是（默认 `tap-to-wake=0` 关闭） | 是（`nuwa_tap_to_wake_host`） | 是（默认关闭） | 是（默认关闭） | **从未实机验证** | 无 |

---

## 2. 硬件规格、总线、供电与共享资源

- **触控芯片**：STMicroelectronics FTM5（`st,fts` / SALIXP，Chip ID0 `0x36`），挂接 SM8550 **SPI4**（注意早期 10 月文档曾误判为 FocalTech，以当前驱动为准）。
- **坐标映射与恢复（`package/NuwaFtm5Core.h`）**：
  - 最多 `10` 个并发触控槽位、单次最多读取 `32` 条 8 字节 FIFO 事件。
  - 超分辨率模式原始范围 `14400×32000`（标准模式 `1440×3200`），映射至 HID 逻辑范围 `30480×20320`；同时保留原生 `1440×3200` 面板坐标供 Tap-to-Wake 状态机使用。
  - 看门狗 4 级分级恢复：`REARM → SPI4 → RESET → RPMH_RESET`（健康检查周期 2500 ticks ≈ 10 s，卡死 IRQ 上限 64 ticks ≈ 256 ms，冷却 500 ticks ≈ 2 s）。
  - **RPMh TCS 2 红线**：SM8550 APPS RSC 的 TCS 2 为共享 active 槽位，仅 ADSP 中断可被响应，触控驱动严格清除 bit 2（`nuwa_ftm5_irq_enable`），严禁使能 TCS 2 中断。
- **实体按键**：通过 PMIC SPMI PON（`pon_apid=560`）与 GPIO（`gpio_apid=583`）上报 `hold`、`voldown`、`volup`；ADT `[adt.buttons]` 声明 `home-button-type = 2`（全面屏手势机型）。
- **Tap-to-Wake 状态机（`package/NuwaTapToWakeCore.h`）**：
  - 熄屏后 600 ms 宽限期（忽略锁屏抬手/误触）、1200 ms 双击防抖冷却、单击按压时长窗口 `15..300 ms`、位移容差 5%（`dx ≤ 72`, `dy ≤ 160`）、边缘防误触留白 ~3.5%（`x ∈ [50, 1390]`, `y ∈ [112, 3088]`）。

---

## 3. 代码入口与构建接线

- **全部编入 `#16` 内核（`scripts/build-nuwa-legacy-display-27.py`）**：
  - `drivers/ShengHidInput/NativeHidInput.cpp`（git submodule，source-API 模式，22G100 `IOHIDDevice` vtable PAC diversity 校验）。
  - `package/HidInputProbe.cpp`、`package/NuwaFtm5Touch.cpp`、`package/NuwaFtm5Core.h`、`package/NuwaTapToWakeCore.h`、`package/ButtonProbe.cpp`、`package/NuwaStage1Stubs.cpp`。
  - 注：`KeyboardProbe.cpp` 未编入 nuwa 22G100 archive（nuwa 无平板键盘盖，且释放 QUP2 SE1 给红外驱动）。

---

## 4. 启动参数与默认行为

| 参数 | `#16` 有效值 | 来源 | 说明 |
| --- | --- | --- | --- |
| `touch` / `touch-hid` | `4` / `1` | `board.toml` | 启用 ST FTM5 触控与 HID 投递 |
| `buttons` | `1` | `board.toml` | 启用 PON/GPIO 电源与音量键 |
| `offline-key-events` / `offline-hid-input` / `offline-hid-home` | `1` / `1` / `1` | `PE_builtin_boot_args` | IOHID 输入与按键前置门禁 |
| `tap-to-wake` | **默认 `0`（关闭）** | `NuwaFtm5Touch.cpp:503` | 仅显式传入 `tap-to-wake=1` 启用 |
| 可选调优参数 | 默认值 | `NuwaFtm5Touch.cpp:504–509` | `touch-delay-ms`、`touch-rpmh`、`touch-super`、`touch-thp-off`、`touch-flip-x`、`touch-flip-y` |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-15 / `22G100` | `1241e0c` | 实体电源/音量键与日常触控 | `[nuwa-buttons] armed: pon_apid=560 gpio_apid=583`；音量滑块与按键响应正常 | 实机日志 + 用户确认（历史开发与实机归档） | `#16` 复测、休眠首触、长按 |
| 2026-12-28 / Host | `6e93e6f` 前序 | `nuwa_ftm5_host`、`nuwa_tap_to_wake_host`、`TouchBoardTests` | 全绿 PASS | 宿主单测 | 非真实触摸屏/熄屏实测 |

---

## 6. 已知缺口与风险

1. **Tap-to-Wake 未实机验证**：默认关闭；启用后需实测熄屏期间的 SPI4 唤醒功耗、口袋防误触以及与 `AppleARMBacklight` 息屏恢复的联动。
2. **细项验收缺失**：四边滑动手势、10 指并发追踪、自动息屏后首次触摸延迟、音量/电源组合长按尚未形成结构化实机记录。

---

## 7. 诊断观测项

- 日志前缀：`NuwaFtm5Touch:`、`[nuwa-buttons]`。
- 统计导出：触控恢复层级与按键状态随 `BootLog`（`log-input=1` 可选）记录。

---

## 8. 实机验收标准与反例

- **通过条件**：单指/多指连续滑动与四边返回手势零断触；熄屏再亮屏后首触立即响应；电源键短按锁屏/唤醒、长按关机菜单、音量键加减与截屏组合键逐项确认；开启 `tap-to-wake=1` 时单独验证单击亮屏、滑动不唤醒、双击不二次锁屏。
- **反例**：能解锁进入桌面不等于边缘滑动、多指或看门狗恢复通过；宿主 `nuwa_tap_to_wake_host` 通过不代表硬件熄屏态可唤醒。
