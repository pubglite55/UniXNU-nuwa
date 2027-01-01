<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 基带、蜂窝通信与 GNSS（Snapdragon X70 MPSS）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| Stage 1B 启动探针（MPSS / GLINK / IPA / GSI / CommCenter 桥） | 是（opt-in `baseband=1`） | 是（`check-nuwa-baseband-host` Stage 1 + C11 12 组 + C++17 13 组） | 是（内核 + `/usr/libexec/qcom-cellular`） | 是（`#16` CI 注入 `baseband=1`） | **未验证** | 12-27 `db9736a` 通过启动探针（`st=11 rc=0 glink=1 svc=49 ipa=5 gsi=1 cc=1`，无 panic） |
| Stage 3 移动数据（WAN / QMAPv5 / `pdp_ip0`） | 控制面门控已入树（默认 `baseband-data=0` 关） | 控制面门控 host 测试通过 | 是（默认关闭） | 是（默认关闭） | **从未实机验证** | 无任何数据封包或上网实测 |
| Stage 4 IMS / VoLTE / SIM2 DSDS / 短信 / 双向语音 | 控制面门控已入树（默认 `baseband-ims=0` / `baseband-ims-sim2=0` 关） | 控制面门控 host 测试通过 | 是（默认关闭） | 是（默认关闭） | **从未实机验证** | 无识卡、驻网、短信、通话音频或 VoLTE 实测 |
| WDS attach profile 缓存 / UIM recovery / IPA WAN 宿主 harness | 是（UIM reprovision 默认关闭） | 是（`check-nuwa-baseband-host.py`：WDS attach/UIM、`QcomIpaWan.inc` mwOpen + 二次 0x23） | 源码已入清单（未重建） | 否 | **未验证** | 无 |
| GNSS 定位（QMI LOC `0x10`） | 仅见接口级代码 | — | — | — | **未适配/未验证** | 无首次搜星、轨迹或定位服务实测 |

---

## 2. 硬件规格、总线、供电与共享资源

- **基带平台**：Qualcomm Snapdragon X70（SM8550 集成 MPSS 处理器）+ IPA v5.5 + GSI 3.0。
- **保留内存布局（`package/NuwaModemReserved.h` & `porting.toml`）**：
  - PAS `0x26` MPSS DTB：`0x9b000000 + 0x80000`
  - PAS `4` MPSS 镜像：`0x8a800000 + 0x10800000`
  - PAS `0x0f` IPA 固件：`0x9b080000 + 0x10000`
  - IPA GSI：`0x9b090000 + 0xa000`
  - low-meta：`0x81480000 + 0x5000`
  - `cdsp_region` RMTFS 共享区：`0x9c900000 + 0x2000000`（FDT#2 合计约 32.6 MiB 保留区已从 `GpuMemoryPool` 挖出）。
- **中断与 SMMU**：
  - IPCC client 2 走 GIC **SPI 229**，由 `AdspProbe.cpp` 在 `nuwa_baseband_ipcc_armed != 0` 时分发给 `nuwa_modem_ipcc_irq`。
  - APPS SMMU 4 KiB：`QcomIpaSmmu.c` 映射 AP SID **`0x4a0`**（显式拒绝 uC SID `0x4a2`），分配前必须持有 `kits/Sm8550Platform/Sm8550Gcc.c` 的唯一强锁 `sm8550_apps_smmu_lock`，并设置 `banks-1` 及 UFS/Wi-Fi/USB/DPU/Video 禁用列表（注意：**尚未建立实机全外设 SMMU bank 占用清单**）。
- **固件与 EFS 访问策略（运行时只读，不入仓）**：
  - `NuwaBasebandProbe.cpp` 直接从本地 UFS FAT `modem_a`/`modem_b` 读取 `image/modem.mdt`、`image/ipa_fws.mdt`、`image/modem_dtb.mdt` + `.bNN`。
  - EFS（`modemst1`/`modemst2`/`fsc`/`fsg`）仅从 GPT 只读预加载到 RAM，所有 TFTP `/readwrite/`（8×1 MiB）写入限定在 RAM 覆盖层，**不回写手机原始 EFS 分区**。

---

