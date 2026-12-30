<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 显示、DPU 扫描输出、120Hz LTPO 与背光

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| 基础帧缓冲 / 几何裁切 / GOP+DPU 扫描输出 | 是 | 是（`check-gop-adreno-backport`、`check-nuwa-dpu9-host`） | 是 | 是 | **未验证** | 22G100 多次进桌面；12-21 `d1c2a75` 实测放大模式 `1125×2436` `native_legacy_blit=0`、`backboardd` CPU `0.86%` |
| 120Hz LTPO 刷新率控制 & VBlank IRQ | 是（默认 `120` 锁 Manual 120Hz；`121/122` 默认未启） | 是（`nuwa_panel_vblank_host` 56 项） | 是 | 是 | **未验证** | 未完成分亮度/切换实机验收 |
| 背光亮度控制与 CoreBrightness 联动 | 是 | 是（`check-nuwa-backlight-host` 6,702 项） | 是 | 是 | **未验证** | 12-23 `18f9068` 用户确认亮度拖动顺滑、无滑块提交 respring |
| 完整多图层 DPU9 / UBWC / 10-bit / HDR / PQ | **未适配**（`Sm8550Dpu9Nuwa.h` 未编入内核） | 仅头文件几何 host 测试 | **未编入内核** | 否 | **未适配** | 无 |

---

## 2. 硬件规格、总线、供电与共享资源

- **面板**：Samsung E6 AMOLED（DTS `samsung,amb673cp01-m2` / 面板命令表 `m2_38_0c_0a_dsc_cmd`），物理分辨率 `1440×3200`，120 Hz LTPO，圆角物理半径 `140 px @ 1440 px` → 逻辑 `42 pt`（ADT `display-corner-radius = 2a00000001000000`）。
- **逻辑画布**：`fb-logical-w=1284`、`fb-logical-h=2778`（对应 D64AP `artwork-device-subtype=2778`、`thin-bezel=1`、`artwork-display-gamut="sRGB"`）；`0016-nuwa-dpu9-aspect-fit-geometry.patch` 去除 `1284×2778 → 1440×3200` 的 `+2.71%` 非等比拉伸并改用 cover crop，修复奇数宽度分屏丢列。
- **寄存器与中断（`package/NuwaPanelCore.h`）**：
  - MDSS 基址 `0x0ae00000`（`MDSS_HW_INTR_STATUS +0x10` bit 0 = MDP），MDP `0x0ae01000`。
  - DSI0 控制器：`0x0ae94000`（TPG FIFO 下发 MIPI DCS 0x05/0x15/0x39 命令）。
  - INTF_1 Tear-Check：`0x0ae36000`（`INTF_TEAR_*` 偏移 `0x280..0x2b4`；TEAR RD_PTR 中断位于 `+0x800/+0x804/+0x808` bit 2，GIC SPI 83 / INTID `115`）。
- **背光 DBV 范围（`NuwaPanelCore.h`）**：正常模式 `4..2047`（`0x7ff`，约 500 nit 常规上限，不含 HBM），默认 `0x280`；线性映射 `2.0 + 498.0 * t` 对齐 CoreBrightness 实测写入行为。
- **共享资源**：`MMCX` / `MXC` 与 `MM0`（DPU9 MNOC_HF floor `0x61000400`）由 `NuwaMmRails.h` 长期保持，相机/视频释放时严禁关闭以免黑屏；UEFI `cont_splash_region` 固定在 `0xb8000000`（`0x2b00000`）。

---

## 3. 代码入口与构建接线

- **已编译入 `#16` 内核（`scripts/build-nuwa-legacy-display-27.py`）**：
  - `drivers/GopFramebuffer`（`53f49cd5`）+ 设备补丁 `patches/gopframebuffer/{0010,0016,0017,0018}`：`NativeLegacyDisplay.cpp`、`NativeGOPPresenter.cpp`、`NativeDpuGeometry.h`。
  - `package/LegacyDisplayProbe.cpp`、`package/NuwaPanelProbe.cpp`、`package/NuwaPanelCore.h`。
  - `package/BacklightProbe.cpp`、`package/AppleARMBacklight.cpp`、`package/NuwaBacklightMath.h`。
