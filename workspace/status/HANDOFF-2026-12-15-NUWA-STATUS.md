# nuwa 交接文档：当前状态（2026-12-16 00:03 UTC+8）

- 目标：Xiaomi 13 Pro（`nuwa`，SM8550）运行 iOS 18.6.2（`22G100`，D64AP / `iPhone14,3`）
- 仓库：`c:\Users\L1872\Desktop\nuwa ios\work\UniXNU-nuwa`
- 分支：`a-track-ios18`
- 本地 HEAD / 远端 `origin/a-track-ios18`：`a568d8b8917b517f1e6cb39a8cbd10d15068bd01`（`a568d8b`）
- 目标设备：Fastboot 序列号 `3705933`（UDID `e648dcd996c0f3fd1bddd4dc25ce54fd2555a0f0`；不触碰 `84cb96e2`）
- 先读：[NOTES.md](NOTES.md) 顶部、[WORKSHEET-2026-12-15-NUWA-UNADAPTED.md](WORKSHEET-2026-12-15-NUWA-UNADAPTED.md)、[plan.md](plan.md)

## 一句话结论

`a568d8b` 已推送；基于 `f495a78` 的 CI `49554180570` 已于 2026-12-15 23:16 UTC+8 **构建成功**（`package` step 30 success），产物待下载离线核验。实机 `3705933` 仍停在 `1241e0c` 的 2200 mV 热补丁 `local-fix-haptics-2200mv`；本地还有一批未提交的 B2-5/背光/GPU/QcomIris 改进，待本地复核提交和 CI 验证。

## 关键状态

### 1. Git 与 CI

- `a-track-ios18` 最近提交：
  - `a568d8b`：新增 `unixnu-patches/0008-nuwa-ios18-metal-buffer-4b-alignment.patch`（B2-2，iOS 18 隔离 `metal2vulkan-nuwa-ios18` 检出、非 threadgroup `Root::Param` 4B 对齐上限）；**尚未触发 CI**。
  - `f495a78`：PM8550B 马达 `2200 mV` 实时流/直驱 + `3600 mV` 短击，`[skip ci]`。
  - `a57162a`、`586c204`、`cbbe455`、`1241e0c`。
