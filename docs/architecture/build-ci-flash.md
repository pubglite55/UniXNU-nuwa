<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 构建体系、启动参数预算、CI 与刷机红线

## 1. 启动参数预算体系（关键约束）

DarwinBoot 命令行存在 **`< 1000 B`** 的硬上限。项目采用**双层参数架构**解决预算紧张问题：

1. **第一层：`board.toml` `payload.kernel_args`（受 `< 1000 B` 约束，用户态读 `kern.bootargs` 时仅可见此层）**
   - 默认 `ios-18.6.2-22G100-d93ap` 解析后 **`678 B`**，加确认参数 `691 B`；USB debug `694 B`、IDS `689 B`、daily `698 B`，由 `scripts/check-board-overrides.py` 校验。
   - 未合并覆盖项的 `712 B` 是 D64AP 参考值。`#16` 的 `714 B` 和注入 `baseband=1` 后的 `725 B` 仅为历史封包证据。
   - **硬红线**：不得把 `baseband=1` 写入默认 `board.toml`，否则破坏 `check-board-overrides.py` 与默认无基带构建基线。
2. **第二层：`package/BootWatchdogPolicy.c:86` `PE_builtin_boot_args[]`（上限 `< 1024 B`，不占命令行字节）**
   - 内核所有通过 `PE_parse_boot_argn()` 读取的开关在命令行未出现时自动回退到此字符串；命令行显式传参永远覆盖内置值。
   - 当前 `#16`（`6e93e6f`）内置全串关键值核对：
     - `owner-staged-apps=1 owner-dataprotect=1 uefi-watchdog=1 appsync=1`
     - `sched_preemption_disable_debug_mode=0 interrupt-masked-debug-mode=0 validation_disables=0x11040`
     - `nuwa-panel-hz=120 nuwa-te-sync=1 wifi-aspm=1 vm_compressor=2 jetsam-min-mb=128`
     - `log-video=1 log-display=1 armcpu-psci-idle=1 gpu-dcvs-min=1 gpu-dcvs-active-min=2`
     - `nuwa-ir=3 nuwa-nfc=2 cpufreq-mem-tier-framing-min=0 gop-fence-missed-global=1 gpu-coherent=0 gpu-dcvs-display-wake=2`
     - 以及 12 个迁移自命令行的 `offline-*` 开关（290 B：`offline-mobile-graphics-load=1` 至 `offline-hid-home=1`）。
   - **容易写错的两个参数**：内置是 `nuwa-panel-hz=120`（锁 Manual 120Hz，不是 122），`gpu-dcvs-display-wake=2`（iOS 交互帧 ALWAYS 模式，不是 1）。

---

## 2. 编译与归档管线

### 2.1 内核与 XnuPrelink 流程

- **内核配置**：依次读取 `arch:configs/common.config`、`os:configs/ios.config`、`configs/nuwa_ios18_defconfig`。`[arch] page_size = 16384` 和 `CONFIG_XNU_ARM64_16K_PAGES=y` 表示请求；后者在有效配置中优先。GPU/外设 SMMU 仍为 4 KiB。`#32–35` 的请求与成品不一致，须[独立核验成品页表](../status/native-pages.md)。
- **XNU 补丁栈**：[D93AP 的 23 条预检补丁](../../os-profiles/ios-18.6.2-22G100-d93ap/patches/xnu/series) 不等于 [D64AP 的 139 条参考补丁](../../patches/xnu-11417/series)。`#16` 和 `#35` 的清单各为 137 个补丁；新构建按对应提交重新核对，不复用历史计数。开发期钩子遵循 `#if DEVELOPMENT || DEBUG` 守卫。
- **核心归档脚本**：`scripts/build-nuwa-legacy-display-27.py`（其中 22G100 仍指向 D64AP，不能直接用于 D93AP）编译并打包 `libNativeLegacyDisplay.late.a`，并按需校验每个类的 vtable PAC diversity（`NativeLegacyDisplay`、`NativeHidInput`、`NuwaSensorHid`、`QcomDwc3Xdci/Xhci`）及 22G100 符号唯一性。
- **Prelink 门禁**：`XnuPrelink`（`0ac4483f` + `patches/xnuprelink/0001`）生成 `kernel.macho`（`#16` 为 `95,059,968 B`），必须满足：
  - `reviewed anchors: 98`
  - `unresolved closure references: 0; stubbed functions: 0`
  - 零 `DYLD_CHAINED_IMPORT`（强默认桩由 `package/NuwaStage1Stubs.cpp` 兜底）。

### 2.2 用户态与运行时 Addon（`payload.runtime`）

以下为 D64AP 的历史配置，不代表 D93AP 已接入：`board.toml` 与 `bitrise.yml` 原先暂存以下用户态产物到 `gpuaddon` / `trustcache`：
- **图形**：`NativeAdrenoMetalV2`（`gpu_backend = "native"`，`NativeMetal@7b8620cb` + `patches/nativemetal/0001–0007`）。
- **音频**：`ShengAudioPlugIn`（`build-sheng-audio-hal.py`）+ 系统插件 `BTAudioHALPlugin.driver`。
- **无线与蓝牙**：`build-wifi-userspace.py`（`wpa_supplicant` + WCN7850 固件 + `wifi-bin` + 合并 launchd cache）、`build-bluetooth-userspace.py`（`BlueTool` + `bluetoothd` + `QcaBTType0.dylib` + `libFuxiAppleID.dylib`）。
- **相机**：`build-camera-hal.py`（`H16ISP.mediacapture`）+ `sanitize-camera-d64.py`（10 份 D64 plist）。
- **账户 / FairPlay / AppSync / 蜂窝**：`build-appleid-userspace.py`、`build-redwood-nacd.py`、`build-redwood-fp.py`、`build-fuxi-sapd.py`（需 `FUXI_FP_ENGINES_URL`）、`build-appsync.py`、`build-nuwa-cellular-userspace.py`（`NUWA_BASEBAND=true` 时产出 `/usr/libexec/qcom-cellular`）。
- **固件暂存**：`firmware_tools = ["scripts/stage-video-firmware.py", "scripts/stage-sensors-pack.py"]`。
- **静态代码修补（`text_fixups`）**：3 处 `dyld_shared_cache_arm64e.03` 听写风暴绕过 + 8 处 `VirtualAudio` 内置扬声器保护绕过。

