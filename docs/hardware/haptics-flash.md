<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 线性马达与双 LED 手电筒（PM8550B HAP525_HV + PM8550 Flash）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| PM8550B HAP525_HV 线性马达（Actuator / CoreHaptics） | 是（当前 **2200 mV** 实时上限 / **3600 mV** 短击上限） | 是（`nuwa_haptics_host` 69 项） | 是 | 是 | **未验证** | 12-15 实机确认 `/product/haptics` ADT 与 `2800 mV` 手感通过（随后源码下调至 `2200 mV` 并修复与 Flash 的 SPMI 竞态） |
| PM8550 双通道 LED 手电筒（Torch 0–500 mA + opt-in 定时脉冲） | 是（脉冲 ≤500 mA / ≤200 ms，默认关闭） | 是（`nuwa_flash_host` 145 项） | 源码已入清单（未重建） | 否 | **未验证** | 12-23 用户确认**锁屏手电筒可用** |
| 控制中心手电筒入口 & 拍照同步闪光（Strobe） | **控制中心入口缺失；曝光同步未适配；仅 opt-in 硬件定时脉冲** | 宿主 `nuwa_flash_host` 覆盖定时/LMH/恢复 | 源码已入清单（未重建） | 否 | **未适配/未验证** | 12-23 实机反馈控制中心缺少手电筒开关 |

---

## 2. 硬件规格、总线、供电与共享资源

### 2.1 线性马达（`package/NuwaHapticsCore.h`）

- **控制器**：Qualcomm PM8550B High-Voltage Haptics（`HAP525_HV`），SPMI SID 7：
  - `PPID 0x7f0` = `HAPTICS_CFG`（`0xf000`，rev 4.0）
  - `PPID 0x7f1` = `HAPTICS_PATTERN`（`0xf100`，rev 4.0）
  - `PPID 0x7f2` = `HAPTICS_HBOOST`（`0xf200`，只读审计）
- **nuwa 1010 LRA 标定参数（以当前头文件为准，勿照抄旧 `2800 mV` 笔记）**：
  - 谐振周期：`NUWA_HAP_LRA_PERIOD_US = 7692 µs`（`0x0602` ≈ **130.0 Hz**）。
  - 额定 RMS 基线：`NUWA_HAP_NOMINAL_VMAX_MV = 1650 mV`（`33 × 50 mV` HV 步进）。
  - 连续直驱 / 实时流峰值上限：`NUWA_HAP_MAX_DIRECT_VMAX_MV = NUWA_HAP_MAX_STREAM_VMAX_MV = 2200 mV`（`44 × 50 mV`）。
  - 短击瞬态上限（61.5 ms PATTERN1）：`NUWA_HAP_MAX_TAP_VMAX_MV = 3600 mV`（对齐出厂 `0xe10` 瞬态峰值，远低于 5 V 硬件限幅）。
  - 波形与制动：`CL_BRAKE + WF_SINE`，制动序列 `[0xff, 0x3f, 0x1f]`。
- **ADT 必备节点**：`board.toml` `[adt.product.haptics.u32]` 设置 `closed-loop = 1`、`supports-3rd-party-haptics = 1`、`power-control-features = 2`（缺失此节点会导致 MobileGestalt 回报 `Haptics: unsupported`，系统 UI 零帧路由到 Actuator）。

### 2.2 双 LED 手电筒 / Flash（`package/NuwaFlashCore.h`）

- **控制器**：Qualcomm PM8550 4 通道闪光灯（SPMI SID 1，外设 `0xee00`，`PPID 0x1ee`，`type=0x18`、`subtype=0x07`）。
- **Torch 参数**：双通道掩码 `0x03`（`led-sources = <1>, <2>`）、`5 mA` IRES 步进、联合最大电流 `500 mA`、`TORCH_CLAMP = 49`、软件电平触发（无安全定时器）。（拍照闪光 12.5 mA IRES / 1500 mA / 1280 ms 仅硬件常量存在，未接入相机曝光同步。）
- **定时闪光（r5，宿主验证，默认关闭）**：`NuwaFlashCore.h` 增加 `nuwa_flash_strobe_begin/complete`：双通道硬件定时（10 ms 步进，默认 200 ms，上限 1280 ms）、flash 12.5 mA IRES、总电流 ≥1000 mA 时先置 `MITIGATION_SW (0x65)` LMH 并等待 500 µs、抢占/恢复 torch、故障时先关断且不恢复；`NuwaFlashProbe.cpp` 仅在 `nuwa-strobe=1` 时暴露 `nuwa_flash_strobe`，并额外限制为 ≤500 mA / ≤200 ms（因此生产入口不会触发 ≥1000 mA LMH 路径）；`NuwaCameraService.cpp` 增加 `NUWA_LIVE_SEL_TRIGGER_FLASH = 8` 与 `fuxi-flash-strobe`/`fuxi-flash-level` 属性。没有相机曝光同步；基础 DT 的 `0xee00` 节点为 disabled，覆盖层/热限流未核实。
- **SPMI 并发防竞态**：马达、红外与手电筒共享 SPMI Arbiter / 开机探针窗口，通过错峰启动（马达 18 s、红外 20 s、手电筒 21 s）与 SPMI 锁消除早期 `rc=2` 并发写故障。
- **16 KiB CPU 页与睡眠关断**：`NuwaFlashProbe.cpp` 的 `mapWindow` 按 `max(PAGE_SIZE, 0x4000)` 对齐映射并加页内偏移；注册 PM 睡眠兴趣，在 `kIOMessageSystemWillSleep` / `kIOMessageSystemWillPowerOff` 且 `torch_on` 时调用 `nuwa_flash_shutdown` 关断双通道，避免无软件监控时 LED 常亮。宿主 `nuwa_flash_host` 119 项通过；真机未验证。

