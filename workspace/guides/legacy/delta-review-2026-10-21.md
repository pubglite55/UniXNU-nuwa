# 核对记录 · 2026-10-21 12:33–12:45（接手后第一轮实测）

> 本文只记**对交接文档的增量与修正**。原始结论见 `docs/交接文档-2026-10-21.md`，不重复抄。
> 所有条目均于本次会话经 GitHub API / 原始文件解析实测，可复现命令见文末。

## A. 原文档说得不够准 / 需要修正的三处

### A1. `uefi-sheng` 有 `main` 和 `sheng` 两个分支，shengPkg 只在 `sheng` 分支上

实测 `GET /repos/UniXNU/uefi-sheng/branches` → `['main', 'sheng']`。`main` 里 35 个小米平台包，
**没有** `shengPkg`，但**有 `nuwaPkg`**（它是从 Mu-Silicium 上游带过来的）。

→ 影响待办 1：**不需要"拆 uefi-nuwa"**。nuwaPkg 已经在上游 `main` 上完整存在（见 A2），
正确做法是 fork `uefi-sheng`，从 `main` 开一个 `nuwa` 分支，只做"补 nuwa 专属驱动/预检/配置"，
不再从 Mu-Silicium 搬目录。sheng 当年走的也是这条路（`sheng` 分支）。

### A2. `nuwaPkg` 的完整清单与关键参数（不必再猜）

| 文件 | 说明 |
|---|---|
| `nuwa.dsc` (2326 B) | `PLATFORM_NAME=nuwa`、GUID `73D912C8-FB8D-49E2-9134-572119F96A3D`、`SUPPORTED_ARCHITECTURES=AARCH64`、`USE_CUSTOM_DISPLAY_DRIVER=1`、`SOC_TYPE=0`（= SM8550-AB）、`!include KailuaPkg/KailuaPkg.dsc.inc` |
| `nuwa.dsc` PCD | DDR base `0x80000000`、**UEFI 栈 `0xA760D000`**、帧缓冲 **1440×3200**、SMBIOS 机型 `13 Pro` |
| `nuwa.fdf` (4519 B) | `[FD.SILICIUM_UEFI]` 用 `$(FD_BASE)/$(FD_SIZE)/$(FD_BLOCKS)`，BlockSize 0x1000 |
| `Include/{APRIORI,DXE,RAW}.inc` | 模块清单 |
| `Library/{MemoryMapLib,ConfigurationMapLib}` | 内存映射，SM8550 平台级 |
| `FdtBlob/sm8550-xiaomi-nuwa.dtb` | 131353 B，已解析，见 A3 |

### A3. 解析 `sm8550-xiaomi-nuwa.dtb` 得到的事实（`scripts/dump-dtb.py` 可复现）

- `/memory@a0000000`：`reg = <0 0xa0000000 0 0x0>` —— 大小是 0，ABL 启动时回填，别当真实内存量用。
- `/chosen/bootargs = "allow_mismatched_32bit_el0"`（ABL 侧参数，与 XNU 无关）。
- **没有 `splash_region` 节点**。→ board.toml 里补 splash 节点的做法是对的，但 sheng/K70 的
  `0xb8000000 + 0x2b00000` 在 nuwa 的 DTB 里**找不到出处**，必须用 nuwa 固件（`uefiplat.cfg` 或 dtbo）另核。
- 显示：`display-subsystem@ae00000`（`qcom,sm8550-mdss`）→ `dsi@ae94000` → `panel@0`，
  面板 compatible = **`samsung,amb673cp01-m2`**，`reset-gpios = <&tlmm 133 GPIO_ACTIVE_LOW>`。
  （LineageOS 的 display dtsi 里另有 `m2a-42-02-0b` 备选面板，说明 nuwa 是双供应商；成品 DTB 用的是三星这颗。）
- 保留内存里 `dump-display-region@a4a80000` 只有 `0x800`，是 dump 区，不是 splash。

### A4. 触控是 FocalTech，不是 Novatek —— sheng 的触控驱动不能直接复用

`qcom/nuwa-sm8550.dtsi` 里是 `xiaomi_touch` 节点 + 大量 `fts,*` 属性（FocalTech）。
sheng 的 README 写的是 **Novatek NT36532E**，驱动在 `drivers/NativeNovatekTouch`。

→ 影响待办 7：第一版先不追触控；要触控就得新写/移植一个 FocalTech 的 HID 输入驱动，
不能指望 `sheng-touch=4` / `sheng-touch-hid=1` 开箱可用。**这是原文档没提的一个真坑。**

