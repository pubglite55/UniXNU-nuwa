<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 内存窗口、SM8550 CPU 拓扑与调度/Jetsam 架构

## 1. 六态状态摘要

| 子项 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| 8 GiB 软件内存窗口 & Device-GRE 适配 | 是 | 是（RamBlock / 补丁应用） | 是 | 是 | **未验证** | 22G100 历史版本多次启动并运行应用 |
| SM8550 8 核 SMP（3E+5P）& CPUFreq | 是 | 是（`thermal_policy_host`、`hakios-perf`） | 是 | 是 | **未验证** | 22G100 历史版本可进桌面；12-15 日志确认 `d0/d1/d2/L3 + memBcm` |
| ArmCpu PSCI 核空闲（`armcpu-psci-idle=1`） | 是（默认仅熄屏态） | 是（`check-armcpu-psci-idle-host`、`check-nuwa-psci-idle-host`） | 是 | 是 | **未验证** | 无实机 PSCI 核掉电与功耗验收 |
| 防 Respring Jetsam 与后台 Prime 隔离 | 是 | 是（`check-nuwa-hakios-perf-host` 97 C + 55 脚本检查） | 是 | 是 | **未验证** | 无实机高压力内存回归验收 |

---

## 2. 内存布局与 8 GiB 软件窗口

1. **物理与软件窗口边界**（依据 `dts/nuwa.dts` 与 `board.toml`）：
   - DTS 注释列出的高位地址区间 `[0x8c0000000, 0xb00000000)` 算术跨度为 **9 GiB**，不是 12 GiB。地址跨度不等于整机物理内存，也不说明区间内每个地址都可分配。
   - 当前配置采用 **8 GiB 软件内存窗口**：起始地址 `0x8c0004000`（`+0x4000` 偏移），长度 `0x200000000`（结束于 `0xac0004000`），与 `board.toml` 中 `payload.dram_size = "0x200000000"` 及 `payload.adt.owned_memory_size = "0x200000000"` 一致。
   - **口径区分**：`8 GiB` 是当前软件授权窗口，**不等于手机物理 RAM 容量**。
2. **关键内核补丁与驱动配合**：
   - `patches/xnu-11417/nuwa-8gib-bootstrap-tables.patch`：扩大 4 KiB 模式的引导表池。固定 8 GiB 软件窗口时，按物理、虚拟两份启动映射估算，4 KiB 模式最坏需 20 页、提供 34 页；16 KiB 模式最坏需 6 页、提供 8 页。两种模式的页数不能直接当字节数比较。
   - [kmem 元数据补丁](../../patches/xnu-11417/nuwa-16k-kmem-fronts.patch)：仅在 BCM2837 的 16 KiB 路径，左右端元数据落在同一页时略过第二次填页，仍设置两端标记和水位；跨页时各填一次。宿主用 681 / 682 个块验证边界，未证明实机启动时必然命中。
   - [内存检查](../../scripts/check-16k-memory.py) 从固定 XNU 源码提取实际分配逻辑。以 8 GiB 内存、关闭 PGZ 和标签的模型得到 24 GiB zone 虚拟地址预算；这不是 DRAM 扩容或实机 VA 测量。重放命令见[页表验证](../status/native-pages.md)。
   - `patches/xnu-11417/native-4k-bootstrap-capacity.patch`、`native-4k-user-abi.patch`、`nuwa-shared-region-slide-clamp.patch`、`nuwa-32k-kernel-stack.patch`、`native-rodata-segment.patch`（将 XnuPrelink 拆出的 `__NATIVE_RODATA` 映射为 RNX，修复 FairPlay/MiniMAC 合入后切换 `cpu_tte` 阶段挂死）。
   - **高位窗口下的 Device-GRE 安全写入**：ADSP PIL 与 VPU30 carveout 位于 `gDramBase` 以下的 Device-GRE 映射区，`AdspProbe.cpp` 与 `VideoProbe.cpp` 对固件拷贝统一使用对齐的 volatile 8 字节存储与清零，避免非对齐 `memcpy`/`bzero` 触发数据异常。
   - **GPU 内存池挖孔（`package/NuwaModemReserved.h` + `GpuMemoryPool.cpp`）**：显式保留 stock MPSS（`0x8a800000..0x9b000000`）与 5 段 FDT#2 区域（约 `32.6 MiB`：`0x81480000+0x5000`、`0x9b000000+0x80000`、`0x9b080000+0x10000`、`0x9b090000+0xa000`、`0x9c900000+0x2000000`）及多段高址保留区，避免与基带/IPA/RMTFS 冲突。
   - `RamBlock`（`847e7207`）提供块缓存，`patches/ramblock/` 配合 4 MiB `readv` 与 `__DATA_CONST` 文本瘦身（释放约 24.6 KiB `__TEXT`）。

---

## 3. CPU 拓扑、中断、调频与调度策略

