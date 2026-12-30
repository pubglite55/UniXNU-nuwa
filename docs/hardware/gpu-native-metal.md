<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# GPU（Adreno 740 / NativeMetal）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| Adreno 740 核心驱动 + `NativeMetal` 主渲染路径 | 是 | 是（`check-nativemetal-migration`、`check-gpu-power-host` 111 项） | 是 | 是 | **未验证** | 22G100 历史版本完成桌面、Settings、App Store、抖音等渲染 |
| YCbCr 420 swizzle（`0007`）与 `mtlFmt=500/501` 阴影转换（`0006`） | 是 | 是（`pm4_a740_test` + `YCBCR_SWIZ_HOST_TEST` + `ycbcr420_to_rgba8_rect`） | 是 | 是 | **未验证** | `#13` 实机曾观察到商店图片偏色与抖音实况图变紫；修复后待复测 |
| 全 Poster 进程 XR10→BGRA8 回退（`0002`） | 是 | 是（`check-nativemetal-migration` + Bitrise `verify_nuwa_poster` 路径） | 是 | 是 | **未验证** | `#12` 刷入后用户仍反馈添加壁纸卡死重启，根因未闭环 |
| GPU DCVS / IFPC / LLCC 功耗与温控策略 | 是 | 是（`gpu_dcvs_policy`、`gpu_llcc`、`gpu_ifpc`、`GpuPowerBoardTests`） | 是 | 是 | **未验证** | 12-23 前基本运行；Batch25/fuxi 温控滑移与 `display-wake=2` 待实测 |
| 偶发全宽洋红横带根治 | **未解决（暂搁置）** | — | — | — | **未通过（开放）** | 12-23 `2868920` 实测 `gop-fence-missed-global=1` + `gpu-coherent=0` 仍复现，用户要求暂缓 |

---

## 2. 硬件规格、总线、供电与共享资源

- **GPU**：Qualcomm Adreno 740（SM8550），配套 GMU（`gmu_gen70200.bin`）、SQE（`a740_sqe.fw`）与 ZAP（当前使用 `sheng` 签名 `a740_zap.mbn`，nuwa 原厂 ZAP 尚未替换）。
- **频率档位（`package/GpuDcvsPolicy.h`）**：8 档 OPP 表 `sheng_gpu_mhz[1..8] = {220, 295, 348, 401, 475, 550, 615, 680} MHz`；`SHENG_GPU_POLL_WINDOW_NS = 50 ms`；温控降温门限默认 `95 °C`（`hyst = 5 °C`，`90..95 °C` 斜坡）；已合入 500 ms 降档温控滑移（升档 1..2 需连续 2 采样，>=3 立即响应）。
- **SMMU 与内存池**：`ArmSmmu4K`（`caa70b01`）+ `GpuMemoryPool.cpp`；物理保留区由 `NuwaModemReserved.h` 显式避让 MPSS / IPA / RMTFS（约 32.6 MiB FDT#2 + stock MPSS）。
- **一致性策略**：当前 `PE_builtin_boot_args` 设 `gpu-coherent=0`（同时关闭 OwnedCoherent / RO import coherent / ImportRwCoherent），`patches/adreno740/0001-default-import-rw-coherent-off.patch` 默认关闭 `importRwCoherentEnabled`。

---

## 3. 代码入口与构建接线

- **当前实际启用的主路径**：`board.toml` `[payload.runtime]` 固定 `gpu_backend = "native"`、`gpu_addon = true`、`[components]` 仅包含 `NativeMetal`（已移除旧 `AdrenoMetal` 别名）。
  - 注：`board.toml` `kernel_args` 中仍保留 `tu-autotune=0`、`m2v-inline=0`（旧 Turnip / `metal2vulkan` 参数遗留），以及仓库内保留的 `patches/adrenometal/0001–0012`、`unixnu-patches/0008-nuwa-ios18-metal-buffer-4b-alignment.patch`；在当前 `gpu_backend = "native"` 下，渲染主插件为 **`NativeAdrenoMetalV2`**。
- **`patches/nativemetal/` 补丁栈（基于 `NativeMetal@7b8620cb`，共 7 补丁）**：
  1. `0001-ios18-publish-marker-sdk-and-runtime-compat.patch`：iOS 18 marker 与 SDK 兼容。
  2. `0002-nuwa-ios18-backboardd-quartzcore-and-backlight.patch`：CoreBrightness 亮度钩子；将所有名称含 `"Poster"` 的 iOS 18 Poster 进程在 `CAMetalLayer -setPixelFormat:`、`MTKView -setColorPixelFormat:`、`newTextureWithDescriptor:`、`newRenderPSO` 上回退 XR10→BGRA8（不改动外部 IOSurface、相册、相机、抖音、SpringBoard、backboardd）。
  3. `0003-air-to-nir-legacy-store-old-and-inline-inttoptr-sampler.patch`：AIR→NIR 兼容修复。
  4. `0004-ios18-camera-photos-xr10-and-compressed-fixes.patch`：相机与相册 XR10/压缩纹理兼容。
  5. `0005-nil-texture-diagnostics.patch`：提高 `nm_v2_oslog_err` 上限至 2048，按 `(reason, mtlFmt, fourCC)` 限流诊断 `nil` 纹理分配失败。
  6. `0006-ios18-ycbcr500-rgba-shadow.patch`：对非 `Tungsten`/`PhotosUICore`/`nmv2_objc_runtime_test` 的 `mtlFmt=500/501`（`'420f'`/`'420v'`）IOSurface 分配 64B 对齐 RGBA8 阴影 BO，按 BT.601/BT.709/BT.2020 定点 NV12→RGBA8 转换（针对抖音实况图变紫）。
  7. `0007-ios18-ycbcr-420-swizzle-and-520-srgb.patch`：为 `NM_FMT_YCBCR_420V`/`420F`/`P010` 补齐 `[Z, X, Y, ONE]` 硬件 swizzle（匹配 CoreImage `_ci_gbra` 与 Mesa `fd6_view.cc`），并将 22G100 `MTLPixelFormatYCBCR8_420_2P_sRGB`（`520` / `0x208`）纳入映射（针对 App Store 图片绿青/品红偏色）。
