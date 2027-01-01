<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# UFS + Wi-Fi + 传感器 SMMU 共存门禁（只读宿主测试）

## 1. 范围与结论

- **宿主侧、只读**：只调用纯规划函数（`planUfsSmmu`/`configureUfsSmmu`、`smmu_plan_bypass*`/`smmu_configure_bypass`），
  在合成寄存器快照上运行；不写 SMMU、不碰控制器/设备/USB，**不是实机或硬件验证**。
- **结论**：没有可安全接管的证据，**生产接管逻辑与低 bank 专例保持不动**；
  `patches/shengufs/nuwa-smmu-adopt-firmware-bank.patch` 仍被阻塞。
- 入口：`tests/test_smmu_coexistence_gate.py`（探针 `tests/smmu_coexistence_probe.cpp`）。

## 2. 钉住的输入（改任一项门禁即失败，须重新审核）

| 项 | 值 |
| --- | --- |
| `drivers/ShengUfs` gitlink | `d9cdb02ce0f9a601224612cbbc791dc71c101801` |
| `SmmuTakeover.h`（d9cdb02）sha256 | `0e96bf65ea565ecb592cff3ef076ad9e83d266a607f6598d565e7dd7f241594a` |
| 旧板补丁应用后的 `SmmuTakeover.h` sha256 | `a009875e446bf21ecb7c74667d236309244084778fa2d8073a7f0e17717c8a81` |
| `tests/SmmuTakeover.cpp`（d9cdb02，未改）sha256 | `5e39493fb4ad1a7c50df51b5777e257e72f0aeedfa8bac8d6837768f25ec33d7` |
| `nuwa-smmu-adopt-firmware-bank.patch` sha256 | `1beeaf8cbf65bbbd1ab2a251dc30d99b50348fe0b28a6ba5c6495d2bb8d4957e` |
| `NativeUfs.cpp` / `RootQueue.h` sha256 | `7fba7f22…` / `b211e129…` |
| `package/SmmuBypass.h` sha256 | `65437c260c34c17b9514085847f729babb10b93fc468b9eca23d8b6e68037b8d` |

## 3. 源码事实（门禁逐条核对，行号由门禁从源码定位）

- **主路径 `hostBringUp`**：`hostStopQueue` → `smmuBypassStream (0x60, gHost.smmuMap, report, gHost.phys, gHost.dmaBytes, 1)`
  （`NativeUfs.cpp:1638`）→ `smmuBypassStream (0x1401, extraMap, extraReport, 0x9c900000ULL, 8ULL << 20, 1)`
  （`NativeUfs.cpp:1646`）；注释明确 `banks - 1` 专留给 `SmmuBypass.h` 共享 bypass 流，UFS/Wi-Fi 从 `banks - 2` 向下取专用 bank。
- **诊断路径 `adoptAndRead`**：`smmuBypassStream (0x60, smmuMap, smmuReport, phys, 16384);`（`NativeUfs.cpp:560`），
  5 参数 → `startFromTop` 默认 **0**。
- **`RootQueue.h` `hostStopQueue`**：只读写 UFSHCI 寄存器（0x30/0x34/0x58/0x78/0x20/0x24/0x60），代码中不含任何
  smmu/wifi/sensor 访问 → **停队列只证明 UFS 控制器停了，不证明 Wi-Fi 或传感器流已停**。
- **`package/SmmuBypass.h`**：`p.bank = banks - 1`（IDR1=0x60000046 → 70 banks → bank 69 为共享 bypass bank）。
- **传感器真实调用者**：`package/NuwaSensorsFastRpc.cpp` `kStreams={0x1004, 0x1084, 0x1064}`、`kArenaPa=0xd0800000`、
  `SSR_ARENA_BYTES=0x800000`（`drivers/QcomQshSensors/SensorsRpc.h:57`）、`smmu_plan_bypass`。