## B. 原文档没有的一手证据：vermeer 证明"手机移植 = 机械替换"

`yyx2025/UniXNU-vermeer`（红米 K70，同 SM8550，2026-10-21 02:39 还在更新）的 `board.toml`
与 sheng 逐段对比，**只有 6 处实质差异**：

1. `[board]` name/description/kit
2. `[kernel]` defconfig 名
3. `[firmware]` `config` / `dsc` / `fd` / `preflight` / `[firmware.defines]` 的 `DEVICE_MODEL` 与 `BUILDID_STRING`
4. `[payload]` `volume`（`VERMEERESP`）/ `title`
5. `[payload.adt]` `tool`
6. `[bootimg.dtb_node]` 的注释（值没改）

**`kernel_args` 里那一串 `sheng-*` 一个没动**，`[kernel.prelink]` 的 roots 也一样。
原因清楚：驱动代码就是 sheng package 的，参数名和实现绑死。→ nuwa 第一版照抄，不要提前改名。

⚠️ 但 vermeer 的 `[userdata]` 两个 LBA 与 sheng **完全相同**且带 `TODO: replace with the GPT entry` 注释
—— 说明那是照抄未验证的值。原文档待办 8 引用了 vermeer 的读取命令，但**不能**把它的数值当参考。

## C. ADT 生成器比预想的便宜：只需改 4 个字符串

`sheng/scripts/make-sheng-adt.py`（13295 B）里真正的设备相关常量只有：

| 位置 | sheng 值 | nuwa 应改成 |
|---|---|---|
| root `model`（非 iPad 身份时） | `sheng-first-boot` | `nuwa-first-boot` |
| root `compatible` | `xiaomi,sheng\0qcom,sm8550\0` | `xiaomi,nuwa\0qcom,sm8550\0` |
| `/product/model` | `xiaomi,sheng` | `xiaomi,nuwa` |
| `/product/product-name`（非 iPad 身份时） | `Xiaomi Pad 6S Pro 12.4` | `Xiaomi 13 Pro` |

GIC（`0x17100000`/`0x17180000`）、timebase `19200000`、UFS（`0x1d84000`/`0x1d80000`）、
DRAM base `0x80000000` 全是 SM8550 级常量，**原封不动**。
→ 已派生 `ports/UniXNU-nuwa/scripts/make-nuwa-adt.py` 并跑通：产出 13488 B，内嵌 `xiaomi,nuwa` 与 `iPad7,1`。

## D. 环境结论（本次实测）

| 项 | 结果 |
|---|---|
| git | 2.55.0.windows.3 可用 |
| python | 3.13.12（托管）/ 3.14.8 可用 |
| 磁盘 | C: 169 GB 可用 —— 拉全部源码（估 40–60 GB）够 |
| WSL | 当前沙箱把 `wsl.exe` 列入黑名单，**我这边跑不了**；机主本机是否可用需自己试 |
| EDK2 / XNU 编译 | Windows 上不做，必须在 Linux（WSL2 或双系统） |

结论：这台 Windows 只做**文本与配置层**的活（board.toml、ADT、脚本、文档、DTB 解析），
编译/刷机放 Linux。这也是本次交付的定位。

## E. 复现命令

```bash
# 分支
curl -s https://api.github.com/repos/UniXNU/uefi-sheng/branches | grep '"name"'
# DTB 解析（不需要 dtc）
python scripts/dump-dtb.py refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb splash memory chosen
python scripts/dump-dtb.py refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb "panel@0"
# 参考文件重新拉取
python scripts/fetch-refs.py
```

## F. 机主固件代际确认：Android 13 / 内核 5.15（MIUI 14 代）之后查出的三条

### F1. 公开的 nuwa 设备树都是 Android 15 之后的，没有 A13/A14 版本

逐分支扫 `android_kernel_xiaomi_sm8550-devicetrees` 的 `nuwa*` 文件数：

| 分支 | nuwa 文件数 |
|---|---|
| `lineage-21`（A14） | 0 |
| `lineage-22.0`（A15 早期） | 0 |
| `lineage-22.2`（A15） | 9 |
| `lineage-23.0`（A16） | 9 |

→ 交接文档 5.2 说"分支 lineage-21～24.0"指的是**内核主体仓**，设备树仓不是这样：
nuwa 的 DTS 是 A15 时期才进 Lineage 的。

