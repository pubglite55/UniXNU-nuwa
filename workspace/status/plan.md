# Xiaomi 13 Pro（`nuwa`，SM8550）iOS 18.6.2（`22G100` / D64AP）适配计划与执行状态

- **更新日期**：2026-12-16
- **目标设备**：Xiaomi 13 Pro（`nuwa`，SM8550），iOS 18.6.2 `22G100` / `iPhone14,3`（D64AP）；保留 `ios-27.0.1-24A446` 覆盖项
- **代码仓库**：`work/UniXNU-nuwa`，分支 `a-track-ios18`，本地与 `origin/a-track-ios18` HEAD `3941b14`（相机 Metal/CoreImage 崩溃修复；前序 `946c47c` deferred `__DATA_CONST`、`c93a4ad` → `df84daf` 已推送）
- **参考基线**：
  - `Mrioosts/UniXNU-fuxi`（`main` @ `6229f23`）
  - `crdroidandroid/android_device_xiaomi_nuwa`（`16.0`）及 `crdroidandroid/android_kernel_xiaomi_sm8550-devicetrees`
  - [小米平板 6S Pro（sheng）| UniXNU](https://unixnu.com/zh/devices/sheng)
  - 锁定 UniXNU 上游 `137740473de6ce9026484f69eb3c5d1703cf77ee`
- **当前约定**：
  - 本轮已完成半离线源码落盘、主机验证、提交推送 `c93a4ad` 与单次 CI 派发；**不操作实机 `3705933`**、**不刷机**、**不碰 `userdata` / 原始基线 / `84cb96e2`**。
  - 用户 Runner 要求：**08:00–21:00 UTC+8 全部使用 ARM runner**；当前 CI 使用 `runner=macos-26`（ARM64）。
  - Wi-Fi 5/6 保持冻结；B3-6（指纹/NFC/红外/蜂窝基带）不排期；不做 FairPlay 解密或 Apple ID/iCloud 认证绕过。
  - 3 个未跟踪蓝牙基线脚本（`scripts/check-bluetooth-22G100-sites.py`、`scripts/data/bluetooth-22G100-sites.json`、`scripts/test-bluetooth-22G100-sites.py`）保持原样未修改；仅在 `porting.toml` 登记归属。
  - 证据分级严格区分：**源码已落盘** / **主机验证** / **CI 待验证** / **实机待验证** / **未实现或冻结**。

---

## 0. 结论摘要

本轮针对未适配、缺失和不稳定项完成了以下工作（均已在 `work/UniXNU-nuwa` 提交并推送为 `c93a4ad`）：

1. **B2-1 8 GiB 内存窗口**：完成 `board.toml`、`dts/nuwa.dts`、`patches/xnu-11417/nuwa-8gib-bootstrap-tables.patch`、jetsam 下限及高位 Device-GRE 固件拷贝修复；用本地 stock DTB 解析确认了高位内存和 ADSP 保留区边界。
2. **B2-2 Metal 4B 对齐**：`unixnu-patches/0008` 已在 `412a179` 入库，本轮未改；仍待 CI 重编 `gpuaddon` / `trustcache` 与实机验证。
3. **B2-3 120 Hz LTPO**：新增 `nuwa-panel-hz=122` 亮度门限切换（Auto 120-60 Hz ↔ Manual 60 Hz）、TE VSync 恢复/减半、统计与 `[nuwa refresh]` 日志，`vsync=120`。
4. **B2-4 QcomIris VPU30**：完成 22G100 构建接线、`Sm8550VideoCc`/`Sm8550AppsSmmu` 编译、`VideoProbe`/`VideoToolboxProbe`/`IrisMedia`/`VtHost`/`VtParavirt` 接线、`NUWA_VIDEO` 桩隔离、`vpu30_4v.mbn` 提取与 `firmware_tools` staging；本地 `video_platform` 主机测试通过。
5. **B2-5 排错工具链**：保留 `412a179` 已有工具链；本轮将 `nuwa_flash_host`、`nuwa_camera_fill_host`、`sanitize-camera-d64.py --self-test`、`sheng_sleep_host`、`qrtr_host`、`qcom_adsp_host`、`video_platform` 纳入本地 pre-push 与 CI 门禁。
6. **B3-1 相机 Phase 1**：完成 `H13ISP.mediacapture` Mock HAL、`NuwaCameraFill.h`、D64 plist Path B1 消毒器、`build-camera-hal.py`、`AppleH13CamIn` 内核服务/探针、xnu 相机 HAL/D64 挂载补丁、UniXNU 0009 运行时 addon/trust 补丁，并解除 `cameracaptured` 的 launchd 禁用。**Phase 2 实拍链路未实现**；HAL 尚未在 Xcode 编译（本机 Windows 无 `xcrun`），待 CI 验证。
7. **B3-2 双 LED 手电筒**：完成 PM8550 双通道 torch 驱动（SPMI SID 1 PPID `0x1ee`）、`sysctl kern.nuwa_flash`（0–500 mA）、`nuwa-flash=1/2` 启动参数、构建/日志接线；`nuwa_flash_host` 45 项通过。
8. **B3-4 休眠唤醒**：确认源码链路（ArmCpu `platform-sleep=1` hook、`ShengSleep.cpp` 唤醒源、`sheng-platform-sleep.patch` 在 hook 存在时清除 `gSleepDisabledFlag`）；保留 `sleep-disabled=1` 作为安全门禁；`sheng_sleep_host` 472 项通过。实机验证待做。
9. **B3-3 ADSP 传感器**：**未实现**，仅完成现状分析；仍缺 QSH protobuf 通道与 iOS `IOHIDEventService` 驱动，详见 §4。
10. **稳定性修复**：8 GiB 高位窗口下 ADSP PIL / VPU carveout 位于 `gDramBase` 以下，已将 `AdspProbe.cpp`、`VideoProbe.cpp` 的固件写入改为对齐的 volatile 8 字节存储与零填充，避免 Device-GRE 上的 `bzero`/非对齐 `memcpy` 异常；修复 `QcomQmp.c` 的 `-Wimplicit-fallthrough` 告警；将 `firmware_tools` 移入 22G100 override，避免 24A446 构建被 VPU 固件步骤阻断。

**本地验证结果**：`python -B scripts/pre-push-check.py --base HEAD --unixnu ../../.tmp/UniXNU-13774047` **全部通过（最终复跑 24.58 s）**；`0009` 补丁在干净的 UniXNU `13774047` + `0001..0008` 上 `git apply --check`/`apply` 与 `py_compile` 通过；真实 D64 plist 消毒输出 10 个 plist、2 个修改、5 个 Path B1 override、1,069,614 字节；VPU 固件 staging 校验通过（2,306,664 字节）。**本轮无实机验证、无刷机**；提交 `c93a4ad` 已推送，CI 状态见 §1 与 §6。

---

## 1. 当前基线与实机状态

| 项目 | 状态 | 说明 |
|---|---|---|
| Git HEAD | `3941b14` | `a-track-ios18` 本地与 `origin/a-track-ios18` 均为 `3941b14`；在 `946c47c`（deferred `__DATA_CONST` 修复）上新增相机 Metal/CoreImage 修复：AdrenoMetal `0005..0008`、`board.toml` cameracaptured launchd env、XNU `zzzz` self-VM kobject grant |
| 历史 CI | `49554180570`（`f495a78`）曾打包成功并离线核验（prelink 0/0，曾实机启动）；`49720123563`（`df84daf`，`macos-26` ARM）prelink `5 unresolved / 338 stubbed`（flash-blocking）；`49720139651`（`df84daf`，`macos-15-intel`）离线核验通过但实机 boot-blocking；`946c47c` ARM `49734892484` 成功（Intel `49734862000` 已取消，均缺本轮相机修复）；`3941b14` 已单次派发 Intel `49742080468`（`macos-15-intel`）与 ARM `49742096643`（`macos-15`），待构建与离线核验 | 等 `3941b14` 构建并离线核验（重点验证 AdrenoMetal 0005-0008、XNU self-VM grant、launchd cameracaptured env、prelink 0/0）；新包刷机需用户明确“刷” |
| 实机 `3705933` | 已双槽刷入本地热修 `usb-df84daf-hotfix-armvm-flash`，已进入 iOS；当前 USB 断开 | `pymobiledevice3 usbmux list` 确认 `iPhone14,3 / iOS 18.6.2 (22G100)`；实机反馈相机 app 黑屏/崩溃，已拉取 `Camera`/`cameracaptured` 崩溃与 unified log 定位根因（见 §1.1）；Camera.app 图标在桌面第 2 页最后一个/Spotlight |
| 本轮新增/修改 | 见 §1.1 与 §5 文件清单 | 相机崩溃修复：`patches/adrenometal/0005..0008`、`board.toml` launchd env、`patches/xnu-11417/zzzz-sheng-ipados27-bringup.patch`、`porting.toml` |
| 构建入口 | `scripts/package.sh` / `.github/workflows/package.yml` | 单次 `workflow_dispatch`：`os=ios-18.6.2-22G100`、`init_data=false`；Intel 用 `runner=macos-15-intel`，ARM 用 `runner=macos-15`（ARM64/Xcode 16.4） |
| 实机约束 | 保持 | 不碰 `userdata`、不碰原始基线镜像、不碰 `84cb96e2`；刷机前需用户明确“刷”并完成 1 字节补丁与 FIPS HMAC 核验 |

---

## 1.1 相机黑屏/崩溃诊断与修复（2026-12-16，`3941b14`）

- **Camera 崩溃根因**：`Camera-2026-12-15-132732.ips` 显示 `EXC_CRASH SIGABRT`，`-[__NSPlaceholderArray initWithObjects:count:]` 收到 nil；CameraUI `+0x1dfa38` 调用 `+[NSArray arrayWithObjects:count:]`（count=1）前，`newBinaryArchiveWithDescriptor:error:` 因 `ShutterLiquid.metallib` 是 Mach-O/AIR 容器（`cf fa ed fe`，`__AIR_DATA`，非 AdrenoMetal `NMBAR002`）返回 nil，CameraUI 未判空直接 `@[archive]`。
- **cameracaptured 崩溃根因**：`cameracaptured-2026-12-15-132733.ips` 等显示 `SIGSEGV KERN_INVALID_ADDRESS 0x0`，线程 `com.apple.coremedia.precompilation`；CoreImage `+[CIKernel kernelWithString:fromMetalLibraryData:]` 在 PortraitFilters prewarm 反射拷贝时解引用空指针。`NBFunction` 缺少 `returnType`（返回 nil → dataType 0），且 `cameracaptured` 未禁用 CI Metal/SDOF prewarm。
- **黑屏原因**：13:39 Camera.app（pid 798）启动后存活，但 `cameracaptured` 未运行/未输出 HAL 日志，Camera 无设备可用导致黑屏；Camera.app 本身存在（`/Applications/Camera.app`，桌面第 2 页最后一个图标，也可通过 Spotlight 搜索）。
- **修复内容（`3941b14`，已推送 `origin/a-track-ios18`）**：
  1. `patches/adrenometal/0005-coreimage-nbfunction-metadata.patch`：`NBFunctionConstant -isRequired` 与 `NBFunction -returnType` 返回 `NBFunctionUnknownReturnType`（`dataType=0xffff`），让 CoreImage 反射解析干净失败并回退 CIKL。
  2. `patches/adrenometal/0006-binary-archive-empty-fallback.patch`：拒绝 `/ImageIO.framework/` HDR Metal archive；对 Mach-O/AIR 的 Apple `.metallib` 返回空 NMBAR archive（`FailOnBinaryArchiveMiss` 干净返回 nil，CameraUI 回退编译 `default.metallib`）。
  3. `patches/adrenometal/0007-imageio-hdr-library-reject.patch`：`newLibraryWithFile:` 拒绝 ImageIO HDR Metal library，避免缺 `MTLArgumentEncoder` 的崩溃。
  4. `patches/adrenometal/0008-shared-buffer-bytes-copy.patch`：Shared `newBufferWithBytes:` 直接 `memcpy`，避免 cameracaptured 沙盒 kobject filter 拒绝 `mach_vm_read_overwrite(mach_task_self())`。
  5. `board.toml`：`[payload.runtime.launchd_job_environment."com.apple.cameracaptured"]` 设置 `CI_ENABLE_METAL_GPU=0`、`CI_SKIP_PREWARMING_SDOF_RENDERING=1`。
  6. `patches/xnu-11417/zzzz-sheng-ipados27-bringup.patch`：为 self-task `mach_vm_*` RPC（4801/4808/4813/4815/4816/4821..4825）增加 kobject-filter `self_vm_grant`（对齐 fuxi）。
- **本地验证**：AdrenoMetal `0001..0008 + zz` 在干净 `bfb49d4e` 全部 `git apply` 通过；修改后的 `ipc_kobject.c` hunk 对干净 xnu-11417.140.69 `git apply --check` 通过；`python -B scripts/pre-push-check.py --base HEAD~1 --unixnu ../../.tmp/UniXNU-13774047` 全绿（127 补丁 / 219 Python / 宿主测试 / 13 区域，14.25s）；`porting.toml` 已更新。
- **CI**：Intel [`49742080468`](https://github.com/pubglite55/UniXNU-nuwa/actions/runs/49742080468)（`macos-15-intel`）与 ARM [`49742096643`](https://github.com/pubglite55/UniXNU-nuwa/actions/runs/49742096643)（`macos-15`）已派发；待构建、离线核验后再由用户明确“刷”。

---

## 2. 功能与硬件适配矩阵

状态口径：`source` = 源码已落盘；`host-verified` = 本机主机测试通过；`CI pending` = 待 CI 编译/打包；`device pending` = 待实机；`planned` = 未实现；`frozen` = 冻结；`out_of_scope` = 不排期。

| 编号 | 模块 | 本轮完成内容 | 涉及关键文件 | 本地证据 | 当前状态 |
|---|---|---|---|---|---|
| B1-1 | 电源与手持温控 | 已有 `412a179` 的 `ThermalPolicy`/`ThermalLevel`、去 `gpu-dcvs-min=8`、`edge-prime-cpu=7`、`cpufreq-boost=1`；本轮未改 | `package/ThermalPolicy.h`, `ThermalLevel.{h,cpp}`, `CpuFreqProbe.cpp`, `GpuPowerProbe.cpp`, `board.toml` | `thermal_policy_host`、`thermallevel_host`、`thermal_host` 通过 | `host-verified` / 实机历史已验部分功能，新包待验 |
| B1-2 | WCD9385 主麦录音 | 已有 `audio=5`、AMIC1/ADC1 路由与双 CS35L41 扬声器；本轮未改 | `package/AudioProbe.cpp`, `board.toml` | 既有音频主机测试通过；历史实机主麦与双扬声器正常 | `device-verified`（历史基线） |
| B1-3 | PM8550B 线性马达 | 已有 130 Hz、2200 mV 驱动与 `/product/haptics` ADT；用户反馈 2200 mV 手感刚好 | `package/NuwaHapticsCore.h`, `NuwaHapticsProbe.cpp`, `ShengAudioService.cpp`, `hal/ShengAudioPlugIn.c` | `nuwa_haptics_host` 69 项通过；实机 2200 mV 手感已反馈 | `device-verified`（2200 mV 手感） |
| B1-4 | 背光与自动锁定 | 已有 `AppleARMBacklight.cpp`、12-bit DBV、`nuwa-dim-factor`；本轮配合 LTPO 门限 | `package/AppleARMBacklight.cpp`, `NuwaPanelCore.h` | 主机 pre-push 通过；新 LTPO 逻辑待实机 | `host-verified` / 实机待验 |
| B2-1 | 8 GiB 内存窗口 | `board.toml`：`dram_size=owned_memory_size=0x200000000`、`payload.size_mib=185`、`jetsam-min-mb=128`；`dts/nuwa.dts`：`reg=<0x8 0xc0004000 0x2 0x00000000>`；新增 `nuwa-8gib-bootstrap-tables.patch`（`BOOTSTRAP_TABLE_SIZE=ARM_PGBYTES*34`）；ADSP/VPU Device-GRE 拷贝修复 | `board.toml`, `dts/nuwa.dts`, `patches/xnu-11417/nuwa-8gib-bootstrap-tables.patch`, `patches/xnu-11417/series`, `package/AdspProbe.cpp`, `package/VideoProbe.cpp`, `package/BootWatchdogPolicy.c` | stock DTB 解析确认 `adspslpi-region@9ea00000` size `0x4880000`、`gpio-reserved-ranges=<32 8>`；补丁 hunk 与 `native-4k-bootstrap-capacity.patch` 上下文对齐；`git apply --stat`/pre-push 通过；dtc 本地缺失跳过 | `source` / `CI pending` / `device pending` |
| B2-2 | Metal 4B 对齐 | `unixnu-patches/0008` 已在 `412a179` 入库；本轮未改 | `unixnu-patches/0008-nuwa-ios18-metal-buffer-4b-alignment.patch` | 历史主机 `cargo test memory::plan::tests` 49/49（见 porting.toml）；本轮无新验证 | `host-verified` / `CI pending` / `device pending` |
| B2-3 | 120 Hz LTPO | `NuwaPanelCore.h` 增加 `kManual60` 与 `kPeakRefreshDbvThreshold=328`（80 nit）；`NuwaPanelProbe.cpp` 增加 `nuwa-panel-hz=122` 在 `nuwa_panel_level()` 中按亮度切换 Auto120/Manual60，恢复/减半 `INTF_TEAR_SYNC_CONFIG_VSYNC`，记录 `stats[24..27]`；`BootLog.c` 输出 `[nuwa refresh]`；`BootWatchdogPolicy.c` 内置 `nuwa-panel-hz=122 nuwa-te-sync=1`；`board.toml` `vsync=120` | `package/NuwaPanelCore.h`, `package/NuwaPanelProbe.cpp`, `package/BootLog.c`, `package/BootWatchdogPolicy.c`, `board.toml` | pre-push 通过；`check-boot-watchdog-policy.py` 通过；无实机面板验证 | `source` / `host-verified`（静态/策略） / `CI pending` / `device pending` |
| B2-4 | QcomIris VPU30 硬件视频解码 | `build-nuwa-legacy-display-27.py` 为 22G100 接入 QcomIris 构建、`Sm8550VideoCc`/`Sm8550AppsSmmu`、`VideoProbe`/`VideoToolboxProbe`/`IrisMedia`/`VtHost`/`VtParavirt` 与 `VtParavirt.late.o`；`NuwaStage1Stubs.cpp` 用 `#ifndef NUWA_VIDEO` 屏蔽冲突桩；`package.yml` 增加 `extract-files.py --section Video`；`board.toml` 22G100 override 增加 `firmware_tools=["scripts/stage-video-firmware.py"]` | `scripts/build-nuwa-legacy-display-27.py`, `package/NuwaStage1Stubs.cpp`, `package/VideoProbe.cpp`, `.github/workflows/package.yml`, `board.toml`, `scripts/stage-video-firmware.py` | `video_platform` 主机测试通过；`stage-video-firmware.py` 校验 `vpu30_4v.mbn`（2,306,664 B，SHA-256 `56c41b7b...`，prefix `firmware/qcom/sm8550/sheng`）；archive nm 符号检查已写入构建脚本（待 CI 执行） | `source` / `host-verified`（video_platform + staging） / `CI pending` / `device pending` |
| B2-5 | 排错工具链 | 保留 `412a179` 的 `fuxi-logdump.m`、`symbolicate.yml`、`pre-push-check.py`；本轮 pre-push/CI 增加 flash/camera/sleep/qrtr/adsp/video 测试；`BootLog.c` 增加 `[flash]`、`[camera]`、`[nuwa refresh]` | `package/fuxi-logdump.m`, `scripts/pre-push-check.py`, `.github/workflows/package.yml`, `package/BootLog.c` | pre-push 全绿；`fuxi-logdump` 串口采集待新 CI/实机 | `host-verified` / `CI pending` / `device pending` |
| B3-1 | 相机 Phase 1（H13ISP Mock HAL） | 新增 `camera/NuwaIspCapture.m`（arm64e `H13ISP.mediacapture`，导出 `H13ISPCaptureDeviceCreate`/`ISPCaptureDeviceCreate`，Front `0x0514` 白帧 4032×3024，Back `0x0703` 蓝帧 4224×3024，D64 12+14 格式表）；`camera/NuwaCameraFill.h`；`camera/vcp_hevc.cfg`；`scripts/sanitize-camera-d64.py`（Path B1 消毒）；`scripts/build-camera-hal.py`（编译/校验 Mach-O/codesign/stage）；`package/NuwaCameraService.cpp` + `NuwaCameraProbe.cpp`（发布 `AppleH13CamIn`，默认 `camera=1`）；`patches/xnu-11417/nuwa-camera-d64-mount.patch`（挂载 MediaCapture/D64）；`unixnu-patches/0009-nuwa-camera-runtime-addon.patch`（运行时 addon 目录与 trust bundle）；`BootWatchdogPolicy.c` 解除 `cameracaptured` 禁用 | `camera/*`, `scripts/sanitize-camera-d64.py`, `scripts/build-camera-hal.py`, `package/NuwaCameraService.cpp`, `package/NuwaCameraProbe.cpp`, `package/LegacyDisplayProbe.cpp`, `patches/xnu-11417/nuwa-camera-d64-mount.patch`, `unixnu-patches/0009-nuwa-camera-runtime-addon.patch`, `package/BootWatchdogPolicy.c`, `board.toml` | 真实 D64 plist 消毒通过（10 plist、2 修改、5 Path B1 override、1,069,614 B）；`nuwa_camera_fill_host` 通过；`0009` 在干净 UniXNU+0001..0008 应用通过；`nuwa-camera-d64-mount.patch` 上下文对齐到 audio 补丁之后（`-7887,7`）；**ObjC HAL 未在本地编译（无 Xcode）** | `source` / `host-verified`（辅助代码/脚本） / `CI pending`（HAL 编译/签名/mount） / `device pending`；Phase 2 未实现 |
| B3-2 | 双 LED 手电筒 | 新增 `package/NuwaFlashCore.h`、`NuwaFlashProbe.cpp`（PM8550 4 通道 LED，SPMI SID 1 PPID `0x1ee`，双通道 5 mA IRES，torch clamp 49，`kern.nuwa_flash` 0–500 mA，`nuwa-flash=1/2`）；接入 `build-nuwa-legacy-display-27.py`、`LegacyDisplayProbe.cpp`、`BootLog.c`、pre-push/CI | `package/NuwaFlashCore.h`, `package/NuwaFlashProbe.cpp`, `package/tests/nuwa_flash_host.c`, `package/LegacyDisplayProbe.cpp`, `package/BootLog.c`, `scripts/build-nuwa-legacy-display-27.py` | `nuwa_flash_host` 45 项通过（修复 `torch_ma` uint8→uint16 溢出后）；pre-push 通过 | `source` / `host-verified` / `CI pending` / `device pending` |
| B3-3 | ADSP 传感器（QSH/SEE） | **未实现**；现有 `ShengQrtr.c`/`QcomQrtr.c` 仅能定位 `msm/adsp/sensor_pd` 域，尚无 QSH protobuf 通道、采样配置、校准或 iOS `IOHIDEventService` 传感器驱动 | `package/ShengQrtr.c`, `package/QcomQrtr.c`, `package/tests/qrtr_host.c`（仅定位/路由测试） | `qrtr_host` 41 项通过（服务定位器，不代表传感器数据通路） | `planned` |
| B3-4 | 完整休眠唤醒 | 源码链路已核对：`board.toml` `platform-sleep=1`；ArmCpu 在 `platform-sleep=1` 且 PSCI method 可解析时安装 `arm64_platform_sleep_hook`；`ShengSleep.cpp` 注册 lid/power 唤醒源；`sheng-platform-sleep.patch` 在 hook 非空时清除 `gSleepDisabledFlag`；保留 ADT `sleep-disabled=1` 作为安全门禁。`sheng_sleep_host.c` 修正为 nuwa stock DTB `gpio-reserved-ranges=<32 8>` | `package/ShengSleep.cpp`, `package/ShengSleep.h`, `package/tests/sheng_sleep_host.c`, `package/ButtonProbe.cpp`, `patches/xnu-11417/sheng-platform-sleep.patch`, `board.toml` | `sheng_sleep_host` 472 项通过；stock DTB GPIO 保留区解析确认 `<32 8>`；**无实机休眠/唤醒验证** | `source` / `host-verified` / `CI pending` / `device pending` |
| B3-5 | Wi-Fi 5/6 与控制面重构 | **严格冻结**；本轮未改网络/固件 | `package/WifiNet.cpp`, `drivers/Ath12kWifi` | 仅保留既有 host 测试；不新增改动 | `frozen` |
| B3-6 | 指纹/NFC/红外/蜂窝基带 | **不排期**（Apple SEP/SE/iOS 框架限制） | — | — | `out_of_scope` |

---

## 3. 本轮逐项实现说明

### 3.1 B2-1 8 GiB 内存窗口与高位 Device-GRE 修复

- **配置与 DTS**
  - `board.toml`：`[payload].size_mib=185`、`dram_size="0x200000000"`、`[payload.adt].owned_memory_size="0x200000000"`；`kernel_args` 保持 `<1000 B`（实测 base 972 B、`xnu-usb-debug` 998 B、`xnu-ids` 983 B、iOS 27 override 971 B）。
  - `dts/nuwa.dts`：`memory@80000000 { reg = <0x8 0xc0004000 0x2 0x00000000>; }`，窗口 8 GiB，结束于 `0xac0004000`，在 stock 动态保留区前留约 1 GiB 余量。
  - `patches/xnu-11417/nuwa-8gib-bootstrap-tables.patch`：将 native 4 KiB 分支 `BOOTSTRAP_TABLE_SIZE` 从 `ARM_PGBYTES * 16` 提升到 `ARM_PGBYTES * 34`（与 16 GiB headroom 匹配），hunk 头 `@@ -117,9 +117,10 @@` 已按 `native-4k-bootstrap-capacity.patch` 应用后的行号校正。
- **保留区核对**（本地 stock `refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb` 解析）：
  - `adspslpi-region@9ea00000` size `0x4880000`（`0x9ea00000..0xa3080000`）。
  - `gpio-reserved-ranges = <32 8>`（pinctrl@f100000），与 `ShengSleep.h` 的 32..39 安全引脚范围一致，比 sheng 的 `<36 4>` 更严格。
- **稳定性修复**
  - 8 GiB 高位窗口启用后，`gDramBase=0x8c0004000`，ADSP PIL 区（`0x9ea00000..`）与 VPU carveout（`0x9bb00000..0x9c200000`）均低于 `gDramBase`，映射为 Device-GRE。
  - `package/AdspProbe.cpp` 与 `package/VideoProbe.cpp` 新增 `copyToDevice()`：按 8 字节对齐使用 `volatile uint64_t` 写入，尾部逐字节；零填充同样使用 volatile 8 字节循环，替代 `memcpy`/`bzero`（DC ZVA 在 Device-GRE 上非法）。
- **状态**：源码已落盘；本地 `git apply --stat`、pre-push、stock DTB 解析通过；**dtc 未安装未编译 DTB；CI 与实机待验证**。

### 3.2 B2-2 Metal 4B 对齐

- `unixnu-patches/0008-nuwa-ios18-metal-buffer-4b-alignment.patch` 已在 `412a179` 入库，本轮无改动。
- 历史证据：0001..0008 在锁定 UniXNU `13774047` 应用通过；`cargo test -p metal2vulkan --lib memory::plan::tests` 49/49。`NativeAdrenoMetal` 属于 `gpuaddon` + `trustcache` 签名产物，必须经 CI 重编后实机验证。

### 3.3 B2-3 120 Hz LTPO

- `package/NuwaPanelCore.h`：
  - 新增 `kManual60` 序列（来自 `dsi-panel-m2-38-0c-0a-dsc-cmd.dtsi` 的 `timing@wqhd_60hz_index_00`，Manual 60 Hz）。
  - 新增 `kPeakRefreshDbvThreshold = 328`（80 nit，来自 `mi,panel-1920pwm-dbv-threshold = <328>`）与 `wantsPeakRefresh(level) { return level > 328; }`。
- `package/NuwaPanelProbe.cpp`：
  - `nuwa-panel-hz=122`：要求 `vsync >= 120`，否则降级为只读 survey（mode 1）；启动发送 `kFixTe120` + `kAuto120`；`nuwa_panel_level()` 首次进入记录 DBV，当亮度跨越 328 时在 Auto120 与 Manual60 间切换，成功时更新 `stats[24]`（120/60）、`stats[25]`（切换次数）；`stats[2]==1`（TE sync）时在 120 Hz 模式减半 `SYNC_CONFIG_VSYNC`、切回 60 Hz 时恢复基准值 `stats[15]`。
  - `stats[24..27]` 记录 active refresh / switches / last DBV / threshold。
- `package/BootLog.c`：新增 `[nuwa refresh] hz=... switches=... dbv=... thresh=...`。
- `package/BootWatchdogPolicy.c`：内置 `nuwa-panel-hz=122 nuwa-te-sync=1 vm_compressor=2 jetsam-min-mb=128`。
- `board.toml`：22G100 与 iOS 27 override 的 `vsync` 均改为 `120`。
- **风险**：未实机验证 DCS 切换时序、低亮度闪烁、TE 同步与功耗；若面板/驱动对 60 Hz 切换有兼容性问题，可通过 `camera=0` 之外的 `nuwa-panel-hz=1` 诊断模式隔离。

### 3.4 B2-4 QcomIris VPU30

- `scripts/build-nuwa-legacy-display-27.py`（仅 `BUILD == '22G100'`）：
  - 调用 `scripts/build-qcom-iris.py` 编译 QcomIris C 部分（IrisMedia / VtHost / VtParavirt 等），编译 `Sm8550VideoCc.c`、`Sm8550AppsSmmu.c`，编译 `VideoProbe.cpp`、`VideoToolboxProbe.cpp`，并用 `llvm-objcopy` 生成 `VtParavirt.late.o`（移除 `__mod_init_func` 并全局化 `__GLOBAL__sub_I_VtParavirt.cpp`）。
  - `NuwaStage1Stubs.cpp` 使用 `-DNUWA_VIDEO=1`，屏蔽重复的 `vt_*`/`sheng_video_probe`/`native_video_fw_*`/`vt_host_trace` 桩；24A446 构建不定义该宏，保留原桩。
  - archive 符号检查新增 `_sheng_video_probe`、`_qcom_iris_video_publish`、`_vt_paravirt_attach`、`_nuwa_camera_probe`、`_nuwa_camera_service_start`。
  - `sources` 清单加入 QcomIris/视频/相机源文件，用于构建报告哈希。
- 固件：
  - `board.toml` 将 `firmware_tools = ["scripts/stage-video-firmware.py"]` 放入 `ios-18.6.2-22G100` 的 `payload.runtime` override（避免 24A446 构建因缺少 VPU 固件而失败）。
  - `.github/workflows/package.yml` 在 22G100 增加 `python3 scripts/extract-files.py --section Video`。
  - 本地运行 `stage-video-firmware.py` 成功：文件 `firmware/qcom/sm8550/sheng/vpu30_4v.mbn`，2,306,664 字节，SHA-256 `56c41b7b28694d261af67db40fa64a6f7076709171876fcc3abf0ce411506edb`，`firmware_prefix`/`directory` 均为 `firmware/qcom/sm8550/sheng`，`hardware_verified=false`。
- **主机验证**：`package/tests/video_platform.c` 对 `Sm8550VideoCc` 与 `Sm8550AppsSmmu` 的寄存器模型测试通过（`video clocks ... ok`、`apps SMMU ... ok`）。
- **待验证**：CI 中实际编译 QcomIris + archive nm 检查、`22G100` VideoToolbox paravirt 协议与 `__DATA`/`__TEXT` 余量、实机硬件解码。

### 3.5 B2-5 排错工具链与门禁

- 保留 `package/fuxi-logdump.m`（`scripts/build-wifi-userspace.py` ios18 编译签名，仅 `qcom-usb-debug=1` 启用）、`.github/workflows/symbolicate.yml`。
- `scripts/pre-push-check.py` 新增：
  - `nuwa_flash_host`（`-I package`）
  - `nuwa_camera_fill_host`（`-I camera`）
  - `sanitize-camera-d64.py --self-test`
  - `sheng_sleep_host`、`qrtr_host` + `QcomQrtr.c`、`qcom_adsp_host` + `QcomMdt/QcomSmem/QcomSmp2p/QcomGlink/QcomQmp/QcomRpmh.c`
  - 若本地存在 `UniXNU-sm8550-common/kits/Sm8550Platform`，追加 `video_platform` 编译测试
- `.github/workflows/package.yml` 同步上述主机测试（`xcrun clang -fsanitize=address,undefined`），并在 22G100 打包后增加 `python3 scripts/check-video-platform.py --tree "$built/tree"`。
- `package/QcomQmp.c`：将无法被 GCC 识别的 fallthrough 注释改为 `/* fall through */`，消除 `-Wimplicit-fallthrough` `-Werror` 失败。
- **待验证**：`fuxi-logdump` 与新增日志行（`[nuwa refresh]`、`[flash]`、`[camera]`）需新 CI 包 + 实机串口采集。

### 3.6 B3-1 相机 Phase 1

1. **D64 plist 消毒**
   - `scripts/sanitize-camera-d64.py`：实现 `without_isp_features`、`apply_path_b1`、`audit_sanitized`、`sanitize_dir`、`self_test`；对真实 `.tmp/cam-d64/D64` 10 个 plist 运行结果：`PASS: sanitized 10 D64 plists (2 modified, 5 Path B1 overrides, 1069614 bytes)`，输出包含 `CameraSetup.plist` 与 `AVCaptureSession.plist`。
2. **HAL 源码**
   - `camera/NuwaIspCapture.m`：2,655 行，arm64e PAC vtable（CoreMedia/CMCapture 22G100 diversity），`H13ISPCaptureDeviceCreate` 与兼容别名 `ISPCaptureDeviceCreate`，Front sensor `0x0514`（白帧 4032×3024）、Back `0x0703`（蓝帧 4224×3024），D64 Back 12 / Front 14 格式表，VCPHEVC 软件编码钩子，`BWGraph` commit 错误日志。已清理 Fuxi/V57/4896/0x0914/0x0904 残留。
   - `camera/NuwaCameraFill.h`：纯 C 像素填充/格式转换辅助；`package/tests/nuwa_camera_fill_host.c` 主机测试通过。
   - `camera/vcp_hevc.cfg`：VCPHEVC 配置文件。
3. **HAL 构建脚本**
   - `scripts/build-camera-hal.py OUTPUT_DIR ios18 --os-root MOUNT`：在挂载的 22G100 OS 镜像中定位 `CMCapture.framework/D64`，消毒到 `D64/`，以 `arm64e-apple-ios18.0` 编译 `H13ISP.mediacapture`，校验 Mach-O（magic `0xfeedfacf`、cputype `0x100000c`、subtype `2`）与导出符号 `_H13ISPCaptureDeviceCreate`/`_ISPCaptureDeviceCreate`，`codesign` 4 KiB page 并读取 CDHash，复制 `vcp_hevc.cfg`，写 `report.json`（`directories: {"camera/MediaCapture": "MediaCapture", "camera/D64": "D64"}`）。
4. **内核服务与挂载**
   - `package/NuwaCameraService.cpp`：定义 `AppleH13CamIn : IOService`，`startCamera()` 设置 `NativeSandboxGrantProcess=cameracaptured,mediaserverd`、`NuwaCameraPhase=1-mock-d64`，在 `/arm-io` 下发布 `isp` 节点（`camera-front=1`、`camera-rear=1`、`device_type=isp`），`registerService()`；成功启动后释放本地引用。
   - `package/NuwaCameraProbe.cpp`：`nuwa_camera_probe()`，读取 boot arg `camera`（默认 1），`OSMetaClass::preModLoad` → `nuwa_camera_service_static_init()` → `postModLoad` → `nuwa_camera_service_start()`；失败状态写入 `native_camera_service[0..1]`。
   - `package/LegacyDisplayProbe.cpp`：weak 调用 `nuwa_camera_probe()`；`BootLog.c` 输出 `[camera] st=... post=...`。
   - `patches/xnu-11417/nuwa-camera-d64-mount.patch`：在 `native_gpu_addon_prepare()` 的 audio mount 之后、`wifi_xpc` 之前插入 camera 逻辑（`camera` boot arg 默认开启）：若 `/System/Library/MediaCapture` 存在，将 `/private/var/ngpu/camera/MediaCapture` union-mount 到 `/System/Library/MediaCapture`，否则将 `/private/var/ngpu/camera` union-mount 到 `/System/Library`；随后将 `/private/var/ngpu/camera/D64` union-mount 到 `/System/Library/PrivateFrameworks/CMCapture.framework/D64`；打印 `camera: hal mount stage ...` 与 `camera: d64 plist mount stage ...`。
   - `unixnu-patches/0009-nuwa-camera-runtime-addon.patch`：在 `scripts/build-boot-runtime.py` 的 bluetooth 之后、appleid 之前加入 `camera_report` 处理：用 `os_mount(request['os_image'])` 挂载 OS 镜像后调用 `camera_tool --os-root mount`，校验 `directories` 相对路径，`addon-add-dir.py` 合并到 addon，写出 `camera-service.json`；在 trust 条件与 bundle 名称中加入 `camera_report` / `camera-owner-trust.bundle`。`scripts/unixnu/runtime.py` 两处条件加入 `spec.get('camera_tool')`，确保准备 `os_image`。
   - `package/BootWatchdogPolicy.c`：移除 `disable-jobs=com.apple.cameracaptured`，使 `cameracaptured` 能随 HAL 启动；更新注释。
5. **待验证/未完成**
   - **本地未编译** `NuwaIspCapture.m`（Windows 无 Xcode）；CI 必须验证 `xcrun clang -Wall -Wextra -Werror` 是否通过、`codesign` CDHash、trustcache 加入、mount 日志。
   - **Phase 2 未实现**：真实 SM8550 CCI/CSIPHY/CSID/IFE 采集链路（前摄 OV32C、后主摄 IMX989、超广角/长焦）仍需后续驱动工作；当前仅为 Mock 白/蓝帧。

### 3.7 B3-2 双 LED 手电筒

- `package/NuwaFlashCore.h`：PM8550 4 通道 flash LED 寄存器核心（REVISION/TYPE/SUBTYPE、STATUS1/2/3、TIMER/ITARGET/MODULE_EN/IRESOLUTION/STROBE/CHAN_EN/THERM/TORCH_CLAMP），`nuwa_flash_probe_and_init` 校验 `type=0x18`、`subtype=0x07` 并写 torch clamp 49；`nuwa_flash_torch_set` 按双通道 5 mA IRES、无安全定时器、SW strobe 流程开关；`torch_ma` 为 `uint16_t`。
- `package/NuwaFlashProbe.cpp`：映射 SPMI arbiter v7（core `0xc400000`、cnfg `0xc42d000`、obsrvr `0xc440000`、chnls `0xc500000`，EE 0），查找 SID 1 PPID `0x1ee` 的 APID 与 owner；18 s 延迟线程（与 haptics 相同初始化窗口）探测并注册 `sysctl kern.nuwa_flash`（0=关，1..500 mA）；支持 `nuwa-flash=0` 禁用、`1` 默认初始化、`2` 开机 500 ms 测试脉冲；导出 `nuwa_flash_torch_set/off`。
- 接线：`build-nuwa-legacy-display-27.py` 编译并归档 `NuwaFlashProbe.o`；`LegacyDisplayProbe.cpp` weak 调用；`BootLog.c` 输出 `[flash]` 行；`package/tests/nuwa_flash_host.c` 45 项通过。
- **待验证**：实机 SPMI 权限/owner、双 LED 亮度与温控、`sysctl` 写入；未实机验证。

### 3.8 B3-3 ADSP 传感器（未实现）

- 现状：`package/ShengQrtr.c` + `QcomQrtr.c` 已实现 QRTR IPC 路由与服务定位器（`qrtr_host` 41 项通过），可定位 `msm/adsp/sensor_pd`（instance 74）；但这只是控制面发现，**没有** QSH/SEE 传感器数据协议、采样率/校准配置、ADSP PD 传感器服务端加载，也没有 iOS `IOHIDEventService`（加速度计/陀螺仪/ALS/距离）驱动。
- 结论：B3-3 保持 `planned`。下一步需要：
  1. 从 `crdroid` / 高通 ADSP 固件与 `sensors.qcom` 提取 QSH protobuf 服务定义与 sensor list/calibration 消息；
  2. 在 `ShengQrtr.c` 上增加 sensor PD 启动与 QSH 通道；
  3. 实现内核 `IOHIDEventService`（加速度/陀螺仪/ALS/距离）并接入 iOS 自动旋屏/自动亮度；
  4. 主机测试覆盖协议编解码，再实机验证。
- 本轮未伪造传感器数据，也未添加无法验证的占位驱动。

### 3.9 B3-4 完整休眠唤醒

- 源码核对结论：
  - `board.toml`：`platform-sleep=1`；ADT 仍保留 `sleep-disabled=1`。
  - 锁定 `ArmCpu@5f370269`：当 `platform-sleep=1` 且 `/psci` method 可解析时安装 `arm64_platform_sleep_hook = &armcpuPlatformSleep`。
  - `package/ShengSleep.cpp`：通过 `armcpu_sleep_register` 注册 lid（TLMM GPIO 171）与 power（PMK8550 PON bit 7）唤醒源；`sheng_sleep_host.c` 覆盖 TLMM 保留区、TE/VSYNC 逻辑与电源键吞键。
  - `patches/xnu-11417/sheng-platform-sleep.patch`：在 `IOPMrootDomain::dispatchPowerEvent` 中，当 `gSleepDisabledFlag && arm64_platform_sleep_hook != NULL` 且 `platform-sleep=1` 时清除 `gSleepDisabledFlag`（打印 `PMRD: sleep enabled by platform-sleep`）；`ml_arm_sleep` 调用 hook。
- 修正：`sheng_sleep_host.c` 原先按 sheng 的 `<36 4>` 期望 GPIO 35 可用，与 nuwa stock DTB `<32 8>` 冲突；已按 nuwa 实际保留区 32..39 修正并通过 472 项检查。
- 保留 `sleep-disabled=1` 的原因：作为未实机验证前的安全门禁；hook 安装后由补丁解除。实机需验证息屏降频、电源键/lid 唤醒、外设（Wi-Fi/BT/GPU/DSI/Touch）恢复。

### 3.10 B3-5 / B3-6 边界

- **B3-5 Wi-Fi 5 GHz / Wi-Fi 6 / 6 GHz / WPA3**：保持冻结；本轮未改 Wi-Fi 代码或固件。历史问题（5 GHz 扫描、WPA3、吞吐）需用户明确解冻后另开专项。
- **B3-6 指纹 / NFC / 红外 / 蜂窝基带**：受 Apple SEP/SE/iOS 框架限制，不排期，仅保留 `crdroid` 硬件记录。
- **已知受阻/未通过项**：
  - Apple 账户/iCloud 最终登录：HTTP 400 `reason=3005`，不做中继/认证绕过；
  - 第三方 FairPlay 加密应用启动：`cryptid=1` 失败，需合法未加密包；
  - AirDrop：缺 `awdl0`/AWDL；
  - App Store 完整下载到启动链路、蓝牙 A2DP/HID、Wi-Fi 2.4 GHz 完整性能尚未验收。

---

## 4. 本地验证记录（2026-12-16）

### 4.1 完整 pre-push 门禁

命令：

```powershell
Set-Location 'work/UniXNU-nuwa'
python -B scripts/pre-push-check.py --base HEAD --unixnu ../../.tmp/UniXNU-13774047
```

结果：**ALL PRE-PUSH CHECKS PASSED in 24.02s**：

- 配置：`kernel_args=972/1000 B`，11 条 ios18 `text_fixups`，firmware manifest 与 HAL plist 有效。
- 补丁：126 个补丁（含新增 8 GiB、camera mount、UniXNU 0009）全部 `git apply --stat` 通过，`git diff --check` 通过。
- Python：219 个脚本 `py_compile` + AST 未定义名/CI 陷阱审计通过。
- DTB：本机未安装 `dtc`，**WARN 跳过**（需 CI `dtc` 验证 `dts/nuwa.dts`）。
- 主机 C/C++ 测试全部通过：
  - `thermal_policy_host`
  - `thermallevel_host`
  - `thermal_host`
  - `nuwa_haptics_host`（69 checks）
  - `nuwa_flash_host`（45 checks）
  - `sheng_sleep_host`（472 checks）
  - `qrtr_host`（41 checks）
  - `qcom_adsp_host`（4184 checks）
  - `nuwa_camera_fill_host`
  - `anisetted_http_host`
  - `wifi_scan_host`
  - `TouchBoardTests`
  - `AudioI2cDiagTests`
  - `video_platform`（video clocks + apps SMMU 寄存器模型）
  - `check-battery-host.py`（5779 checks）
  - `sanitize-camera-d64.py --self-test`（2 plist、2 modified、4 Path B1 overrides）
- 符号/源码卫生：`package/` 源码引用与 `printf`/`IOLog` 参数 ≤ 32 检查通过。
- `porting-record.py check --base HEAD`：13 个结构化区域通过；另用 `check_changes` 模拟全部 35 个变更文件，所有 owner 的 findings/evidence 更新检查通过。

### 4.2 额外专项验证

| 检查 | 命令/方法 | 结果 |
|---|---|---|
| UniXNU 0009 补丁 | 干净 `.tmp/UniXNU-13774047` 拷贝上应用 `0001..0008`，再 `git apply --check/apply 0009`，`py_compile` 两个修改文件 | 通过；补丁已由 UTF-16/CRLF 修正为 UTF-8/LF（4,702 字节） |
| D64 plist 消毒 | `python scripts/sanitize-camera-d64.py --source ../../.tmp/cam-d64/D64 --output <tmp>` | 10 plist、2 modified、5 Path B1 overrides、1,069,614 字节；输出含 `CameraSetup.plist`、`AVCaptureSession.plist` |
| VPU 固件 staging | `python scripts/stage-video-firmware.py <tmp>` | 通过；`firmware/qcom/sm8550/sheng/vpu30_4v.mbn`，2,306,664 B，SHA-256 `56c41b7b28694d261af67db40fa64a6f7076709171876fcc3abf0ce411506edb` |
| Watchdog 策略 | `python scripts/check-boot-watchdog-policy.py --work-dir <tmp> --cc gcc --no-sanitize` | 通过；移除 `cameracaptured` 禁用后策略内容/权限/错误路径测试通过 |
| stock DTB 核对 | Python FDT 解析 `refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb` | `gpio-reserved-ranges=(32,8)`；`adspslpi-region` size `0x4880000` |
| 补丁行号/上下文 | 解析 `nuwa-audio-hal-nonunion.patch` 计算 post-audio 行号；核对 `native-4k-bootstrap-capacity.patch` post 行号 | camera hunk `-7887,7` 精确匹配；8 GiB hunk 已从 `-118` 修正为 `-117` |
| board 参数预算 | `tomllib` 解析 `board.toml` | base 972 B、`xnu-usb-debug` 998 B、`xnu-ids` 983 B、ios27 971 B（均 <1000 B） |

### 4.3 本轮明确未验证项

- **未触发 CI**（按要求留到明天一次性构建）。
- **未安装 `dtc`**：`dts/nuwa.dts` 未在本地编译成 DTB。
- **无 Xcode / `xcrun`**：`camera/NuwaIspCapture.m` 未在本地编译、未本地 `codesign`；`scripts/build-camera-hal.py` 仅通过 Python 语法/AST 检查，未执行编译分支。
- **无实机操作**：未刷机、未操作 `3705933`、未采集 SHLOG。
- `NuwaFlashProbe.cpp`、`NuwaCameraService.cpp`、`NuwaCameraProbe.cpp`、`NuwaPanelProbe.cpp` 等内核 C++ 依赖 macOS SDK/XNU 头，未在 Windows 本地编译；由 CI 验证。

---

## 5. 变更文件清单

### 5.1 已修改（`git status` 显示 M）

- `.github/workflows/package.yml`：新增 flash/camera/sleep/qrtr/adsp 主机测试、VPU 固件提取步骤、`check-video-platform.py` 打包后检查。
- `board.toml`：8 GiB（`dram_size`/`owned_memory_size`）、`size_mib=185`、`vsync=120`、`firmware_tools` 移入 ios18 override、`camera_tool`/`camera_target`。
- `dts/nuwa.dts`：高位 8 GiB memory 窗口。
- `package/AdspProbe.cpp`、`package/VideoProbe.cpp`：Device-GRE 对齐 volatile 拷贝/零填充。
- `package/BootLog.c`：`[nuwa refresh]`、`[flash]`、`[camera]` 行与弱符号声明。
- `package/BootWatchdogPolicy.c`：内置 `nuwa-panel-hz=122 nuwa-te-sync=1 vm_compressor=2 jetsam-min-mb=128`；移除 `disable-jobs=com.apple.cameracaptured`；更新注释。
- `package/LegacyDisplayProbe.cpp`：weak 调用 `nuwa_flash_probe`、`nuwa_camera_probe`。
- `package/NuwaPanelCore.h`、`package/NuwaPanelProbe.cpp`：120 Hz LTPO 亮度门限切换、Manual60、TE 同步恢复/减半、stats[24..27]。
- `package/NuwaStage1Stubs.cpp`：`#ifndef NUWA_VIDEO` 屏蔽视频冲突桩。
- `package/QcomQmp.c`：修正 fallthrough 注释以通过 `-Werror`。
- `package/tests/qrtr_host.c`：初始化 `req`/`ans`，消除 `-Wmaybe-uninitialized`。
- `package/tests/sheng_sleep_host.c`：按 nuwa stock DTB `<32 8>` 修正保留 GPIO 断言。
- `patches/xnu-11417/series`：加入 `nuwa-8gib-bootstrap-tables.patch`、`nuwa-camera-d64-mount.patch`（LF）。
- `porting.toml`：补全新文件路径归属与 2026-12-16 findings。
- `scripts/build-nuwa-legacy-display-27.py`：flash 编译/归档；22G100 QcomIris/VideoToolbox/相机服务接线；`NUWA_VIDEO`；archive nm 检查；sources 哈希。
- `scripts/pre-push-check.py`：新增主机测试与 camera sanitizer 自测。

### 5.2 新增（未跟踪）

- `camera/NuwaIspCapture.m`、`camera/NuwaCameraFill.h`、`camera/vcp_hevc.cfg`
- `package/NuwaCameraProbe.cpp`、`package/NuwaCameraService.cpp`
- `package/NuwaFlashCore.h`、`package/NuwaFlashProbe.cpp`
- `package/tests/nuwa_camera_fill_host.c`、`package/tests/nuwa_flash_host.c`
- `patches/xnu-11417/nuwa-8gib-bootstrap-tables.patch`
- `patches/xnu-11417/nuwa-camera-d64-mount.patch`
- `scripts/build-camera-hal.py`、`scripts/sanitize-camera-d64.py`
- `unixnu-patches/0009-nuwa-camera-runtime-addon.patch`
- 保持未动的 3 个蓝牙基线脚本：`scripts/check-bluetooth-22G100-sites.py`、`scripts/data/bluetooth-22G100-sites.json`、`scripts/test-bluetooth-22G100-sites.py`

---

## 6. CI 与离线核验计划

### 6.1 触发前检查（本地）

1. 确认工作区改动已整理并提交（建议提交信息包含 `[skip ci]`，随后用单次 `workflow_dispatch` 触发构建，避免 push 自动重复触发；3 个未跟踪蓝牙基线脚本按约定保持不提交/不修改，除非用户另行决定）。
2. 在提交后的同一版本上再运行一次：

```powershell
Set-Location 'work/UniXNU-nuwa'
python -B scripts/pre-push-check.py --base HEAD~1 --unixnu ../../.tmp/UniXNU-13774047
```

3. 检查 `.cache/firmware/qcom/sm8550/sheng/vpu30_4v.mbn` 是否仍在本地（CI 会重新运行 `scripts/extract-files.py --section Video`，本地缓存不随仓库提交）。

### 6.2 单次 `workflow_dispatch`

- Workflow：`.github/workflows/package.yml`
- 输入：
  - `os`: `ios-18.6.2-22G100`
  - `init_data`: `false`（复用已保存的 `data.dbr` seed；确保缓存未过期）
  - `runner`: `macos-26`（ARM64；用户要求 08:00–21:00 UTC+8 全部 ARM 构建；不改变其他输入）
  - `usb_debug`: `false`（除非需要默认 USB CDC-ACM 串口）
  - `absinthe_relay`: 空
- 必须存在的 secret：`UNIXNU_UNIQUE_CHIP_ID`（8 hex）。
- 只触发一次；用单个 `gh run watch` 跟踪，不重复 dispatch。

### 6.3 CI 应通过的阶段（重点观察）

1. **设备补丁与 host 测试**：ShengUfs/QcomDwc3/Ath12kWifi 补丁；新增 `nuwa_flash_host`、`nuwa_camera_fill_host`、`sanitize-camera-d64 --self-test`、`sheng_sleep_host`、`qrtr_host`、`qcom_adsp_host`；既有音频/热/电池/Wi-Fi/蓝牙测试。
2. **UniXNU 补丁**：`unixnu-patches/0001..0009` 全部 `git apply`；`scripts/build-boot-runtime.py` 与 `scripts/unixnu/runtime.py` 通过 `py_compile`。
3. **VPU 固件**：`extract-files.py --section Video` 下载/校验 `vpu30_4v.mbn`；runtime 构建时 `stage-video-firmware.py` 将 `firmware/qcom/sm8550/sheng/vpu30_4v.mbn` 加入 Data addon。
4. **Camera HAL**：runtime 构建调用 `scripts/build-camera-hal.py`：
   - 从挂载的 22G100 OS 镜像读取 D64 plist 并消毒；
   - `xcrun clang -target arm64e-apple-ios18.0 -fobjc-arc -Wall -Wextra -Werror` 编译 `H13ISP.mediacapture`；
   - 校验导出符号与 Mach-O 头，`codesign` 4 KiB page，记录 CDHash；
   - 将 `camera/MediaCapture/H13ISP.mediacapture`、`camera/vcp_hevc.cfg`、`camera/D64/*.plist` 合并进 `gpuaddon.bin`，写 `camera-service.json`，并将 CDHash 加入 `camera-owner-trust.bundle`。
5. **内核构建**：`xnu-11417` 系列应用（含 `nuwa-8gib-bootstrap-tables.patch`、`nuwa-camera-d64-mount.patch`）；`build-nuwa-legacy-display-27.py` 编译 QcomIris/VideoToolbox/相机服务/flash；archive nm 符号检查通过；`dtc` 编译 `dts/nuwa.dts`。
6. **打包与预链接**：`prelink.log` 零未解析引用、零桩函数；`boot.img`、`payload.img`、`kernel.macho`、`package.manifest.json` 上传；`check-video-platform.py --tree "$built/tree"` 通过。
7. **注意**：若 camera HAL 编译报 `-Werror` 告警或 D64 plist 路径找不到，优先从 CI 日志修正 `build-camera-hal.py`/`NuwaIspCapture.m`；若 `vpu30_4v.mbn` 下载失败，检查 `proprietary-files.txt` 的 Video 条目与网络镜像。

### 6.4 CI 完成后离线核验（下载到 `downloads/`）

1. 下载 `images-ios-18.6.2-22G100` 与 `logs-ios-18.6.2-22G100` 工件。
2. 检查 `prelink.log`：0 unresolved、0 stub。
3. 检查 `gpuaddon.bin` 内容：
   - `camera/MediaCapture/H13ISP.mediacapture`
   - `camera/MediaCapture/vcp_hevc.cfg`
   - `camera/D64/CameraSetup.plist`、`AVCaptureSession.plist` 等 10 个 plist
   - `firmware/qcom/sm8550/sheng/vpu30_4v.mbn`
   - `NativeAdrenoMetal.bundle` 等原有 GPU 资源未丢失
4. 检查 `camera-service.json`（CDHash、plist 统计、directories）与 `camera-owner-trust.bundle` 是否包含 `H13ISP.mediacapture` CDHash。
5. 检查 `kernel.macho` 中 `AppleH13CamIn` 服务/`H13ISP` 挂载补丁与 `BOOTSTRAP_TABLE_SIZE` 编译产物；确认 `payload.img` 尺寸符合 185 MiB 配置与 192 MiB 分区上限。
6. 确认 `data.dbr` 缓存未被超限淘汰（保护 seed 缓存）。

### 6.5 实机验证计划（仅在用户明确“刷”后执行）

刷机前置门禁（沿用工作区约定）：

- 先经用户明确“刷”；
- 离线确认 `prelink` 零未解析/零 stub；
- 按 `scripts/prepare-usb-flash.py` 完成 `0x32189c4` 1 字节补丁与 FIPS HMAC 核验；
- 双槽 `Writing ... OKAY` 后才 `set_active a` 与 `reboot`；
- 绝不挂载/格式化/擦除/写入 `userdata`，不碰原始基线与 `84cb96e2`。

实机观察项与日志关键字：

| 项目 | 实机验证内容 | 预期日志/接口 |
|---|---|---|
| 8 GiB 内存 | 启动后可用内存/Jetsam 限额、RamBlock/VM 统计、无高位保留区冲突 | `vm_compressor=2`、`jetsam-min-mb=128`、无 ADSP/VPU PIL 写入异常 |
| 120 Hz LTPO | 高亮/低亮切换、`stats[24..27]`、TE 周期、低亮度闪烁与功耗 | `[nuwa refresh] hz=... switches=... dbv=... thresh=328`、`[nuwa te]` |
| QcomIris VPU30 | `vpu30_4v.mbn` 加载、VPU SMMU/时钟、VideoToolbox 硬解/软解回退 | `[video]`/`vt_*` 统计、`video_probe` 状态 |
| 相机 Phase 1 | `AppleH13CamIn` 发布、HAL/D64 挂载、`cameracaptured` 启动、Camera.app 预览（前白/后蓝） | `[camera] st=... post=...`、`camera: hal mount stage ...`、`camera: d64 plist mount stage ...` |
| 手电筒 | `kern.nuwa_flash` 0→500→0 mA、`nuwa-flash=2` 开机脉冲 | `[flash] st=2 apid=... owner=0 ...`、`[nuwa-flash]` |
| 休眠唤醒 | 电源键/息屏/唤醒、平台 sleep hook、外设恢复 | `PMRD: sleep enabled by platform-sleep`、`[sleep]` 统计 |
| 回归项 | 主麦/双扬声器、2200 mV 马达、触摸/按键、GPU/Metal 4B、USB 调试日志 | 既有日志行与 `fuxi-logdump` 串口输出 |

---

## 7. 风险、未完成项与下一步优先级

### 7.1 本轮风险

1. **Camera HAL 未本地编译**：`NuwaIspCapture.m` 与 `NuwaCameraService.cpp` 依赖 Xcode/iOS SDK 与 XNU 头，CI 可能暴露 `-Werror` 或 API 差异；这是明天 CI 的首要观察点。
2. **Camera xnu 挂载补丁**：`nuwa-camera-d64-mount.patch` 只做了行号/上下文静态核对，未在真实 `xnu-11417` 源树上 `git apply`（本地无 xnu-11417 完整源码）；CI 的 `apply device and OS profile patches` 会直接验证。若 hunk 偏移，按 audio 补丁后的实际上下文微调。
3. **8 GiB 高位 DRAM**：`dts/nuwa.dts` 与 `board.toml` 已按 fuxi/stock DTB 边界设置，但 `dtc` 未在本地编译；实机需确认高位窗口不撞动态保留区，且 ADSP/VPU Device-GRE 拷贝路径正常。
4. **120 Hz LTPO**：DCS 切换与 TE 同步未实机验证；若低亮度切换导致闪烁或黑屏，可先通过 `nuwa-panel-hz=1` 只读模式或回退 `vsync=60` 隔离。
5. **休眠唤醒**：保留 `sleep-disabled=1` 安全门禁；实机验证前不要假设深度休眠稳定。
6. **固件工具作用域**：`firmware_tools` 已仅放在 22G100 override，避免 24A446 构建因缺少 VPU 固件失败；若后续给 24A446 启用视频，需要同步增加对应 override 与提取步骤。
7. **porting.toml**：已补充路径与 2026-12-16 findings；提交后若运行 `porting-record.py check --base <parent>`，所有变更文件 owner 的 findings/evidence 已覆盖（本地模拟 35 个文件通过）。

### 7.2 明确未完成/阻塞

- **B3-3 ADSP 传感器**：`planned`，未实现；需 QSH 协议与 `IOHIDEventService` 驱动。
- **B3-1 相机 Phase 2**：未实现；当前仅 Phase 1 Mock 白/蓝帧。
- **B2-2 / B2-3 / B2-4 / B3-1 / B3-2 / B3-4**：均待 CI 编译/打包与实机验证，不能仅凭主机测试宣称功能完成。
- **受阻项**：Apple ID/iCloud 登录（HTTP 400 `reason=3005`）、FairPlay 加密应用（`cryptid=1`）、AirDrop（缺 `awdl0`/AWDL）、App Store 完整下载链路、蓝牙 A2DP/HID、Wi-Fi 2.4 GHz 完整性能。
- **冻结/不排期**：B3-5 Wi-Fi 5/6（冻结）；B3-6 指纹/NFC/红外/蜂窝（`out_of_scope`）。

### 7.3 明天之后建议顺序

1. 单次 CI 构建 → 下载工件 → 离线核验 `prelink.log`、`gpuaddon.bin`、`camera-service.json`、trust bundle、VPU 固件。
2. 若 CI 全绿，按刷机门禁刷入 `3705933`，依次验证：启动/8 GiB 内存 → LTPO/背光 → 手电筒 → 相机 Phase 1 → VideoToolbox → 休眠唤醒 → 音频/马达/触摸回归。
3. 根据实机日志修复相机 HAL/挂载与 LTPO 参数。
4. 启动 B3-3 传感器协议调研与 B3-1 Phase 2 摄像头驱动（优先前摄 OV32C，与 fuxi 同拓扑）。
5. Wi-Fi 5/6 仅在用户明确解冻后另开专项，先采 SHLOG 再动代码。

---

## 8. 关键文件索引

- 配置与 DTS：`work/UniXNU-nuwa/board.toml`、`work/UniXNU-nuwa/dts/nuwa.dts`
- 内核补丁：`work/UniXNU-nuwa/patches/xnu-11417/series`、`nuwa-8gib-bootstrap-tables.patch`、`nuwa-camera-d64-mount.patch`
- UniXNU 补丁：`work/UniXNU-nuwa/unixnu-patches/0009-nuwa-camera-runtime-addon.patch`
- 构建脚本：`work/UniXNU-nuwa/scripts/build-nuwa-legacy-display-27.py`、`scripts/build-camera-hal.py`、`scripts/sanitize-camera-d64.py`、`scripts/stage-video-firmware.py`
- 门禁与 CI：`work/UniXNU-nuwa/scripts/pre-push-check.py`、`.github/workflows/package.yml`
- 显示/背光：`package/NuwaPanelCore.h`、`NuwaPanelProbe.cpp`、`AppleARMBacklight.cpp`、`LegacyDisplayProbe.cpp`
- 手电筒：`package/NuwaFlashCore.h`、`NuwaFlashProbe.cpp`、`package/tests/nuwa_flash_host.c`
- 相机：`camera/NuwaIspCapture.m`、`camera/NuwaCameraFill.h`、`camera/vcp_hevc.cfg`、`package/NuwaCameraService.cpp`、`NuwaCameraProbe.cpp`、`package/tests/nuwa_camera_fill_host.c`
- 视频：`package/VideoProbe.cpp`、`VideoToolboxProbe.cpp`、`drivers/QcomIris/**`、`package/NuwaStage1Stubs.cpp`
- 内存/ADSP：`package/AdspProbe.cpp`、`package/QcomQmp.c`、`package/ShengSleep.h`、`package/tests/sheng_sleep_host.c`
- 记录：`work/UniXNU-nuwa/porting.toml`、`NOTES.md`、`HANDOFF-2026-12-15-NUWA-STATUS.md`、`WORKSHEET-2026-12-15-NUWA-UNADAPTED.md`
