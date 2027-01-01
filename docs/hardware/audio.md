<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 音频子系统（WCD9385 + 双 CS35L41 + AudioReach）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| 双 CS35L41 立体声扬声器 + 底部主麦（AMIC1） | 是 | 是（`check-audio-dsp/mix/init-flow/clock/pd`、`AudioI2cDiagTests`） | 是 | 是 | **未验证** | 12-15 实机确认左右均衡（左 0.107 / 右 0.117 RMS）与底部主麦 `StartIO DigitalMic r=0`；12-23 反馈音频稳定 |
| 48 kHz 定点 DSP（`audio-eq=1..3`）与 EINT 故障降级 | 是（DSP 默认 `0` 旁路） | 是（`check-audio-dsp-host`） | 是 | 是 | **未验证** | 无实机听感与故障注入验收 |
| 本地回铃音下行混音（`NuwaVoiceCall` + `AudioProbe`） | 是（仅 local ringback；无 VCPM/上行/完整通话音频） | 是（`test_nuwa_voice_call.py` 30 例：10 case × 3 编译器） | 源码已接入（未重建） | 否 | **未验证** | 无 |
| 副麦诊断/双麦采集（`audio-mic=1/2`） | 是（默认 `0` 关；硬件映射未验证） | 是（`check-nuwa-audio-gaps-host`、`audioreach_host` 212 项） | 是（默认关） | 是（默认关） | **未验证** | 无 |
| 听筒单扬声器（`NuwaAmpRoute.h`）& USB-C 模拟耳机（`NuwaHeadsetCore.h`） | 双功放已接路由，听筒与耳机不可用 | 是（`check-audio-dsp-host`、`check-nuwa-audio-gaps-host`） | 听筒无固件时拒绝，耳机仅宿主模型 | 否 | **未适配** | 无 |
| 蓝牙音频（`BTAudioHALPlugin.driver`） | 仅暂存系统插件 | 打包哈希检查 | 是 | 是 | **未验证** | 无 A2DP/HFP-SCO 实机验收 |
| USB-C 数字音频（UAC） | **未适配** | — | 否（prelink 无 UAC kext） | 否 | **未适配** | 无 |

---

## 2. 硬件规格、总线、供电与共享资源

- **Codec 与功放**：Qualcomm WCD9385 codec（复位 GPIO108，micbias 2750 mV，BOB1 3.296–3.96 V）+ 两颗 Cirrus Logic CS35L41 智能功放；nuwa DTS 禁用 WSA/WSA2 与 DMIC。
- **CS35L41 I2C 与声道映射**：
  - GENI I2C 总线 `0x00880000`（QUP2 SE0），19.2 MHz 源 + 400 kHz 时序候选（`CLK_CFG=0x21`、`SCL_COUNTERS=0x503018`）。
  - 底部功放 `amp 0`：`0x40`，I2S **Slot 1**（右声道），复位 GPIO183；顶部功放 `amp 1`：`0x42`，I2S **Slot 0**（左声道），复位 GPIO182；nuwa 复位引脚驱动强度 `(1<<9)|(7<<6)`（16 mA），释放等待 10 ms，首读 4 字节 DEVID 最多重试 3 次（间隔 10 ms）。
  - 内部 CS35L41 DSP 当前旁路（无 `.wmfw`/`.bin` 加载器），板级默认增益 18 dB。
- **麦克风**：默认仅启用底部主麦 AMIC1（MICBIAS1 2.75 V、ADC1、SoundWire TX DEC2）；顶部副麦 AMIC5（ADC4 / MICBIAS4 `0x3026`）为 opt-in 诊断路径且硬件映射未实测。
- **无 3.5 mm 耳机孔**：USB-C 模拟耳机对应 `fsa4480@42`（`i2c@0x00988000`，GPIO7 `sbu_uart_en`）+ WCD938x HPHL/HPHR + AMIC2/ADC2，RX SoundWire 与 PM8550B 线性马达共享，当前未接入生产代码。

---

## 3. 代码入口与构建接线

- **内核（已编入 `#16`，`build-nuwa-legacy-display-27.py` 传入 `-DNUWA_AUDIO_CS35L41=1`）**：
  - `package/AudioProbe.cpp`、`package/NuwaCs35l41.{c,h}`、`package/GeniI2c.{c,h}`、`package/ShengAudioService.cpp`、`package/ShengGpr.c`、`package/ShengAudioReach.c`（已修正 `RD_SH_MEM_EP_DATA_BUFFER_DONE_V2` 偏移为 0）。
  - 通话回铃音（r5，宿主验证）：`package/NuwaVoiceCall.c` 增加 `nuwa_voice_mix_ringback()`，在 `NuwaVoiceLocalRingback` 阶段把 48 kHz 单声道回铃以饱和叠加写入交错立体声；`package/AudioProbe.cpp` 在非测试音播放 period 中通过 weak_import 调用它。`nuwa_voice_audio_available()` 仍为 0。
  - 核心策略头文件：`NuwaAudioDsp.h`（纯定点 Q30/Q8 48kHz：95Hz 二阶 Butterworth HPF、平衡/人声 biquad、220Hz 分频、2:1 压缩器、-1 dBFS 限幅器）、`NuwaAudioI2cClock.h`、`NuwaAudioPd.h`、`NuwaAudioRetry.h`、`NuwaMicRoute.h`、`NuwaWcd938xMic.h`、`AudioI2cDiag.h`。
  - r6：`AudioProbe.cpp` 用 `NuwaAmpRoute.h` 约束声道、增益与上电；默认 `audio-route=0` 立体声。`audio-route=1` 缺 HALO 固件时在初始化功放前拒绝，不用外放代替听筒。部分上电失败时尝试关闭所有已探测功放。`NuwaHeadsetCore.h` 仅宿主测试，不操作 GPIO7/FSA4480。