1. **SM8550 8 核拓扑（`dts/nuwa.dts`）**：
   - **E 簇（`d0`）**：`cpu0..cpu2`（3 × Cortex-A510），`unixnu,cluster-type = "E"`。
   - **P 簇（`d1` + `d2`）**：`cpu3..cpu6`（Gold）与 `cpu7`（Prime X3），均标注 `unixnu,cluster-type = "P"`，并通过 `edge-prime-cpu=7` 向调度器声明 Prime 核。
   - **核心启动参数**：`smp=1 armcpu-spi-ipi=1 armcpu-self-ipi=1 armcpu-edge=1 edge-prime-cpu=7 cpufreq=4 cpufreq-boost=1 cpufreq-boost-ms=350 cpufreq-frame-ms=180`。
2. **CPUFreq 与共享内存档位（`package/CpuFreqProbe.cpp` + `package/ThermalPolicy.h`）**：
   - 区分重负载渲染与轻度 60 Hz 合成器刷新，避免空闲刷新把 Prime X3 / L3 / LPDDR5X 钉死在高档位。
   - 共享 L3 + LPDDR5X/ACV BCM 档位分 `0/1/2` 三档；可选参数 `cpufreq-mem-tier-framing-min` 当前由 `PE_builtin_boot_args` 设为 `0`。
   - 强符号定义 `sheng_bright_save = 1` 与 `sheng_sched_has_active_gpu_render()` 放在 `CpuFreqProbe.cpp`，避免 Apple `ld -fixup_chains` 产生 `DYLD_CHAINED_IMPORT`。
3. **调度器扩展（`patches/xnu-11417/sheng-edge-prime-cpu.patch`）**：
   - `edge-bg-prime-iso=1`（默认开）：在存在其他空闲核心时，将低优先级后台线程（`role < 3`、`sched_pri <= 20`，GPU 活跃渲染期间收紧至 `<= 10`）隔离出 Prime CPU 7，不改动 `sched_clutch` 或 `struct thread` ABI。
   - 250 ms 无锁 GPU 渲染客户端租约（`sheng_sched_note_gpu_client_thread`），避免渲染线程被后台任务抢占 Prime 核。
4. **PSCI 核空闲（`patches/xnu-11417/nuwa-psci-idle.patch` + `ArmCpu` `13a27d44`）**：
   - `PE_builtin_boot_args` 当前设为 `armcpu-psci-idle=1`（**仅息屏态启用 PSCI 核空闲**，亮屏自适应模式 `2` 已回退关闭）。
   - `nuwa_clean_poc`、`nuwa_idle_migrate_timers` 与 `nuwa_try_platform_idle` 均位于 `#if DEVELOPMENT || DEBUG` 守卫内。
   - 开发内核的调度器自检（`sched_preemption_disable_debug_mode=0`、`interrupt-masked-debug-mode=0`、`validation_disables=0x11040`）通过 `PE_builtin_boot_args` 关闭，以消除开发内核自带的高开销中断/抢占采样和 `madvise` 调试清零（保留核心断言）。

---

## 4. Jetsam 与压缩器策略

- `PE_builtin_boot_args` 固定 `vm_compressor=2` 与 `jetsam-min-mb=128`。
- `patches/xnu-11417/nuwa-jetsam-min-memlimit.patch` 为进程最低内存限额兜底（对 `cameracaptured` 单独托底 512 MiB）。
- `patches/xnu-11417/nuwa-jetsam-anti-respring.patch`（针对 22G100 D64AP 8 GiB 窗口的实测优先级：`locationd/apsd=140`、`SpringBoard=160`、`backboardd=170`、`CommCenter=190`）：
  - 开发内核下将 `proc_memstat_skip()` 置为空操作；
  - 抑制 `>= 1024 MB` 的 `EXC_RESOURCE` corpse fork（可调 `jetsam-corpse-min-mb`）；
  - 前台进程被杀后引入健康等待循环（`jetsam-settle-enable=1`、`jetsam-settle-max-pri=140`、每 25 ms 轮询 `nuwa_memorystatus_is_healthy()`，最长 250 ms），严格低于 `SpringBoard`/`backboardd` 优先级，避免连环杀进程引发桌面重起。

---

## 5. 缺口与验收标准

- **当前缺口**：`#16` 上逐核在线状态、持续多核负载频率与功耗曲线、PSCI 息屏态核掉电稳定性、8 GiB 窗口高内存压力下 Jetsam 行为均缺乏实机数据；`nuwa` 物理 12 GiB 内存尚未扩展为 >8 GiB 窗口。
- **验收标准**：实机核实 8 核全部在线且集群分类正确；通过 `BootLog` `[cpu psci]` 与 CPUFreq/温控行记录空闲、互动与持续负载下的频率及温度；重度应用切换不触发异常 respring 或 panic。
