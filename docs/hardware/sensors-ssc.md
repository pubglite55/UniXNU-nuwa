<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 传感器子系统（ADSP SSC / QSH / HID）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| 加速度 / 陀螺仪 / 磁力计 / 9Axis / 6Axis / Device Motion（指南针） | 是（100B v2 Compass + 冷启 `rotv` 回退） | 是（`check-nuwa-sensors-host` 2,315 项、`22g100-abi` 220 slots） | 是 | 是 | **未验证** | 12-27 `db9736a`：9 路 HID `err=0`、`k7/k8 st=3`（`ok=12111→18879`, `ovf=0`），**用户实测指南针表盘跟转通过** |
| 屏幕自动旋转（`0x20/0x8a` + `'ashd'` SPU Client） | 是 | 是 | 是 | 是 | **未验证** | 12-26 `f5257e3`：实机日志确认 `UP=0x20/0x8a Orientation: 20` 且 >10m 不断流（未记录用户视觉确认） |
| 环境光 ALS（自动亮度，type 12 事件 + MobileGestalt） | 是 | 是 | 是 | 是 | **未验证** | 12-23 旧版用户确认自动亮度可用；12-26 日志 ALS 84 次 |
| 距离感应（Proximity，type 14 事件，仅接受 FAR/NEAR） | 是 | 是（Build `#11` 增协议类型校验） | 是 | 是 | **未验证** | 12-26 日志记录 25 次事件，但 **UI 息屏/遮挡行为从未实机确认** |
| 气压计（Barometer） | **未适配**（仅代码枚举 `NSK_PRESSURE`） | — | 否 | 否 | **未适配** | 无任何实机证据，严禁写“支持气压计” |

---

## 2. 硬件规格、总线、供电与共享资源

- **架构路径**：nuwa 物理传感器（LSM6DSO IMU、AK0991x 磁力计、TCS3720 ALS/Prox、BMP5 等）不挂在 AP 侧直接 I2C/SPI，而是由 **SM8550 ADSP Sensor PD（`msm/adsp/sensor_pd`）** 托管，AP 侧通过 GLINK `IPCRTR` → QRTR（本地客户端端口 2）访问远端 QMI 服务 `0x190`（`sns_client`），并通过共享 GLINK 通道 `fastrpcglink-apps-dsp` 提供 FastRPC 反向文件服务读取传感器配置与注册表。
- **传感器配置包**：`firmware/sensors/pack.bin`（`SSCPACK1` 格式，69 项：61 文件 + 8 目录，`194,080 B`，SHA-256 `3dc82ba6...`，源自 nuwa ROM `OS3.0.312.0.WMBCNXM`），经 `scripts/stage-sensors-pack.py` 暂存至 `/private/var/ngpu/firmware/sensors/pack.bin`；**与实机所装 ROM 的一致性仍未核验**。
- **9 路 HID 发布映射（`NuwaSensorsHid.c` + `NuwaSensorHid.cpp`）**：
  - 加速度计 `0xff00/0x03`（`0x20/0x73`）、陀螺仪 `0xff00/0x09`（`0x20/0x7a`）、磁力计 `0xff00/0x0a`、设备方向 `0x20/0x8a`（含 `AppleSPULib` `'ashd'` UserClient 与 `NativeSandboxGrantProcess="backboardd,locationd"`）、环境光 `0xff00/0x04`（满足 MobileGestalt `ambient-light-sensor` 匹配）、距离 `0xff00/0x08`（`Placement=1`）、Device Motion `0xff0c/0x08`（22G100 `locationd` v2 = **100 B**，`0x58..0x63` 为 `magBiasEstVar[3]`）、9Axis `0xff0c/0x04`、6Axis `0xff0c/0x05`。
- **22G100 `IOHIDEventDriver` ABI 挂接**：通过 `scripts/hid-event-22G100-d64ap.json` 离线校验并重签 220 槽位 vtable，替换 `setProperties`（槽 44）与 `copyEvent`（槽 201），调用原版 type 12（ALS）与 type 14（Prox）事件构造器并通过 `dispatchEvent`（槽 198）投递。`HidInputProbe.cpp` 以 score 6000 注册内核 `IOHIDEventDriver`，避免被 DriverKit 抢占。
- **与 `locationd` 配合**：`BootWatchdogPolicy.c` `lite_jobs` 已移除 `com.apple.locationd`（使其默认运行，支撑 `CLCompass7` 与 `CLOrientationNotifier`）。

---

## 3. 代码入口与构建接线