- **用户态配合**：
  - `board.toml` 对 `com.apple.backboardd` 仅设置 `CA_DISABLE_DETACHED=1`（防止 CoreAnimation 提交单表面 `validateSwap` 拒绝的 detached overlay 图层；明确**不注入** `CA_DISPLAY_EDR_HEADROOM=1` 等 EDR 环境变量以免落入被拒的 `b3a8` 扩展动态范围路径）。
  - `patches/nativemetal/0002-nuwa-ios18-backboardd-quartzcore-and-backlight.patch` 承载 `NuwaIos18Compat.mm` 的 CoreBrightness `DisplayBrightness` 字典包装（防滑块提交 respring）与 `Commit` 状态跟踪。
- **未编入内核**：`drivers/Sm8550Dpu9/Sm8550Dpu9Nuwa.h`（2-LM 拓扑原型，当前仅做宿主检查）。

---

## 4. 启动参数与默认行为

| 参数 | `#16` 有效值 | 来源 | 作用 |
| --- | --- | --- | --- |
| `vsync` / `vsync-fixed` | `120` / `1` | `board.toml` | 120 Hz 固定 VSync 目标 |
| `dpu-scanout` / `fb-gpu` / `fb-bgra` | `2` / `1` / `1` | `board.toml` | DPU 直接扫描输出与 GPU 帧缓冲 |
| `fb-logical-w` / `fb-logical-h` | `1284` / `2778` | `board.toml` | D64AP 逻辑分辨率 |
| `backlight` | `2` | `board.toml` | 12-bit DBV 背光与 EM-cycle 2s-dwell 去抖 |
| `nuwa-panel-hz` | **`120`**（非 122） | `PE_builtin_boot_args` | 锁定 Manual 120Hz DCS 序列；`121`=Auto 120–60Hz，`122`=亮度门控（DBV≤328 切 60Hz），均需显式覆写才启用 |
| `nuwa-te-sync` | `1` | `PE_builtin_boot_args` | DCS 成功后对 `INTF_TEAR_SYNC_CONFIG_VSYNC` 减半同步 |
| `gop-fence-missed-global` | `1` | `PE_builtin_boot_args` | 未命中单表面写入清单且存在未退休 GPU 工作时回退等待全局 fence |
| `wallpaper-freeze` | `1` | `board.toml` | 壁纸冻结兼容开关 |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-21 / `22G100` | `d1c2a75` / CI `50732677552` | 放大模式 `1125×2436` + 扫描输出 | `native_legacy_blit` 0/69、`backboardd` CPU `0.86%`、`nuwa-gpu-scanout` 挂接 `NativeGOPPresenter::waitSwap()` | 实机 spindump（历史开发与实机归档） | `#16`、LTPO 动态切频 |
| 2026-12-23 / `22G100` | `18f9068` | 控制中心亮度条拖动与提交 | 拖动顺滑，无滑块提交导致的 backboardd respring | 用户实测（`porting.toml` Batch21 finding） | EM-cycle 2s-dwell、`#16` |
| 2026-12-28 / Host | `6e93e6f` 前序 | 宿主门禁（`check-nuwa-backlight-host`、`check-nuwa-dpu9-host`、`nuwa_panel_vblank_host`、`check-gop-adreno-backport`） | 全绿 PASS | 宿主单测与补丁应用 | 非真机视觉与刷新率验证 |

---

## 6. 已知缺口、未适配项与风险

1. **LTPO 切换与 120fps 流畅度**：Batch24（EM-cycle 背光 2s-dwell 去抖）与 Batch25（GPU DCVS display-wake 热门限调整）尚缺 `#16` 实机帧间隔与卡顿复测。
2. **HDR / EDR / PQ 未适配**：`SupportsPQEOTF=false`，无 HBM (>2047 DBV) 路径。
3. **完整 DPU9 后端未接入**：多图层合成、UBWC 4.0（默认 `native_dpu9_ubwc_mode=0`）、10-bit/FP16 扫描未实现；`CA_DISABLE_DETACHED=1` 仍为必需绕过。
4. **壁纸卡死重启未定因**：见 [gpu-native-metal.md](gpu-native-metal.md) 与 [current-status.md](../status/current-status.md)，尚无证据把重启归因于背光或显示驱动单点。