- **CI 49554180570**（[链接](https://github.com/pubglite55/UniXNU-nuwa/actions/runs/49554180570)）：`headSha=f495a78`，`event=workflow_dispatch`，`os=ios-18.6.2-22G100`，`runner=macos-15-intel`，`init_data=false`，**conclusion=success**（updatedAt `2026-12-15T15:16:03Z`）。尚未下载到 `downloads/ios-18.6.2-22G100-f495a78/ci-49554180570/`，因此未完成 `prelink` 0 未解析/0 stub、payload 参数、ADT、APFS 1B/FIPS HMAC 与镜像配对核验。
- 历史已确认基线：CI `49499589857`（`1241e0c`）；旧 CI `49546852803`（`cbbe455`）已取消。
- 本地未提交文件见下节；`work/uefi-nuwa` 无本地未推送改动。

### 2. 实机状态

- 最后刷入：`downloads/ios-18.6.2-22G100-1241e0c/ci-49499589857/local-fix-haptics-2200mv/`，`boot_a` 与 `boot_b` 均 `OKAY`，`set_active a` 成功，`reboot OKAY`，`userdata` 未动。
- 该镜像基于 `1241e0c` + APFS 1B 补丁 + CS35L41 声道槽位修复 + `/product/haptics` ADT + PM8550B 2200 mV（3600 mV tap）。
- **未刷入** `f495a78` 完整 CI 镜像或 `a568d8b`；`f495a78` CI 产物可先核验再决定是否刷入。
- 2200 mV 马达手感尚未得到用户确认；2800 mV 版本此前已获用户确认，双扬声器与主麦已确认正常。

### 3. 本地未提交改动（`work/UniXNU-nuwa`）

来自参考项目 `Mrioosts/UniXNU-fuxi`（`f7d95cc`）比对后的落地批次，当前均未提交/推送：

- **B2-5 排错工具链**：新增 `package/fuxi-logdump.m`、`scripts/pre-push-check.py`、`.github/workflows/symbolicate.yml`；`scripts/build-wifi-userspace.py` 已接线按 `arm64e-apple-ios18.0` 编译签名 `fuxi-logdump`（仅 `qcom-usb-debug=1` 启用）。
- **背光与自动锁屏**：`package/AppleARMBacklight.cpp` 增加 `gDisplayOnTs` + `copyProperty("displayOnContinuousTimestamp")` 防轮询重置、`gLastLit` 与 `nuwa-dim-factor`/`fuxi-dim-factor` 锁屏前预调暗（不改滑块）。
- **GPU 启动延迟与遥测**：`package/GpuPowerProbe.cpp` 移除 `zapEnd()` 2 秒与 probe 10 秒固定 `IOSleep`（改 `gpu-delay-ms`，默认 0），导出 `native_gpu_metal_stage`/`native_gpu_probe_done`，接入可选 `gpu-dcvs-display-top`（`weak_import native_legacy_last_display_wait`）。
- **QcomIris `__DATA` 瘦身与前置桩**：修改 `drivers/QcomIris/kernel/{IrisMedia,VtHost,VtParavirt}.cpp` 与 `drivers/QcomIris/tests/kernel-stub/IOKit/IOLib.h`（延迟 `IOMallocZero`、`RingSize=64`、`vt_host_trace[8][112]`、`vt_paravirt_hostless`、`NativeSandboxGrantProcess="*"`、`native_vt_connect_granted()`）；**默认未接入构建**，待固件与协议验证。
- `porting.toml` 已记录上述改动；根目录 `plan.md`、`NOTES.md` 已更新。
- 保留未跟踪的 3 个蓝牙基线脚本不动：`scripts/check-bluetooth-22G100-sites.py`、`scripts/data/bluetooth-22G100-sites.json`、`scripts/test-bluetooth-22G100-sites.py`。

**当前本地校验**：`python -B scripts/pre-push-check.py --base HEAD --skip-porting-record` 已通过（123 补丁 stat、217 Python 脚本、9 项宿主 C/电池测试等）；完整含 `porting-record.py` 需本机复跑。此前已在上游锁定 tree 上验证 `unixnu-patches` 0001..0008 应用与 `py_compile`，`metal2vulkan` 单测 49/49 通过。

## 未适配功能清单（完整版见工作表）

- **P2**：B2-1 内存扩容 4.75→8 GiB（需真机 UEFI 高位 DRAM 边界）；B2-2 Metal 4B 对齐（已提交 `a568d8b`，待 CI/实机）；B2-3 120 Hz LTPO 实机验证；B2-4 QcomIris VPU30 硬解（需 `nuwa` 签名 `vpu30_4v.mbn` 与 22G100 VideoToolbox 核验）；B2-5 排错工具链（本地待提交/CI/实机）。
- **P3**：B3-1 相机 Phase 1/2；B3-2 双 LED 手电筒；B3-3 ADSP 传感器（加速度/陀螺仪/ALS/距离）；B3-4 完整休眠唤醒（`sleep-disabled=1` 仍在）；B3-5 Wi-Fi 5/6（冻结）；B3-6 指纹/NFC/红外/蜂窝基带（受安全芯片/框架限制，不排期）。
- **受阻/未通过**：Apple 账户与 iCloud 最终登录（`HTTP 400 reason=3005`，不再做 `AAAbsintheSigner` 中继/认证绕过；官方设备辅助登录未验证）；第三方 FairPlay 加密 App（`cryptid=1` 报 `set_code_unprotect() error 4` / `EBADEXEC 85`，需合法未加密包）；AirDrop（缺 `awdl0`/AWDL）；App Store 下载到启动链路未端到端验证；蓝牙 A2DP/HID/完整配对未独立验收；Wi-Fi 2.4 GHz 吞吐/重连未最终验收。
- **待实机回归**：B1-1 电源温控、B1-4 圆角/亮度曲线/单电芯电池/按键防漏按、2200 mV 马达手感、背光自动锁屏/预调暗改动、B2-5 `fuxi-logdump` 串口输出。

## 交接建议顺序

1. 本地复跑完整 `python -B scripts/pre-push-check.py --base HEAD`，检查 `porting.toml` 13 区域后把未提交改动带 `[skip ci]` 提交推送（注意保留 3 个蓝牙脚本不动）。
2. 下载 CI `49554180570`（`f495a78`）产物到新建 `downloads/ios-18.6.2-22G100-f495a78/ci-49554180570/`，按既有离线流程核验 `prelink.log` 0 unresolved/0 stubbed、payload、`0x32189c4` APFS 1B/FIPS HMAC、双容器配对与 2200 mV/声道/ADT 变化。
3. 若核验通过且用户批准，再双槽刷入 `3705933` 并测试 2200 mV 手感、音频、蓝牙、显示/温控回归。
4. 基于包含未提交改动的新提交（及 `a568d8b`）单次触发 `workflow_dispatch`（`os=ios-18.6.2-22G100`、`init_data=false`、按需 `runner=macos-15-intel`），验证 Metal 4B、B2-5 `fuxi-logdump`/`symbolicate`。
5. 随后按 `plan.md` 顺序推进未适配项：优先可独立落地的 B3-2 手电筒或 B2-5 接线验证，再处理 B2-1（需采 UEFI 内存图）、B2-3、B2-4、B3-1、B3-3、B3-4；继续冻结 Wi-Fi 5/6，不做认证/DRM 绕过。

## 固定约束

- 严禁挂载、格式化、擦除或写入 `userdata`；不触碰原始基线镜像与 `84cb96e2`，设备操作限定 `3705933`。
- 提交带 `[skip ci]`；只做单次 `workflow_dispatch`，常规构建 `init_data=false`，保护 `data.dbr` 缓存。
- 保留 3 个未跟踪蓝牙基线脚本不变；继续冻结 Wi-Fi 5/6。
- 证据严格区分：源码/宿主测试 ≠ CI ≠ 离线核验 ≠ 刷机 ≠ 开机 ≠ 用户体验通过。所有文件使用 `file:///` 链接。
