<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 22G100 原生 CPU 页验收

**D64AP 的 Bitrise #32–35 全部请求 16 KiB，但成品内核和用户页表仍为 4 KiB。** 它们是必拒反例，不能作为原生 16 KiB 镜像发布、刷机或比较性能。#30 为 4 KiB 对照。D64AP 已停用打包，只保留历史对照。默认目标 [D93AP](d93ap.md) 只做宿主预检，不能继承同为 22G100 的 D64AP 成品结论。

## 历史静态复核

各行都检查了独立内核和打包内核。后两列是 SHA-256 前 16 位，用于区分同次构建的两种文件。每包中 `boot` 和 `cust` 的内核逐字节相同；独立内核和打包内核摘要不同，不能把前者的测量结果填到后者。

| Bitrise / 提交 | 请求 (B) | 成品内核 / 用户表 (B) | `arm_init` 写入移位 | 独立内核 | `boot` / `cust` 内核 |
| --- | ---: | ---: | ---: | --- | --- |
| #30 `54ef836` | 4096 | 4096 / 4096 | 12 | `aa8884aae23a15fa` | `ee951edcde0df326` |
| #32 `8e7075a` | 16384 | 4096 / 4096 | 12 | `865d4cf121d3e9e0` | `906cda3aac15e517` |
| #33 `bd217e3` | 16384 | 4096 / 4096 | 12 | `cabc2289b02361c9` | `7fbd0bdb49d87f09` |
| #34 `bbb2ce7` | 16384 | 4096 / 4096 | 12 | `44869187f34ec280` | `7f0ae1c94c6ff846` |
| #35 `ec507dd` | 16384 | 4096 / 4096 | 12 | `4ad80ffefb7d91bd` | `a13153d5f44b586b` |

核对的是 `com.apple.kernel` 里真正选用的页表。以 #35 为例，`_native_pt_attr` 指向 `_pmap_pt_attr_4k`，`_native_user_pt_attr` 指向 `_pmap_pt_attr_4k_user`，两者均为 4096 / 12；`arm_init` 写入 `PAGE_SHIFT_CONST` 的也是 12。旧报告的 `cpu_page=16384` 是写死的值。#35 的 0 未解析、0 桩函数和组件摘要检查仍有效，但只证明相关检查通过。历史五包原始审计 JSON 的 SHA-256：`7e489d702736141cff1a0d42a67959a226fad5141d8da81037bbab6bec4072d2`。原始镜像和报告不随仓库发布。

独立复跑 `tests/test_kernel_pages.py` 在普通和优化模式各通过 12 项；五包合计 15 个内核摘要与原始复核一致。所有旧包启动 TCR 的 TG0/TG1 为 0/2，T0SZ/T1SZ 为 26/26。下表是**本次核验器 JSON 报告**的 SHA-256 前 16 位（未指定单独 `--payload`，按下方命令检测三个输入）。错误退出时也保留实测页值；表中的非零退出是预期结果。

| 构建 | 期望 (B) | 退出码 | 页报告摘要前缀 |
| --- | ---: | ---: | --- |
| #30 | 4096 | 0 | `0d4b165fe18121f2` |
| #32 | 16384 | 1 | `1e0f212613ab92d4` |
| #33 | 16384 | 1 | `c53909ebc1d1a04e` |
| #34 | 16384 | 1 | `ac8e9fb1c95d603c` |
| #35 | 16384 | 1 | `92087c4fabc68b81` |

## 四种证据不能互相代替

| 记录项 | 可接受的依据 | 不能据此推断 |
| --- | --- | --- |
| `requested_cpu_page` | 目标配置或检查时明确指定的期望值 | 目标内核实际选择了该模式 |
| `compiled_cpu_page` | 对应目标及 RELEASE 参考构建生成的常量和构建记录 | 镜像确实打入该内核 |
| `binary_cpu_page` | 每份成品的原生、内核与用户页表选择和启动代码相符 | 设备成功启动或用户进程所见值 |
| `runtime_cpu_page` | 对应构建、对应启动周期的实际日志；用户态另验 `getpagesize()`、`sysconf(_SC_PAGESIZE)`、`hw.pagesize` | 其他构建或其他机型的运行值 |

