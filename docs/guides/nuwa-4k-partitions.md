<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 小米 13 Pro（nuwa）原厂机：4K 双系统分区准备与恢复

**原厂机没有 `unixnu`。** 它不是 Android 的 B 槽，也不是 `super` 里的动态分区。项目样机从原 `userdata` 尾部划出独立的物理分区给 iOS。GitHub Actions 只构建镜像，不会改变手机布局。**不要把刷机命令里的 `unixnu` 改成 `userdata`。**

| 你现在的情况 | 从哪里开始 |
| --- | --- |
| 只想下载源码、云构建或验包 | 去[主教程](ios18-4k-build-and-flash.md)第 1–5 节，不用改手机 |
| 第一次用原厂机 | 先做下面的识别和备份。建议先完成主教程第 1–5 节，确认有完整可用的构建材料，再决定是否改变分区 |
| 已经做过双系统，想升级 | **不要再分区**。核对第 6 节的布局，回主教程用 `update`，保留原种子和根卷 |
| `unixnu` 存在但来源、容量或数据不明 | 只做只读检查。不能当成空白首装，也不能靠重建种子来恢复 |

> [!CAUTION]
> 这不是无损扩容。参考机改造后重新建立了 Android 的 F2FS，原 Android 数据不能靠改回分区表找回。错误的 GPT 或中途断电可能让 Android、Recovery 都无法启动。若要求保留原数据但没有独立、验证可恢复的备份和该机型可用的恢复环境，停在只读检查。

## 1. 先确定是哪个布局

