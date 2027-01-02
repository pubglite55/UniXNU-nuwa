<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 16k 分支当前状态与历史交接基线

## 默认供体 · iPhone 16 Pro（2027-01-02）

默认选择 `ios-18.6.2-22G100-d93ap`（`iPhone17,1`，原生 16 KiB CPU 页，4 KiB 外设页与 UFS 块）。硬件仍为 Xiaomi 13 Pro / SM8550。D64AP 已停用打包；Bitrise #39 是旧供体，不是 D93AP 镜像。

- **Bitrise #40**：完成 D93AP AEA 裸卷解密、`check-d93-root.py` 校验、C 验证 `VerifiedRoot` 策略生成与 QuartzCore/UIKitCore/bluetoothd 用户态位点核实。
- **Bitrise #43（`c92af96`）与 #44（`7f4953e`，`build_d93_userdata`）**：完成 D93AP 原生 16 KiB 目标编译、零未解析/零桩预链接（`reviewed anchors: 99`；`unresolved closure references: 0; stubbed functions: 0`）、双变体 `DEVELOPMENT`/`RELEASE` 与 `kernel`/`boot`/`cust` 的 `check-build-pages.py --profile ios-18.6.2-22G100-d93ap --expect 16384` 全项门禁（`binary_cpu_page=16384`、`split_16k=true`、`boot_tcr=0x800326519a511`），并产出确定性 32 片 `SHNGROOT v2` sparse root（8×1.59 GB tar 分桶以适配 Bitrise 2 GiB 单产物上限，`image_sha256=28939ee2...` 与 #43 一致）。本地已完成 APFS 时间比较 1 字节离线补丁（`0x39ba1e4`，`0x54000483 -> 0x5400048b`，FIPS HMAC `8fa407f3...` 未变）与 32 片重组哈希核验（`verified_offline=true`，**`hardware_verified=false`**，待实机启动与功能验收；D93AP 音频 HAL 与 D93 相机挂载当前未启用）。

## 16k 分支 · PR #3 集成（2027-01-01，r5–r6）