---

## 3. 代码入口与构建接线

- **全部编入 `#16` 内核（`scripts/build-nuwa-legacy-display-27.py`）**：
  - 马达：`package/NuwaHapticsCore.h`、`package/NuwaHapticsProbe.cpp`、`package/ShengAudioService.cpp`、`hal/ShengAudioPlugIn.c`（音频 HAL 侧承载 `Actuator` 设备端口路由）。
  - 手电筒：`package/NuwaFlashCore.h`、`package/NuwaFlashProbe.cpp`；并通过 `NuwaCameraService.cpp` 的 `NUWA_LIVE_SEL_SET_TORCH`、`NUWA_LIVE_SEL_TRIGGER_FLASH`、`fuxi-torch-available=true` 与 `fuxi-flash-available`/`fuxi-flash-strobe` 与相机服务协调开关。

---

## 4. 启动参数与默认行为

| 参数 / Sysctl | `#16` 有效值 | 来源 | 说明 |
| --- | --- | --- | --- |
| `nuwa-flash` | 默认 `1`（初始化就绪、灯灭） | `NuwaFlashProbe.cpp:5` | `0` 禁用；`2` 执行开机 500 ms / 500 mA 测试脉冲 |
| `kern.nuwa_flash` | 运行时 sysctl (`0..500 mA`) | `NuwaFlashProbe.cpp` | 直接控制双通道 torch 电流 |
| `nuwa-strobe` | 默认 `0`（关闭） | `NuwaFlashProbe.cpp` | 仅 `1` 时开放 `nuwa_flash_strobe` / `fuxi-flash-strobe`；仍限 ≤500 mA、≤200 ms |
| 马达开关 | 随 `audio=5` 与 `/product/haptics` 自动就绪 | `NuwaHapticsProbe.cpp` | 无需额外 boot-arg |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-15 / `22G100` | `1241e0c` + 热补丁 | PM8550B 初始化 + `/product/haptics` + `2800 mV` 手感 | `HAP525_HV ready apid=(631,632,556) rev=(4.0,ptn=4,hbst=0x2) fault=0x0`；用户确认震感正常（随后代码改为 `2200 mV`） | 实机日志 + 用户反馈（历史开发与实机归档） | 当前 `2200 mV` 档位、`#16` 与 Flash 共存复测 |
| 2026-12-23 / `22G100` | `2868920` 前序 | 锁屏界面手电筒开关 | 用户确认锁屏手电筒可点亮/关闭；反馈控制中心缺少入口 | 用户反馈（历史开发与实机归档） | 多档亮度、控制中心入口、`#16` 复测 |
| 2026-12-16–28 / Host | `6e93e6f` 前序 | `nuwa_haptics_host` (69 项) & `nuwa_flash_host` (45 项) | 全绿 PASS | 宿主单测 | 非实机震感/光强/温升验证 |
| 2027-01-01 / Host | r4 | 16K `mapWindow` 对齐、睡眠/关机 torch 关断、`nuwa_flash_host` | `nuwa_flash_host` 119 checks PASS | 宿主单测 | 非实机 16K 映射、睡眠关断或光强/温升验证 |
| 2027-01-01 / Host | r5 | 双路定时闪光、LMH、抢占恢复、故障关断、睡眠互锁 | `nuwa_flash_host` 145 checks PASS（C11 + C++17 + gnu++2b）；`NuwaCameraService` selector 8 仅源码接入 | 宿主单测 | 非实机 16K 映射、曝光同步、光强/温升/热限流验证 |

---

## 6. 已知缺口与未适配项

1. **马达**：需在 `#16` 复测 `2200 mV` 连续流上限下的系统 UI 触觉、键盘反馈与铃声震动，并确认与 `NuwaFlashProbe` 错峰/加锁后开机 `fault=0x0` 无复发 `st=-5`。
2. **手电筒控制中心入口缺失**：需查明 D64AP 控制中心手电筒模块依赖属性。
3. **拍照同步闪光未适配**：当前提供独立常亮 torch 与默认关闭的 opt-in 定时脉冲接口（≤500 mA / ≤200 ms），没有相机曝光同步；基础设备树 `0xee00` 为 disabled，覆盖层与热限流未核实，不能声称 1500 mA / 1280 ms 拍照闪光可用。

---

## 7. 诊断观测项

- `BootLog` 行：`[haptics]`（`native_ahs_notifier_state`、`native_haptics_stats[10]`）、`[flash]`。
- `native_flash_stats[11..14]`：`strobe_on`、`strobe_ma`、`strobe_duration_ms`、`off_pending`（`[0..10]` 布局不变）。
- 内核日志前缀：`[nuwa-haptics]`、`[nuwa-flash]`。

---

## 8. 实机验收标准与反例

- **通过条件**：开机 `[nuwa-haptics]` 与 `[nuwa-flash]` 均无 SPMI 竞态错误；验证系统开关/键盘/长按/来电马达反馈力度适宜；验证锁屏手电筒开关、多档亮度调节与连续点亮温控保护正常。
- **反例**：锁屏手电筒可用不等于控制中心入口或拍照同步闪光可用；opt-in 定时脉冲接口存在也不等于相机曝光同步或 1500 mA 闪光通过；历史 12-15 `2800 mV` 反馈不能直接替代 `#16` `2200 mV` 实机验收。