## 3. 代码入口与构建接线

- **内核（已编入 `#16`，`build-nuwa-legacy-display-27.py` 传入 `-DNUWA_BASEBAND=1 -DNUWA_BASEBAND_RUNTIME_CHIP`）**：
  - `drivers/QcomSdx70Baseband/transport/{QcomGlink.c,QcomQrtr.c,QcomRmtfs.c,QcomTftp.c,QcomSdx70Mpss.cpp}`（符号去重：`QcomGlink.c` 重命名为 `sdx70_glink_*`，复用 `package/` 已有的 `QcomSmem`/`QcomMdt`/`QcomSmp2p`/`QcomQmp`/`QcomRpmh` 与 `kits/ArmSmmu4K`）。
  - `drivers/QcomSdx70Baseband/ipa/QcomIpaSmmu.c`、`commcenter/coachz_baseband.cpp`（`.late.o` 延迟注册，上报 `BasebandRadioType=SDX70`）。
  - 板级胶水：`package/NuwaBasebandProbe.cpp`、`package/NuwaBasebandGate.{c,h}`、`package/NuwaModemReserved.h`、`package/BootWatchdogPolicy.c`（当 `baseband!=0` 时在 `lite=1` 下放行 `com.apple.CommCenter`）。
- **参考适配（r5，宿主验证）**：`drivers/QcomSdx70Baseband/commcenter/CommCenterAttachProfile.inc` 增加 WDS attach profile 缓存与 client lifetime/epoch 校验；`CommCenterUimRecovery.inc` 改为显式 opt-in（`xigua-uim-reprovision` 默认 0）并增加 PIN-safe/AID 过滤；`coachz_baseband.cpp` 接线 `bb_uim_recovery_*` / `bb_attach_*`；`tests/test_sdx70_baseband.c` 增加 `cc_test` 与基于真实 `QcomIpaWan.inc` 的 `wan_test_harness`（timers=1→23、timers=0→19、二次 0x23、GSI IEOB attach/arm/ISR）。
- **用户态代理（已编入 `#16`）**：
  - `drivers/QcomSdx70Baseband/userspace/QcomCellularAgent.mm` → 由 `scripts/build-nuwa-cellular-userspace.py` 在 `NUWA_BASEBAND=true` 时交叉编译并签名，经 `build-appleid-userspace.py` 暂存为 `/usr/libexec/qcom-cellular`（launchd 标签 `org.unixnu.qcom.cellular`），仅在内核校验通过后才向 `configd` 发布 `pdp_ip0`。

---

## 4. 启动参数与默认行为

| 参数 | 默认 `board.toml` | `#16` CI 镜像 | 说明 |
| --- | --- | --- | --- |
| `baseband` | **未设置（默认关）** | **`1`**（CI 注入） | 启用 Stage 1B MPSS/IPA/CommCenter 探针与放行 `CommCenter`；**严禁写入默认 `board.toml`** |
| `baseband-chip-id` | 未设置 | 未设置（默认 `0x001FE0E1`） | 运行时覆盖 Sahara 芯片 ID（22G100 D64AP `CommCenter` 所需值尚未实证） |
| `baseband-data` | 未设置（关） | **未设置（关）** | Stage 3 移动数据 WAN DMA / GSI 门控（须同时 `baseband=1`） |
| `baseband-ims` | 未设置（关） | **未设置（关）** | Stage 4 SIM 1 IMS DCM 门控（须同时 `baseband=1`） |
| `baseband-ims-sim2` | 未设置（关） | **未设置（关）** | Stage 4 SIM 2 IMS 门控（须同时 `baseband=1` 与 `baseband-ims=1`） |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-27 / `22G100` | `db9736a` / CI `52017970658` | Stage 1B 启动探针（`baseband=1`） | `baseband: st=11 rc=0 glink=1 svc=49 ipa=5 gsi=1 cc=1`；`baseband-probe: st=3 rc=0 efs=4 tstat=8 twr=2 tmiss=3 fat=1 lock=1`；无 panic | 两次实机诊断（2026-12-27 实机诊断归档） | 不代表识卡、驻网、数据、短信、语音、IMS、VoLTE 或 `#16` 回归 |
| 2026-12-28 / `22G100` | `6a21166` / Bitrise `#8` | 用户态代理拉起 | `qcom-cellular`（PID 39）存活 | 实机进程观察（历史开发与实机归档） | 不代表 `pdp_ip0` 发布或网络可用 |
| 2026-12-27–28 / Host | `6e93e6f` 前序 | `check-nuwa-baseband-host.py` | Stage 1 5 组 + C11 12 组 + C++17 13 组 + 门控测试 PASS | 宿主单测 | 非真实基带射频或运营商网络验证 |
| 2027-01-01 / Host | r5 | WDS attach profile / UIM recovery / IPA WAN host harness | `check-nuwa-baseband-host.py` PASS：WDS attach/UIM、`QcomIpaWan.inc` mwOpen（timers=1→23, timers=0→19）与二次 0x23 Live Update、GSI IEOB；`QcomSdx70Mpss.cpp` 未被该宿主检查编译 | 宿主单测 | 非实机基带/ARM/目标构建；无信号、通话、数据或 UIM 行为结论 |
| 2027-01-01 / Host | r6 | MPSS 启动、WAN/IMS 配置、语音回调 | 从 `QcomSdx70Mpss.cpp` 提取启动和开关函数；线程创建失败释放 TX 锁、重试、8 组 WAN/IMS/SIM2 组合与回铃启停通过 | `check-nuwa-baseband-host.py`（C++17 / gnu++2b） | 内核线程、物理总线及射频未在宿主运行 |