- **用户态 HAL 与系统修补**：
  - `hal/ShengAudioPlugIn.c`（`scripts/build-sheng-audio-hal.py`，`arm64e-apple-ios18.0`）+ `board.toml` `audio_system_plugins = ["BTAudioHALPlugin.driver"]`。
  - ADT `[adt.product.audio.u32] acoustic-id = 8004`。
  - `board.toml` `text_fixups` 含 8 处 `VirtualAudio` 补丁，绕过无 Apple AOP 扬声器保护与 `IsVirtualDevice` 判定。
  - `patches/xnu-11417/{zzyd-sheng-audio-addon-mount,nuwa-audio-hal-nonunion}.patch`。
- **与传感器共享 FastRPC**：`AudioProbe.cpp` 的 `fastRpcRxHook` 在上下文低字节为 `SSR_PD_SENSORS (2)` 时直接返回，防止传感器 PD 帧覆盖 `audiopd` 应答。

---

## 4. 启动参数与默认行为

| 参数 | `#16` 有效值 | 说明 |
| --- | --- | --- |
| `audio` | `5`（`board.toml`） | 启用音频探针与服务 |
| `adsp` | `2`（`board.toml`） | 启动 ADSP 与 AudioReach GPR 通道（音频强依赖） |
| `log-audio` | `1`（`board.toml`） | 开启音频 BootLog 行 |
| `audio-eq` | 默认 `0`（旁路） | 可选 `1` balanced / `2` dialogue / `3` balanced+width |
| `audio-mic` | 默认 `0`（AMIC1 单声道） | 可选 `1` AMIC5 诊断 / `2` AMIC1+AMIC5 双声道（硬件未验证） |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-15 / `22G100` | `1241e0c` + 热补丁 | 双扬声器左/中/右分声道录屏与底部主麦 | 左 RMS 0.107 / 右 0.117 / 双声道 0.155，用户确认正常；`StartIO DigitalMic r=0` | 实机日志 + 录屏频谱（历史开发与实机归档） | `#16` 回归、DSP、EINT、400kHz I2C |
| 2026-12-23 / `22G100` | `2868920` 前序 | 日常使用音频反馈 | 用户确认音频整体稳定 | 用户反馈（历史开发与实机归档） | 听筒、副麦、耳机、BT/USB-C 音频 |
| 2026-12-22–28 / Host | `6e93e6f` 前序 | DSP/EINT/I2C/AudioReach/audio-gaps 宿主套件 | 全绿 PASS | 宿主单测 | 非硬件波形或声学验收 |
| 2027-01-01 / Host | r5 | 本地回铃音混音与停音路径 | `test_nuwa_voice_call.py --cc gcc --cxx g++`：30 cases PASS（C11 + C++17/gnu++2b，-Werror），21 个回铃采样与公式一致；`check-audio-dsp-host.py`、`check-nuwa-audio-gaps-host.py`、`check-audioreach-host.py`（212 checks）、`test_nuwa_audio_profile.py`（43 cases）PASS | 宿主单测 | 非实机通话音频、VCPM、上行/下行路由或声学验证 |

---

## 6. 已知缺口、未适配项与外部依赖

1. **硬件确认缺口**：`400 kHz` I2C 时序（`0x21`/`0x503018`）与首读 NACK 彻底消除需在 `#16` 核查 `[audio-i2c-clock]` 结果 0 与真实 DEVID；`audio-eq=1..3` 听感与 EINT 温控降增益（18 dB → 8 dB，每 2 dB 步降、8 次健康轮询恢复）未实测。
2. **未适配音频路由**：顶部听筒模式、双麦降噪/波束成形、USB-C 模拟耳机（FSA4480 寄存器仍为占位）、USB-C UAC 数字耳机。
3. **厂商校准依赖**：无 ACDB（`Forte_acdb_cal.acdb`）与 CS35L41 DSP 固件（`spk-cali`/`spk-prot`/`T-handset.txt`）加载器，原厂音频 blobs 不入仓。
4. **通话音频仍未适配**：r5 仅把本地回铃音混入已有立体声播放 period，没有 AudioReach VCPM 语音图、VOICEMMODE 子图、ACDB 校准或上行/下行通话路由；`nuwa_voice_audio_available()` 恒为 0，不能据此声称通话音频可用。

---

## 7. 诊断观测项

- `BootLog` 行：`[audio-clock]`（`native_audio_clock[4]`）、`[audio-i2c-clock]`（`native_audio_i2c_clock[16]`）、`[audio-i2c]`（`native_audio_i2c[16]`）、`[audio-i2c-amp]`（`native_audio_i2c_amp[6][24]`）、`[audio-i2c-first]`、`[audio-pd]`、`[audio-route]`、`[audio-mix]`。
- 故障日志：`[audio-fault] amp=... action=...`。

---

## 8. 实机验收标准与反例

- **通过条件**：`[audio-i2c-clock]` 返回 `0`、两颗 CS35L41 读出真实 DEVID/REVID 且零 NACK；左右分声道播放音量/相位一致；录音回放主麦清晰无爆音；蓝牙配对后单独记录 A2DP 与 HFP/SCO。
- **反例**：`audio=5` 开启、`ShengAudioService` 启动或单次无 NACK 探针不等于双声道/录音/蓝牙音频通过；本地回铃音混音通过不代表通话音频或 VoLTE 可用；历史 12-15 录屏不替代 `#16` 复测。
