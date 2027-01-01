<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 相机子系统（四摄 + SM8550 CAMSS + `H16ISP.mediacapture`）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| 四摄内核 CAMSS 驱动（`QcomCamera` + `QcomCameraDarwin`） | 是（Phase 2B RAW10 单流） | 是（`check-qcomcamera` 8 套 + Darwin + `nuwa-modes --check`） | 是 | 是 | **未验证** | **无任何真实传感器探测或出图记录** |
| `AppleH16CamIn` 服务与 `H16ISP.mediacapture` HAL（ABI v2） | 是（单源多输出 + 8 项快门 FIFO + 5s 超时） | 是（`nuwa_camera_pattern_host` 242,112 项 + 4 套辅助 host 测试） | 是（`211,376 B`） | 是 | **未验证** | 早期 `d202b9c` 仅证 `cameracaptured` 加载旧 Mock HAL（全黑 `frames=0`），**零实景出图证据** |
| 真实 3A 校准、AF 对焦、OIS 防抖、EEPROM、同步闪光、录像 | **未适配**（r5 仅增加默认关闭的 opt-in 定时脉冲接口，无曝光同步） | 闪光核心见 `nuwa_flash_host` 145 项 | 源码已接入（未重建） | 否 | **未适配/未验证** | 无 |

---

## 2. 硬件规格、总线、供电与共享资源

### 2.1 四摄硬件映射表（`drivers/QcomCamera/README.md`，驱动表非实测）

| 逻辑角色 | D64 逻辑端口 | 传感器 | CCI 总线与 7-bit 地址 | CSIPHY / 流水线 | RAW10 模式 | Bayer | 芯片 ID 探测期望 | 实机状态 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Wide（后主摄） | `0x0703` | Sony IMX989 | CCI0 M1 `@0x10` | CSIPHY2（3 C-PHY trios）→ CSID_LITE0 → VFE_LITE0 | `4096×2304`（stride 5120） | RGGB | `0x0989 @0x0016` | 未验证 |
| Front（前置） | `0x0514` | OmniVision OV32C | CCI1 M1 `0x18 → 0x10`（经网关） | CSIPHY4（4-lane D-PHY）→ CSID_LITE1 → VFE_LITE1 | `3264×1836` | BGGR | `0x563243 @0x300A`（**仅候选 ID**） | 未验证 |
| Tele（长焦） | `0x0713` | Samsung S5KJN1 | CCI0 M0 `@0x2D` | CSIPHY3（4-lane D-PHY）→ CSID_LITE0 → VFE_LITE0 | `4080×2296` | GRBG | `0x38E1 @0x0000` | 未验证 |
| Ultra（超广角） | `0x0772` | Samsung S5KJN1 | CCI1 M0 `@0x3D` | CSIPHY5（4-lane D-PHY）→ CSID_LITE1 → VFE_LITE1 | `4080×2296` | GRBG | `0x38E1 @0x0000` | 未验证 |

> **关键硬件边界**：D64 端口号不是芯片 ID；前摄 `0x18` 为网关，代理返回零不等于识别成像芯片；nuwa 无后置景深传感器（`QCOM_CAM_REAR_DEPTH = NULL`），不可套用 `sheng` 模组表。

### 2.2 时钟、GPIO、供电、中断与 SMMU

