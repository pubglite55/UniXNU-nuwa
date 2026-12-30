<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 固件清单、依赖锁定与专有文件隔离边界

## 1. 固件来源与校验矩阵（`proprietary-files.txt`）

以下汇总依据 `proprietary-files.txt` 及各暂存脚本，明确区分**来源一致性已确认**与**仍借用 `sheng` 或未核验 ROM 匹配**的项：

| 子系统 | 固件文件 | 大小 | SHA-256（前 16 位） | 来源与消费脚本 | 来源核验状态与风险 |
| --- | --- | ---: | --- | --- | --- |
| **视频（VPU30）** | `qcom/sm8550/sheng/vpu30_4v.mbn` | 2,306,664 B | `56c41b7b28694d26` | `sheng-firmware` (`2c1e2729`)；`scripts/stage-video-firmware.py` → `/private/var/ngpu/firmware/qcom/sm8550/sheng/vpu30_4v.mbn` | 使用 `sheng` 镜像；未做 nuwa 实机视频解码验收 |
| **GPU（Adreno 740）** | `qcom/gmu_gen70200.bin` | 66,844 B | `1a2a419c39046d31` | `sheng-firmware` (`2c1e2729`)；`fetch-adreno-inputs.py` → `build-adreno740-kits.py` | 通用 SM8550 GMU |
| **GPU（Adreno 740）** | `qcom/a740_sqe.fw` | 75,380 B | `6d38046654333a6a` | 同上 | 通用 SM8550 SQE |
| **GPU（Adreno 740）** | `qcom/sm8550/sheng/a740_zap.mbn` | 12,088 B | `4fd56fefa82c82a6` | 同上 | **注意**：当前为 `sheng` 签名 ZAP，nuwa 原厂 ZAP 提取仍在追踪 |
| **Wi-Fi（WCN7850）** | `ath12k/WCN7850/hw2.0/amss.bin` | 6,090,816 B | `43aadfd3df887f27` | `linux-firmware` (`a4ce85e9`)；`firmware/wcn7850/manifest.json` → `build-wifi-userspace.py` | 与 `sheng` WFW1 SHA-256 比对一致；支持 GitLab + kernel.org 重试 |
| **Wi-Fi（WCN7850）** | `ath12k/WCN7850/hw2.0/m3.bin` | 299,660 B | `0e72f44df7defc26` | 同上 | 同上 |
| **Wi-Fi（WCN7850）** | `ath12k/WCN7850/hw2.0/board-2.bin` | 2,431,968 B | `6a98237c743d8647` | 同上 | 同上 |
| **蓝牙（QCA）** | `qca/hmtbtfw20.tlv` | 231,484 B | `e757354efe4af426` | `sheng-firmware` (`053da477`)；`firmware/bluetooth/manifest.json` → `stage-bluetooth-firmware.py` | 借用 `sheng-firmware`；历史实机日志加载 `BTFW.HAMILTON 2.0.0` |
| **蓝牙（QCA）** | `qca/hmtnv20.bin` | 9,036 B | `8c54ce84da45b71d` | 同上 | 借用 `sheng-firmware` |
| **传感器（QSH SSC）** | `firmware/sensors/pack.bin`（已入仓） | 194,080 B | `3dc82ba6ff4da9bf` | `SSCPACK1`（69 项：61 文件 + 8 目录），源自 nuwa ROM `OS3.0.312.0.WMBCNXM`；`scripts/stage-sensors-pack.py` → `/private/var/ngpu/firmware/sensors/pack.bin` | **未核验**是否与测试机实装 ROM 一致 |
| **基带（X70）** | `modem.mdt`、`ipa_fws.mdt`、`modem_dtb.mdt` + `.bNN`、EFS(`modemst1/2/fsc/fsg`) | 设备分区直读 | — | 运行时由 `NuwaBasebandProbe.cpp` 从手机本地 UFS `modem_a`/`modem_b` 与只读 GPT 预读到 RAM | **不入仓**；RAM-only 写入，不改写原始 EFS |
| **ADSP** | `adsp.mbn` / `adsp_dtb` 等 | 设备分区直读 | — | `AdspFirmware.c` / `AdspProbe.cpp` 运行时加载 | **不入仓** |
| **历史继承未用项** | `novatek_nt36532_n81a_fw_csot.bin`、`nanosic/MCU_Upgrade.bin` | — | — | `proprietary-files.txt` 继承自 `sheng` 模板 | nuwa 使用 ST FTM5 触控且无键盘盖，不消费这两项 |

---

## 2. 专有与外部依赖隔离红线（严禁入仓）

以下文件**绝不允许提交**至 `UniXNU-nuwa` 或工作区公开文档目录：

1. **相机 83 项专有依赖与 4 份 ODM 模组 bin**：
   - `drivers/QcomCamera/src/QcomCamNuwaModes.h`（85,321 B）仅包含由 `tools/nuwa-modes.py` 从四份 QTI 3.5 ODM bin 提取的寄存器写序列与延迟；原始 bin 的 SHA-256 锁定在 `nuwa-modes.py` `MODULES` 表（Wide `cfebc516...`、Front `1cf87edb...`、Tele `48002799...`、Ultra `d28f0705...`），原始 bin 本身不入仓。
   - 83 项专有相机二进制（23 plugins、4 sensor `.so`、3 actuator、4 EEPROM、2 OIS + `aon_front.pb`、4 sensormodule、6 tuned、5 fdconfig、6 OIS fw、25 CAMERA_ICP）全部排除在仓库外。