**影响**：机主在 MIUI 14 上，拿不到"同代"的 DTS。但**内核基线仍是 5.15**（Lineage 从没把 sm8550 挪出 5.15），
所以 DTS 与机主的内核世代是同一条线，差异只在 A15/A16 适配层。可用，但设备专属值（面板第二供应商、
触控固件、PMIC 配置）要以**机子自己的固件**为准，不能只信 Lineage。

### F2. 分区是 Android 13 的 GKI 布局（`init_boot` 存在）

来自 `crdroidandroid/android_device_xiaomi_sm8550-common@16.0/BoardConfigCommon.mk`：

| 项 | 值 |
|---|---|
| `BOARD_BOOT_HEADER_VERSION` | 4 |
| `BOARD_INIT_BOOT_HEADER_VERSION` | 4 |
| boot | 192 MiB（201326592 B） |
| init_boot | 8 MiB |
| vendor_boot | **96 MiB**（100663296 B） |
| dtbo | 24 MiB |
| super | 9 GiB |

→ 确认是 A13 起的三段式启动链（boot / init_boot / vendor_boot）。

### F3. ⚠️ 192 MiB 的 payload 装不进 vendor_boot

sheng 的 `[payload] size_mib = 192`，而 nuwa 的 `vendor_boot` 只有 **96 MiB**。
uke 那条"payload 放 vendor_boot 引导"的经验在 nuwa 上**不能原样照搬**，三选一：

1. 把 `size_mib` 压到 64 以内（ESP 里少塞点东西，验证阶段够用）；
2. 走 `boot`（192 MiB，刚好卡满，几乎没余量）；
3. 按 Mu-Silicium 常规做法把 UEFI FD 塞 boot、payload 走独立分区/内存盘。

**这是上机前必须先定的一条**，否则编出来的镜像根本刷不进去。

### F4. 因此：`uefiplat.cfg` 必须从机主自己的 ROM 取，不能继承 sheng/vermeer 的值

- sheng 的源码是 `uefi.elf`（来自 `sheng_global_images_OS3.0.305.0.WNXMIXM` 完整 fastboot 包），
  再 `uefiextract` 出 `RawFiles/uefiplat.cfg`。见 `UniXNU-sheng/scripts/import-sheng-uefi.py`。
- vermeer 说的"K70 内存窗口与 sheng 相同"是在 **OS1.0.x** 上测的；机主是 **MIUI 14（V14.0.x）**，
  ABL 分属不同代，**不能直接继承**。

取法（阶段 1 前做，Windows 上就能做）：

```text
1. 下载 nuwa 的 MIUI 14 fastboot 包（文件名形如 nuwa_images_V14.0.x.0.TMBCNXM_*.tgz）
2. 解出 images/uefi.elf
3. uefiextract uefi.elf all   → 得到 RawFiles/uefiplat.cfg
4. 读里面的 UEFI FD base / stack / Display Reserved，回填 board.toml 与 [firmware]
```

## G. ⚠️ 重大修正：macOS 不是"只有 userdata 卡"，是内核编译就卡

交接文档第 4 节写的是「构建在 Linux 下进行，macOS 缺口只是 userdata 的 `hdiutil`」。
官方文档与构建驱动源码对不上这个说法。实测依据：

| 来源 | 原文 |
|---|---|
| `docs/zh/guide/requirements.md` | 「构建驱动在 **macOS** 上运行。内核步骤调用带 `iphoneos` SDK 的 `xcodebuild`，`--skip-setup` 调用 `hdiutil`」 |
| `scripts/unixnu/kernel.py:72` | `tool('xcodebuild', 'the kernel step builds with the Xcode iphoneos SDK')` |
| `scripts/unixnu/ipsw.py:210` | `subprocess.run(['/usr/bin/compression_tool', '-decode', '-a', 'lzfse', ...])` —— **硬编码绝对路径** |
| `scripts/unixnu/payload.py:68` | `tool('hdiutil')`（只在 `--skip-setup` 分支） |
| `scripts/unixnu/payload.py:56` | `write_volume` 用的是 `mformat` / `mcopy`（**mtools，跨平台**） |

### 逐步骤的真实可移植性

| 步骤 | Linux 能跑吗 | 卡在哪 |
|---|---|---|
| `defconfig` / `fetch` / `tree` | ✅ | — |
| `build package`（EDK2） | ✅ | 需要 clang/lld/nasm/iasl |
| `build firmware` | ✅ | 同上 |
| `bootimg` | ✅ | Python 打包，无 mac 依赖 |
| `build payload` | ✅ | mtools + `llvm-nm`；**仅 `--skip-setup` 要 hdiutil** |
| `build kernel` | ❌ | `xcodebuild` + iPhoneOS SDK |
| `ipsw fetch`（解 kernelcache） | ❌ | `/usr/bin/compression_tool` 写死；可换成开源 `lzfse` 命令行绕开 |
| `build userdata` | ❌ | `hdiutil` 挂载 DMG |

