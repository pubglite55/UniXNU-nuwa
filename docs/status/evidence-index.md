<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 证据索引（CI / 离线核验 / 历史实机）

> **使用准则**：证据按时间、OS 基线、源码提交与构建号严格绑定。任何历史记录只能证明**当时版本**在**所记录条件**下的观测结果，严禁跨 OS（如 iOS 27 `24A446` → iOS 18 `22G100`）或跨提交冒充当前 `#16`（`6e93e6f`）验收。对外公开引用前须剔除设备序列号、UDID、本机绝对路径与含个人标识的日志原文。

---

## PR #3 · r5–r6 宿主证据（2027-01-01）

| 检查入口 | 通过范围 | 不覆盖 |
| --- | --- | --- |
| `check-d93-xnu.py`、`test_nuwa_startup.py` | 23/23 补丁，D64AP 与 D93AP 启动依赖各 14/14 | D93AP 镜像和实机启动 |
| `check-nuwa-baseband-host.py` | MPSS 启动函数提取、线程失败释放锁后重试、8 组 WAN/IMS 配置、真实语音回调、WDS/UIM/IPA | XNU 工作线程、驻网与真实数据收发 |
| `check-audio-dsp-host.py`、`test_nuwa_voice_call.py`、`test_nuwa_audio_profile.py` | 双功放部分上电失败回滚、EINT、通话状态与混音 30 例、音频隔离 43 例 | 听筒固件、模拟耳机与通话上下行 |
| `check-usb-audio-0004.py` | 补丁哈希、105 个 XDCI 私有槽、音频失败路径 | USB 枚举及重插 |
| `check-battery-host.py`、`nuwa_flash_host.c` | battmgr 8175 项、热控 226 项、闪光 145 项 | 板上热敏通道、功率曲线和拍照同步 |

## 22G100 原生页证据

[五包对照及复核命令](native-pages.md)：Bitrise #30 为 4 KiB 对照，#32–35 的 16 KiB 请求均未落实到成品。每包独立内核、`boot` 与 `cust` 内核分别核对。无对应实机页值。

## 一、历史实机与构建关键里程碑（按时间倒序）