用已经解锁、能回到原厂 Android A 槽的 `nuwa`。安装 [Platform-Tools](https://developer.android.com/tools/releases/platform-tools)、Git、Python 3.11+。按键进入 bootloader fastboot，**不是 fastbootd**。在 Windows PowerShell 5.1 中先查，不刷写：

```powershell
fastboot devices
```

只接这一部手机，核实自己的序列号。以下循环只读变量，原厂机查最后一项可能提示不存在；记录每一项的输出，不能只看最后的退出码。

```powershell
& {
    $Phone = Read-Host 'Expected fastboot serial'
    if ($Phone -notmatch '^[A-Za-z0-9._-]+$') { throw 'Missing serial' }
    foreach ($Key in 'product','unlocked','is-userspace','current-slot','slot-unbootable:a',
                      'partition-size:boot_b','partition-size:cust','partition-size:userdata','partition-size:unixnu') {
        fastboot -s $Phone getvar $Key
    }
}
```

共同条件：`product=nuwa`，`unlocked=yes`，`is-userspace=no`，`current-slot=a`，`slot-unbootable:a=no`，`boot_b=0xC000000`，`cust=0x80000000`。设备型号或引导状态不符，不继续。

| 检查项 | 参考原厂布局 `stock` | 改造后布局 `dual` |
| --- | --- | --- |
| UFS LUN0 | 253340155904 B，61850624 个 4096 B 逻辑扇区 | 不变 |
| GPT 表项 | 32 项，32 项占用 | 128 项，33 项占用 |
| 第 32 项 `userdata` | LBA 3110976…61850618，240597577728 B，`0x3804BBB000` | LBA 3110976…31946751，118111338496 B，约 110 GiB，`0x1B7FFC0000` |
| 第 33 项 `unixnu` | 不存在 | LBA 31946752…61850618，122486239232 B，约 114.074 GiB，`0x1C84BFB000` |

`getvar` 没有结果可能是 bootloader 不提供该变量，**不等于分区不存在**。以两份完整 GPT 验证为准。区间含首尾。上表容量是 **LUN0**，不是包装盒标称容量；`/sys/class/block/sda/size` 使用 512 B 计数单位，不可直接当作上表 LBA。

- **256 GB**：仅支持逐项匹配参考布局的机器。同容量仍可能存在不同分区表，不能只比最后一个地址。
- **128 GB、512 GB、1 TB 或任何其他布局**：本方案不支持直接分割。需要单独采集几何、设计 Android 与 iOS 空间预算，并同步调整[板级范围](../../board.toml)、[根镜像构建](../../scripts/build-unixnu-root-image.py)、[离线封包校验](../../scripts/prepare-usb-flash.py)和恢复验证。不要按比例换算或借用别人的 GPT。
- **为什么不能照搬上游的通用缩容指令？** [固定版本的通用工具](https://github.com/UniXNU/UniXNU/blob/6a8a3639b16b2bae452034e3701b03d8d9a4b111/scripts/dual_sys/gpt.py)需要空闲表项且容量按整 MiB 对齐。参考机原表已满，目标尾部也不是整 MiB。改为 128 项时主表和备表各多占 3 个扇区。不能把 114.074 当成精确输入。

## 2. 备份和恢复条件

**先准备能独立恢复 Android 的路径，再处理 GPT。**

1. 在 Android 正常工作时，把照片、文件、聊天记录、应用导出和账户恢复材料备份到手机之外。抽样恢复打开，确认备份无需依赖这部手机才能解锁。不要只备份到内部存储。
2. 保存本机系统版本、当前槽位、原厂完整包、可用的同版恢复环境及原 `boot_b`、`cust` 镜像。参考机还单独备份了 `boot_a/b`、`init_boot_a/b`、`vendor_boot_a/b`、`dtbo_a/b`、`vbmeta_a/b`、`vbmeta_system_a/b`、`recovery_a/b`、`metadata`、`misc`、`devinfo` 和 `cust` 共 18 个分区。**这 18 项不含个人数据，也不是整机备份。** 使用恢复环境的备份功能，按需另存完整、同一时点的加密数据与配套元数据备份；仅有 `metadata` 不能恢复加密用户数据。
3. 在另一块物理盘留第二份。用备份工具的校验功能核对源与副本的字节数、SHA-256，再用下段复核两份导出目录。目录应仅包含要比较的备份文件，避免放在源码仓库或公共同步盘。保留导出工具的恢复说明和记录。

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $One = (Resolve-Path -LiteralPath (Read-Host 'First backup folder')).Path
    $Two = (Resolve-Path -LiteralPath (Read-Host 'Second backup folder')).Path
    if ($One -eq $Two) { throw 'Need an independent backup' }
    $Files = @(Get-ChildItem -LiteralPath $One -Recurse -File -Force)
    if (!$Files.Count) { throw 'Empty backup' }
    foreach ($F in $Files) {
        $Other = Join-Path $Two ($F.FullName.Substring($One.Length).TrimStart('\'))
        if (!$F.Length -or $F.Length -ne (Get-Item -LiteralPath $Other).Length -or
            (Get-FileHash -LiteralPath $F.FullName -Algorithm SHA256).Hash -ne
            (Get-FileHash -LiteralPath $Other -Algorithm SHA256).Hash) { throw "Mismatch: $Other" }
    }
    "Matching backup files: $($Files.Count)"
}
```

4. 确认同一台机器能分别进入 bootloader、**适配 nuwa 且已授权的 Recovery**，并能从 A 槽启动 Android。分区维护需要独立于 Android 数据盘运行的环境，能够检查和读回原始 LUN0 扇区，并能在新边界下正确处理 Android 文件系统和加密状态。项目历史样机使用的是适配版 Skyward；本仓库不提供其镜像，不能拿其他机型的同名 Recovery 代替。只有普通 fastboot 或只有刷分区镜像功能时，不能用它写整盘 GPT。

## 3. 采集本机 GPT（只读）

在**另一个 PowerShell 窗口**进入主教程已克隆的 `nuwa-4k` 仓库根目录。如果还没克隆，先运行以下两行；已有源码就跳过：

```powershell
. {
    git clone --single-branch --branch a-track-ios18 https://github.com/pubglite55/UniXNU-nuwa.git nuwa-4k
    if ($LASTEXITCODE -ne 0) { throw 'Clone failed' }
    Set-Location -LiteralPath '.\nuwa-4k'
}
```

按键进入适配的 Recovery，关闭 MTP，保持数据分区离线。运行 `adb devices -l`，手动核对 Recovery 中的序列号，不假设它与 fastboot 的编号相同。ADB 必须已经获得该恢复环境许可。工具不解锁、不申请提权、不挂载分区。

```powershell
. {
    $ErrorActionPreference = 'Stop'
    $Gpt = Join-Path $PWD.Path 'scripts\dual-system-gpt.py'
    function Check-GptExit([string]$Step) {
        if ($LASTEXITCODE -ne 0) { throw "$Step failed: $LASTEXITCODE" }
    }
    python -B -X utf8 tests/test_dual_system_gpt.py -v; Check-GptExit 'self-test'
    adb devices -l; Check-GptExit 'adb'
    $Device = Read-Host 'Expected recovery ADB serial'
    if ($Device -notmatch '^[A-Za-z0-9][A-Za-z0-9._:-]*$') { throw 'Bad serial' }
    adb -s $Device shell cat /proc/mounts; Check-GptExit 'mount list'
    $Vault = (Resolve-Path -LiteralPath (Read-Host 'Existing private backup folder outside the repo')).Path
    $Before = Join-Path $Vault 'before'
    $Plan = Join-Path $Vault 'plan'
    $After = Join-Path $Vault 'readback'
}
```

若 `/data`、`/sdcard` 绑定、`metadata` 或其解密映射仍在使用，停止维护。确认 ADB 指向本机，系统分区不在写入、没有待完成 OTA，再运行：

```powershell
& {
    python -B -X utf8 $Gpt capture --serial $Device --out $Before
    Check-GptExit 'read GPT'
}
```

[分区工具](../../scripts/dual-system-gpt.py) 只有 `capture` 和 `check-live` 会联系手机。两者都核对型号、LUN0、`cust/super/userdata` 节点映射和容量，只读两次头尾的 GPT 窗口并比较。`capture` 输出到**新的** PC 目录，不覆盖旧文件：

| 文件 | 范围和作用 |
| --- | --- |
| `primary.bin` | LBA 0…5，24576 B，含保护 MBR、主表和原厂头部空隙 |
| `backup.bin` | LBA 61850619…61850623，20480 B，含尾部空隙和备表 |
| `layout.json` | 状态、范围、字节数和 SHA-256；不是 Android 数据备份 |

- `PASS layout=stock ... GPT=32 CRC=OK`：把整个 `before` 目录异盘复制并核对，再继续第 4 节。
- `PASS layout=dual ... GPT=128 CRC=OK`：已分区，**跳过第 4、5 节**。在第 6 节使用“已有布局”路线。
- 其他结果：停止。GPT 主备不一致、只剩一份、容量不符、访问被拒、设备映射不同，都不能靠改参数继续。不要公开任何原始 GPT、设备标识、私有日志或备份。

## 4. 在电脑上生成本机方案

必须保留原始 `before` 目录。每次生成新方案都会分配新的分区 GUID，**只使用这一次核对过的一对文件**。

```powershell
& {
    python -B -X utf8 $Gpt verify $Before --state stock; Check-GptExit 'stock layout'
    python -B -X utf8 $Gpt plan $Before --out $Plan; Check-GptExit 'offline plan'
    python -B -X utf8 $Gpt verify $Plan --state dual --stock $Before; Check-GptExit 'proposed layout'
    Get-Content -LiteralPath (Join-Path $Plan 'layout.json') -Raw -Encoding UTF8
}
```

预期：`plan` 里两张表通过 CRC，#1–31 不变，#32 的起始位置、类型、GUID 和属性保持不变，仅缩短末端；#33 新建 `unixnu`，板级配置与边界一致。扩表占用的 6 个空隙扇区有非零内容就拒绝生成。`plan` 不调整文件系统，也不会把任何内容发回手机。

**到这里手机尚未发生分区变化。** 仅想核对能否适配时，到这里就可以结束。

## 5. 从方案到实机：只用于已核实的原厂布局

### 5.1 必须先确定 Android 数据如何处理

**参考机走的是备份后重建 Android 数据卷的路线，不是无损缩容。** GPT 只定义边界，原来约 224 GiB 的文件系统不会随分区末端变化自动变成约 110 GiB。Android 显示“已用不到 110 GiB”也不代表尾部没有数据。

改变设备之前必须同时满足：

- 已完成第 2 节的备份与恢复演练，明确接受原 Android 数据可能全部丢失。要求无损迁移的设备到此停止，仓库没有经过验证的无损方案。
- 已确认本机恢复环境在 Android Data 不可用时也能独立工作，能按**新边界**处理 Android 文件系统并使加密状态一致。不能依赖内部存储提供恢复文件。缺任一能力时，先不要写表。
- 电量和供电充足，连接可靠，关闭自动重启、自动挂载、MTP、后台更新。维护期间不能运行 Android，不能有使用目标盘的挂载、交换或活动映射。全程保留当前恢复会话和独立的原厂救援路径。

### 5.2 重新确认是同一部手机和同一对文件

```powershell
. {
    $Fresh = Join-Path $Vault 'immediately-before'
    python -B -X utf8 $Gpt capture --serial $Device --out $Fresh; Check-GptExit 'fresh snapshot'
    python -B -X utf8 $Gpt verify $Fresh --state stock --match $Before; Check-GptExit 'original pair'
    python -B -X utf8 $Gpt verify $Plan --state dual --stock $Fresh; Check-GptExit 'plan provenance'
    adb -s $Device shell cat /proc/mounts; Check-GptExit 'check that filesystems are offline'
}
```

以上任一项失败、目录换过、线重插过或换过设备，都不能沿用上一轮确认。`--stock` 会用方案中的新分区 GUID 和当前旧表重新推导整对 GPT，比对全部字节，并非只看容量。

### 5.3 分两次交付 GPT 窗口

**以下是改变实机边界的步骤，不能当作常规更新。** 使用已经在本机验证过、支持按 LBA 精确写入并导出回读的离线维护环境。项目参考记录是 Recovery 中对 UFS LUN0 的两次定长扇区写入。下表给出在维护工具中逐项填写的参数；不是 Android 分区镜像刷入。不要用 `fastboot flash` 猜测 GPT 分区名，也不要把这两个小文件当整盘镜像恢复。若手中的工具只能选 `boot`、`cust` 等分区，或者不能指定起始 LBA 与长度，就不具备这个能力。

1. 在维护工具里选 **UFS LUN0**，再次确认逻辑扇区 4096 B、总长度 253340155904 B，设备映射与采集时相同。只选择**本机 `plan`** 的两份文件，与 `layout.json` 核对输入文件的长度和 SHA-256。关闭自动扩容、清盘、修复 GPT、补齐到整盘等功能。没有明确的“只更新指定扇区”模式就停。
2. **只处理第一行**，提交、同步，再从物理盘独立读回这一段到电脑。不要从工具缓存或原文件目录复制。读回验证成功前不得提交第二行。
3. **只处理第二行**，提交、同步，再读回。两次都不改变 `boot_a/b`、`cust`、`super`、`recovery_*` 或数据分区内容。改变的是主备 GPT 中的分区边界。

| 顺序 | 方案文件 | 起始 LBA | 扇区数 | 结束 LBA（含） | 文件字节数 | 导出回读名 |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| ① 备表 | `plan/backup.bin` | 61850619 | 5 | 61850623 | 20480 | `tail-read.bin` |
| ② 主表 | `plan/primary.bin` | 0 | 6 | 5 | 24576 | `head-read.bin` |

**用 Recovery 的扇区工具时，文件从哪里来？** 参考环境的 `/tmp` 是内存盘 `tmpfs`。下面是一种可选的文件传输方式，要求 Recovery 已提供 `mktemp`、`sha256sum`、`dd`。只将两份方案放到新建的内存目录，**这段命令没有写分区**。若使用独立维护器直接读电脑文件，可跳过传输段。

```powershell
. {
    python -B -X utf8 $Gpt check-live --serial $Device --stock $Before --plan $Plan --expect stock
    Check-GptExit 'unchanged original before staging'
    $Mounts = adb -s $Device shell cat /proc/mounts; Check-GptExit 'mounts'
    if (!($Mounts -match '^\S+\s+/tmp\s+tmpfs\s+')) { throw 'Need a verified RAM directory' }
    $Ram = adb -s $Device shell mktemp -d /tmp/nuwa-XXXXXXXX; Check-GptExit 'RAM directory'
    if ($Ram -cnotmatch '^/tmp/nuwa-[A-Za-z0-9]{8}$') { throw 'Unexpected RAM path' }
    foreach ($Name in 'backup.bin','primary.bin') {
        $File = Join-Path $Plan $Name
        adb -s $Device push $File "$Ram/$Name"; Check-GptExit 'stage image in RAM'
        $Digest = adb -s $Device shell sha256sum "$Ram/$Name"; Check-GptExit 'RAM digest'
        if (($Digest -split '\s+')[0] -ne (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash) { throw 'Bad transfer' }
    }
    Write-Host "RAM files verified in $Ram"
}
```

若维护人员使用 Recovery 终端的 `dd`，表中每行对应一次**定长扇区操作**。输入是刚核过摘要的内存文件，输出设备必须是本机核实的 LUN0 整盘（参考机为 `/dev/block/sda`，不是 `sda32`、`sda33` 或其他 LUN）。块大小 `bs=4096`，**写入偏移用 `seek`，读取偏移用 `skip`**。备表单次参数为 `seek=61850619 count=5`，主表单次参数为 `seek=0 count=6`。要求非截断、同步落盘、实际字节数与表中相同，再独立读回。不要使用默认块大小、追加模式、整盘写入或忽略 I/O 错误的选项。这里不提供可被误粘贴的一键整盘写入命令。

以下块**只从设备读回到临时内存文件再传到电脑**，仅用于上述 Recovery 传输路线。第一行操作后输入 `backup`，第二行操作后输入 `primary`。独立维护器用户直接将表中的相应窗口导出到 `$Vault`。

```powershell
& {
    if (!$Ram -or $Ram -cnotmatch '^/tmp/nuwa-[A-Za-z0-9]{8}$') { throw 'No verified RAM path' }
    $Which = Read-Host 'Which window was just written: backup or primary'
    if ($Which -ceq 'backup') { $Start = 61850619; $Count = 5; $Name = 'tail-read.bin' }
    elseif ($Which -ceq 'primary') { $Start = 0; $Count = 6; $Name = 'head-read.bin' }
    else { throw 'Unknown window' }
    $Local = Join-Path $Vault $Name
    if (Test-Path -LiteralPath $Local) { throw 'Do not reuse old readbacks' }
    adb -s $Device shell dd if=/dev/block/sda "of=$Ram/$Name" bs=4096 "skip=$Start" "count=$Count"
    Check-GptExit 'read physical window'
    adb -s $Device pull "$Ram/$Name" $Local; Check-GptExit 'copy window to PC'
}
```

**第一行完成后**，在电脑上运行以下只读检查：必须恰好是“主表仍为原表，备表已是新表”。此时 `capture` 会拒绝不一致的 GPT，这是正常的；只用 `check-live` 核对中间状态。必须看到 `MATCH checkpoint=backup-only`，且独立导出文件也核对成功，才允许处理第二行。此时不要重启、自动修复或让系统挂载数据。中断处理见第 7 节。

```powershell
& {
    python -B -X utf8 $Gpt check-live --serial $Device --stock $Before --plan $Plan --expect backup-only
    Check-GptExit 'backup written, primary unchanged'
}
```

**每写一行都要做文件比较**，将维护工具独立导出的回读文件放在 `$Vault` 下。第一次核对 `backup`，第二次核对 `primary`。第二行完成后再按 5.4 验收整张表。

```powershell
& {
    $Which = Read-Host 'Readback to compare: backup or primary'
    if ($Which -ceq 'backup') { $ReadName = 'tail-read.bin'; $Length = 20480 }
    elseif ($Which -ceq 'primary') { $ReadName = 'head-read.bin'; $Length = 24576 }
    else { throw 'Unknown window' }
    $Expected = Join-Path $Plan "$Which.bin"
    $Actual = Join-Path $Vault $ReadName
    if ((Get-Item -LiteralPath $Expected).Length -ne $Length -or (Get-Item -LiteralPath $Actual).Length -ne $Length -or
        (Get-FileHash -LiteralPath $Expected -Algorithm SHA256).Hash -ne
        (Get-FileHash -LiteralPath $Actual -Algorithm SHA256).Hash) { throw 'STOP: sector readback mismatch' }
    "Exact match: $Which ($Length bytes)"
}
```

### 5.4 同时验证两张表，再处理 Android

两次回读都匹配后，仍在 Recovery 里从同一部设备重新采集。**不要拿 `plan` 目录冒充 `readback`。**

```powershell
& {
    python -B -X utf8 $Gpt capture --serial $Device --out $After; Check-GptExit 'physical readback'
    python -B -X utf8 $Gpt verify $After --state dual --match $Plan --stock $Before
    Check-GptExit 'both tables, source and exact plan'
}
```

拿到 `PASS layout=dual` 且两项命令都成功后，才可让设备**重新进入 Recovery** 刷新内核分区映射。不要直接进入 Android 或 iOS。确认 ADB 对象后，下面只读取节点和尺寸：

```powershell
& {
    foreach ($Name in 'userdata','unixnu') {
        adb -s $Device shell readlink -f "/dev/block/by-name/$Name"; Check-GptExit $Name
        adb -s $Device shell blockdev --getsize64 "/dev/block/by-name/$Name"; Check-GptExit $Name
    }
}
```

期望：`userdata → /dev/block/sda32`，118111338496 B；`unixnu → /dev/block/sda33`，122486239232 B。**节点还是老尺寸时停止**，不能靠修改刷机脚本继续。

在参考机的破坏性迁移中，维护人员在此时使用适配版 Skyward 的 **Rebuild Data** 流程，按新尺寸重新建立 Android F2FS；Android 下次启动重新建立加密状态。这是单独的、会丢失数据的 Android 恢复操作，不是 `plan`、刷 iOS、切槽或“恢复出厂设置”自动完成的。不要把未调整的旧文件系统强行启动，不要把原 224 GiB 的整分区镜像恢复到 110 GiB，也不能把 `unixnu` 当作 Android Data。没有该机型已验证的处理路径，必须在 **5.1 之前**停止。

## 6. 验收：先证明 Android 正常，再决定是否首装 iOS

**已是双系统**：如果第 3 节的 `before` 本来就显示 `layout=dual`，只用下面的只读核验，不需要 `plan`、`readback`，更不需要重建 Android 数据卷：

```powershell
& {
    python -B -X utf8 $Gpt verify $Before --state dual
    Check-GptExit 'existing dual layout'
}
```

**本次新改造**：第 5 节全部完成后，把新布局的 `readback`、`layout.json` 和原厂备份一起离线保存。先从 A 槽正常启动 Android，确认能进入桌面、存储容量符合新布局、写入普通用户文件并重新开机后文件仍在。若 A 槽异常，先恢复 Android，不写 iOS。

两条路线都要重新进 bootloader，复查第 1 节的 `dual` 容量及 A 槽健康状态。分区表校验**不能证明** `unixnu` 的内容可覆盖。新划出的空间可能残留旧数据；仅在明确知道来源、已完成备份、确认没有要保留的系统或数据且该空间专供首次建根时，才能按首装处理。不确定就停。

| 结果 | 下一步 |
| --- | --- |
| 新分区已验收、专用空白空间可覆盖、A 槽已验证 | [主教程](ios18-4k-build-and-flash.md)选 `new`。若已完成同一窗口第 1–5 节，从第 6 节开始，按顺序手动确认 34 项 |
| 已有匹配布局和 iOS 安装，原安装种子、UUID 与备份齐全 | [主教程](ios18-4k-build-and-flash.md)选 `update`，只更新 `boot_b` 和 `cust`，不重写根分片 |
| 只有同名分区、缺旧种子、主备表不一致或 A 槽异常 | 停止，不套用另一种模式，不改校验条件 |

## 7. 回退和中断处理

| 停在哪一步 | 能做什么 | 不能假设什么 |
| --- | --- | --- |
| 只运行了 `capture`、`plan`、`verify` | 不需要手机回退，保留 `before` | PC 上出现 `dual` 方案不代表手机已改 |
| 只有备表被改，主表仍与 `before` 完全一致，且没有其他写入 | 保持离线。独立导出两窗口确认状态；只有旧主表逐字节匹配时，才可按第 5.3 节第一行的范围，用**本机 `before/backup.bin`** 恢复旧备窗口并读回 | 不能直接重启；工具拒绝两表不一致是正确行为，不要选“自动修复”猜哪张为准 |
| 两表已改，但还没处理文件系统、没启动、没写根卷 | 同机同盘、状态明确时，可按第 5.3 节相同范围先恢复 `before/backup.bin`，回读匹配后再恢复 `before/primary.bin`。比较时参考目录换成 `$Before` | 只限完整 6+5 窗口备份，不能混用旧 3+2 文件，也不能套其他手机的 GPT |
| 已重建 Android 数据、已写 `unixnu`、系统已运行或写入状态不明 | 先保留现状与离线备份。要回原厂，按该机型、同版本的完整恢复方案处理分区、引导与配套数据，再从可恢复备份还原 | **只还原 GPT 不会恢复文件或加密状态**。不要直接把两个有数据的分区合并 |
| 仅 B 槽 iOS 启动失败、Android A 健康 | 按[主教程第 8 节](ios18-4k-build-and-flash.md)回到 A 槽 | 切槽不会恢复 GPT，也不会恢复原 `cust` 或 `boot_b` |

若从完整双系统表恢复两份原表，在恢复旧备表后、恢复旧主表前，用 `check-live` 的 `--expect rollback-backup` 核对“新主表、旧备表”。从仅有备表改变的中断状态恢复旧备表后，预期已是 `stock`，**不要再写原本正确的主表**。任何不匹配都停止，不要轮流尝试不同方案。

恢复时使用新的临时目录和新的回读目录，绝不能复用改造时的 `tail-read.bin` / `head-read.bin`。恢复源只能是事先异盘核验过的 `$Before`，不是 `$Plan`。仅在确实完成原表恢复、且 `$Before` 是本机原厂备份时，另存新的读回目录并比对：

```powershell
& {
    $Restored = Join-Path $Vault 'restored-readback'
    python -B -X utf8 $Gpt capture --serial $Device --out $Restored; Check-GptExit 'restored readback'
    python -B -X utf8 $Gpt verify $Restored --state stock --match $Before; Check-GptExit 'original windows'
}
```

只有 `layout=stock` 和两窗口逐字节匹配，才能说**分区表与原始备份一致**。文件系统、加密和系统能否正常启动要另外验证。

## 8. 证据范围

2026-12-19 项目样机的主备 GPT 记录可核对原厂 32 项与改造后 128 项；用当时新增分区的 GUID 离线复算，两张表均与实机回读逐字节一致。旧备份只保存了原厂实际使用的 3+2 扇区，**无法证明当时另外 6 个空隙扇区的内容**。新工具会额外保存这些扇区并在生成方案前检查。仓内[离线测试](../../tests/test_dual_system_gpt.py)使用合成数据，不包含真实手机的 GPT 或 GUID。发布本教程时没有重新执行分区、恢复或刷机测试。
