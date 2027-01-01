<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 整机硬件六态适配总览矩阵

> **PR #3 · r5–r6**：本次新增结果均为宿主测试。D93AP 已通过 23 条补丁预检与 14/14 启动依赖检查；D64AP 的整机打包与历史真机结果不转记给 D93AP。下表的打包、加载和历史实机列沿用原基线。

> **范围注记（2027-01-01）**：本表 `#16` 属于 `a-track-ios18` 的 4 KiB 基线。`16k` 分支 [#32–35 的成品](native-pages.md) 同样选用 4 KiB 页，并非原生 16 KiB。各版本的编译、写入和硬件证据不得互相继承。

> **核心原则**：本表面向源码提交 `6e93e6f`（Bitrise `#16`，iOS 18.6.2 / `22G100`）。**当前 `#16` 全表实机验收均为「未验证」**；表内所有历史实机结果均严格标注日期、提交与 OS 边界，**不得视为 `#16` 验收结论**。

---

## 一、整机硬件六态适配矩阵

| # | 子系统 / 细项 | 硬件 / 总线 / 核心入口 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | 实机验证（`#16` vs 历史基线） | 未适配 / 关键缺口 |
| ---: | --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | **引导与双系统容器** | ABL v3 `boot.img` + `uefi-nuwa` + `DarwinBoot`；`boot_b` / `cust` / `unixnu` | 是 | 是（封包与预算门禁） | 是 | 是（仅 `boot_b`+`cust`） | **#16 未验证**；历史 22G100（`d1c2a75`/`2868920`/`f5257e3`/`db9736a`/`6a21166`）多次进桌面 | `#16` 开机未确认；根镜像复用 `f9e4f57` 32 块 |
| 2 | **CPU / SMP / 调频 / PSCI 空闲** | SM8550 8 核（3E+5P）；`ArmCpu`、`CpuFreqProbe.cpp`、`sheng-edge-prime-cpu`、`nuwa-psci-idle` | 是 | 是（`armcpu-psci-idle`、`hakios-perf`） | 是 | 是 | **#16 未验证**；历史 22G100 可进桌面，12-15 日志见 CPUFreq `d0/d1/d2/L3 + memBcm` | 逐核在线、持续负载、Prime 隔离、PSCI 真实核掉电功耗未验收 |
| 3 | **内存与 Jetsam** | 8 GiB 软件窗口（`0x8c0004000`）；`RamBlock`、`nuwa-8gib-bootstrap-tables`、`GpuMemoryPool.cpp`、`nuwa-jetsam-anti-respring` | 是 | 是（RamBlock / Jetsam / `hakios-perf`） | 是 | 是 | **#16 未验证**；历史 22G100 实机可运行 | 8 GiB 窗口 ≠ 物理 12 GiB；防 respring settle 未实测 |
| 4 | **存储 / UFS** | SM8550 UFS；`ShengUfs`（`d9cdb02c`）、`VerifiedRoot`、`VirtioMmioBlock`；`native-ufs-root=1 data-persist=2` | 是 | 是（`ShengUfs` patch、`offline-owner-devvp`） | 是 | 是 | **#16 未验证**；历史 22G100 已挂载 SHNGROOT/SHNGDATA | `vnode_rele_ext` 关机 panic 修复与 `#16` 持久读写待观察 |
| 5 | **显示 · 基础输出与几何裁切** | Samsung E6 `m2_38_0c_0a` 1440×3200（逻辑 1284×2778）；`GopFramebuffer`（0010/0016/0017/0018）、`NativeLegacyDisplay`、`NativeGOPPresenter` | 是 | 是（`gop-adreno-backport`、`nuwa-dpu9-host`） | 是 | 是 | **#16 未验证**；历史 22G100 桌面正常，`d1c2a75` 实测 `1125×2436` `native_legacy_blit=0` | `Sm8550Dpu9Nuwa.h` **未编入内核**；多图层/UBWC/10-bit/FP16 DPU9 与 HDR/PQ **未适配** |
| 6 | **显示 · 120Hz LTPO 与背光** | `NuwaPanelCore.h`/`NuwaPanelProbe.cpp`（PE 内置 `nuwa-panel-hz=120` 锁 120Hz）、`AppleARMBacklight.cpp`（`backlight=2`） | 是（`121/122` 默认未启用） | 是（`nuwa_panel_vblank_host`、`nuwa-backlight-host`） | 是 | 是 | **#16 未验证**；历史 `18f9068`（12-23）确认亮度拖动顺滑无卡死 | 120/60Hz 动态切换、VBlank latch、EM-cycle 2s-dwell、120fps 卡顿待实测 |
| 7 | **GPU（Adreno 740 / NativeMetal）** | Adreno 740；`Adreno740`、`NativeMetal`（0001–0007）、`GpuPowerProbe`、`GpuDcvsPolicy`、`gpu-coherent=0`、`gpu-dcvs-display-wake=2` | 是 | 是（`nativemetal-migration`、`gpu-power-host`、`pm4_a740_test`） | 是 | 是 | **#16 未验证**；历史 22G100 基础桌面与应用渲染已运行 | `0007` YCbCr 420、`0006` 500 阴影、`0002` 全 Poster 回退待复测；洋红横带暂搁置；`a740_zap.mbn` 仍用 sheng 固件 |
| 8 | **相机（四摄 + CAMSS + HAL）** | IMX989(`0x0703`)/OV32C(`0x0514`)/S5KJN1×2(`0x0713`/`0x0772`)；`QcomCamera`、`NuwaCameraService.cpp`、`NuwaIspCapture.m`、`NuwaCameraLive.h` | 是（Phase 2B RAW10 / ABI v2） | 是（`nuwa_camera_pattern_host` 242,112 项、`check-qcomcamera` 8 套） | 是（内核 + `H16ISP.mediacapture` 211 KB） | 是 | **#16 未验证；历史亦零真实出图证据（0/4）** | 4 路芯片 ID（OV32C 仅候选）、IMX989 3.0 Gsym/s PHY、400MHz timer、首帧/连拍/5s 超时、3A 校准、AF/OIS/EEPROM/同步闪光、录像均未验收或未适配 |
| 9 | **Wi-Fi · 2.4/5GHz STA** | WCN7850；`Ath12kWifi`（`aa9a1b02` + 8 补丁）、`WifiProbe.cpp`、`WifiNet.cpp`；`wifi=5` | 是 | 是（`wifi-reg-snapshot`、`wifi-request-dispatch`、`ath12k-reg-5ghz`） | 是 | 是 | **#16 未验证**；历史 12-21 `d1c2a75`/12-23 证实 2.4GHz 自动连接取址上网 | `#11` 5GHz 监管快照待复测；WPA3、6GHz、Wi-Fi 6/7、吞吐与 BT 共存未验收 |
| 10 | **Wi-Fi · AWDL / AirDrop** | `WifiAwdl.cpp`（需显式 `awdl=1`，`#16` 未启用） | 是（默认冻结） | 部分（BT ch6 共存/电源门控 host 测试） | 是（默认关闭） | 是（默认关闭） | **未验证**（12-15 实机日志证实缺 `awdl0`，AirDrop 不可用） | AWDL/AirDrop 冻结、未验收 |
| 11 | **蓝牙** | WCN7850 QCA BT（UART14）；`QcaBluetooth`（`f61266ce`）、`BluetoothProbe.cpp`、`BTAudioHALPlugin.driver`；`bluetooth=1` | 是 | 是（`test-native-ios18-bt`） | 是 | 是 | **#16 未验证**；历史 12-15 日志确认 `BTFW.HAMILTON 2.0.0`、`3.2 Mbps`、BLE 扩展扫描/广播 | A2DP、HFP/SCO、HID 外设、重连与 Wi-Fi 共存未验收；固件来自 `sheng-firmware` |
| 12 | **音频 · 双扬声器与底部主麦** | WCD9385 + 双 CS35L41（I2C `0x880000` `@0x40/0x42`）；`AudioProbe.cpp`、`NuwaCs35l41`、`ShengAudioService`/`PlugIn`；`audio=5` | 是 | 是（`audio-dsp/mix/init-flow/clock/pd`、`AudioI2cDiagTests`） | 是 | 是 | **#16 未验证**；历史 12-15 实机确认双扬声器左右均衡与底部主麦录音；12-23 反馈音频稳定 | 400kHz I2C 时序候选与 NACK 根除、`audio-eq=1..3`（默认 0）、EINT 降级待实测；无 ACDB/CS35L41 固件加载器 |
| 13 | **音频 · 副麦 / 听筒 / USB-C 耳机** | `NuwaMicRoute.h`（`audio-mic=1/2` 默认 0）；`NuwaAmpRoute.h`；`NuwaHeadsetCore.h`（FSA4480） | 已接双功放路由；拒绝无固件的听筒请求，FSA4480 仅宿主模型 | 是（`audio-dsp-host`、`nuwa-audio-gaps-host`） | 仅立体声可激活；FSA4480 无生产后端 | 未激活 | **未验证** | 听筒通话路由、AMIC5/多麦降噪、USB-C 模拟耳机、USB-C 数字 UAC（缺 kext）均**未适配/未验收** |
| 14 | **传感器（ADSP SSC / QSH）** | ADSP `sensor_pd` QMI `0x190` + FastRPC；`QcomQshSensors`、`NuwaSensors*`、`NuwaSensorHid`（9 路 HID）；`sensors=1011 sensors-prox-on=1` | 是 | 是（`nuwa-sensors-host` 2,315 项、`22g100-abi` 220 slots） | 是 | 是 | **#16 未验证**；历史：12-27 `db9736a` 确认**指南针跟转**+9 路 HID `err=0`；12-26 `f5257e3` 日志确认**自动旋转**与 >10m 不断流；12-23 确认**自动亮度**（旧版） | `#16` 三件套待复测；距离感应 UI 行为未确认；**气压计无证据不宣称支持**；`pack.bin` ROM 匹配性未核验 |
| 15 | **触控与实体按键** | ST FTM5（SPI4）；`NuwaFtm5Touch.cpp`、`ButtonProbe.cpp`；`touch=4 touch-hid=1 buttons=1` | 是 | 是（`nuwa_ftm5_host`、`TouchBoardTests`） | 是 | 是 | **#16 未验证**；历史实机确认多指触控、锁屏解锁、音量/电源键（`pon=560 gpio=583`） | 边缘滑动、多指追踪、休眠首触与长按分项验收待补 |
| 16 | **息屏轻触唤醒（Tap-to-Wake）** | `NuwaTapToWakeCore.h` + `NuwaFtm5Touch.cpp`（默认 `tap-to-wake=0`） | 是（默认关） | 是（`nuwa_tap_to_wake_host`） | 是（默认关） | 是（默认关） | **从未实机验证** | 需实机启用验证防误触与功耗 |
| 17 | **线性马达（Haptics）** | PM8550B HAP525_HV（SPMI SID7）；`NuwaHapticsCore.h`（130Hz、nominal 1650mV、direct/stream **2200mV**、tap **3600mV**） | 是 | 是（`nuwa_haptics_host`） | 是 | 是 | **#16 未验证**；历史 12-15 曾验证 2800mV 手感（后调为 2200mV 并修 SPMI 并发锁） | 当前 2200mV 档位及与 Flash 并发防竞态待实机复测 |
| 18 | **手电筒 / 闪光灯** | PM8550 4 通道 LED（SPMI SID1 PPID `0x1ee`）；`NuwaFlashCore.h`/`NuwaFlashProbe.cpp`（torch 0–500mA，clamp 49） | 常亮与受限定时脉冲（默认关闭） | 是（`nuwa_flash_host` 145 项） | 是 | 是 | **#16 未验证**；历史 12-23 用户确认**锁屏手电筒可用** | 控制中心入口缺失；多档亮度与**拍照同步闪光（Strobe）未适配** |
| 19 | **红外（IR Blaster）** | GENI SPI SE `0x884000`（GPIO60–63）；`QcomGeniSpi`、`NuwaIrCore.h`/`NuwaIrProbe.cpp`；PE 内置 `nuwa-ir=3` | 是 | 是（`geni-spi-host`、`nuwa-ir-host` 52,281 项） | 是 | 是 | **从未实机验证** | 实机载波（37.5kHz）、距离与发射响应待测；无红外接收、无用户态 App |
| 20 | **NFC** | NXP SN-NCI（`i2c@a80000@0x28`）；`NuwaNfcCore.h`/`NuwaNfcProbe.cpp`；PE 内置 `nuwa-nfc=2` | 是（仅 NCI 探针/复位/发现后下电） | 是（`nuwa-nfc-host` 618+3,394 项） | 是 | 是 | **从未实机验证** | 无实机读卡证据；`RPMH_LN_BB_CLK2` 未投票；**Apple NFC / 卡模拟 / Apple Pay / SE 未适配** |
| 21 | **基带 · Stage 1B 启动探针** | Snapdragon X70 集成 MPSS；`QcomSdx70Baseband`、`NuwaBasebandProbe.cpp`、`QcomCellularAgent.mm`；CI `baseband=1` | 是（opt-in） | 是（`nuwa-baseband-host`） | 是（内核 + `/usr/libexec/qcom-cellular`） | 是 | **#16 未验证**；历史 12-27 `db9736a` 实机通过 Stage 1B 探针（`st=11 glink=1 svc=49 ipa=5 gsi=1 cc=1`，无 panic） | 仅探针通过，不代表驻网/通信；`/baseband` ADT 节点（D64AP 值）与 vmm 隐藏名单已入树（host，待实机）；`CBS_CHIP_ID` 待实证 |
| 22 | **基带 · 数据 / 短信 / 语音 / VoLTE / 双卡 / GNSS** | `baseband-data` / `baseband-ims` / `baseband-ims-sim2`（默认全关）；QMI LOC `0x10` | WDS attach、UIM 恢复、IPA WAN 和本地回铃混音；无双向语音 | MPSS 启动/重试、WAN/IMS 门控与语音回调通过 | 是（默认关） | 是（默认关） | **完全未实机验证** | 识卡、驻网、PDP 数据、短信、通话音频、IMS/VoLTE、双卡、热点、GNSS 搜星定位均未验收/未闭环 |
| 23 | **USB（DWC3）** | SM8550 DWC3（`NUWA_USB2_ONLY=1`）；`QcomDwc3`（8 补丁）、`NuwaUsbRetimerCore.h`（跳过 PS5169）；`usb=2` | 是（设备模式 + 调试串口备选） | 是（`smmu/ucsi/pm_host`、`usb-audio-0004`、`usb-hotplug-host`） | 是 | 是 | **#16 未验证**；历史 22G100 多次 `usbmux` 枚举 `iPhone14,3` | USB3（锁 USB2）、Host/OTG、USB-C UAC、PM 重试与长跑稳定性未适配或未验收 |
| 24 | **视频硬解 / 编码（VPU30）** | QcomIris VPU30（`vpu30_4v.mbn`）；`QcomIris`、`VideoProbe.cpp`（默认开）、`VtHost`/`VtParavirt` | 是 | 是（`video_platform`、`vt_host_policy_host`、`stage-video-firmware`） | 是（含编码器开关） | 是 | **从未实机验收** | 无实机硬解/编码播放验收；固件用 `sheng/vpu30_4v.mbn`；与相机共享 `NuwaMmRails` 待联测 |
| 25 | **电池 / 充电 / 温控** | PM8550/PM8550B；`ShengBattmgr`/`ShengBattery`、`ThermalProbe`/`ThermalLevel`；`charge-auth=0 thermal=1` | 是 | 是（`battery-host`、`thermal*_host`） | 是 | 是 | **#16 未验证**；历史 12-15 日志确认电量/电压/电流/温度/循环及 `thermal 200ms` | `charge-thermal=1` 仅遥测，不写 ADSP；PD/PPS 协商功率上限、`charge-auth`、热降功率待测；**无线充/反充未适配** |
| 26 | **RTC 与整机休眠 / 唤醒** | PMK8550 RTC（`NuwaRtcPersist.cpp`）；`ShengSleep.cpp`；`platform-sleep=1` + ADT `sleep-disabled=1` | 是（受 `sleep-disabled=1` 门禁） | 是（`rtc_offset_host`、`sheng_sleep_host`、`boot_power_host`） | 是 | 是 | **从未实机验收** | 离线重启时钟持久待测；熄屏 ≠ suspend，真实休眠/唤醒/外设恢复/待机耗电未验收 |
| 27 | **诊断与日志链路** | `BootLog.c`（SHLOG001）、`BootDiagExport.c`、`NuwaRootShell.c`（`sysctl -b64`）、`fuxi-logdump.m` | 是 | 是（`nuwa_root_shell_host` 202 项、`boot_diag_host`） | 是 | 是 | **#16 未验证**；历史 22G100 已建立 USB `unixnu-shd` / `als_diag` / SHLOG 路径 | 无物理 UART（禁 `serial=3`）；`sysctl -b64` 导重启前日志待实测 |

---

## 二、明确未适配硬件与安全能力（严禁写成已支持）

| 项目 | 当前边界 |
| --- | --- |
| **屏下指纹 / 生物识别 / Face ID** | 未适配；前摄出图亦不代表 Face ID |
| **安全硬件（SE / SEP 硬件等价能力）** | 未适配；账户登录由用户态兼容守护模拟，不代表硬件密钥保护或 Apple Pay |
| **无线充电 / 反向无线充电** | 未适配；无驱动与功率验收 |
| **气压计（Barometer）** | 未适配/无实机证据；仅代码内有 `NSK_PRESSURE` 枚举 |
| **USB 3.x / USB Host (OTG) / USB-C UAC 数字音频** | 未适配；编译期锁定 `NUWA_USB2_ONLY=1`，prelink 无 UAC kext |
| **听筒通话路由 / 顶部副麦降噪 / USB-C 模拟耳机（FSA4480）** | `NuwaAmpRoute` 已接双功放；听筒缺 DSP 固件，`NuwaHeadsetCore` 仅宿主模型 |
| **相机 AF 对焦 / OIS 防抖 / EEPROM 标定 / 拍照同步闪光** | 未适配；`QcomCamera` 未接入 companion I2C 设备，独立 torch ≠ 同步闪光 |
| **HDR / EDR / PQ 显示与完整多图层 DPU9 后端** | 未适配；`SupportsPQEOTF=false`，`CA_DISABLE_DETACHED=1`，`Sm8550Dpu9Nuwa.h` 未编入内核 |

---

## 三、恢复后实机验收空表（`#16` / `6e93e6f`，当前不执行）

### 3.1 四摄实机验收空表

| 物理模组 / D64 端口 | 预期芯片 ID | 芯片 ID 回读 | 首帧与连续 IRQ | 实景预览 | 拍照保存与回看 | 镜头切换无残帧 | 录像与回放 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 后主摄 IMX989 / `0x0703` | `0x0989 @0x0016` | 待测 | 待测 | 待测 | 待测 | 待测 | 待测 |
| 前置 OV32C / `0x0514` | 候选 `0x563243 @0x300A` | 待测 | 待测 | 待测 | 待测 | 待测 | 待测 |
| 长焦 S5KJN1 / `0x0713` | `0x38E1 @0x0000` | 待测 | 待测 | 待测 | 待测 | 待测 | 待测 |
| 超广角 S5KJN1 / `0x0772` | `0x38E1 @0x0000` | 待测 | 待测 | 待测 | 待测 | 待测 | 待测 |

### 3.2 其余子系统验收准绳（不能用作替代证据的反例）

| 分组 | 必须保留的验收证据 | 不能替代通过的反例 |
| --- | --- | --- |
| 引导、CPU、内存、UFS | 版本对应、进桌面、逐核在线、负载/空闲状态、重启前后文件可读、长跑无异常 | 槽位回读、软件内存窗口值、分片校验 |
| 显示、GPU、背光 | 同素材色彩与裁切对照；分亮度记录面板刷新、呈现帧间隔、卡顿、温度、息屏恢复 | 启动参数 `120` 或单张截图 |
| 触控、按键、传感器 | 多指边缘、长按唤醒；横竖屏切换；明暗变化、近远遮挡、罗盘跟转分别留证 | HID 枚举或样本计数 |
| 音频、马达、灯 | 左右分声道、主麦录放、听筒/耳机路由；振动、锁屏灯、控制中心、拍照闪光分记 | 服务启动或单一入口可用 |
| Wi-Fi、蓝牙 | 按频段记录接入、取址、联网、重连与吞吐；BLE、HID、A2DP/HFP 及共存分记 | 扫描可见、固件版本或能开启开关 |
| 蜂窝、定位 | 识卡、驻网、短信、数据、双向语音、IMS、双卡分记；室外首次与连续定位 | 基带 Stage 1B 启动、指南针或网络定位 |
| 电源、RTC、休眠 | 充电曲线、协商功率、温度、离线重启时钟、待机耗电与唤醒后外设状态 | 电量百分比、屏幕熄灭 |
| USB、IR、NFC、视频 | USB 重插传输与主机模式；红外接收端响应；测试标签读卡；视频逐格式硬件会话与帧数 | 单次枚举、开机探针或软件解码 |