| 日期 / OS | 提交 / 构建 | 证据类型 | 核实观测内容 | 证据出处（归档摘要） | 未覆盖范围 / 限制 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-29 / `22G100` | `6e93e6f` / Bitrise `#16` | 编译 + 离线核验 + 写入收据 | `prelink` 0/0、137 补丁、`H16ISP.mediacapture` 211 KB、APFS 1B + FIPS 未变、`boot_b`+`cust` 写入并回读 `slot b` | Bitrise `#16` 离线核验报告（`_verification.json`）与写入收据（`flash-6e93e6f-receipt.json`） | **无开机、USB 枚举、四摄出图或任何功能实机证据** |
| 2026-12-28 / `22G100` | `82484d1` / Bitrise `#15` | 写入收据 + 用户反馈 | 商店可下载但已装 App 启动闪退；iCloud 照片可同步但端到端加密数据提示未同步且点击继续无效；壁纸添加卡死重启 | 写入收据（`flash-82484d1-receipt.json`）、历史开发归档 | 不含 `9f3463f` 与 `#16` 相机改动；图片偏色截图来自 `#13` 阶段，未证明 `#15` 上仍偏色 |
| 2026-12-28 / `22G100` | `d92f603` / Bitrise `#13` | 写入收据 + 实机日志/诊断 | `apsd` 连上苹果推送、`fuxi-anisetted` 注入 Redwood ADI；定位 App Store 图片 YCbCr 420 偏色、已装 App `hw.nuwa_fp_stats reg=0 miss=33` 与 iCloud 22G100 选择器不匹配 | 写入收据（`flash-d92f603-receipt.json`）、历史开发归档 | 未确认新补丁修复效果 |
| 2026-12-28 / `22G100` | `6a21166` / Bitrise `#8` | 实机运行日志 | 顺利进桌面；`redwood_nacd` / `redwood_fpd` / `fuxi-anisetted` / `qcom-cellular` 全活；真机首次直通苹果实网跑通 FairPlay SAP v1 握手签出 501 B；坐实 `fuxi-sapd` 5s 超时截断根因 | 写入收据（`flash-6a21166-receipt.json`）、历史开发归档 | 旧 `fuxi-sapd` 偶发 `-42151`，后于 `#9` `610c31e` 修复 |
| 2026-12-27 / `22G100` | `db9736a` / Actions `52017970658` | 实机日志 + 用户实测 | **指南针表盘跟转通过**；9 路 HID `err=0`、`k7/k8 st=3`（`ok=12111→18879`, `ovf=0`）；**基带 Stage 1B 探针通过**（`st=11 rc=0 glink=1 svc=49 ipa=5 gsi=1 cc=1`，无 panic）；设置中 Apple 账户可登录但慢 | 写入收据（`flash-db9736a-receipt.json`）、2026-12-27 实机诊断归档、历史开发归档 | 不代表指南针绝对航向精度；不代表蜂窝信号/数据/通话/IMS；当时商店与 iCloud 均未通过 |
| 2026-12-26 / `22G100` | `f5257e3` / Actions `51922040479` | 实机日志 | **自动旋转日志通过**（`UP=0x20/0x8a Orientation: 20`）；传感器 >10 分钟不断流（~370 pkt/s，`ovf=0`，ALS 84 次、Prox 25 次）；反汇编实机 `locationd` 坐实指南针 100B v2 根因 | 写入收据（`flash-f5257e3-receipt.json`）、历史开发归档 | 未记录自动旋转用户视觉确认；未测 `#16` 回归 |
| 2026-12-24 / `22G100` | `2b4482b` / Actions `51556337506` | 写入收据 + `usbmux` 枚举 | 刷入后 48s 内 `usbmux` 枚举 `iPhone14,3 / 18.6.2 / 22G100` | 写入收据（`flash-2b4482b-receipt.json`）、历史开发归档 | Batch24/25 120fps 与背光去抖未见后续实测闭环 |
| 2026-12-23 / `22G100` | `18f9068` / `2868920` | 用户实测反馈 | 确认 **Wi-Fi 自动连接、自动亮度（ALS）、锁屏手电筒、音频稳定、亮度拖动顺滑无卡死**；确认洋红横带仍存在并决定暂搁置；当时自动旋转/指南针/距离未通、控制中心手电筒缺失 | 写入收据（`flash-2868920-receipt.json`）、历史开发归档 | 旧版本反馈，不作为 `#16` 复测结论 |
| 2026-12-21 / `22G100` | `d1c2a75` / Actions `50732677552` | 实机 spindump + syslog | 放大模式 `1125×2436` 下 `native_legacy_blit` 降至 `0/69`、`backboardd` CPU `0.86%`、`nuwa-gpu-scanout` 挂接成功；Wi-Fi 自动连网并收发 HTTPS/UDP；抖音正常启动存活 | 历史开发归档 | 仅针对当时显示/Wi-Fi 2.4GHz 状态 |
| 2026-12-15 / `22G100` | `1241e0c` + 热补丁 `local-fix-haptics-2800mv` / `2200mv` | 实机日志 + 录屏频谱 + 用户反馈 | **双 CS35L41 扬声器左右均衡**（左 RMS 0.107 / 右 0.117）；**底部主麦** `StartIO DigitalMic r=0`；**马达** 2800mV 手感确认（随后源码改为 2200mV）；**蓝牙** `BTFW.HAMILTON 2.0.0` `3.2 Mbps` + BLE 扩展扫描；**电池** `pct=64% mv=3975 cap=4767/4820 temp=28.2C`；**按键** `pon_apid=560 gpio_apid=583`；**温控** `period=200ms`；证实缺 `awdl0` 致 AirDrop 不可用 | 历史开发归档 | 历史对照基线；2200mV 与后续音频/蓝牙改动仍需在 `#16` 复测 |
| 2026-11-28 / `24A446`（iOS 27） | `cea9aa7` / `ff754ba` | 历史实机（跨 OS） | iOS 27 阶段验证 SHLOG001 v5（143 slots）与 FTM5 触控解锁、SHNGDATA 恢复 | `porting.toml` | **iOS 27 历史记录，严禁用于验收 22G100（iOS 18）** |

---

## 二、宿主门禁证据（非实机验收）

在 `6e93e6f`（`#16`）合入前，本地宿主门禁记录如下（均基于 Windows MinGW / Python，**不含 iPhoneOS SDK / arm64e 编译，且未启 ASan**）：

- **相机**：`nuwa_camera_pattern_host` 242,112 项断言、`nuwa_camera_fill_host`、`nuwa_camera_formats_host`、`nuwa_camera_dict_merge_host`、`nuwa_vcp_cfg_host`、`check-qcomcamera.py`（8 套 C + Darwin + verify-mainline）、`nuwa-modes.py --check`（四模组）均 PASS。
- **传感器 / Wi-Fi / 音频 / 红外 / NFC / 基带 / GPU / 账户**：详见各子系统文档第 5 节及 `pre-push-check.py`（15 个 `porting.toml` 区域、180 补丁 / 261 脚本，在 `82484d1` 与 `f593950` 全绿）。

---

## 三、公开归档边界

- 原始 CI 产物镜像、安装种子（`data.dbr` / `inputs.json`）、本地刷机收据与含个人/设备标识的实机日志均留存在本地离线归档，不提交至本公开仓库。