- **内核电源与调度接线**：`package/GpuPowerProbe.cpp`、`package/GpuDcvsPolicy.h`、`package/GpuIfpc.h`、`package/GpuLlcc.h`、`package/GpuPowerBoard.h` 均编译入 `libNativeLegacyDisplay.late.a`。

---

## 4. 启动参数与默认行为

| 参数 | `#16` 有效值 | 来源 | 作用 |
| --- | --- | --- | --- |
| `gpu-power` / `gpu-metal` / `gpu-dcvs` / `gpu-addon` | `9` / `1` / `1` / `1` | `board.toml` | 开启 GPU 电源管理、Metal、DCVS 与 runtime addon |
| `gpu-owned-coherent` | `1`（但被内置 `gpu-coherent=0` 总控覆盖） | `board.toml` / `PE_builtin` | `PE_builtin` 设 `gpu-coherent=0`（注意命令行未写 `gpu-coherent=`，故内置 `0` 生效） |
| `gpu-dcvs-min` / `gpu-dcvs-active-min` | `1` / `2` | `PE_builtin_boot_args` | 空闲最低档 OPP 1（220 MHz）、活跃最低档 OPP 2（295 MHz） |
| `gpu-dcvs-display-wake` | **`2`**（`ALWAYS`） | `PE_builtin_boot_args` | iOS 交互帧始终启用 display-wait 升频（SpringBoard/Safari/WebKit 直接提交 Metal） |
| `log-gpu` | `1` | `board.toml` | Metal 插件直接读取原始 `kern.bootargs` 中的 `log-gpu` |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-21 / `22G100` | `d1c2a75` / CI `50732677552` | `NativeAdrenoMetalV2` 运行抖音与桌面 | 正常渲染，零 Turnip/m2v 依赖，`ByteVC2_dec` 存活 | 实机日志（历史开发与实机归档） | 后续 `0005`–`0007`、`#16` |
| 2026-12-23 / `22G100` | `2868920` / CI `51243178534` | 锁屏/切应用/卡顿触发洋红横带 A/B | `gop-fence-missed-global=1` + `gpu-coherent=0` 后仍偶发洋红横带 | 用户实测（历史开发与实机归档） | 暂搁置，未根治 |
| 2026-12-28 / Host | `f593950` / `82484d1` | `0007` YCbCr 420 swizzle C++20 单测 + 7 补丁迁移门禁 | `420V/420F/P010` 默认 `[Z,X,Y,1]` + GBRA `[X,Y,Z,1]` PASS | 宿主单测（历史开发与实机归档） | 实机 App Store 与抖音同页色彩复测 |

---

## 6. 已知缺口与风险

1. **商店图片偏色（`0007`）与抖音实况图（`0006`）待复测**：须在 `#16` 上对照同一页面/素材确认。
2. **添加壁纸卡死重启未闭环**：`#12` 扩大 Poster XR10 回退后未证明解决；需区分 Poster 扩展崩溃、SpringBoard/backboardd 重载与内核硬重启（须抓取 `kern.unixnu_prev_log`）。
3. **洋红横带暂搁置**：保持独立开放项，不与 YCbCr 偏色混淆。
4. **固件来源**：`a740_zap.mbn` 仍为 `sheng` 签名版本。

---

## 7. 诊断观测项

- `NativeAdrenoMetalV2` 统一日志：`nmv2-niltex`、`nmv2-pass-emit`、`nmv2-ycbcr500-rgba`。
- `BootLog` / `sysctl`：重启前日志通过 `unixnu-shd` 执行 `sysctl -b64 kern.unixnu_prev_log` 导出完整 `SHLOG001`。

---

## 8. 实机验收标准与反例

- **通过条件**：同素材复测 App Store 图标/横幅与抖音实况图色彩还原正常；添加/切换多款壁纸不卡死、不重启；连续高负载渲染记录 GPU 频率、温度与帧稳态。
- **反例**：宿主 `pm4_a740_test` 通过或 App Store 可下载应用不代表图片色彩修复；Poster 扩展加载不代表壁纸切换不重启。