- **MCLK**：四摄均请求 `19.2 MHz`（`BI_TCXO`，`src=0, hid=1`）；MCLK1..4 = GPIO `101/102/103/104`（GPIO104 需 `cam_aon_mclk4` selector 1 + TLMM `egpio_enable` bit 12）。
- **复位与 LDO 使能 GPIO**：`RESET_N` = `117`(ultra) / `118`(wide) / `119`(tele) / `120`(front)；高有效 LDO 使能 = `69/66/6`(wide AVDD1/AVDD2/VAF)、`57`(tele AVDD)、`91`(ultra AVDD)。
- **CCI GPIO**：CCI0 M0 `110/111`、CCI0 M1 `112/113`、CCI1 M0 `114/115`、CCI1 M1(AON) `208/209`（egpio + I2C 上拉 bit 13）。CCI2 在 nuwa overlay 中禁用。
- **14 路 RPMh 电源轨投票**：`bobb2 3104`、`smpg4 1350`、`smpg6 1900`、`ldoe1 880`、`ldoe3 1200`、`ldom5 1800`、`ldom2 1056`、`ldom1 1104`、`ldom3 2800`、`ldom4 2800`、`ldoc1 1056`、`ldoc2 1056`、`ldob14 3104`、`ldob16 3104` mV。
- **CSIPHY 与中断**：CSIPHY2 `0x0ACE8000` SPI 479（INTID 511）；CSIPHY5 `0x0ACEE000` SPI 89（INTID 121）；`CSID_LITE0/1` INTID `637/408`（edge）。
- **共享资源与 SMMU**：
  - Wide+Tele 共享 `CSID_LITE0/VFE_LITE0`；Front+Ultra 共享 `CSID_LITE1/VFE_LITE1`；同一时刻仅允许 1 颗传感器 streaming。
  - CAMNOC BCM：CN0 `0x60004001`、MM0 `0x61000400`（DPU9 floor）、MM1 `0x60000001`；与 `QcomIris` 通过 `package/NuwaMmRails.h` 共享 MM1 引用计数，最后释放时保留 `MMCX/MXC` 与 `MM0` floor。
  - SMMU 处理相机 SID `0x800` / `0x820`（低位 context bank 避开 USB 66 与 TZ/HYP 67–68）；共享 ping-pong DMA 按最大帧 16 KiB 对齐（Wide `4096×2304` RAW10 单槽 `11,796,480 B`，双缓冲合计 `23,592,960 B`）。

---

## 3. 代码入口与构建接线

- **内核驱动（已编入 `#16`）**：
  - `drivers/QcomCamera/{include,src,kernel}`（`build-qcom-camera.py` + `QcomCameraDarwin.cpp`）：模式序列在 `src/QcomCamNuwaModes.h`（85,321 B，由 `tools/nuwa-modes.py` 从 4 份 ODM bin 生成）与 `src/QcomCamNuwaProgram.h`。
  - `package/NuwaCameraProbe.cpp` 与 `package/NuwaCameraService.cpp`：发布 `AppleH16CamIn` 及 UserClient，声明 `NativeSandboxGrantProcess="cameracaptured,mediaserverd"`、`NuwaCameraPhase="2-qcom-camss"`、`NuwaCameraStreaming=false`（直到首个有效 GRAB 才置 true）。
  - 采集防脏帧：`qcom_camera_copy_raw_new()` 前后比对 `ready_token`，失败返回 `-2`（注意旧直接 NV12/YUY2 路径无此保护）。复位后重读物理 ID，不匹配记 `probe_err=0xDEAD1000` 并返回 `-6`。
  - 闪光脉冲（r5，宿主验证）：`NuwaCameraService.cpp` 增加 `NUWA_LIVE_SEL_TRIGGER_FLASH = 8` 与 `fuxi-flash-strobe`/`fuxi-flash-level` 属性，调用 weak_import `nuwa_flash_strobe`；后者默认由 `nuwa-strobe=0` 关闭，开启也限制 ≤500 mA / ≤200 ms，无曝光同步。
- **用户态 HAL 与 D64 配置（已编入 `#16`）**：
  - `camera/NuwaIspCapture.m` + `camera/NuwaCameraLive.h` + `camera/NuwaCamera{Fill,Formats,DictMerge,Pattern,Timing}.h` → 由 `scripts/build-camera-hal.py` 编译为 `H16ISP.mediacapture`（`#16`：`211,376 B`，`cdhash=93e6f139886ed9f51f61bde57f0f34ce98bc4551`）。
  - `scripts/sanitize-camera-d64.py` 暂存 10 份 D64 plist；`patches/xnu-11417/nuwa-camera-d64-mount.patch` 负责挂载。
  - `board.toml` 为 `com.apple.cameracaptured` 设置 `CI_ENABLE_METAL_GPU=0`、`CI_SKIP_PREWARMING_SDOF_RENDERING=1`；`nuwa-jetsam-min-memlimit.patch` 单独托底 512 MiB。