- **音频真实调用者**：`package/AudioProbe.cpp` `kStreams={0x1001, 0x1081, 0x1061}`、`kBufferBytes=64 KiB`、`smmu_plan_bypass_scan`。
- **固件 handoff 证据**（补丁注释，Hardware 2026-10-23 / 2026-11-28）：只有 slot 2、`SMR=0x80000060`、`S2CR=2`。
  **没有接管瞬间该 bank 的 SCTLR/CBAR/CBA2R 三元组观测值**。

## 4. S2CR 解码交叉核对（与场景矩阵分开验证）

- ARM SMMUv2（ARM IHI 0062D.c）S2CR：`TYPE` = bits [17:16]（`0b00` Translation、`0b01` Bypass、`0b10` Fault、
  `0b11` Reserved），`CBNDX` = bits [7:0]。
- 固定版 `SmmuTakeover.h` 读的正是这两个字段：`bool translates = ((s2cr >> 16) & 3) == 0;` 与 `(s2cr & 255)`。
- `package/SmmuBypass.h` 注释：bypass 流用 `S2CR TYPE=TRANSLATE`；`TYPE=BYPASS` 的 S2CR 在本固件读回 FAULT。
- 因此 **`S2CR=0` 是 TYPE=Translation、CBNDX=0，不是 Bypass**；旧补丁接管 bank 0 来自 `s2cr & 255`，
  不是来自 bypass 解释。`TYPE=1` 才是架构上的 Bypass。
- 探针 `decode` 行与 `own-type1/2/3` 场景验证行为：本流 SMR 匹配时 TYPE=0（handoff、s2cr-zero）被当作 translating
  （stock 拒绝、旧补丁接管）；TYPE=1/2/3 两个构建都拒绝 `conflicting UFS stream mapping`。

## 5. 场景矩阵（18 个场景 × 两种调用顺序 × 真实调用者）

寄存器文件：IDR0=`0x40000080`、IDR1=`0x60000046`（70 banks / 128 pages）、IDR2=`0x5111`。
顺序：`main` = `hostBringUp`（UFS start=1 → Wi-Fi start=1 → 传感器 → 音频）；
`diag` = `adoptAndRead`（UFS 默认 start=0 → 传感器 → 音频，不设 Wi-Fi 流）。
UFS DMA 输入取历史地址 `0x8cb5e9000`，字节数取真实三个尺寸（`kDmaBytes`/`kDmaBytesEightSlots`/`kDmaBytesOneSlot`）。

