<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 红外发射器与 NFC（GENI SPI + NXP SN-NCI）

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| 红外发射器（IR Blaster，GENI SPI） | 是（NEC / raw / repeat / burst） | 是（`check-geni-spi-host` 20 长度、`check-nuwa-ir-host` 52,281 项） | 是 | 是（PE 内置 `nuwa-ir=3`） | **从未实机验证** | 无任何实机载波或发射记录 |
| NFC 底层芯片探针（NXP SN-NCI） | 是（RESET / INIT / RF_DISCOVERY 后下电） | 是（`check-nuwa-nfc-host` 618 + 3,394 项） | 是 | 是（PE 内置 `nuwa-nfc=2`） | **从未实机验证** | 无任何实机 I2C/NCI 应答或读卡记录 |
| Apple NFC 框架 / 卡片模拟 / Apple Pay / SE | **完全未适配** | — | 否 | 否 | **未适配** | 无（绝不宣称支持 Apple Pay 或 iOS NFC 读卡） |

---

## 2. 硬件规格、总线、供电与共享资源

### 2.1 红外发射器（`docs/nuwa-ir-blast.md` & `package/NuwaIrCore.h`）

- **控制器与总线**：SM8550 `qupv3_se9_spi`（`spi@884000`, `0x4000` B），QUPv3_2 wrapper `0x8c0000`；GIC SPI `583`（轮询 PIO 模式保持屏蔽，无 GPI DMA）。
- **时钟与引脚**：
  - `GCC_QUPV3_WRAP2_S1_CLK`（vote `0x52010` bits `0/1/2/3/5`；halts `0x233d4/0x233d0/0x233cc/0x23004/0x1e13c`；RCG `0x1e148` DFS 优先选 `19.2 MHz` BI_TCXO，若无精确项回退最接近载波的可用 DFS 档位，非 DFS 读直接 CFG/M/N）。
  - TLMM `GPIO60..63` = `qup2_se1`（func 1，6 mA，无上下拉）。
- **载波编码规则**：
  - 沿用 Linux `ir-spi` 规则：1 个载波周期 = 16 bit SPI，请求 SPI 速率 `carrier_hz × 16`。在 19.2 MHz 时钟下请求 38 kHz 得 `div=32` → 600 kHz SPI → **37.5 kHz 实际载波**（-1.3%）；40 kHz 得 40.0 kHz 精确载波。
  - 上限 `4096 words / 8192 B`（超限直接返回 `EINVAL/-22`，绝不静默截断；38 kHz 下单次最长 burst 107.8 ms，NEC 帧为 2566 words）。

### 2.2 NFC（`package/NuwaNfcCore.h`）

- **芯片与总线**：NXP SN-NCI（`qcom,sn-nci`），挂接 `qupv3_se0_i2c`（QUP1 SE0 `0x00a80000`，wrapper `0x00ac0000`，7-bit 地址 `0x28`，QUP SMMU SID `0xa3`）。
- **时钟、供电与引脚**：
  - GCC wrap1 vote `0x52008` bits `18..22`，RCG `0x18010`，1 MHz I2C 时序（`CLK_CFG=0x11`、`SCL_COUNTERS=(2<<20)|(8<<10)|18`）。
  - TLMM：`GPIO28/29` = `qup1_se0` I2C（func 1，上拉，2 mA）、`GPIO30` VEN、`GPIO12` FIRM、`GPIO31` CLKREQ、`GPIO55` IRQ；GIC SPI `353`（INTID 385）与 TLMM 汇总 SPI `208`（INTID 240）。
  - RPMh 共享电源轨：`ldob15` `1800 mV`（HPM 7，与 Audio/Wi-Fi 共享）；**缺口**：`RPMH_LN_BB_CLK2`（`nfc_ref_clk`）尚无已验证的 cmd-db 资源名，驱动故意未对其投票。
- **板型与 retimer 冲突门控**：由于 nuwa 原厂 ABL DTB 中 `i2c@a80000` 无 `nq@28` 子节点，`NuwaNfcGateSignals` 通过 `hasSe0I2c` 放行 nuwa NFC 总线，同时与 `NuwaUsbRetimerCore.h` 协同确保 USB 不会误写 `0x28`。

---

## 3. 代码入口与构建接线