---

### 6.1 原生息屏显示（AOD）实现 · 2026-12-30（宿主通过，待实机验证）

**已实现并接入系统状态机；宿主门禁通过，实机未验证。**

- 面板侧：`NuwaPanelCore.h` 新增从手机 Android DTBO（`m2_38_0c_0a_dsc_cmd`，`timing@wqhd_120hz_index_01`）逐字节复制的真 doze-LBM 表：`kDozeLbmEnter`（57 B，6 条 DCS，含 `51 07 0A` 过渡 DBV、`BB 31`/`F7 0F`/`53 24` 低功耗设置）与 `kDozeLbmExit`（141 B，13 条 DCS，即 `mi,mdss-dsi-doze-lbm-nolp-command`，退出并恢复 16-pulse EM），AOD 亮度 `kDozeLbmDbv = 0x14`（20，≈5 nit，来自 `mi,doze-lbm-dbv-level`）。这些表只在面板已唤醒时可用，与常规 60/120 Hz 时序表互不替代。
- 内核侧：`NuwaPanelProbe.cpp` 新增 `nuwa_panel_aod_enter()` / `nuwa_panel_aod_exit(restore)`（`gDsiLock` 串行、失败回退到退出表；AOD 期间忽略普通亮度写，真灭屏仍走 `0x51 0` + `0x28` + `0x10`）；`AppleARMBacklight.cpp` 解析启动参数 `nuwa-aod`（默认 1）与 `nuwa-aod-dbv`（默认 20），发布 `nuwa-aod-enabled`，新增 IOKit 属性 `fuxi-aod-state`（CBAODState 0..4）驱动进入/退出并保留/恢复 `gLastLit`。
- 用户侧：`patches/nativemetal/0002-…backlight.patch` 的 `NuwaIos18Compat.mm` 在 `nuwa-aod-enabled=1` 时把 `CBAODState.isAODSupported` / `CBAODModule.aodEnabled` 改为 YES，写入 BLSH 的 `com.apple.BacklightServices` 两个 override（`deviceSupportsAlwaysOnOverride`、`deviceSupportsAlwaysOnFlipbookOverride`）与 `CBSupportsAlwaysOnOverride`，并 hook `CBAODState setAODState:` / `setAODStateExternal:` 转发到 `fuxi-aod-state`；`nuwa-aod=0` 恢复旧的强制关闭行为。
- 尚未验证：iOS 18 的实际 AOD 状态机（BLSH `dsao`、SpringBoard 锁屏常显界面、1 Hz 刷新）、低功耗实际功耗、误唤醒、烧屏与温控策略；AOD 期间仍按 120 Hz 时序工作（未切 1/10 Hz timing 表）。宿主：`nuwa_panel_vblank_host` 215 项、`check-nuwa-backlight-host` 16951 项、`check-nativemetal-migration` 11 补丁均 PASS。
- 启用前仍须实测：AOD 进入/退出后 TE 与亮度恢复、触摸与正常唤醒、普通灭屏与平台深睡（无盖板模式的 `ShengSleep.cpp` 只允许电源键唤醒）、以及 5 nit 下的功耗与防烧屏。

## 7. 诊断观测项

- `BootLog` 行：`[nuwa refresh]`、`[swap rejected]`（由 `PE_builtin_boot_args` 中 `log-display=1` 开启）。
- `sysctl`：`hw.unixnu_dpu_ubwc_scanout`。

---

## 8. 实机验收标准与反例

- **通过条件**：同一素材下确认几何比例无拉伸、无丢列；分低/中/高亮度实测面板刷新率与呈现帧间隔；亮度条连续拖动、熄屏再亮屏及自动息屏恢复均无黑屏/闪烁/respring。
- **反例**：`vsync=120` 或 `nuwa-panel-hz=120` 参数存在不等于面板实际以 120Hz 呈现；单张静态截图不等于无卡顿或背光去抖生效。