**结论**：macOS 的需求面比文档记录的大一圈——至少涵盖 `build kernel`、kernelcache 解码、userdata。

### 因此正确的分工（也解释了 uke 为什么那么干）

```
Linux（WSL2 够用）         macOS（GitHub Actions / 借一台 / 黑苹果）
├ fetch / tree             ├ ipsw fetch（解 kernelcache）
├ build package            ├ build kernel        → kernel.macho
├ build firmware           └ build userdata（最后再说）
├ build payload
└ bootimg
        ↑ kernel.macho 传回来
```

uke 用 GitHub Actions 编内核（带 `out/` 缓存、改一次等约 10 分钟），不是偷懒，是因为**内核只能在 macOS 上编**。
交接文档把这句写成了"他选的路"，实际是"唯一的路"。

→ 对机主的意义：**双系统 Linux 不是第一优先级**。阶段 1（UEFI → 菜单 → payload）只靠 WSL2 就能做完；
内核那步走 GitHub Actions 的 macOS runner（公开仓免费）。16 GB 内存也跑不动 macOS 虚拟机，这条路可以直接划掉。

## H. nuwaPkg 内存映射自洽性实测：自带的 map 与自带的 DTB 对不上 9 处

UniXNU-sheng 的 `scripts/check-sheng.py` 有一条硬规矩：编译出来的设备树里每个 `/reserved-memory`
区间都必须能在 `MemoryMapLib.c` 里找到一条 `Reserv` 行（属性对齐、互不重叠）。我把它移植成
`scripts/check-nuwa-memmap.py`（不依赖 `fdtget`，直接解 DTB，Windows 上也能跑），对 nuwaPkg 跑了一遍：

```
UEFI map rows    : 41
DTB reservations : 27
```

**18 个覆盖，9 个没覆盖**：

| DTB 保留区 | 起止 | 备注 |
|---|---|---|
| `xbl-sc-region` | 0xD8100000 + 0x40000 | 正好接上 `CPUCP FW 0xD8140000`，没单独声明 |
| `xbl-dt-log-merged-region` | 0x81A00000 + 0x260000 | map 里 `XBL DT` 只声明了 0x40000，其余 0x220000 没声明 |
| `aop-config-merged-region` | 0x81C80000 + 0x74000 | `AOP` 只到 0x81CE4000，尾部 64 KiB 漏了 |
| `adspslpi-region` | 0x9EA00000 + 0x4880000 | |
| `mpss-dsm-region` | 0xD4D00000 + 0x3300000 | |
| `hwfence-shbuf-region` | 0xE6440000 + 0x2DD000 | |
| `rmtfs-region` | 0xE8100000 + 0x280000 | |
| `llcc-lpi-region` | 0xFF800000 + 0x600000 | |
| `xbl-ramdump-region` | 0x81200000 + 0x280000 | |

**怎么读这个结果**：这些多半是固件自用、UEFI 不会去分配的区间，未必致命（sheng 那边也有 AOP/ADSP
的合并区间被拆开声明的先例）。但它至少说明 **nuwaPkg 的 map 和 dtb 不是同一次构建产出的**，
属于"上游给的底座，能省很多事，但不能盲信"。阶段 1 上机时如果出现 DXE 阶段崩溃或内存踩踏，
这 9 条是第一嫌疑。

顺带把 board.toml 需要的三个值从 nuwa 自己的 map 里读实了（不是从 sheng 抄的）：

| 项 | 值 |
|---|---|
| UEFI FD | `0xA7100000` + `0x300000`（与 `Resources/Configs/nuwa.toml` 一致） |
| UEFI Stack | `0xA760D000` + `0x40000`（与 `nuwa.dsc` 的 PCD 一致） |
| **Display Reserved** | **`0xB8000000` + `0x2B00000`** → board.toml 的 splash 节点值已落实，TODO 消掉 |

三处互相印证（dsc / Resources 配置 / MemoryMapLib），说明 nuwaPkg 的平台参数本身是自洽的，
只有"map 对 dtb"这一条不齐。

复现：

```bash
python scripts/check-nuwa-memmap.py \
    --dtb refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb \
    --memmap refs/nuwaPkg/MemoryMapLib.c
```


