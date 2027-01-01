<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 电源管理、电池充电、温控、RTC 与整机休眠

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| 电池电量/电压/电流/温度/循环上报（Battmgr） | 是（单电芯适配） | 是（`check-battery-host`、`battmgr_host`） | 是 | 是 | **未验证** | 12-15 实机日志确认 `[nuwa-battery] published: pct=64% mv=3975 ma=-422 ext=1 chg=1 cap=4767/4820 temp=28.2C cycles=533` |
| 温控采样与分域热降频（`ThermalProbe` + `ThermalPolicy`） | 是（200ms 采样 / 500ms tick） | 是（`thermal_policy_host`、`thermallevel_host`、`thermal_host`） | 是 | 是 | **未验证** | 12-15 实机日志确认 `[nuwa-thermal] period=200 ms` 运行正常 |
| PD/PPS 快充协商、`charge-auth` 与充放电温控 | 部分实现（`charge-auth=0` 默认关） | 是（PD/PPS 桶 host 测试） | 是 | 是 | **未验收** | 无完整充电曲线与功率上限实测 |
| ADSP 充电热控模型（`ShengChargeThermal` / `OP_BATTERY_SET`） | 仅 opt-in 影子遥测（`charge-thermal=0` 默认关；不写 ADSP 限流） | 是（`charge_thermal_host` 226 项 + `battmgr_host` 8175 项） | 源码已入清单（未重建） | 否 | **未验证** | 无 |
| PMK8550 硬件 RTC 偏移持久化 | 是（只读硬件 RTC + 偏移落盘） | 是（`nuwa_rtc_offset_host`） | 是（`-DNUWA_RTC_PERSIST=1`） | 是 | **未实机验收** | 无离线断网重启时间保持实证 |
| 整机休眠与唤醒（`ShengSleep` + `platform-sleep`） | 是（与 ADT `sleep-disabled=1` 并存） | 是（`sheng_sleep_host` 472 项、`boot_power_host`） | 是 | 是 | **从未实机验收** | 无真实 suspend/resume 与待机耗电数据 |
| 无线充电 / 反向无线充电 | **未适配** | — | 否 | 否 | **未适配** | 无 |

---

## 2. 硬件规格、总线、供电与共享资源

- **PMIC 体系**：PM8550 / PM8550B / PMK8550（经 SPMI PMIC Arbiter v7 与 ADSP `PMIC_RTR_ADSP_APPS` GLINK 通道通信）。
- **电池管理（`ShengBattmgr` / `ShengBattery`）**：
  - Xiaomi 13 Pro 为单电芯方案（代码跳过双电芯查询）；发布 `IOPMPowerSource` 及 `BmRealType` / `BmPdVerified` / `AppleRawExternalConnected`。
  - 支持 PD/PPS 适配器标称电压桶（`5/9/12/15/20 V` 及 PPS `500 mV` 取整）与 `sheng_battmgr_should_notify_status()` 状态去重。
  - r5 引入 `ShengChargeThermal.h`（纯整数 VIRTUAL-SENSOR / MONITOR-BAT / SIC-BAT / JEITA / USB NTC backstop）与 `ShengAdc5Gen3.h`（ADC5 模型）；`ShengBattmgr` 增加 `OP_BATTERY_SET (0x31)` 的 prop 10（热档）与 prop 12（充电电流）编解码、重试/超时/旧值拒绝，`valid` 扩展为 64 位并新增 `BmThermalLevelMax`（慢字段）。
  - nuwa 板级 ADC5 热敏通道未证实，`ShengBattery.cpp` 不填 `board_valid`/`usb_valid`，模型仅回退 `battery_mc`；`charge-thermal=1` 时只发布 `NuwaThermal*` 影子属性并定时刷新，不调用 `sheng_battmgr_set_thermal_level/set_fcc_ua`，不向 ADSP 写入充电限流。
- **温控包络（`package/ThermalPolicy.h`，针对 nuwa 掌机机身调优）**：
  - DDR 内存热迟滞：`>= 80 °C` 触发、`< 75 °C` 解除（触发时限制 `d1/d2 <= 80%`、`d0 <= 66%`）。
  - E 簇（`d0`, 3×A510）率先卸荷：本域 `72/76/80 °C` 或 P 核热点 `78/82/86 °C` 阶梯降至 `89% / 83% / 73%`。
  - Gold 簇（`d1`）：`78..88 °C` 线性降频至 `60%`；Prime 核（`d2`）：`80..90 °C` 线性降频至 `60%`。
  - 板级安全压力档：`TRAPPING (3)` 压 E 簇至底频 / P 簇 `65%`；`SLEEPING (4)` 压 E 簇至底频 / P 簇 `50%`。
- **PMK8550 RTC（`package/NuwaRtcOffsetCore.h`）**：
  - SPMI SID0 外设 `0x61`（32-bit 秒计数器 `@0x48..0x4b`，bit 7 控制运行），硬件 RTC **严格只读**。
  - 系统挂钟偏移 `offset = wall_sec - raw_sec` 以 32 字节 `NUWARTC1` 记录（含 `saved_raw` + `int64 offset_sec` + IEEE CRC32，合法范围 `2023-01-01..2040-01-01`）持久化到 `/private/var/db/unixnu-rtc-offset`；若检测 `cur_raw_sec < saved_raw`（PMIC 掉电复位），自动拒绝旧偏移且不回退日历。
- **共享多媒体电源轨（`package/NuwaMmRails.h`）**：`mmcx.lvl`、`mxc.lvl`、`MM1`（`0x60000001u` 开 / `0x40000000u` 关）在 `VideoProbe.cpp` 中通过 `AppsSmmuLock` 串行化 APPS_RSC TCS 2，在相机与 VPU30 间做引用计数，最终释放保留 `MMCX/MXC` 维持 MDSS/DSI0。

