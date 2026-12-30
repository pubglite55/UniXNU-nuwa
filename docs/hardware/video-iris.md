<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 硬件视频编解码子系统（QcomIris VPU30）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| QcomIris VPU30 平台驱动与 `vpu30_4v.mbn` 固件暂存 | 是（默认开启，`sheng-video=0` 可关） | 是（`video_platform`、`stage-video-firmware`、`nuwa_mm_rails_host`） | 是（含 `-DQCOM_IRIS_ENABLE_ENCODER=1`） | 是 | **从未实机验收** | 无实机硬解/编码播放与帧数验收 |
| `VideoToolbox` 半虚拟化编解码桥（`VtHost`/`VtParavirt`） | 是 | 是（`vt_host_policy_host`） | 是 | 是 | **从未实机验收** | 12-21 `d1c2a75` 抖音可见软件/应用内 `ByteVC2_dec`，**不代表 VPU30 硬件会话工作** |

---

## 2. 硬件规格、总线、供电与共享资源

- **硬件与固件**：SM8550 Iris VPU30 硬件视频引擎；固件 `qcom/sm8550/sheng/vpu30_4v.mbn`（`2,306,664 B`，SHA-256 `56c41b7b28694d261af67db40fa64a6f7076709171876fcc3abf0ce411506edb`，源自 `sheng-firmware` `2c1e2729`），运行时暂存路径 `/private/var/ngpu/firmware/qcom/sm8550/sheng/vpu30_4v.mbn`。
- **8 GiB 高位窗口适配**：VPU30 carveout 位于 `gDramBase` 以下的 Device-GRE 区域，`VideoProbe.cpp` 已改为对齐 volatile 8 字节写入与清零，避免非对齐 `memcpy`/`bzero` 异常。
- **共享多媒体电源轨（`package/NuwaMmRails.h`）**：`VideoProbe.cpp` 拥有 `nuwa_mm_rail_get/put()` 实现，通过 `AppsSmmuLock` 串行化 APPS_RSC TCS 2，与 `QcomCamera` 共享 `mmcx.lvl` / `mxc.lvl` / `MM1`（`0x60000001u`）；最后客户端释放仅关 `MM1`，保持 `MMCX/MXC` 维持显示输出。
- **SMMU 与时钟**：编译链包含 `kits/Sm8550Platform/{Sm8550VideoCc.c,Sm8550AppsSmmu.c}`。

---

## 3. 代码入口与构建接线

- **全部编入 `#16` 内核（`scripts/build-nuwa-legacy-display-27.py`，定义 `-DNUWA_VIDEO=1 -DQCOM_IRIS_ENABLE_ENCODER=1 -DQCOM_IRIS_HEAP_TABLES=1`）**：
  - `drivers/QcomIris/`（`scripts/build-qcom-iris.py` + `kernel/{IrisMedia.cpp,VtHost.cpp,VtParavirt.cpp}`，其中 `VtParavirt` 以 `.late.o` 延迟注册）。
  - `package/VideoProbe.cpp`、`package/VideoToolboxProbe.cpp`、`package/NuwaMmRails.h`。
  - XNU 补丁：`patches/xnu-11417/nuwa-iris-vt-kobj.patch`（移植自 `UniXNU-fuxi` P0/P1）。
  - 固件暂存：`board.toml` `[os_overrides."ios-18.6.2-22G100".payload.runtime] firmware_tools` 包含 `scripts/stage-video-firmware.py`。
  - 归档强制校验符号：`_sheng_video_probe`、`_qcom_iris_video_publish`、`_vt_paravirt_attach`。

---

## 4. 启动参数与默认行为

| 参数 | `#16` 有效值 | 来源 | 说明 |
| --- | --- | --- | --- |
| `sheng-video` | **默认 `1`（开启）** | `VideoProbe.cpp:747–748` | 传入 `sheng-video=0` 关闭 VPU 探针并让 VideoToolbox 回落自有编解码器（**默认值不证明硬解在运行**） |
| `log-video` | `1` | `PE_builtin_boot_args` | 打开 `v.core.debug_level = 1\|2\|8` 与 BootLog `[video]` 行 |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-20–28 / Host | `6e93e6f` 前序 | `video_platform`、`vt_host_policy_host`、`nuwa_mm_rails_host`、`stage-video-firmware.py` | 固件校验、编码器 `-12903` 守卫、MM 轨引用计数与构建接线均 PASS | 宿主单测（`porting.toml`） | **无实机 VPU 启动、硬解或编码验证** |
| 2026-12-29 / `22G100` | `6e93e6f` / Bitrise `#16` | arm64e 编译与符号校验 | 编入 `kernel.macho` 且 `prelink` 0/0 | `build-nuwa-legacy-display-27.py`、`#16` `prelink.log` | 无实机验证 |

---

## 6. 已知缺口与风险

1. **零实机视频硬解/编码验收**：尚未确认 VPU30 固件在 nuwa 真机完成加载认证、尚未确认 H.264/HEVC 真实硬解会话建立与出帧。
2. **固件来源**：当前沿用 `sheng/vpu30_4v.mbn`，需在实机确认签名/PAS 认证是否完全兼容 nuwa。
3. **与相机并发电源轨切换**：`NuwaMmRails` 引用计数在相机 + 录像/视频播放同时启停时的实机表现未测试。

---

## 7. 诊断观测项

- `BootLog` 行：`[video]`（由 `log-video=1` 启用）。
- 内核跟踪数组：`vt_host_trace[8][112]`、`native_video_fw_error[6][200]`、`native_video_fw_text[4][100]`、`vt_paravirt_*`。

---

## 8. 实机验收标准与反例

- **通过条件**：分别播放标准 H.264 / HEVC（1080p 与 4K）视频并录制短视频，确认 `[video]` / `vt_host_trace` 记录真实 VPU 硬件会话建立、解码/编码帧计数递增、画面无花屏/偏色、CPU 占用明显低于纯软解，且与相机交替开关不触发黑屏或 MM 轨错误。
- **反例**：视频能播放（如应用内置软解 `ByteVC2_dec`）或 `sheng-video` 默认开启均**不能**证明 QcomIris VPU30 硬件编解码生效。
