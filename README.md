# UniXNU nuwa

## ❤️ 感谢名单

> [!TIP]
> 特别感谢 [**huangjunsen0406**](https://github.com/huangjunsen0406) 赞助 **Codex Token**，支持本项目的开发与维护！

Board support for **Xiaomi 13 Pro (`nuwa`, Qualcomm SM8550)** under UniXNU Format 2. This repository owns board configuration (`board.toml`), board DTS (`dts/nuwa.dts`), kernel/driver patch stacks, board probes (`package/`), embedded drivers (`drivers/QcomCamera`, `drivers/QcomSdx70Baseband`, `drivers/QcomIris`, `drivers/QcomQshSensors`, `drivers/QcomGeniSpi`), camera HAL (`camera/`), and packaging/host-verification scripts (`scripts/`).

Shared SM8550 platform code lives in [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) (pinned in `feeds.toml`); generic tooling and OS profiles live in [UniXNU](https://github.com/UniXNU/UniXNU).

**小米 13 Pro · iOS 18.6.2（4K）中文教程**

- **原厂机 / 没有 `unixnu`** → [先识别分区、备份、准备双系统布局及核对回退条件](docs/guides/nuwa-4k-partitions.md)。原厂没有 `unixnu`；仅记录过一种 256 GB 布局，改分区不是无损升级。
- **已有匹配布局 / 只想编译** → [GitHub Actions 构建、离线封包、首装或更新与回退](docs/guides/ios18-4k-build-and-flash.md)。[分区工具](scripts/dual-system-gpt.py) 和[封包工具](scripts/prepare-usb-flash.py) 均不写手机。
- **512 GB 适配任务书** → [给执行 AI 的 512 GB 双系统适配与刷机教程](docs/guides/nuwa-512gb-4k-ai-guide.md)。这是待执行方案，不是已适配代码；当前只验证了 256 GB 布局。
- **只备份 GPT（Recovery 只读）** → [在 Recovery 中备份分区表（256 GB / 512 GB）](docs/guides/nuwa-gpt-backup.md)。只读头尾窗口，不写手机；备份含本机 GUID，不要公开。

## Targets and Version Boundaries

| Target OS | Donor Identity | XNU Source | Defconfig | Role & Boundary |
| --- | --- | --- | --- | --- |
| **iOS 18.6.2 (`22G100`)** | `iPhone14,3` / `D64AP`, arm64e, 4 KiB pages | `xnu-11417.140.69` | `nuwa_ios18_defconfig` | Active default target on `a-track-ios18` |
| iOS 27.0.1 (`24A446`) | `iPhone17,2` / `D94AP`, arm64e | `xnu-12377.121.6` | `nuwa_ios27_defconfig` | Retained explicit OS override (`--os ios-27.0.1-24A446`); historical tag `ios27-24A446-stable` (`7fc961c`) |
| iOS 16.7.16 | Legacy B-track | Separate tree | See `ios16` | Preserved legacy baseline; do not merge Format 2 changes into `ios16` |

> **Evidence boundary**: Source presence, host test PASS, macOS CI compilation, zero-stub prelink, offline verification, writing a partition, and booting/using hardware are distinct stages. None of them substitutes for on-device qualification of the specific revision. Historical iOS 27 or older iOS 18 device results do not qualify newer revisions.

## 当前基线、证据边界与硬件状态

### 证据边界（先读）

- **最后一次有完整构建、离线核验和写入记录的基线**：Bitrise `#16`（`6e93e6f`，iOS 18.6.2 `22G100`）。`prelink` 为 0 unresolved / 0 stubbed，137 个有序 XNU 补丁，`boot_b` + `cust` 写入成功并回读 `current-slot=b`。**`#16` 没有进入 iOS、USB 枚举或任何硬件/功能实机验收记录。**
- **当前 `a-track-ios18` HEAD** 还包含 `#16` 之后的代码提交（2026-12-29 至 2026-12-31 的 AOD 能力门控、NativeMetal/YCbCr、120fps、Wi-Fi RSN、基带 DT/CI opt-in 等）。仓库没有这些后续提交的真机验收记录；**当前 HEAD 不宣称已通过实机验证。**
- **“已验证”在本页的含义**：下面“实机已验证”只指仓库记录的**历史 `22G100` 实机证据**（注明日期/提交），不是 `#16` 或当前 HEAD 的验收。宿主测试、编译、离线核验、写入成功、槽位回读都不等于硬件功能通过。
- **页面大小与内存**：`[arch] page_size = 4096`（禁止 16 KiB）；8 GiB 是软件 DRAM 窗口（`0x8c0004000`、`0x200000000`），位于 SM8550 12 GiB 高 bank 内，不等于可用的完整物理 12 GiB。
- **双系统分区**：只验证过参考机的 **256 GB** 布局（Android `userdata` LBA `3110976..31946751`；iOS `unixnu` LBA `31946752..61850618`，122486239232 B）。原厂机没有 `unixnu`，需先完成[分区准备](docs/guides/nuwa-4k-partitions.md)。[512 GB 适配任务书](docs/guides/nuwa-512gb-4k-ai-guide.md) 只是待执行方案，**没有 512 GB 代码、构建或实机验证**；其他容量未适配。
- **内核命令行预算**：当前默认 `kernel_args` = `712 B`；仅当 CI 选择 `baseband=1` 时为 `723 B`；默认 + `confirm` 为 `725 B`，均 `< 1000 B`。`baseband=1` 不要写进默认 `board.toml`。常驻内核开关位于 `package/BootWatchdogPolicy.c` 的 `PE_builtin_boot_args[]`（`< 1024 B`），包括 `nuwa-panel-hz=120`、`nuwa-te-sync=1`、`gpu-dcvs-display-wake=2`、`gpu-coherent=0`、`gop-fence-missed-global=1`、`armcpu-psci-idle=1`、`nuwa-ir=3`、`nuwa-nfc=2` 和 12 个 `offline-*` 开关。

### 实机已验证的硬件（历史 `22G100` 证据）

| 硬件 / 子系统 | 实际观测到的结果 | 证据边界 / 未覆盖 |
| --- | --- | --- |
| **引导、UEFI、DarwinBoot、双系统启动、UFS 根卷** | 历史 `22G100` 多个版本进入桌面；`SHNGROOT v2` + `SHNGDATA` 挂载并持久读写；`boot_b` / `cust` / `unixnu` 布局实际使用 | 历史提交 `d1c2a75`、`2868920`、`f5257e3`、`db9736a`、`6a21166`；`#16` 只确认写入和槽位回读，**未确认开机或 USB** |
| **CPU / SMP / CPUFreq** | 8 核 3E+5P 可进入桌面；12-15 日志见 CPUFreq `d0/d1/d2/L3 + memBcm` | 逐核在线、持续负载、Prime 隔离、PSCI 真实核掉电功耗未验收 |
| **内存 8 GiB 软件窗口** | 历史 `22G100` 可运行 | 8 GiB 软件窗口 ≠ 物理 12 GiB；Jetsam 防 respring settle 未实测 |
| **显示基础输出、几何裁切、背光** | `22G100` 历史桌面正常；`d1c2a75` 实测放大模式 `1125×2436`、`native_legacy_blit=0`；12-23 用户确认亮度拖动顺滑无卡死 | 120 Hz LTPO 动态切换、VBlank latch、EM-cycle、HDR/PQ 未验收 |
| **GPU（Adreno 740 / NativeMetal 基础渲染）** | 历史 `22G100` 完成桌面、Settings、App Store、抖音等渲染 | 仅基础渲染；`0006`/`0007` YCbCr、Poster `0002`、120fps、AOD 以及 `#16` 之后的 NativeMetal 提交均未实机复测 |
| **触控 FTM5 与实体按键** | 历史实机确认多指触控、锁屏解锁、桌面导航；12-15 确认音量/电源键，`pon_apid=560 gpio_apid=583` | 边缘滑动、多指追踪、休眠首触、长按分项验收未补齐 |
| **线性马达（PM8550B HAP525_HV）** | 历史 12-15 确认 2800 mV 档位手感 | 当前源码改为 2200 mV stream / 3600 mV tap；2200 mV 档位及与 Flash 并发防竞态未复测 |
| **手电筒（PM8550 4 通道 LED）** | 历史 12-23 用户确认锁屏手电筒可用 | 控制中心入口缺失；多档亮度与拍照同步闪光（Strobe）未适配 |
| **音频：双 CS35L41 扬声器 + 底部主麦** | 历史 12-15 确认左右均衡（左 0.107 / 右 0.117 RMS）和底部主麦 `StartIO DigitalMic r=0`；12-23 反馈音频稳定 | 48 kHz DSP/EQ 默认未启用、EINT 降级、副麦、听筒、USB-C 音频未验收或未适配 |
| **Wi-Fi 2.4 GHz STA** | 历史 `d1c2a75`/12-23 确认自动连接、取址并收发 HTTPS/UDP | 5 GHz 监管快照、WPA3、6 GHz、Wi-Fi 6/7、长跑吞吐未验收 |
| **蓝牙控制器与 BLE** | 历史 12-15 确认 `BTFW.HAMILTON 2.0.0`、`3.2 Mbps`、BLE 扩展扫描/广播 | A2DP、HFP/SCO、HID 外设、重连与 Wi-Fi 共存未验收 |
| **传感器（ADSP SSC / QSH）** | 历史 12-27 `db9736a` 确认 9 路 HID `err=0` 和指南针表盘跟转；12-26 日志确认自动旋转事件；12-23 旧版确认自动亮度（ALS） | 距离感应 UI 行为未确认；气压计未适配；`pack.bin` ROM 匹配性未核验 |
| **USB 2.0 设备模式** | 历史 `22G100` 多次刷入后通过 `usbmux` 枚举 `iPhone14,3 / 18.6.2 / 22G100`（例：12-24 `2b4482b`） | USB 3.x、Host/OTG、USB-C UAC、长跑热插拔/PM 重试未适配或未验收 |
| **电池与温控** | 历史 12-15 日志确认电量、电压、电流、温度、循环次数；温控 `period=200 ms` | PD/PPS 充电协商、完整充电曲线、`charge-auth`、热降功率未验收 |
| **基带 Stage 1B 启动探针** | 历史 12-27 `db9736a` 通过：`st=11 rc=0 glink=1 svc=49 ipa=5 gsi=1 cc=1`，无 panic | **仅启动探针**；不代表识卡、驻网、数据、短信、语音、IMS、双卡或 GNSS |
| **诊断与日志链路** | 历史 `22G100` 已建立 SHLOG001、`unixnu-shd`、`kern.unixnu_als_diag` 只读 sysctl 路径 | `sysctl -b64` 导出重启前日志待复测；无物理 UART，禁止 `serial=3` |

历史实机还观察到 Apple 账户登录、App Store 下载、iCloud 照片同步、APNs 连接等部分系统服务行为；这些**不是硬件验收**，且仍有开放问题（见下）。

### 已实现 / 已编译但未实机验证

- **Wi-Fi 5 GHz**：监管快照同步已实现；WPA3、6 GHz、Wi-Fi 6/7、吞吐未验收。
- **蓝牙音频与共存**：A2DP、HFP/SCO、HID 外设、重连、与 Wi-Fi 共存未验收。
- **显示 120 Hz / 120fps**：120 Hz LTPO 动态切换、VBlank latch、EM-cycle 背光去抖、120fps 节奏控制未实机验收；偶发洋红横带暂搁置。
- **NativeMetal / YCbCr**：`0006`/`0007`、Poster `0002`、GLES/YCbCr444、CSC、120fps 及 `#16` 之后的 AOD/YCbCr 提交均待实机复测。
- **音频 DSP 与路由**：48 kHz 定点 DSP / `audio-eq`、EINT 降级、`audio-mic=1/2` 副麦/双麦诊断未验收。
- **Tap-to-Wake**：默认关闭（`tap-to-wake=0`），从未实机验证。
- **红外发射（IR）**：GENI SPI 红外发射已实现，从未实机验证；无红外接收、无用户态 App。
- **NFC**：仅 NXP SN-NCI 探针/复位/发现后下电，从未实机验证；无实际读卡证据。
- **视频硬解/编码（VPU30）**：QcomIris VPU30 已实现，从未实机验收；与相机共享的 MM 电源轨未联测。
- **RTC 与整机休眠**：PMK8550 RTC 偏移持久化、`platform-sleep` / 真 suspend-resume、待机耗电未验收。
- **基带 Stage 3/4**：`baseband-data`、`baseband-ims`、`baseband-ims-sim2` 控制面已入树但默认关闭；数据、短信、语音、VoLTE、双卡均未实机验证。
- **当前马达档位**：2200 mV stream / 3600 mV tap 与并发锁待复测。
- **UFS 关机 panic 修复**：`vnode_rele_ext` 相关修复及 `#16` 持久读写待观察。
- **`#16` 之后的代码**：AOD 能力门控、NativeMetal/YCbCr、120fps、Wi-Fi RSN IE、基带 DT/CI opt-in 等提交只有宿主/编译证据，没有新的真机验收。

### 明确未适配的硬件与能力

> 下表只列**明确未适配或未接入生产路径**的能力；“未实机验证”不等于未适配，见上一节。

| 硬件 / 能力 | 当前边界 |
| --- | --- |
| **屏下指纹 / 生物识别 / Face ID** | 未适配；前摄出图不代表 Face ID |
| **硬件安全模块 SE / SEP** | 未适配；Apple Pay 依赖的硬件安全能力未适配，用户态账户兼容栈不等同硬件密钥保护 |
| **无线充电 / 反向无线充电** | 未适配；无驱动与功率验收 |
| **气压计（Barometer）** | 未适配；仅有 `NSK_PRESSURE` 枚举，无实机证据 |
| **USB 3.x / USB Host (OTG) / USB-C UAC 数字音频** | 未适配；编译期锁定 `NUWA_USB2_ONLY=1`，prelink 无 UAC kext |
| **听筒通话路由 / 顶部副麦降噪 / USB-C 模拟耳机（FSA4480）** | 未接入生产路径；`NuwaAmpRoute.h`、`NuwaHeadsetCore.h` 仅 host scaffold |
| **相机 AF 对焦 / OIS 防抖 / EEPROM 标定 / 3A / 拍照同步闪光 / 录像** | 未适配；独立 torch 不等于同步闪光 |
| **HDR / EDR / PQ 与完整多图层 DPU9 后端** | 未适配；`Sm8550Dpu9Nuwa.h` 未编入内核，`SupportsPQEOTF=false` |
| **AWDL / AirDrop** | 冻结/默认关闭；历史实机日志确认缺 `awdl0`，AirDrop 不可用 |
| **GNSS 定位** | 仅接口级代码；无首次搜星、轨迹或定位服务实测 |
| **蜂窝数据 / 短信 / 语音 / VoLTE / 双卡（Stage 3/4）** | 控制面已入树但默认关闭，未接入默认生产路径；从未实机验证；当前只有 Stage 1B 启动探针 |
| **红外接收 / 用户态遥控 App** | 无红外接收、无用户态 App；只有红外发射路径 |
| **Apple NFC / 卡模拟 / Apple Pay** | 未适配；NXP NFC 仅为探针级支持，不能视为 Apple NFC/SE 能力 |

### 已知问题与开放缺口

| 问题 | 最后可见现象 | 当前状态 / 需要什么 |
| --- | --- | --- |
| **`#16` 与当前 HEAD 缺少实机启动/功能验收** | `#16` 只写入 `boot_b` + `cust` 并回读 `slot b`；没有进入 iOS、USB 枚举或硬件结果 | 需要真机启动与逐项验收；`#16` 之后的代码提交也不能算已验证 |
| **App Store 已安装 App 启动闪退** | `#15` 用户反馈：商店可下载，安装后启动即闪退 | `#16` 包含相关 FairPlay/`accountsd` 保护但未复测；需查 `hw.nuwa_fp_stats`、`.cred` 存在性和脱敏崩溃原因 |
| **商店图片偏色** | `#13` 观察到绿青/品红偏色；`#14` 增加 `0007` 420 swizzle / `520` sRGB | 待同一页面、同一素材在 `#16` 上复测；不能用“可下载”代替色彩验收 |
| **iCloud 端到端加密数据未同步** | `#15` 反馈：照片可同步，但密码/健康/地图等提示未同步，点“继续数据同步”无效 | `#16` 含 `9f3463f` 空 `dsid` 保护，待复测并收集脱敏错误码 |
| **添加/切换壁纸卡死并自动重启** | `#12`/`#15` 仍有反馈 | Poster `0002` 回退未闭环；需复现并抓 `kern.unixnu_prev_log` / `sysctl -b64` SHLOG001 |
| **四摄实景出图** | 历史与 `#16` 均无真实出图；当前 0/4 | 需要逐项验证芯片 ID、首帧、连拍、5 s 超时、镜头切换、拍照/录像；AF/OIS/EEPROM/strobe 未适配 |
| **120 Hz / 120fps / 距离感应 / 手电筒入口** | 120fps 卡顿、距离感应 UI 行为待复测；偶发洋红横带用户已暂缓；锁屏手电筒可用但控制中心入口缺失 | 需分项实机验收；洋红横带仍是开放问题 |
| **蜂窝与定位** | 只有 Stage 1B 启动探针通过；无识卡、驻网、数据、短信、语音、IMS、双卡、GNSS | Stage 3/4 门控默认关闭；GNSS 未适配 |
| **Wi-Fi 5 GHz / 蓝牙音频 / 共存** | 2.4 GHz STA 与 BLE 有历史实机证据；5 GHz、A2DP/HFP/HID、共存未验收 | 需要按频段/协议分项实测；AWDL/AirDrop 不可用 |
| **IR / NFC / VPU30 / RTC / 休眠 / Tap-to-Wake** | 均无实机验收 | 需要逐项真机测试；不能以编译或宿主测试代替 |
| **音频 DSP / 副麦 / 听筒 / USB-C 音频** | 双扬声器和底部主麦有历史证据；其余未验收或未适配 | 需要补齐路由、固件、DSP/EQ、耳机电声验收 |
| **UFS 关机 panic 修复与持久读写** | `vnode_rele_ext` 修复与 `#16` 持久读写待观察 | 需要长跑、重启前后文件可读性和关机/唤醒验证 |
| **构建状态** | 最新完整成功构建为 Bitrise `#16`；GitHub Actions 历史 `#351`/`#352` 因未分配 runner 被取消 | 仓库记录中没有当前 HEAD 的后续完整构建记录；需重新跑一次完整构建并记录 Run ID |
| **512 GB 与其他容量** | 只验证过 256 GB 参考布局；原厂机没有 `unixnu` | [512 GB 任务书](docs/guides/nuwa-512gb-4k-ai-guide.md) 未适配、未构建、未刷机；其他容量没有方案 |

## Technical Documentation & Project Ops

- **Full documentation index**: [docs/README.md](docs/README.md) (three guides: 4K build, 4K partition preparation, 512 GB adaptation task book; plus 25 reference documents with six distinct evidence states)
- **Current baseline & open issues (2026-12-29 snapshot)**: [docs/status/current-status.md](docs/status/current-status.md)
- **27-item hardware adaptation matrix**: [docs/status/hardware-matrix.md](docs/status/hardware-matrix.md)
- **Build & historical device evidence index**: [docs/status/evidence-index.md](docs/status/evidence-index.md)
- **Structured porting record**: [porting.toml](porting.toml) (validated by `porting-record.py`)
- **Project Wiki**: [GitHub Wiki](https://github.com/pubglite55/UniXNU-nuwa/wiki)
- **Security policy**: [SECURITY.md](SECURITY.md)

## Repository Layout

| Path | Responsibility |
| --- | --- |
| `board.toml`, `feeds.toml`, `unixnu.lock`, `.gitmodules` | Board configuration, pinned SoC/upstream sources, and submodules (`ShengUfs`, `ShengHidInput`, `QcomDwc3`, `Ath12kWifi`) |
| `porting.toml` | Structured 15-area porting record validated by `porting-record.py` |
| `configs/`, `dts/nuwa.dts` | Kernel defconfigs (`nuwa_ios18_defconfig`, `nuwa_ios27_defconfig`) and board DTS |
| `patches/` & `unixnu-patches/` | Ordered XNU (`xnu-11417`, `xnu-12377`), driver submodule, and UniXNU tooling patch stacks |
| `drivers/` | In-tree drivers (`QcomCamera`, `QcomSdx70Baseband`, `QcomIris`, `QcomQshSensors`, `QcomGeniSpi`, `Sm8550Dpu9`) + 4 submodule gitlinks |
| `package/`, `camera/`, `hal/` | Board probes, core C/C++ state machines, host tests (`package/tests/`), `H16ISP.mediacapture` HAL, and `ShengAudioPlugIn` |
| `scripts/` | Archive/userspace/firmware builders (`build-nuwa-legacy-display-27.py`, `build-camera-hal.py`, etc.), ABI fixtures, and `pre-push-check.py` |
| `bitrise.yml`, `.github/workflows/` | macOS CI build (`build_nuwa` / `package.yml`), porting-record, ABI extraction, and symbolication workflows |
| `proprietary-files.txt` | Firmware SHA-256 provenance manifest (no vendor blobs, ODM camera bins, or IPSW/SDK assets are committed) |

## Host Validation & Packaging

Run local host verification before pushing (validates patches, Python scripts, host C/C++ tests, boot-arg budgets, and `porting.toml` — does not compile arm64e or qualify hardware):

```sh
python3 scripts/pre-push-check.py --unixnu <pinned-UniXNU-checkout> --base <base-commit>
```

Full arm64e packaging requires macOS with Xcode 16.4, `UNIXNU_UNIQUE_CHIP_ID` (never committed), and the installation's preserved Data seed (`data.dbr` + `inputs.json`; do **not** use `--init-data` on an existing installation). Push commits with `[skip ci]` and trigger a single manual workflow run (`bitrise.yml` `build_nuwa` or `.github/workflows/package.yml`). For the current 4K workflow and offline packager, follow the [GitHub Actions guide](docs/guides/ios18-4k-build-and-flash.md).

## Device Safety & Hygiene

- Never flash without offline verification (`prelink` 0 unresolved / 0 stubbed, unique APFS 1-byte patch outside FIPS range with unchanged HMAC, `cust` 4 KiB FAT32 + zero 16 MiB log tail).
- Never mount, erase, format, or write Android `userdata`, `boot_a`, `super`, or `recovery_*`; routine iOS updates write `boot_b` and `cust` only.
- Never commit `.tmp/`, ODM camera module binaries, proprietary vendor blobs, IPSW/SDK extracts, credentials, or raw device logs containing personal identifiers.
- `nuwa` has no wired UART: never add `serial=3`.

## Attribution & Licensing

This board support is derived from and builds on the [UniXNU](https://github.com/UniXNU/UniXNU) project and [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) (pinned in `feeds.toml`). Root license: BSD-2-Clause-Patent (see `LICENSE`).

Original files by pubglite55 listed in [docs/AGPL-FILES.md](docs/AGPL-FILES.md) are licensed under AGPL-3.0-or-later (full text: [docs/LICENSE-AGPL.txt](docs/LICENSE-AGPL.txt)); their SPDX headers state this. AGPL covers only pubglite55's original work. All other files and subdirectories remain under their original licenses (BSD-2-Clause-Patent, MIT, GPL-2.0, GPL-3.0, APSL-2.0, etc.) as stated in their SPDX headers and per-directory `LICENSE` files; those terms govern those parts. Original copyright and attribution notices are retained throughout. Proprietary firmware provenance is recorded in `proprietary-files.txt`.

Thanks to the upstream UniXNU and UniXNU-sm8550-common contributors, to upstream authors bluseliu50, rponeawa, rpone, and Jelly10086 whose code arrived via upstream sync, and to everyone whose work this port builds on or learned from. Thanks also for the BC1.2 CDP work in wh1stl3/UniXNU-nuwa (ported in `package/NuwaUsbHotplugCore.h`, attribution retained in its header) and OddlyLabs' fuxi work.

This project is maintained and driven solely by pubglite55.