---

## 3. 代码入口与构建接线

- **已编入 `#16` 内核（`scripts/build-nuwa-legacy-display-27.py`）**：
  - 电池：`package/BatteryProbe.cpp`、`package/ShengBattery.cpp`（`.late.o` 延迟注册）、`package/ShengBattmgr.{c,h}`、`package/ShengChargeAuth.{c,h}`（依赖 `AdspProbe.cpp` `adsp=2`）。
  - 充电热控（r5，宿主验证）：`package/ShengChargeThermal.h`、`package/ShengAdc5Gen3.h`、`package/tests/charge_thermal_host.c` 已加入 `build-nuwa-legacy-display-27.py` 源码摘要清单；`check-battery-host.py` 顺序运行 `battmgr_host` 与 `charge_thermal_host`。
  - 温控：`package/ThermalProbe.cpp`、`package/ThermalLevel.{cpp,h}`（`.late.o`）、`package/ThermalPolicy.h`。
  - RTC：`package/NuwaRtcPersist.cpp`、`package/NuwaRtcOffsetCore.h`、`package/BoardClock.{cpp,h}`。
  - 休眠与关机：`package/ShengSleep.{cpp,h}`、`package/BootPower.h`、`package/BootReset.c`；配套 XNU 补丁 `sheng-platform-power.patch`、`sheng-platform-sleep.patch`。

---

## 4. 启动参数与默认行为

| 参数 | `#16` 有效值 | 来源 | 说明 |
| --- | --- | --- | --- |
| `adsp` | `2` | `board.toml` | 启动 ADSP 与 Battmgr GLINK 通道 |
| `charge-auth` | `0` | `board.toml` | 默认关闭充电器认证握手 |
| `charge-thermal` | 默认 `0`（关闭） | `ShengBattery.cpp` | `1` 时仅启用影子遥测属性与 2 s 热控定时器；不写 `OP_BATTERY_SET`；ADC5 通道未验证，回退电池温度 |
| `thermal` | `1` | `board.toml` | 启用 200 ms 采样 / 500 ms tick 温控服务 |
| `platform-sleep` | `1` | `board.toml` | 注册 `ShengSleep` 电源键唤醒源与休眠钩子 |
| ADT `sleep-disabled` | `1` | `board.toml` `[adt.defaults.u32]` | 与 `platform-sleep=1` 并存的安全门禁（平台钩子决定最终是否清除 `gSleepDisabledFlag`） |
| `uefi-watchdog` | `1` | `PE_builtin_boot_args` | UEFI 看门狗策略 |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-15 / `22G100` | `1241e0c` | 电池上报与温控周期 | `[nuwa-battery] pct=64% mv=3975 ma=-422 ext=1 chg=1 cap=4767/4820 temp=28.2C cycles=533`；`[nuwa-thermal] period=200 ms` | 实机日志（历史开发与实机归档） | `#16`、PD/PPS 功率、温控实测降频 |
| 2026-12-20–28 / Host | `6e93e6f` 前序 | `check-battery-host`、`thermal*_host`、`nuwa_rtc_offset_host`、`sheng_sleep_host`、`boot_power_host`、`nuwa_mm_rails_host` | 全绿 PASS | 宿主单测 | 非实机充放电、RTC 持久化与 suspend 验收 |
| 2027-01-01 / Host | r5 | 充电热控模型、64 位 battmgr、OP_BATTERY_SET、影子遥测 | `check-battery-host.py --cc gcc --no-sanitize`：battery manager 8175 checks + charge-thermal 226 checks PASS；提取的 `ShengBattery::observeThermal` 在 C++17/gnu++2b PASS；`charge_auth_host` PASS | 宿主单测 | 非实机快充曲线、ADC5 通道、ADSP 限流写入或温升验证 |

---

## 6. 已知缺口与未适配项

1. **快充与电源安全**：PD/PPS 实际协商电压电流曲线、满电截止、高温限流与 `charge-auth` 行为均未实机验收。r5 的 `ShengChargeThermal`/`OP_BATTERY_SET` 只完成宿主模型与默认关闭的影子遥测；nuwa ADC5 通道未证实，生产路径不写 ADSP 热档/充电电流。
2. **无线充电与反向充电**：**完全未适配**。
3. **关机与休眠**：滑动关机真实下电（PSCI）、整机深度 suspend 进入/唤醒、唤醒后 Wi-Fi/BT/触控/背光/传感器全外设恢复及待机掉电速率均缺实机验收。
4. **RTC 离线持久化**：需在断网环境下验证重启后时间不回退、无跳变。

---

## 7. 诊断观测项

- 日志前缀：`[nuwa-battery]`、`[nuwa-thermal]`、`[nuwa rtc]`、`[usb mtbf]`。
- 属性：`NuwaThermalEstimateMC`、`NuwaThermalModelLevel`、`NuwaThermalModelFCCuA`、`NuwaThermalProfile`、`NuwaThermalJEITA`（仅 `charge-thermal=1` 且外接电源/温度有效时发布，断开或超时清理）。
- `sysctl`：`kern.unixnu_als_diag` 附带温控摘要。

---

## 8. 实机验收标准与反例

- **通过条件**：记录 20%→80% 实测充电功率/温度曲线与插拔识别；断网重启后核对系统时间精确延续；熄屏静置 >30 分钟记录电池电流/掉电率、确认真实进入休眠并经电源键一次唤醒，且所有外设恢复正常；滑动关机彻底断电无冻屏。
- **反例**：状态栏显示电量百分比不代表快充或温控安全通过；屏幕熄灭不代表整机进入 suspend 休眠。