2. **音频厂商校准与 DSP 固件**：`Forte_acdb_cal.acdb`、CS35L41 `.wmfw`/`.bin`、`T/B-handset/music/handfree`、`capi_cirrus_sp.so`、`dsp.img` 均不入仓；本树无 ACDB / CS35L41 固件加载器。
3. **FairPlay / SAP 外部引擎**：`libCoreFP.so`、`libstoreapi.so` 仅在 CI 构建阶段通过私有环境变量 `FUXI_FP_ENGINES_URL` 注入，不入仓。
4. **Apple IPSW / SDK / Data Seed / 个人日志**：`iPhoneOS.sdk`、22G100 IPSW、`data.dbr`、`UNIXNU_UNIQUE_CHIP_ID`、`.tmp/`、含个人账号/UDID/序列号的真机日志严禁提交。

---

## 3. Git Submodules、Feeds 与 `#16` 锁定版本清单

### 3.1 设备仓 Git Submodules（`.gitmodules`）

本仓库通过 4 个 Git Submodule 锁定外设驱动（CI 阶段执行 `git submodule update --init --recursive` 并串行应用对应 `patches/*/`）：

| 子模块路径 | 上游仓库 | `#16` 锁定提交 | 设备补丁目录 |
| --- | --- | --- | --- |
| `drivers/ShengUfs` | `UniXNU/ShengUfs` | `d9cdb02ce0f9a601224612cbbc791dc71c101801` | `patches/shengufs/` |
| `drivers/ShengHidInput` | `UniXNU/ShengHidInput` | 见仓库 gitlink | — |
| `drivers/QcomDwc3` | `UniXNU/QcomDwc3` | 见仓库 gitlink（原基准 `d4e96f32`） | `patches/qcomdwc3/`（8 补丁：0001–0004、0006–0009） |
| `drivers/Ath12kWifi` | `UniXNU/Ath12kWifi` | `aa9a1b024ffb5ca782fda6a4f43c23e32f5383af` | `patches/ath12kwifi/`（8 补丁：0001–0008） |

### 3.2 内嵌在设备仓的原生驱动目录（非子模块）

- `drivers/QcomCamera/` — SM8550 CAMSS 纯内核 C11 核心与 Darwin 桥（已编译入 `#16`）
- `drivers/QcomSdx70Baseband/` — Snapdragon X70 MPSS/IPA/CommCenter 与用户态代理（已编译入 `#16`）
- `drivers/QcomIris/` — SM8550 VPU30 与 VideoToolbox 半虚拟化桥（已编译入 `#16`）
- `drivers/QcomQshSensors/` — `SSCPACK1` 与 FastRPC 反向文件服务（源自 `UniXNU/QcomQshSensors@c6d6e7a`，已编译入 `#16`）
- `drivers/QcomGeniSpi/` — GENI SPI 轮询驱动（源自 `UniXNU/QcomGeniSpi@eac47ba`，已编译入 `#16`）
- `drivers/Sm8550Dpu9/` — 2-LM DPU9 头文件原型（**当前未编入内核 archive**，仅作宿主测试）

### 3.3 `feeds.toml` 与 `#16` 核心组件版本（`package.manifest.json`）

| 依赖 | 锁定提交 | 说明 |
| --- | --- | --- |
| `UniXNU`（主框架） | `6a8a3639b16b2bae452034e3701b03d8d9a4b111` | 应用 `unixnu-patches/0001..0014` |
| `UniXNU-sm8550-common`（`soc:sm8550`） | `69cbd21c3b1172c7f5263ac5720302331170791c` | `feeds.toml` 锁定，勿无证据升级 |
| `QcomXnuUsbDebug`（`refer`） | `de6d7548cf85f7c4f10eee3d6936790eb30bf97d` | USB CDC-ACM 调试串口/截屏模块 |
| `driver:Adreno740` | `0bd6c5e4528833401bd635224862c3f111587866` | 叠加 `patches/adreno740/0001` |
| `driver:NativeMetal` | `7b8620cbd28a257d87d67d1ce3298dd4ad7f8911` | 叠加 `patches/nativemetal/0001–0007` |
| `driver:GopFramebuffer` | `53f49cd506aa8e07adcfda22a620a2c70671e5b6` | 叠加 `patches/gopframebuffer/0010,0016,0017,0018` |
| `driver:QcaBluetooth` | `f61266ce4e54bafd0986f967201b0fcc77406f6f` | 22G100 嵌入组件 |
| `driver:ArmCpu` / `ArmDTPlatform` | `13a27d44b1693cfe` / `8491e9868afb0571` | `ArmCpu` 已上游合入 `ArmCpuPsciIdle.h` |
| `driver:AppleKeyStoreState` / `DarwinBoot` / `RamBlock` | `f08daaac` / `28bf7aea` / `847e7207` | 见 `#16` `package.manifest.json` |
| `kit:XnuPrelink` / `ArmSmmu4K` / `VerifiedRoot` / `AdrenoFirmware` / `AdrenoPM4` | `0ac4483f` / `caa70b01` / `974f043d` / `20ad3d7a` / `282606b5` | 见 `#16` `package.manifest.json` |
| `refer:xnu`（`22G100` 实际构建） | `43a90889846e00bfb5cf1d255cdc0a701a1e05a4` | 注意 `unixnu.lock` 顶部记录的 `xnu` 为 `ac9718fb`，实际构建以 `#16` `package.manifest.json` 为准 |