---

## 3. CI 体系与缓存卫生

| 平台 | 工作流文件 | 角色与现状 | 关键卫生红线 |
| --- | --- | --- | --- |
| **Bitrise（当前主用）** | `bitrise.yml`（`build_nuwa`、`extract_ios_sdk`、`verify_nuwa_poster`） | `osx-xcode-16.4.x`；`#16` 在 `g2.mac.large` 约 12m13s 完成；默认 `NUWA_BASEBAND=true`、`NUWA_REDWOOD_NACD=true`、`NUWA_BUILD_USERDATA_ROOT=false`、`NUWA_INIT_DATA=false` | 内存感知并发限流（防 6–8 GiB 机型 OOM）；按需使用 `BITRISEIO_DATA_DBR_URL` / 加密 `NUWAENC1` 保留 Data Seed |
| **GitHub Actions（备选）** | `.github/workflows/package.yml`、`porting-record.yml`、`extract-ios18-abi.yml`、`symbolicate.yml` | `#351`/`#352` 因托管 macOS runner 未分配取消（非代码问题） | 推送必须带 `[skip ci]`；仅单次 `workflow_dispatch` + 单 watcher；保护 `data.dbr` 缓存不被 10 GiB 上限淘汰 |

**当前只做 D93AP 宿主预检**。仓库打包入口默认 D93AP，但在选取安装种子前拒绝未验收的 D93AP 和已退役的 D64AP；D94AP 仍须显式选择。

**历史 D64AP 原生页验收**：Bitrise 与 Actions 都要求干净的 XNU 输出和两套实际编译记录；不恢复仅有 RELEASE 成品而无生成对象的缓存，不改变安装种子策略。构建后的 [check-build-pages.py](../../scripts/check-build-pages.py) 必须成功才能发布镜像；失败时按[诊断记录](../status/native-pages.md) 追查缺失、冲突或旧产物。不能仅靠 CI 构建号、启动命令行或预链接 0/0 判为原生 16 KiB。D93AP 仍禁止打包，D94AP 使用独立流程。

**Bitrise Cloud 的调度边界**：仓内默认值不更新云端保存的 `OS_PROFILE`。不可直接重跑 #39，重新启用前须另行同步云端配置。云端决定步骤图、标题和 `run_if`，仓内 [run-bitrise-step.py](../../scripts/run-bitrise-step.py) 只同步指定标题中的脚本。D64AP 在旧的发布步骤中执行页检查，不能再依赖仓内单独新增的标题。构建恢复键按本次运行隔离，XNU 参考、运行时工具链输出和 UEFI 构建缓存禁止回存，不影响安装种子和 Rust。运行 `python3 -B tests/test_build_pages.py` 验证旧标题、冷构建和发布条件。

**安装种子（Data Seed）铁律**：
- 现有 22G100 安装必须保留原始安装对应的 `data_volume_uuid`、`data.dbr` 与 `inputs.json`（均存于私有 CI 缓存与本地离线备份，不写入公开文档）。
- 日常更新**严禁**勾选 `init_data=true` 或重造 `data.dbr`，否则会导致已有持久数据卷身份失配。

---

## 4. 离线封包与刷机硬门禁

任何镜像在上机前必须按以下顺序通过门禁（**当前项目处于暂停态，下列步骤仅作规范留存，禁止自动执行**）：

1. **本地宿主门禁（推仓前）**：`scripts/pre-push-check.py` 全部 7 阶段 PASS、干净 `xnu-11417` `git apply --check --whitespace=error` PASS、`porting-record.py check` 15 区域 PASS、零 CRLF。
2. **CI 产物完整性**：下载的顶层产物与 `SHA256SUMS.txt` 逐字节一致；`logs/prelink.log` 确认 `unresolved closure references: 0; stubbed functions: 0`。
3. **本地离线封包（`prepare-usb-flash.py`）**：
   - 生成独立 `dual-system-flash/` 目录（与顶层未打补丁镜像严格区分）；
   - 验证 `_verification.json`：`verified_offline=true`、APFS `signature_matched=true`、`kernel_changed_bytes=1`、`crypto.resealed=false`、FIPS HMAC 未变、`cust` 4 KiB FAT32 + 16 MiB 全零日志尾、命令行字节数精确匹配。
4. **刷机授权与执行边界**：
   - 必须获得用户针对该次构建的明确「刷」指令（历史收据不延续授权）；
   - 仅限白名单目标设备（`product=nuwa`, `unlocked=yes`, `is-userspace=no`）；
   - 仅允许写入 `boot_b` 与 `cust`（`-S 256M`），执行 `set_active b` 并回读 `current-slot=b` / `slot-unbootable:b=no` 后 `reboot`，写入本地刷机收据；
   - **严禁重放 `_verification.json` 中的 `unixnu` 32 分片计划**，严禁触碰 `boot_a`、`userdata`、`super`、`recovery_*`。