[D93AP](d93ap.md) 的 23 条补丁和启动依赖 14/14 在宿主预检通过，但 `example=true`，不能直接打包。Bitrise [#38](https://app.bitrise.io/app/a7d56baf-d421-46bc-9c94-d90bc0f541e8/build/aa4ce537-e4ed-4589-b197-ecda5be0928f) 通过的是 `dc72f2c`，不包含本次改动。

- 基带：WDS attach、UIM 恢复策略、IPA WAN 更新、MPSS 启动失败清理和重试均有宿主测试。不代表已驻网、拨通或可上网。
- 音频：双 CS35L41 使用路由计划，部分上电失败时尝试关闭所有已发现功放；本地回铃只能混入已有播放流。听筒固件、模拟耳机后端和双向通话音频仍缺。
- 电源与灯：充电热模型仅输出遥测；定时闪光需要显式启用，限 500 mA / 200 ms，不与曝光同步。USB 重插、真实快充功率和灯光效果均待实测。

[宿主验收记录](evidence-index.md)与下方历史设备证据分开判定。

## 历史构建与设备记录

> **Bitrise #37（`74d26ff`，D64AP）未发布镜像**：两套真实编译常量和预链接输入已证实为 16 KiB，构建机对独立与三份嵌入内核的页检查通过。内存宿主测试缺 macOS SDK 系统头，发布被阻止。没有本地最终镜像或实机页值。详见[分级证据](native-pages.md)。

> **Bitrise #36（`04b5535`，D64AP）失败**：DEVELOPMENT 与 RELEASE 参考内核完成链接，预链接 0/0。云端工作流没有调度新增的独立页检查步骤，材料不齐时发布阶段拒绝镜像。没有对应的编译页、成品页或实机页证据，既不能判成功，也不能断言回落到 4 KiB。详见[构建证据与修复](native-pages.md)。

> **2027-01-01 成品更正**：D64AP #32、#33、#34、#35 的 CPU 和用户页表实测均为 4096 / 移位 12，**不得用于原生 16 KiB 验收**。#30 是 4 KiB 对照，见[五包证据及复核命令](native-pages.md)。

> **组件检查**：D64AP 两个父版本 #33 和 #34 分别通过组件离线检查。[整合版 #35](https://app.bitrise.io/app/a7d56baf-d421-46bc-9c94-d90bc0f541e8/build/24783503-fe5e-4c36-b77a-46f3dac76dae) `ec507dd` 已独立通过 12 份大小、11 个 SHA-256、成对 FAT、ADT、运行时输入与 prelink 0/0；最长启动项 743 B。它没有根镜像分片，不是 [D93AP 固件预检](d93ap.md) 的构建。均无新实机证据。下方为旧历史，不是当前操作授权。

> **历史暂停声明**：截至 2026-12-29，开发、编译、CI 派发、Git 推送与实机操作全部暂停。最后一次实机写入为 Bitrise `#16`（`6e93e6f`），**仅确认写入与槽位回读成功，尚无进入 iOS、USB 枚举或任何硬件/功能的实机验收证据**。

> **以下为 2026-12-29 的 `a-track-ios18` 历史交接**，不是 `16k` 的最新提交或设备操作指令。

---

## 1. 权威代码与构建快照

| 项目 | 核实值 |
| --- | --- |
| 权威设备源码仓 | `pubglite55/UniXNU-nuwa` |
| 分支 | `a-track-ios18` |
| 本地 HEAD / `#16` 源码提交 | `6e93e6f685d7bd3236bbeffd123dcdebc49dd11a`（`nuwa: drive live camera from RAW10 frames with shutter timeouts [skip ci]`） |
| 工作树状态 | 已跟踪文件零改动；仅未跟踪 `.tmp/`（禁止提交） |
| 目标 OS 基线 | iOS 18.6.2（`22G100`，`iPhone14,3` / D64AP），XNU `11417.140.69`，4 KiB 页，arm64e |
| 保留覆盖基线 | iOS 27.0.1（`24A446`，`iPhone17,2` / D94AP），XNU `12377.121.6`（独立构建选项，不可与 22G100 混用） |
| 最新成功构建 | Bitrise `#16`（workflow `build_nuwa`，`g2.mac.large` / Xcode 16.4，完成于 `2026-12-28T18:52:48Z`，耗时约 12m13s） |
| 同期未编译 CI | GitHub Actions `#351`（`macos-15`）与 `#352`（`macos-15-intel`）均因未分配到托管 runner 被取消（0 步、0 产物） |

---

## 2. Bitrise `#16` 离线核验与写入证据

- **离线核验依据**：Bitrise `#16` 产物离线核验报告（`_verification.json`）与本地双系统写入收据（`flash-6e93e6f-receipt.json`，仅保存于本地归档，不入公开仓）。

### 2.1 离线核验关键字段

- `SHA256SUMS.txt` 共列 11 个 CI 顶层文件，本机已下载其中 5 个（`boot.img`、`cust.img`、`kernel.macho`、`logs-ios-18.6.2-22G100.tar.gz`、`package.manifest.json`）并全部重算 SHA-256 一致；其余 6 项（`cust.json`、`data-seed-inputs.json`、`data.dbr`、`nuwa-cellular.report.json`、`redwood_nacd.report.json`、`redwood-fp.report.json`）未下载到本地。
- `logs/prelink.log`：`reviewed anchors: 98`、`unresolved closure references: 0; stubbed functions: 0; runtime qualification: pending`；`kernel.macho` 大小 `95,059,968 B`。
- `package.manifest.json`：137 个有序 `patches/xnu-11417/*` 补丁、12 个驱动组件、6 个基础 kit、命令行 `725 B`（含 `baseband=1`）。
- 相机产物：`kernel.macho` 含 `AppleH16CamIn` / `NuwaCameraStreaming` / `QcomCameraDarwin` / `NuwaCameraService`；`H16ISP.mediacapture` 编译产物 `211,376 B`（`cdhash=93e6f139886ed9f51f61bde57f0f34ce98bc4551`）。
- 1 字节 APFS 补丁与 FIPS：offset `0x32189c4`（`0x54000483 -> 0x5400048b`，`signature_matched=true`，`kernel_changed_bytes=1`）；FIPS 范围 `0x49dc000..0x5637be4`，HMAC `0ec0b0f2c8eb83a152a1652e73b3fa9a9650e6ad0d3764abe368df0f798dbb3f`（`resealed=false`）。
- 封包输出（区别于 Bitrise 顶层未打补丁镜像）：
  - `dual-system-flash/boot.img`：`195,858,432 B`，SHA-256 `f36306834e5d384bba93ea3e9a391212da7a0a3c988ab04b7d061ed7ec01cfe2`
  - `dual-system-flash/cust.img`：`2,147,483,648 B`，SHA-256 `d6906a1f407930ddf310c5eaab30f1d6974b7c96298e1a7b4c07fcff08cbcdbf`
  - 报告标志：`verified_offline=true`、`hardware_verified=false`、`automatic_flash=false`。

### 2.2 写入执行边界（2026-12-29 08:19:11 UTC+8）

- 写入目标：仅白名单测试机（`product=nuwa`）的 `boot_b`（OKAY 5.417s）与 `cust`（`-S 256M`，OKAY 7.220s），随后 `set_active b`（OKAY 68.758s，回读 `current-slot=b`、`slot-unbootable:b=no`）并 `reboot`（0.049s）。
- 未触碰分区：`boot_a`、`unixnu`、`userdata`、`super`、`recovery_a`、`recovery_b`。
- `_verification.json` 中的 `flash_plan` 虽包含 `unixnu` 的 32 个历史分片（复用 `f9e4f57`），但仅作离线完整性清单，**实际未写入且不得重放整份计划**。
- 回读与重启成功不证明系统进入 iOS；未见 ADB 也不能反推启动失败。

---

## 3. 最近构建栈回溯（`#11`–`#16`）

| Build | Commit | 主要内容 | 状态边界 |
| --- | --- | --- | --- |
| `#16` | `6e93e6f` | 相机 Phase 2B（RAW10 单源多输出 + 8 项快门 FIFO + 5s 超时；并包含 `9f3463f` `accountsd` 空 `dsid` 崩溃保护） | 已编译、离线核验通过、已刷 `boot_b`+`cust`；**无实机启动与功能结果** |
| `#15` | `82484d1` | iCloud / Apple ID 22G100 选择器与钩子对齐（包含 `#14` `f593950`） | 已刷；用户反馈 App Store 下载的 App 仍闪退、iCloud 端到端加密数据未同步 |
| `#14` | `f593950` | NativeMetal YCbCr 420 swizzle（`0007`）、FairPlay `auto_enroll` 与 `UniXNU-fuxi` P0/P1 移植 | 已派发，无独立刷机收据；代码已合入 `#15` 与 `#16` |
| `#13` | `d92f603` | 零虚拟机 FairPlay/DownloadDispatch、`redwood_nacd` Jetsam 192 MiB、iCloud/退登、APNs、MiniMAC 原厂对齐 | 已刷；实机发现商店图片偏色、已装 App 闪退、iCloud 部分失败 |
| `#12` | `bf29f22` | App Store AMD/Anisette 同步、iCloud `sbd`/`loginDelegates` NAC、全 Poster 进程 XR10→BGRA8 回退 | 已刷；壁纸卡死重启仍未闭环 |
| `#11` | `b9a5689` | Wi-Fi 5 GHz 监管快照同步、proximity 协议校验加固与回归门禁 | 已刷；5 GHz 与 proximity 未见实机复测确认 |

---

## 4. 当前系统级未闭环问题（截至 `#15` 反馈，`#16` 均待复测）

| 问题 | 最后反馈现象 | 已有改动与缺口 |
| --- | --- | --- |
| **App Store 已装 App 启动闪退** | 商店可下载应用，但安装后启动即闪退 | `#13` 接入 `redwood_fpd`/FairPlay，`#14/#15` 放宽 `auto_enroll` 与 `store_guid` 补全；仍未闭环，需区分新装/已装并查 `hw.nuwa_fp_stats`、`.cred` 落盘与脱敏崩溃原因 |
| **商店图片偏色** | 此前截图见抖音图标/横幅与汽水音乐卡片绿青/品红偏色 | `#14`（`f593950`）新增 `patches/nativemetal/0007` 补齐 `420V`/`420F`/`P010` swizzle `[Z,X,Y,1]` 与 `520` sRGB；待用同页面同素材复测，不能用“可下载”代替色彩验收 |
| **iCloud 端到端加密数据未同步** | 账户可用且照片能同步，但提示「部分 iCloud 数据未在同步」（密码、健康、地图等），点击「继续数据同步」无效果 | `#15` 对齐 22G100 选择器，`9f3463f`（含于 `#16`）增加 `AALoginDelegatesResponse` 空 `dsid` 保护；待复测并收集脱敏错误码 |
| **添加/切换壁纸卡死自动重启** | 进入添加壁纸界面时卡死并自动重启 | `#12` 扩展所有 Poster 进程 XR10→BGRA8 回退仍未消除；`#9` 起已具备 `unixnu-shd` 只读 `sysctl -b64 kern.unixnu_prev_log`，待复现后取 SHLOG001 区分进程重启与整机硬重启 |
| **四摄实景出图** | 尚无任何一次真实出图验证 | `#16` 包含 Phase 2B 全链路；4 路芯片 ID、PHY 档位、首帧、连拍、5s 超时、切换均待实机逐项填表 |
| **暂缓项** | 偶发全宽洋红横带（用户明确暂缓）；控制中心手电筒入口缺失；120fps 卡顿与距离感应 UI 行为待复测 | 保持独立开放项，不与其他渲染缺陷混淆 |

---

## 5. 恢复工作后的接手顺序（当前不执行）

1. 获得用户明确恢复与诊断授权后，先确认手机当前开机界面与系统状态；**禁止未经诊断直接重刷**。
2. 经许可只读确认 `usbmux` 枚举、内核版本与构建标识（仅见 `22G100` 不足以区分 `#15` 与 `#16`）。
3. 若发生过重启，优先通过只读方式保存对应启动周期的 `kern.unixnu_prev_log` / SHLOG001，防止后续重启覆盖。
4. 按优先级推进验证：四摄出图 → App Store 闪退 / iCloud 加密数据 / 壁纸卡死 → 传感器三件套复测 → Wi-Fi 5GHz / 蓝牙音频 → 120Hz / 温控 / 休眠 → IR / NFC / VPU → 基带 Stage 3/4 专项。