| 场景 | d9cdb02（stock） | 旧板补丁 | 分类 |
| --- | --- | --- | --- |
| `firmware-handoff`（slot 2、SMR=0x80000060、S2CR=2） | 两条路径都 `conflicting UFS stream mapping` | 两条路径都接管 bank 2 / slot 2（reuse=1），写 cb=0、CBA2R=1、CBAR=0x10000、S2CR=2、SMR=0x80000060 | 旧版预期失败 / 接管未证实 |
| `firmware-handoff-triple`（同场景，bank 2 已 CBAR=0x10000、CBA2R=1、SCTLR.M=1；反事实） | 同上拒绝 | 计划完全相同（不读三元组），首写 `cb=0` 直接清掉 SCTLR=0x61 | 未校验三元组 |
| `firmware-handoff-both`（UFS slot 2/bank 2 + Wi-Fi slot 3/bank 3） | 两条路径都拒绝 UFS；Wi-Fi 也 `conflicting UFS stream mapping` | UFS→bank 2、Wi-Fi→bank 3 各自接管 | 接管未证实 |
| `firmware-bank-out-of-range`（S2CR bank 80 ≥ 70） | `conflicting UFS stream mapping` | `firmware stream bank out of range` | 边界拒绝 |
| `firmware-handoff-shared-first`（其他流 0x61 在更低 slot 同 bank 2） | 拒绝 | `adopted context bank shared with another stream` | 顺序相关拒绝 |
| `firmware-handoff-shared-last`（其他流 0x61 在更高 slot 同 bank 2） | 拒绝 | `reserved context bank already used` | 顺序相关拒绝 |
| `firmware-handoff-shared-type1`（另一流 S2CR TYPE=1 即架构 Bypass 指 bank 2） | 拒绝 | 仍接管 bank 2（共享检查只数 TYPE=0） | 边界缺口 |
| `s2cr-zero`（SMR 匹配但 S2CR=0，即 TYPE=Translation/CBNDX 0，非 Bypass） | 拒绝 | 接管 bank 0（写 CBNDX=0） | 泛收 TRANS |
| `own-type1` / `own-type2` / `own-type3`（本流 S2CR TYPE=1/2/3） | 拒绝 | 拒绝 | 解码边界（不变项） |
| `low-bank`（本流已在 bank 1） | 拒绝（上游测试 L25 专例） | 接管 bank 1 | 泛收 TRANS + 破坏上游测试 |
| `top-ours-bypass`（本流在 top bank 69、干净 bypass） | 移到 68 | 接管 69（占用共享 bypass bank） | 最高 bank 冲突风险 |
| `top-ours-stage1`（本流在 69 且 SCTLR.M=1） | `main` 移到 68，传感器随后 `reserved context bank is not a bypass bank`；`diag` 拒绝 | 接管 69 并清零 SCTLR=0x61；传感器/音频随后落 69 | 最高 bank 冲突风险 |
| `top-shared-clean`（本流与 0x1c00 都在 69） | `main` 移到 68；`diag` 拒绝 | 同 stock | 不变项 |
| `clean` | UFS 68、Wi-Fi 67、传感器/音频 69 | 同 stock | 不变项 |
| `masked`（SMR mask=1） | 拒绝 | 拒绝 | 不变项 |
| `duplicate`（两条 0x60） | 拒绝 | 拒绝 | 不变项 |

探针每个构建 306 行；完整矩阵按 `(build, scenario)` 的 sha256 摘要固定在测试里，任一行漂移即失败。

## 6. 上游原测试（未修改）

- d9cdb02 + stock 头：`g++ -std=c++17 -O2 -Wall -Wextra -Werror tests\SmmuTakeover.cpp` → **PASS**。
- 同一文件 + 旧板补丁头：在 `SmmuTakeover.cpp, line 25`（低 bank 1 专例 `assert(plan().error)`）断言失败；
  过了它，`:156` 的 `leave(5,0x60,1,0); assert(dedicated().error);` 也会失败。
  门禁把这条失败作为**独立事实**记录，不改上游测试、不改低 bank 专例。

## 7. 命令与结果（宿主；Windows，g++ 16.2.0 / Python 3.14.8）

```powershell
cd work\nuwa-off-ufs
python -B tests\test_smmu_coexistence_gate.py
```

输出：`GATE: PASS (host-only; no safe takeover proven, old patch remains blocked)`；
`probe_rows` stock/patched 各 306；`handoff_register_triple_observed: false`；
`upstream_test` stock `PASS` / patched `FAIL at SmmuTakeover.cpp line 25`。

## 8. 未验证 / 阻断项

- 接管瞬间 bank 2 的 SCTLR/CBAR/CBA2R 三元组无任何观测证据；补丁“按新 bank 重编程”是假设，
  且 `write(cb,0)` 会直接清掉该 bank 上已有的 stage-1。
- Wi-Fi 0x1401 与传感器流在接管时刻的 SMMU 状态同样没有实机证据；`hostStopQueue` 只覆盖 UFS 控制器。
- 本门禁是宿主只读规划，不是实机验证，也不提出生产修改。

## 9. 运行依赖

- 本机 g++（或 `CXX`）与一个已检出 d9cdb02 的 ShengUfs：本工作树 `drivers/ShengUfs` 为空时，
  自动在同级 worktree 中查找校验通过的检出；也可设 `SHENGUFS_DIR`。
- 不写仓库文件；`--report <path>` 可导出 JSON 摘要。