- **全部编入 `#16` 内核（`scripts/build-nuwa-legacy-display-27.py`）**：
  - `drivers/QcomQshSensors/{SensorsPack.c,SensorsRpc.c}`（`UniXNU/QcomQshSensors@c6d6e7a`）。
  - `package/QcomQrtr.c`、`package/ShengQrtr.c`、`package/NuwaSensorsProto.c`（Build `#11` 收紧 proximity 仅接受 FAR/NEAR）、`package/NuwaSensorsCore.c`、`package/NuwaSensorsCompass.c`（100B v2 + 冷启 `rotv` 回退）、`package/NuwaSensorsHid.c`、`package/NuwaSensorsPack.c`、`package/NuwaSensorsRpc.c`、`package/NuwaSensorsFastRpc.cpp`、`package/NuwaSensorHid.cpp`、`package/NuwaSensorsProbe.cpp`、`package/NuwaSensorsRing.h`（8×1056 B 环形缓冲，拒绝 >1056 B 巨帧防截断）、`package/HidInputProbe.cpp`。
  - 不伪造样本：仅在收到真实 QMI 0x190 样本后才触发回调；`copyEvent` 无样本时回退原实现返回 null。

---

## 4. 启动参数与默认行为

> **注意**：`docs/nuwa-sensors-ssc.md` 为旧阶段备忘（写 `sensors=371` / `115`），当前 `6e93e6f` 一律以 **`sensors=1011`**（`0x3F3`）为准。

| 参数 | `#16` 有效值 | 来源 | 位含义说明 |
| --- | --- | --- | --- |
| `sensors` | **`1011` (`0x3F3`)** | `board.toml` | 低 2 位 `3`（完整 streams）\| `0x10` orientation \| `0x20` ALS \| `0x40` proximity \| `0x80` sensor-only descriptor \| `0x100` FastRPC 反向文件服务 \| `0x200` compass / device motion |
| `sensors-prox-on` | `1` | `board.toml` | 无客户端需求时也按 5 Hz 持续采集距离样本 |
| `adsp` | `2` | `board.toml` | 启动 ADSP 与 IPCRTR（传感器强依赖） |
| `offline-hid-input` | `1` | `PE_builtin_boot_args` | 加载 `IOHIDFamily` / `IOHIDEventDriver` 并等待 `IOHIDResource` |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-27 / `22G100` | `db9736a` / CI `52017970658` | 9 路 HID 注册 + 指南针 App 实测 | 9 路 HID `err=0`，`k7/k8 st=3`（`ok=12111→18879`, `ovf=0`）；**用户确认表盘跟转** | 实机诊断 + 用户反馈（2026-12-27 实机诊断归档） | 绝对航向精度、`#16` 回归 |
| 2026-12-26 / `22G100` | `f5257e3` / CI `51922040479` | 自动旋转与 >10 分钟连续流稳定性 | `UP=0x20/0x8a Orientation: 20`；T+8m ~370 pkt/s，`ovf=fail=bad=stale=0`；ALS 84 次、Prox 25 次 | 实机日志（历史开发与实机归档） | 自动旋转用户视觉复测、Prox UI 行为、`#16` |
| 2026-12-23 / `22G100` | `18f9068` / `2868920` | 自动亮度用户体验 | 用户确认自动亮度可用（当时版本） | 用户反馈（历史开发与实机归档） | `#16` 复测 |
| 2026-12-28 / Host | `b9a5689`（含于 `#16`） | `check-nuwa-sensors-host` 2,315 项（含 FAR/NEAR 校验） | PASS | 宿主单测（历史开发与实机归档） | 非实机事件验收 |

---

## 6. 已知缺口与风险

1. **`#16` 三件套待复测**：自动旋转（实机视觉切换）、ALS（明暗光照变化跟随）与距离感应（遮挡通话/UI 行为）均需在 `#16` 上逐项验证。
2. **气压计未适配**：严禁以 `NSK_PRESSURE` 枚举宣称支持。
3. **固件与校准依赖**：`firmware/sensors/pack.bin` 来源 ROM 与实机 ROM 匹配性未核验；默认轴向为单位矩阵、ALS 缩放 1000，精确校准需实机标定。
4. **巨帧上限**：IPCRTR 使用 1024 B intent，环形缓冲上限 1056 B，超长 QMI 巨帧会被丢弃并计入 `native_sensors_stats[6]`。

---

## 7. 诊断观测项

- `sysctl`：`kern.unixnu_als_diag`（通过 `unixnu-shd` 执行 `sysctl kern.unixnu_als_diag`，不加 `-n`），输出传感器、`native_sensor_hid`、QRTR 与温控摘要。
- 内核统计：`native_sensors_stats[16]`、`native_sensor_hid[6][5]`、`native_qrtr_stats[14..15]`；日志前缀 `[nuwa-sensors]`。

---

## 8. 实机验收标准与反例

- **通过条件**：关闭旋转锁定后横竖旋转均正确响应；明暗环境切换确认亮度条与 `last lux` 同步变化；遮挡/移开顶部确认近远状态与 UI 响应；指南针表盘连续平稳跟转且 >10 分钟 `ovf=fail=bad=0`。
- **反例**：HID 枚举 `err=0` 或样本计数递增不代表自动旋转/自动亮度/距离感应 UI 行为可用；历史 `db9736a` 指南针通过不代表 `#16` 已复测。