---

## 6. 已知缺口与未适配项

1. **无端到端蜂窝能力验收**：SIM 识别、运营商驻网、信号强度、PDP 数据收发、短信收发、双卡 DSDS、VoLTE/IMS 承载与双向通话音频路由均未完成实机验证。
2. **IODT 与芯片 ID**：`/baseband` ADT 节点已按 22G100 D64AP DeviceTree 写入 `board.toml`（`[adt.baseband.*]` + `[adt.product.string] baseband-chipset = "mav21"`；UniXNU `6a8a363` 的 `devicetree.py` 直接发出，无需改 UniXNU）；`nuwa-vmm-present-proc-filter.patch` 默认隐藏名单补 `CommCenter`/`abm-helper`/`CommCenterRootHelper`/`BasebandUpdater`/`MobileGestaltHelper`/`fuxi-logdump`（消除 `IsVirtualDevice` 根因）。以上均为宿主/静态验证、**待实机验证**；D64AP `CommCenter` 真实芯片 ID（`baseband-chip-id=`）与 Sahara PK-hash 分类仍待实证。
3. **SMMU bank 共存风险**：全外设并发运行时的动态 SMMU bank 占用清单尚未实机建立。
4. **GNSS 未适配闭环**：仅有 QMI LOC `0x10` 接口痕迹，无搜星/定位实测证据。
5. **r5–r6 验证范围**：WDS attach cache、UIM recovery 与 IPA WAN 通过宿主单测。MPSS 启动测试替代了内核边界调用，不等同于编译或运行完整驱动。UIM reprovision 默认关闭；D93AP 仍为 `example=true`，只做预检。

---

## 7. 诊断观测项

- `sysctl kern.unixnu_als_diag`（`BootDiagExport.c` 追加两行）：
  - `baseband: st rc dsm rmtfs dtb dauth minit mauth iauth qmp smp2p glink svc ipa gsi cc`（源自 `native_sdx70_boot_stats[16]`）
  - `baseband-probe: st rc efs tstat twr tmiss fat lock`（源自 `native_nuwa_baseband_stats[8]`）

---

## 8. 实机验收标准与反例

- **通过条件**：分阶段独立验收——先确认 `#16` Stage 1B 无回归；再在独立测试中分别开启 `baseband-data=1` / `baseband-ims=1` 逐项留证识卡、驻网、双向短信、数据流量、双向语音清晰度、IMS 注册与双卡切换；GNSS 须在室外记录首次冷启定位时间与连续轨迹。
- **反例**：`cc=1`、`qcom-cellular` 存活、指南针转动或基于 Wi-Fi 的网络定位均**不能**证明蜂窝通信或 GNSS 定位可用。