未知值保持未知，不能用配置回填；某阶段缺少必要证据或有冲突，就停在该阶段。静态通过并不要求伪造运行记录。32 KiB 内核栈、链接时 fixup 分页、CodeDirectory 签名分块均不等同于 CPU 页。GPU / 外设 SMMU 与 UFS LBA 仍为 4096 字节；DRAM 软件窗口仍为 8 GiB。

## XNU 11417 架构与双模式宿主验证

D64AP 与 D93AP 引用同一份 [BCM2837 页表补丁](../../patches/xnu-11417/arm64-bcm2837-16k-option.patch)。它基于 [UniXNU 6a8a363 的 12377 方案](https://github.com/UniXNU/UniXNU/blob/6a8a3639b16b2bae452034e3701b03d8d9a4b111/patches/xnu-12377/arm64-bcm2837-16k-option.patch)，按 XNU 11417 的逐级掩码、原有 4 KiB 用户切换和启动映射改写，保留 BSD-2-Clause-Patent 许可及署名。未设或关闭开关仍走 4 KiB。打开时，BCM2837 的 C 和汇编使用相同模式；启动汇编遇到与 `genassym` 不同的移位或字节数会报错。

| 模式 | 移位 / 字节 | 启动 TG0/TG1 | 启动 TTBR0/1 地址位数 | 用户 / 内核根项数 |
| --- | --- | --- | --- | --- |
| D64AP 4 KiB | 12 / 4096 | 0 / 2 | 38 / 38 | 512 / 256（原有用户切换，非完整 47 位空间覆盖证明） |
| D93AP 4 KiB | 12 / 4096 | 0 / 2 | 38 / 38 | 256 / 256（预检） |
| 两者 16 KiB | 14 / 16384 | 2 / 1 | 47 / 39 | 2048 / 8（TTBR0 长根与 TTBR1 短根） |

`XNU` 指向本地 Git 检出 `43a90889846e00bfb5cf1d255cdc0a701a1e05a4`。脚本按清单顺序在临时目录重放 D64AP 的相关文件改动，D93AP 则重放完整的预检序列；不在原始 XNU 工作树应用补丁。

```sh
python3 -B tests/test_xnu_pages.py
python3 -B scripts/check-xnu-pages.py --xnu "$XNU" --cc gcc
python3 -B scripts/check-16k-memory.py --xnu "$XNU" --cc gcc
```

P1 宿主复测：GCC 16 下两系列共 18 项，D93AP 单独入口 9 项，单测普通和优化模式各 7 项。测试提取真实 `genassym` 片段和汇编预处理结果；它不等于目标编译器生成并用于链接的两份 `assym.s`，也不能证明实际内核把所需符号保留到了最终 fileset。DEVELOPMENT/DEBUG 栈为 32768 字节、RELEASE 为 16384 字节，两个页模式下相同。

P2 在 D64AP 与 D93AP 中各引用一次同一 [kmem 修正](../../patches/xnu-11417/nuwa-16k-kmem-fronts.patch)。四组宿主组合分别通过 [8 GiB 起止、启动表池和元数据边界](../architecture/memory-cpu-scheduling.md) 检查。未改变 DTS、内存上限或 jetsam 策略。

[高位物理地址回归](d93ap.md) 在 D93AP 增加同一份已用于 D64AP 的 64 位转换补丁后，检查两种页大小下各 13 个地址和同步长度。D64AP 清单仍为 139 项。`dc72f2c` 的 D93AP 是 16 项预检，`78ec66c` 加入辅核复位标识匹配后为 17 项；`ce69567` 加入 [CPU 空闲计时与两个强引用的宿主编链回归](d93ap.md#cpu-idle-accounting) 后为 18 项。`6068a2c` 的 19 项再复用 [非活动 L2 块拆分时保留邻接映射的处理](d93ap.md#inactive-l2-block-splits)，覆盖 4/16 KiB，空表不预填。该布局条件未在 #38 的 16 KiB 内核文本投影中触发；这不是 D93AP 实机修复证据。空闲计时仅检验合法的 0–7 号 CPU；未完成 Darwin 链接、调度或硬件验证。Bitrise #38 的真实 16 KiB 构建与离线组件证据仅属于 `dc72f2c` 的 D64AP，不覆盖此后续提交。

`3eb8b7b` 的 D93AP 第 20 项是 [独立的 E/P 板头适配](d93ap.md#sm8550-topology-and-native-ep-registration)：原 19 个共享补丁保持原序，另在末尾选择 D93AP 专用项。nuwa 的 3E/5P 是调度分组，调频与温控仍按 3/4/1 三个频域。

当前 21 项在共享段中按 D64 顺序复用 [非 Apple 的 CPU 计数能力选择](d93ap.md#sm8550-cpu-counter-capabilities)，仍以 D93AP 专用项结尾。19/20 项的固定计数路径不能由 KPC 返回不支持来排除。能源字段或估算参数不是硬件能耗读数。两个阶段都改变结构布局，须各自独立重建 SDK 头、OBJROOT、依赖归档和两档 `assym.s` 与 RELEASE 参考。宿主投影不等同于 MIDR、汇编偏移、实际目标链接或设备测量。

## 启动遥测：缺行不等于通过

[BootLog](../../package/BootLog.c) 只在系统日志开启、现有槽位末块能放下完整行和结尾 NUL 时追加 `[pages]`。不增加写入次数或调整日志周期。`compiled_cpu_page` 取 `ARM_PGBYTES`；`PAGE_SIZE` 是宏值，可能是常量；`runtime_cpu_page` 取启动后独立的 `page_size`；`kernel_map_page` 仅在 `kernel_map` 非空时读取。若未采到完整行、值为 `unknown` 或目标页值不一致，不能据此通过硬件验收。`user_page=unknown` 是预期行为，内核记录不能代替进程测量。

```sh
python3 -B scripts/check-boot-log-host.py
python3 -B scripts/check-boot-log-prev-host.py
```

以上检查使用模拟页值和日志槽；没有实际设备样本。

## 用户进程与外设边界

[NuwaUserPageProbe](../../package/NuwaUserPageProbe.c) 只测运行它的 Darwin 进程，不自动打包。宿主可以运行 `python3 -B tests/test_probe_pages.py`；实际设备上的三值仍未测。以下为可选的独立编译与调用接口，第二条命令在目标环境执行：

```sh
xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=18.0 -std=c11 -Wall -Wextra -Werror package/NuwaUserPageProbe.c -o NuwaUserPageProbe
./NuwaUserPageProbe --expect 16384
```

`getpagesize()`、`sysconf(_SC_PAGESIZE)` 与当前任务的 `hw.pagesize` 必须一致且符合期望。三者一致但不符合预期时保留 `runtime_user_page` 并失败；缺失或矛盾时它为 `null`。4 KiB 对照显式传 `--expect 4096`。`ArmSmmu4KProbe` 和 `ConstantUploadsProbe` 的离线场景要求 4 KiB CPU 页和非空内核映射；它们不是 16 KiB 验收工具，不放宽旧断言。

### 兼容性检查范围

- `f5bef93` 的 24 个固定 `--pagesize 4096` 脚本中，6 个来自 D64 的运行时构建，3 个来自 CI，14 个为独立工具、样例或诊断，1 个仅做宿主断言。这是签名分块而非 CPU 页。另有 17 个 4 KiB 专用用户态诊断，不能用于 16 KiB 通过判定。
- #35 GPU 附加包的 26 个单架构 Mach-O 共 127 段，起始、虚拟地址和取整检查未发现 16 KiB 对齐冲突；25 个签名按 4 KiB、1 个按 16 KiB 分块。这不等同于实际装载，更不能证明新包的格式。
- 用固定 Adreno740 `9bf9160` 和 ArmSmmu4K `caa70b0` 的宿主模拟，在 C++17 / GNU++2b、4 KiB / 16 KiB CPU 页组合下，每组检验 128 个映射和 288 个边界拒绝用例。GPU 页仍为 4 KiB。DPU、Iris、USB 和 UFS 的测试覆盖部分实际循环与跨页边界，不等于整链硬件验证。
- **独立未通过项**：ShengUfs `d9cdb02` 的 `tests/SmmuTakeover.cpp:25` 在既有板级接管补丁下失败。相关实现与 #30、#35 相同，不能归为本次 16 KiB 回归。暖启时若 UFS 或 Wi-Fi 保留并启用最高 bank 的地址转换，传感器 FastRPC 可能申请失败；需在硬件验收前核定。未改变该驱动或原测试，未证实实机冲突。

## D64AP 构建与发布条件

[Bitrise #36](https://app.bitrise.io/app/a7d56baf-d421-46bc-9c94-d90bc0f541e8/build/545b2050-c238-4ab4-901c-75a0d27a8cd3)（`04b5535`）**未通过**。正式 DEVELOPMENT 内核和 RELEASE 参考内核已链接，`prelink.log` 记录 94,961,664 字节、0 未解析、0 桩，运行验证仍待做。诊断包 SHA-256 为 `7ae513063d48130b988c400cce790e5599bb4e43b757887fb664577d513629cb`。其中 31 个日志没有页证据目录，发布清单也没有候选内核、两份镜像或打包清单。构建日志中的 `GENASSYM` 只说明运行过生成步骤，并未给出生成常量。**本次 CPU 页大小未知**。

云端保存的 26 步工作流按[精确标题](../../scripts/run-bitrise-step.py)取出仓内脚本正文；在仓内新增独立步骤并不能让云端自动调用它。#36 在打包后直接进入原发布步骤，因缺少验收结果而拒发。修复保留旧步骤标题，并在归档步骤内调用一次原检查。须同时满足前序构建成功、检查返回成功、当次摘要有效且六个证据文件齐全。失败时查看 `logs/page-gate.log` 和已有诊断，不能把旧报告或 `unqualified-*` 当作有效证据。

对干净的 D64AP 构建，Bitrise 和 GitHub Actions 都在打包后执行以下检查。`BUILT` 是本次构建输出根目录（包含 `tree`、`kernel`、`boot`、`payload`、`runtime` 和 `logs`）。命令只执行一次，同一目录已有证据时拒绝覆盖。

```sh
python3 -B scripts/check-build-pages.py --built "$BUILT" --expect 16384 --cc clang
```

在日志归档的 `logs/page-evidence/` 中核对：

- `summary.json`：有效配置、运行时构建请求、DEVELOPMENT 与 RELEASE 参考构建、预链接 0/0 和四份输出摘要。`runtime_request_page` 是构建输入，不是手机运行值。
- `DEVELOPMENT-assym.s` 和 `RELEASE-assym.s`：分别核对 `PGSHIFT`、`PGBYTES`、`KERNEL_STACK_SIZE` 及其 `_NUM` 值。目标版期望 14、16384、32768，参考版期望 14、16384、16384。还需在构建机核实 RELEASE 输入和实际链接文件的关系。
- `binary.json`：要求独立、`boot`、`cust`、`payload` 内核的真实页证据一致，区分独立和打包后的摘要，验证完整 ramdisk 与 `payload.img` 一致。
- `check-xnu-pages.log` 和 `check-16k-memory.log`：查看该构建机针对固定 XNU 的两项宿主检查。

失败日志可能缺少未生成的文件，任何必要证据缺失均不能放行。宿主合成正例只验证检查器；本地离线包还须核对提交、清单、安装种子、ADT、FAT 成员、启动菜单和签名相关格式。硬件和根卷资格不由此脚本授予。

## #37：编译和构建机成品通过页检查，整次构建失败

[Bitrise #37](https://app.bitrise.io/app/a7d56baf-d421-46bc-9c94-d90bc0f541e8/build/56ab72d4-9e76-4610-beb5-b2d6a7f438cb) 使用 `74d26ff` / D64AP。两份诊断归档经发布清单核对：`logs` SHA-256 `db05cbb4b4156b88a291532715744a31cf795200d919bcd4334d0be9feba3885`、`prelink-inputs` SHA-256 `9447b915768b3a35e77530da2813b22cf6cceb5911946e8aab51abd8bf277597`。以下分别列出可直接复核的材料和仅由构建机记录的结果。

| 证据 | 结果 | 边界 |
| --- | --- | --- |
| 两份 `assym.s` | 14 / 16384；表池 131072 字节，DEVELOPMENT / RELEASE 栈分别为 32768 / 16384 | 归档中主值与 `_NUM` 一致，全文摘要匹配 |
| 两个自编 `MH_EXECUTE` 输入 | DEVELOPMENT `7aab733e…`、RELEASE `632ed36d…`，两者的 `arm_init` 写 14，启动 TCR 与 2048 / 8 项双根一致 | 本地独立读取的是预链接输入。RELEASE 经 LTO 需核对实际引用；输入的 fixup 分页为 4096，并非 CPU 页 |
| 最终内核的 CI `binary.json` | 独立内核 `418a5e35…` 与 `boot` / `payload` / `cust` 中的 `51dba89f…` 全部通过 16 KiB 双根检查，TG0/TG1 为 2/1，T0SZ/T1SZ 为 17/25 | 本地核对了构建机报告和预链接元数据，未获上述四个文件，不能独立重测打包结果 |
| `prelink.log` | 94,961,664 字节，0 未解析 / 0 桩，运行资格待测 | 没有运行时或用户态页值，不放行设备 |

**失败发生在宿主测试，不在目标内核的页检查。** Apple Clang 17 的 XNU 源码测试 18 项通过；编译内存测试的第一个 4 KiB 对照时，`check-16k-memory.log` 报 `fatal error: 'assert.h' file not found`。定位 Clang 可执行文件不会给后续进程自动设置 SDK 根。该测试返回 2，`page-gate.log` 记录 `gate_exit=1 publish_images=no`，没有镜像或打包清单发布。

修复只在 Darwin 上为[内存宿主测试](../../scripts/check-16k-memory.py)选择 macOS SDK，对编译和链接显式传 `-isysroot`，不借用 iPhoneOS 头，不改内核、检查表达式、`-Werror` 或发布条件。`python3 -B tests/test_memory_sdk.py` 单独检查 SDK 选择和错误路径。真实 macOS SDK 的编链和运行仍须下一次构建确认。

## 只读复核

从设备仓执行，使用同次 CI 的原始文件。`OUT` 指向新的报告目录，不覆盖历史产物。`--expect` 单位为字节。

```sh
mkdir -p "$OUT"
python3 -B scripts/check-kernel-pages.py --kernel "$CI/kernel.macho" \
  --boot "$CI/boot.img" --cust "$CI/cust.img" \
  --expect 16384 --require-split --report "$OUT/pages.json"
```

有单独 `payload.img` 时同时传 `--payload "$CI/payload.img"`。只传 `--kernel` 仅能证明该文件。`--require-split` 要求本项目的 16 KiB 用户长根和内核短根具有独立、可复核的实际引用。#30 去掉该参数并使用 `--expect 4096` 应通过，#32–35 使用 `--expect 16384` 应非零退出并报告实测页与预期不同。缺文件或无法解析导致的失败不是有效的 4 KiB 反例。真实 16 KiB 正例仍须来自独立构建；合成单元测试不算成品。