- **ABI v2 实时分发与快门契约（`camera/NuwaCameraLive.h:921-996`）**：
  - 4 个逻辑端口共用 `NuwaLiveSource` 单物理源，按 30 fps mode 2 请求 RAW10；每 tick 只借一帧，全部输出转换完成后先 RELEASE 再回调上层，所有输出共享 IRQ 序号与 PTS；无有效帧/失败不补测试图。
  - 快门 FIFO 最多排队 8 份 settings（不存图像），每份带独立 ticket 与入队时间，仅主 `StillImage` 回调或入队成功才消费，停流清空；`NUWA_LIVE_STILL_TIMEOUT_NS = 5 s`，入队和每 tick 清理过期项，转换期间超时不投递，旧 generation/ticket 回调不可确认新请求。

---

## 4. 启动参数与默认行为

- `package/NuwaCameraProbe.cpp:48–50` 默认启用相机服务（`enabled = 1`），显式传入 `camera=0` 可关闭服务与挂载；**默认开启仅证明配置存在，不证明任何传感器已探测成功**。

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-29 / Host | `6e93e6f` | `nuwa_camera_pattern_host`（同帧双格式、快门超时/ticket/重入/复用）+ 4 套辅助 host + `check-qcomcamera` + `nuwa-modes --check` | 242,112 项断言及全套宿主检查 PASS（MinGW，无 ASan） | 宿主测试（历史开发与实机归档） | 无 iPhoneOS SDK 编译、无实机传感器/DMA |
| 2026-12-29 / `22G100` | `6e93e6f` / Bitrise `#16` | macOS arm64e 交叉编译、prelink 0/0、离线核验与写入 | `H16ISP.mediacapture` 211 KB + 内核符号完整；已刷 `boot_b`+`cust` | `#16` 构建日志、`_verification.json`、`flash-6e93e6f-receipt.json` | **无任何 `#16` 实机启动、探测或出图结果** |

---

## 6. 已知缺口、未适配项与外部依赖

1. **硬件参数待实机验证**：四颗芯片 ID（尤其 OV32C 候选 `0x563243`）、IMX989 3.0 Gsym/s PHY 档位（由 PLL 推断）、CSIPHY timer 400 MHz 时钟来源（主线 `camcc-sm8550` 与下游 `camcc-kalama` 存在分歧）、Bayer 相位与镜像方向。
2. **上层交互缺口**：3A（AE/AF/AWB）仍为兼容 metadata 无校准回读；无 `StillImageRaw` 投递；HAL 5 秒超时仅释放排队 settings，未向上游 graph 发送拍照失败通知，上游超时行为待测；`NuwaCameraService` 沙箱授权范围与 D64 挂载待实机确认。
3. **未适配伴随硬件**：EEPROM0..3、AF actuator0/2/3、OIS0/3 与拍照曝光同步闪光（1500 mA / 1280 ms）未入驱动；r5 仅增加默认关闭的 opt-in 定时脉冲接口（≤500 mA / ≤200 ms，宿主模型），录像、视频通话与第三方相机 App 均未验证。
4. **专有隔离**：4 份 ODM 模组 bin 与 83 项 QTI/小米专有相机文件均不在仓库且严禁提交。

---

## 7. 诊断观测项

- 日志前缀：`[nuwa-camera]`、`[nuwa-camera-hal]`、`[camera]`（BootLog 行）。
- 遥测与属性：`native_camera_stats[24]`（含 `wide_probe_err` / `front_probe_err`）、IOKit 属性 `NuwaCameraProbeRc`、`NuwaCameraStreaming`。

---

## 8. 实机验收标准与反例

- **通过条件**：按 [hardware-matrix.md §3.1](../status/hardware-matrix.md#31-四摄实机验收空表) 对 4 路镜头分别留证：芯片 ID 回读（两颗 S5KJN1 ID 相同，须靠总线地址与遮挡响应区分）、首个有效 GRAB 与 `NuwaCameraStreaming=true`、持续递增的 `delivered IRQ=`、画面随真实场景变化、连续拍 3 张不同场景并回看均有效不重复、镜头切换/停流重开无残帧串流、5 秒超时不卡死。
- **反例**：`cameracaptured` 加载 HAL 或 `UserClient ready` 不等于出图；遮挡镜头产生暗帧不等于无帧超时测试；单路出图不能推论四路通过。