- **全部编入 `#16` 内核（`scripts/build-nuwa-legacy-display-27.py`）**：
  - 红外：`drivers/QcomGeniSpi/GeniSpi.{c,h}`（源自 `UniXNU/QcomGeniSpi@eac47ba`）+ `package/NuwaIrCore.h` + `package/NuwaIrProbe.cpp`（开机延迟 20 s 初始化，位于马达 18 s 与手电筒 21 s 之间）。
  - NFC：`package/NuwaNfcCore.h` + `package/NuwaNfcProbe.cpp`。
  - 启动钩子与日志：`LegacyDisplayProbe.cpp` 调用探针；`BootLog.c` 输出 `[ir]` 与 `[nfc]` 持久行（即使初始化失败也在清理前快照统计）。

---

## 4. 启动参数与默认行为

| 参数 / Sysctl | `#16` 有效值 | 来源 | 说明 |
| --- | --- | --- | --- |
| `nuwa-ir` | **`3`**（驱动自身缺省 `1`） | `PE_builtin_boot_args` | `0` 禁用；`1` 仅探测+sysctl；`2` 发 NEC `0x00/0x00`；`3` 开机发 ~100 ms 38 kHz 测试脉冲（**请求而非发射成功证据**） |
| `kern.nuwa_ir` / `_carrier` / `_duty` | 38000 Hz / 50% | `NuwaIrProbe.cpp` | 运行时控制：`off`、`nec <addr> <cmd>`、`repeat`、`raw <us...>`、`burst <us>` |
| `nuwa-nfc` | **`2`** | `PE_builtin_boot_args` | `1` 执行 RESET+INIT 后下电；`2` 执行 RESET+INIT+RF_DISCOVERY 后下电（**不代表完成读卡**） |

---

## 5. 分项证据记录

| 日期与 OS | 提交 / 构建 | 子功能与测试条件 | 观测结果 | 证据类型与出处 | 未覆盖范围 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-22–28 / Host | `6e93e6f` 前序 | `check-geni-spi-host`、`check-nuwa-ir-host`（52,281 项）、`check-nuwa-nfc-host`（618 + 3,394 项） | 全绿 PASS | 宿主单测（`porting.toml` `ir` & `diagnostics`） | **零实机硬件验证** |
| 2026-12-29 / `22G100` | `6e93e6f` / Bitrise `#16` | 目标 arm64e 编译与归档校验 | `_nuwa_ir_probe`、`_nuwa_nfc_probe` 编入内核并写入设备 | `build-nuwa-legacy-display-27.py`、`#16` 收据 | 无实机开机探针或波形/读卡结果 |

---

## 6. 已知缺口与未适配项

1. **红外**：无红外接收器；轮询 PIO 模式；无 iOS 用户态遥控器 App/服务；37.5 kHz 载波实际驱动电流、发射距离与家电响应全未实机测试。
2. **NFC**：`RPMH_LN_BB_CLK2` 未投票，若芯片依赖外部参考时钟可能在实机初始化超时；仅完成底层 NCI 探针，无 iOS `CoreNFC` / `nfcd` 桥接，**完全不支持 Apple Pay、交通卡或 SE 模拟**。

---

## 7. 诊断观测项

- `BootLog` 行：`[ir]`（`native_ir_stats[16]`，含 `src=`/`dfs=`/`err`）、`[nfc]`（`native_nfc_stats[16]`，含 `stage/mode/state/error/lastrx/tx/rx/frag/tmo/i2c/proto/pins/clk/scl/rail/cnt`）。
- 日志前缀：`[nuwa-ir]`、`nuwa-nfc:`。

---

## 8. 实机验收标准与反例

- **红外通过条件**：确认 `[ir]` 与 `[nuwa-ir] ready` 且 `err=0`，通过红外接收头/示波器或真实家电（如电视/空调）验证 `kern.nuwa_ir` 发送 NEC/raw 码可被稳定识别并记录有效距离。
- **NFC 通过条件**：确认 `[nfc]` 完成 RESET/INIT/RF_DISCOVERY 且无 I2C/超时/时钟错误；使用实体 NFC 测试标签验证射频场发现与 UID 应答。
- **反例**：`PE_builtin_boot_args` 中写入 `nuwa-ir=3 nuwa-nfc=2` 只是开机测试请求，不能当作硬件可用证据；NFC 芯片应答 NCI RESET 不等于支持 Apple Pay 或 iOS NFC 读卡。
