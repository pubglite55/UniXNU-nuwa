<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 小米 13 Pro：用 GitHub Actions 构建并刷入 iOS 18.6.2（4K 双系统）

适用：小米 13 Pro `nuwa` / SM8550，分支 `a-track-ios18`，`ios-18.6.2-22G100`，`iPhone14,3` / D64AP，XNU 11417.140.69，CPU 页 4096 B。**不适用于 16K、其他机型或旧的双 boot 分区方案。**

在 GitHub 的 macOS runner 编译，在 Windows 下载并离线封包，最后才接手机。用的是本分支的 [package 工作流](../../.github/workflows/package.yml)、[封包工具](../../scripts/prepare-usb-flash.py) 和[输入检查模块](../../scripts/nuwa_flash_inputs.py)，不需要作者电脑上的脚本或 Mac。只想编译、验包可停在第 5 节。

> [!IMPORTANT]
> **原厂机没有 `unixnu`，GitHub Actions 和封包工具也不会自动创建。** 第一次请先看 [第 0 步：原厂分区识别、备份、双系统准备和恢复](nuwa-4k-partitions.md)。可以先完成本文第 1–5 节，在改动设备前确认构建材料齐全。第 6 节起只适用于已解锁、A 槽 Android 正常、已完成分区验收的设备。不能把分区名改成 Android `userdata`。

## 1. 先分清首装和更新

| 分区 | 期望容量 | `new` 空白首装 | `update` 已有安装 |
| --- | ---: | --- | --- |
| `boot_a` | Android A | 不动 | 不动 |
| `boot_b` | `0xC000000` = 201326592 B | 封包后的 `boot.img` | 同左 |
| `cust` | `0x80000000` = 2147483648 B | 封包后的 `cust.img` | 同左 |
| `unixnu` | `0x1C84BFB000` = 122486239232 B | 按 01 → 32 写根分片 | **不写**，保留 iOS Data |

[板级配置](../../board.toml) 的 `[userdata]` 指向独立 `unixnu` 的 LBA 31946752–61850618，单位 4096 B，**不是手机的 `userdata` 分区**。100 GiB 是 iOS Data 的逻辑大小；根镜像和分区总容量也不是一个数。参见[启动和存储布局](../architecture/boot-and-storage.md)。

- 首装只适用于**已确认空白且专用于此系统**的 `unixnu`，还必须确认该设备的 bootloader 支持分次写 Android sparse、保留 `DONT_CARE` 区域。分区同名、同大小不能证明空白或支持此写法。
- 更新要有原安装的完整下载目录（含原始种子、元数据和两组根分片）。没有原安装种子，**不要改成首装**。先找回备份；重建流程不能恢复用户数据。
- 两种方式都会覆盖 `boot_b` 和整个 `cust`，包括尾部 16 MiB 的旧启动日志。先在设备外保存 Android 和 iOS 数据、可恢复的分区备份与旧日志，并确认自己能回到 bootloader。切回 A 不会撤销覆盖。

准备 Windows PowerShell 5.1、[Git](https://git-scm.com/downloads/win)、[GitHub CLI](https://cli.github.com/)、[Python 3.11+](https://www.python.org/downloads/windows/)、[7-Zip](https://www.7-zip.org/) 和 [Android SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools)。用 NTFS 等支持大文件的本地盘；首装建议预留至少 40 GiB，另留备份空间。GitHub 账户要能使用 macOS runner、有足够分钟和制品存储额度。

## 2. 从空目录取得源码，准备自己的仓库

**在同一个新 PowerShell 窗口**按节运行，每次复制整个代码块。报错就停，之前失败的窗口不要接着刷。`gh auth login` 如已登录可省略。以下用一个尚不存在的本地目录 `nuwa-4k`。

```powershell
. {
    $ErrorActionPreference = 'Stop'
    function Check-Exit([string]$Step) {
        if ($LASTEXITCODE -ne 0) { throw "$Step failed: $LASTEXITCODE" }
    }
    git --version; Check-Exit 'git'
    gh --version; Check-Exit 'gh'
    python -c "import sys,tomllib; print(sys.version)"; Check-Exit 'Python 3.11+'
    $SevenZip = Join-Path $env:ProgramFiles '7-Zip\7z.exe'
    if (!(Test-Path -LiteralPath $SevenZip -PathType Leaf)) { throw 'Set $SevenZip to 7z.exe' }
    gh auth login; Check-Exit 'gh login'
    $Branch = 'a-track-ios18'
    $OS = 'ios-18.6.2-22G100'
    git clone --single-branch --branch $Branch https://github.com/pubglite55/UniXNU-nuwa.git nuwa-4k
    Check-Exit 'clone'
    Set-Location -LiteralPath '.\nuwa-4k'
    $Rev = git rev-parse HEAD; Check-Exit 'revision'
    $Rev
    python -B -X utf8 scripts/check-board-overrides.py; Check-Exit 'board'
    python -B -X utf8 tests/test_prepare_usb_flash.py -v; Check-Exit 'offline tests'
}
```

看到完整 40 位提交号、板级检查通过和测试 `OK` 再继续。只做本地封包不需要拉取子模块，Actions 会递归检出。用 **Git clone**，不要用没有提交历史的源码 ZIP。

1. 在 GitHub 新建自己有写权限的**空白私有仓库**，不初始化 README、许可或 `.gitignore`。普通公开 fork 可能公开镜像和安装种子。不要把这些制品放在公共仓库、Release 或 Issue。
2. 在新仓库 **Settings → Actions → General** 暂时禁用 Actions。工作流也监听该分支的 push，先禁用可避免第一次推送就开跑。以下只把源码分支推到你的空仓库，不推送下载文件。已有相同提交的私有仓库：仍设置 `$Repo`，跳过 `git push` 那一行。

```powershell
. {
    $Repo = Read-Host 'Your private GitHub repository (OWNER/REPO)'
    if ($Repo -notmatch '^[A-Za-z0-9-]+/[A-Za-z0-9_.-]+$') { throw 'Expected OWNER/REPO' }
    $Visibility = gh repo view $Repo --json visibility --jq .visibility; Check-Exit 'check repository'
    if ($Visibility -cne 'PRIVATE') { throw 'Use a private repository' }
    git push "https://github.com/$Repo.git" "HEAD:refs/heads/$Branch"; Check-Exit 'push source'
}
```

3. 确认仓库默认分支为 `a-track-ios18`，该分支有 `.github/workflows/package.yml`。在 **Settings → Secrets and variables → Actions → New repository secret** 添加 `UNIXNU_UNIQUE_CHIP_ID`，值是本机对应的**非零 8 位十六进制平台种子**，不是 fastboot 序列号。已有安装必须沿用原值。不要把种子写到命令、仓库或截图里。
4. 在 **Settings → Actions → General** 启用 Actions，允许该工作流用到的官方 actions。用下段再确认云端分支与本地提交一致。`$Mode` 首装输入 `new`，更新输入 `update`；更新时输入旧下载根目录的绝对路径，不是旧封包目录。下载与输出放在源码仓库之外。

```powershell
. {
    $Remote = gh api "repos/$Repo/commits/$Branch" --jq .sha; Check-Exit 'remote revision'
    if ($Remote -cne $Rev) { throw 'Remote branch is not at the local commit' }
    $Mode = Read-Host 'Mode: new or update'
    if ($Mode -cnotin @('new','update')) { throw 'Bad mode' }
    $Init = if ($Mode -ceq 'new') { 'true' } else { 'false' }
    $Old = $null
    if ($Mode -ceq 'update') {
        $Old = (Resolve-Path -LiteralPath (Read-Host 'Original installation download directory')).Path
        if (!(Test-Path -LiteralPath (Join-Path $Old "installation-seed-$OS"))) { throw 'Missing original seed' }
    }
    $Store = Join-Path (Split-Path -Parent $PWD.Path) 'nuwa-4k-artifacts'
}
```

## 3. 用 GitHub Actions 构建一次

**网页和 CLI 二选一，不要两边都启动。** 网页进入自己的仓库 → **Actions → package → Run workflow**，`Use workflow from` 选择 `a-track-ios18`。按下表填写，检查后点一次 **Run workflow**。

| 输入 | 空白首装 `new` | 日常更新 `update` |
| --- | --- | --- |
| `os` | `ios-18.6.2-22G100` | 相同 |
| `init_data` | `true`，仅在没有安装种子时创建 | **`false`**，复用原种子 |
| `build_userdata_root` | `true`，生成 SHNGROOT v2 和 32 片 | `false`，只从旧下载核验根 |
| `runner` | `macos-15` | 相同 |
| `usb_debug`、`baseband` | 两项都 `false` | 相同 |
| `redwood_nacd` | `true`（工作流默认值） | 相同 |
| `data_seed_url`、`data_seed_sha256` | 留空 | 有原缓存时留空 |
| `absinthe_relay`、`fp_engines_url` | 留空 | 留空 |

如果选择 CLI，**只运行下面这一块**来代替网页点击：

```powershell
& {
    gh workflow run package.yml -R $Repo --ref $Branch -f "os=$OS" -f "init_data=$Init" -f "build_userdata_root=$Init" -f usb_debug=false -f baseband=false -f runner=macos-15 -f redwood_nacd=true
    Check-Exit 'workflow dispatch'
}
```

- `init_data=true` 也会请求根构建，**不保证覆盖已有缓存创建新种子**。不要在同一套缓存下混用不同安装。`build_userdata_root` 指构建机上的镜像产物，不是刷手机的命令。
- 更新时，若缓存丢失或迁移了仓库，必须先取回原始 `data.dbr` 和 `inputs.json`。工作流支持在网页同时指定 `data_seed_url`（runner 可读的 HTTPS 地址，原文件不超过 64 MiB）和 `data_seed_sha256`（原文件 64 位十六进制 SHA-256，与原记录一致）。输入框不是 Secret，不能填含口令或令牌的链接。没有合适的私有传输方式就停止；缓存冲突也要先核实。不要用 `init_data=true` 救更新。
- 仅需重新生成根核验材料时可用 `init_data=false`、`build_userdata_root=true`，仍须核对原安装种子并用 `update` 封包，**不要重写 `unixnu`**。
- 本教程按普通 USB 菜单构建，不选 `usb_debug=true`。若特意只启用 `baseband=true`，封包时须另传 `--baseband`。当前工作流没有 `baseband_data` 开关。

## 4. 锁定本次运行，下载所有制品

网页和 CLI 构建都从这里继续。在列表中找刚才启动的那次，核对时间、提交和 URL。**Run ID** 是 URL 中 `/actions/runs/` 后的整串数字 `databaseId`，不是 `#` 后的运行序号。没有新记录时刷新列表，不要重复派发。

```powershell
& {
    gh run list -R $Repo --workflow package.yml --branch $Branch --commit $Rev --event workflow_dispatch --limit 5 --json databaseId,createdAt,headSha,status,conclusion,url
    Check-Exit 'list runs'
}
```

```powershell
. {
    $RunId = Read-Host 'Actions Run ID'
    if ($RunId -notmatch '^[1-9][0-9]*$') { throw 'Bad run ID' }
    gh run watch $RunId -R $Repo --exit-status; Check-Exit 'watch build'
    $Meta = gh run view $RunId -R $Repo --json databaseId,headBranch,headSha,workflowName,status,conclusion,event,url
    Check-Exit 'run metadata'
    $Json = $Meta -join "`n"
    $Run = $Json | ConvertFrom-Json
    if ([string]$Run.databaseId -cne $RunId -or $Run.headBranch -cne $Branch -or $Run.headSha -cne $Rev -or
        $Run.workflowName -cne 'package' -or $Run.event -cne 'workflow_dispatch' -or
        $Run.status -cne 'completed' -or $Run.conclusion -cne 'success') { throw 'Wrong or failed run' }
    $Raw = Join-Path $Store "ci-$RunId"
    $Out = Join-Path $Store "verified-$RunId-$Mode"
    if ((Test-Path -LiteralPath $Raw) -or (Test-Path -LiteralPath $Out)) { throw 'Choose a fresh store' }
    New-Item -ItemType Directory -Path $Raw -Force | Out-Null
    [IO.File]::WriteAllText((Join-Path $Raw 'run.json'), $Json, [Text.UTF8Encoding]::new($false))
    gh run download $RunId -R $Repo -D $Raw; Check-Exit 'download all artifacts'
    Get-ChildItem -LiteralPath $Raw -Name
}
```

只开一个 `watch`。镜像、种子和分片通常只保留 **1 天**，日志 **3 天**；成功后立即下载并另存。多制品下载会自动解压，每个制品一个目录。不要用单个 `-n` 下载到同一层，也不要重排或拼接分片。PowerShell 5.1 的 `>` 默认不是 UTF-8，上面显式保存 `run.json`。

```text
ci-<RunID>/
  run.json
  images-ios-18.6.2-22G100/             boot.img, cust.img, cust.json, kernel.macho,
                                        package.manifest.json, 全根时另有 unixnu-root-v2.json 等
  logs-ios-18.6.2-22G100/               prelink.log 和两个 archive 构建日志等
  installation-seed-ios-18.6.2-22G100/  data.dbr, inputs.json
  unixnu-pieces-a-ios-18.6.2-22G100/    pieces.json, piece-01.simg … piece-16.simg
  unixnu-pieces-b-ios-18.6.2-22G100/    piece-17.simg … piece-32.simg
```

允许各目录内保留工作流产生的嵌套路径，但每个必需文件只能有一份。日常更新可完全没有根报告和分片，封包工具会从 `$Old` 读取整套；只有一半就报错，不跨 run 拼包。`payload.img` 已内嵌在 `boot.img` 中，不用另找。**整个 `$Raw` 是需要保留的安装档案**，不能只留两个输出镜像；`data.dbr` 是安装种子，不是用户数据的完整备份。

## 5. 离线封包，核对输出（仍不接手机）

保持本地 `HEAD` 等于本次构建的 `$Rev`。工具从 Git 读取该提交的板表和补丁次序。`new` 不传旧目录；`update` 必须传 `--previous`，且旧目录不能是本次下载。输出目录必须不存在，且不能在任一输入目录里面。

```powershell
. {
    $Session = $null
    $PackArgs = @('--actions-dir', $Raw, '--revision', $Rev, '--run-id', $RunId,
                  '--mode', $Mode, '--output', $Out, '--sevenzip', $SevenZip)
    if ($Mode -ceq 'update') { $PackArgs += @('--previous', $Old) }
    # 仅当这次构建明确选了 baseband=true，才取消下面一行的注释：
    # $PackArgs += '--baseband'
    python -B -X utf8 scripts/prepare-usb-flash.py @PackArgs
    Check-Exit 'offline packaging'
    $Receipt = Join-Path $Out '_verification.json'
    $V = Get-Content -Raw -Encoding UTF8 -LiteralPath $Receipt | ConvertFrom-Json
    $V.checks
    $V.flash_plan.commands | Format-Table target,file
}
```

- `prelink.log` 必须只有一组 `unresolved closure references: 0; stubbed functions: 0`。默认内核参数为 712 B；仅启用 `baseband` 时为 723 B。启动菜单、4K 板型、ADT、种子、两套 FAT 内容、根清单与 32 片均须匹配。
- 外置内核对构建清单，内嵌内核对镜像内的构建元数据。工具验证兼容修正的特征、位置和单字节差异，复核原始 FIPS HMAC 不变，不重新封签。原始 CI 镜像不是刷入文件。
- 只认退出码 0、**本次新目录**中的 `boot.img`、`cust.img` 和 `_verification.json`。报告里的根分片是下载目录的绝对路径，工具不再复制十几 GiB。失败残留、旧报告、移动了路径的目录都不要用于刷机；换未用过的输出目录重新验包。

逐项核对报告并建立本窗口的操作记录。这里会再次读取全部分片，可能需要几分钟。`verified_offline` 只表示离线通过，**不表示已刷入、能启动或硬件正常**。

```powershell
. {
    $Session = $null
    function Check-Image([string]$Path, [long]$Size, [string]$Digest) {
        if ($Size -le 0 -or $Digest -notmatch '^[0-9a-f]{64}$' -or
            (Get-Item -LiteralPath $Path).Length -ne $Size -or
            (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $Digest) { throw "Mismatch: $Path" }
    }
    if ($Mode -cnotin @('new','update') -or $V.mode -cne $Mode -or
        $V.source_revision -cne $Rev -or $V.ci_run_id -cne $RunId -or
        $V.verified_offline -ne $true -or $V.automatic_flash -ne $false -or $V.hardware_verified -ne $false -or
        $V.patch.offset -ne '0x32189c4' -or $V.patch.kernel_changed_bytes -ne 1 -or
        $V.patch.signature_matched -ne $true -or $V.crypto.resealed -ne $false -or
        $V.crypto.hmac_sha256 -notmatch '^[0-9a-f]{64}$') { throw 'Invalid offline receipt' }
    $Boot = Join-Path $Out 'boot.img'
    $Cust = Join-Path $Out 'cust.img'
    $Plan = @($V.flash_plan.commands)
    $Wanted = @('boot_b','cust')
    if ($Mode -ceq 'new') { $Wanted += @('unixnu') * 32 }
    if (($Plan.target -join ',') -cne ($Wanted -join ',') -or $V.outputs.unixnu_pieces.Count -ne 32 -or
        $Plan[0].file -ne $Boot -or $Plan[1].file -ne $Cust -or
        $Plan[0].sha256 -ne $V.outputs.boot_b.sha256 -or $Plan[1].sha256 -ne $V.outputs.cust.sha256 -or
        $V.outputs.boot_b.bytes -gt 201326592 -or $V.outputs.cust.bytes -ne 2147483648) { throw 'Wrong plan' }
    Check-Image $Boot $V.outputs.boot_b.bytes $V.outputs.boot_b.sha256
    Check-Image $Cust 2147483648 $V.outputs.cust.sha256
    for ($i = 0; $i -lt 32; $i++) {
        $Piece = $V.outputs.unixnu_pieces[$i]
        if (![IO.Path]::IsPathRooted($Piece.file) -or
            [IO.Path]::GetFileName($Piece.file) -cne ('piece-{0:D2}.simg' -f ($i + 1))) { throw 'Wrong piece order' }
        if ($Mode -ceq 'new' -and ($Plan[$i+2].file -ne $Piece.file -or
            $Plan[$i+2].sha256 -ne $Piece.sha256)) { throw 'Wrong root plan' }
        Check-Image $Piece.file $Piece.sparse_bytes $Piece.sha256
    }
    $Session = [pscustomobject]@{ Run = $RunId; Revision = $Rev; Mode = $Mode; Inspected = ''; Approved = '';
        Written = 0; Active = ''; Busy = $false; ReceiptHash = (Get-FileHash -LiteralPath $Receipt -Algorithm SHA256).Hash }
    "Offline checks passed: $Mode, $($Plan.Count) planned writes. No device accessed."
}
```

预期：首装 **34** 项，更新 **2** 项。**不要把 JSON 中的计划自动执行。** 如果只需要构建或验包，到此为止。

## 6. 写入前只读检查

原厂机需先在单独窗口完成[分区准备与现场回读](nuwa-4k-partitions.md)。已有安装不要重复分区。只有一份电脑上生成的 GPT 方案，不代表设备已经完成改造。

用手机按键进入 bootloader fastboot，先确认已备份、A 槽 Android 正常，电脑只接这一台。不要在 fastbootd 或挂载数据的恢复环境中操作。序列号用自己的设备记录核对，不要把终端输出公开。

```powershell
. {
    if ($null -eq $Session -or $Session.Written -ne 0 -or $Session.Busy) { throw 'Need a fresh receipt' }
    $Session.Approved = ''; $Session.Inspected = ''
    fastboot devices; Check-Exit 'devices'
    $Serial = Read-Host 'Expected fastboot serial from your own device record'
    if ($Serial -notmatch '^[A-Za-z0-9._-]+$') { throw 'Invalid serial' }
    function Read-BootVar([string]$Key) {
        # fastboot 通常把 getvar 值写到 stderr。仍检查原生命令退出码和唯一匹配。
        $ErrorActionPreference = 'Continue'
        $Lines = @(fastboot -s $Serial getvar $Key 2>&1)
        Check-Exit $Key
        $Pattern = '^\s*(?:\(bootloader\)\s*)?' + [regex]::Escape($Key) + ':\s*(\S+)\s*$'
        $Values = @(foreach ($Line in $Lines) { if ("$Line" -match $Pattern) { $Matches[1] } })
        if ($Values.Count -ne 1) { throw "Unknown or ambiguous: $Key" }
        return $Values[0]
    }
    function Check-Var([string]$Key, [string]$Expected) {
        $Actual = Read-BootVar $Key
        if ($Actual -cne $Expected) { throw "Unexpected $Key" }
        Write-Host "$Key = $Actual"
    }
    Check-Var 'serialno' $Serial
    Check-Var 'product' 'nuwa'
    Check-Var 'unlocked' 'yes'
    Check-Var 'is-userspace' 'no'
    Check-Var 'current-slot' 'a'
    Check-Var 'slot-unbootable:a' 'no'
    $Sizes = @{ boot_b = 201326592; cust = 2147483648; userdata = 118111338496; unixnu = 122486239232 }
    foreach ($Part in $Sizes.Keys) {
        $Hex = Read-BootVar "partition-size:$Part"
        if ($Hex -notmatch '^0x[0-9a-f]+$' -or [Convert]::ToUInt64($Hex, 16) -ne $Sizes[$Part]) {
            throw "Wrong partition size: $Part"
        }
        Write-Host "$Part = $Hex"
    }
    $Session.Inspected = $Serial
}
```

任一变量不支持、值不同、当前不在健康的 A 槽、备份或分区来源不明都停止。**容量检查不验证 LBA、空白状态或备份可恢复性**，须另行核对你准备这套分区布局时的记录。不要用别的分区名替代。

## 7. 手工写入

以下开始改变设备。每次只运行对应的一个块，核对所有 `Sending` / `Writing ... OKAY`、没有 `FAILED` 且退出码为 0，才输入 `OKAY`。任一失败、拔线、状态不明或窗口关闭，停止，不切槽、不重启，不从中间猜进度。保留完整回显；不要手改计数器。

```powershell
. {
    function Check-Step([int]$Expected) {
        if ($null -eq $Session -or $Session.Busy -or $Session.Revision -cne $Rev -or $Session.Run -cne $RunId -or
            $Mode -cnotin @('new','update') -or $Session.Mode -cne $Mode -or !$Serial -or
            $Session.Inspected -cne $Serial -or $Session.Approved -cne "$Mode $Serial $RunId" -or
            $Session.Written -ne $Expected -or $Session.Active -ne '' -or
            $Session.ReceiptHash -ne (Get-FileHash -LiteralPath $Receipt -Algorithm SHA256).Hash) { throw 'Stop: check receipt and session' }
        Check-Var 'serialno' $Serial
        Check-Var 'current-slot' 'a'
    }
    $Session.Approved = Read-Host "After checking layout, backups and mode, type exactly: $Mode $Serial $RunId"
    Check-Step 0
}
```

### 7.1 两种模式都写 `boot_b` 和 `cust`

先写 B 槽的引导镜像，不是 `boot_a`，也不是独立的 `payload.img`：

```powershell
& {
    Check-Step 0
    Check-Image $Boot $V.outputs.boot_b.bytes $V.outputs.boot_b.sha256
    $Session.Busy = $true
    fastboot -s $Serial flash boot_b $Boot
    Check-Exit 'boot_b'
    if ((Read-Host 'boot_b Writing OKAY? Type OKAY') -cne 'OKAY') { throw 'Stop' }
    $Session.Written = 1; $Session.Busy = $false
}
```

再写 `cust`。`-S 256M` 可能产生多段传输，每段都要成功；该操作也覆盖旧启动日志：

```powershell
& {
    Check-Step 1
    Check-Image $Cust 2147483648 $V.outputs.cust.sha256
    $Session.Busy = $true
    fastboot -s $Serial -S 256M flash cust $Cust
    Check-Exit 'cust'
    if ((Read-Host 'All cust writes OKAY? Type OKAY') -cne 'OKAY') { throw 'Stop' }
    $Session.Written = 2; $Session.Busy = $false
}
```

### 7.2 仅限 `new`：给空白 `unixnu` 写入 32 片

**更新直接跳至 7.3。** 首装按 `01` 到 `32` 的顺序，每次运行下面整个块一次，输入一个两位编号并核对反馈。每一片都是有自己位置的 sparse 文件，不能拼接、跳号、循环自动刷或在分片之间擦除分区。

```powershell
& {
    if ($Mode -cne 'new') { throw 'Never flash the root on update' }
    $Number = Read-Host 'Blank unixnu only: next piece 01..32'
    if ($Number -notmatch '^(0[1-9]|[12][0-9]|3[0-2])$') { throw 'Bad piece number' }
    $i = [int]$Number - 1
    Check-Step ($i + 2)
    $Piece = $V.outputs.unixnu_pieces[$i]
    $Path = $Piece.file
    if ([IO.Path]::GetFileName($Path) -cne "piece-$Number.simg") { throw 'Wrong piece' }
    Check-Image $Path $Piece.sparse_bytes $Piece.sha256
    $Session.Busy = $true
    fastboot -s $Serial flash unixnu $Path
    Check-Exit "piece-$Number"
    if ((Read-Host "Piece $Number written OKAY? Type OKAY") -cne 'OKAY') { throw 'Stop' }
    $Session.Written++; $Session.Busy = $false
    Write-Host "Confirmed $Number / 32"
}
```

### 7.3 全部成功后才启用 B 槽

核对写入记录：更新只有两项；首装还有 32 片。只有本次所有写入成功才切换：

```powershell
& {
    if ($Mode -ceq 'new') { Check-Step 34 } else { Check-Step 2 }
    if ((Read-Host 'All planned writes confirmed? Type ACTIVATE-B') -cne 'ACTIVATE-B') { throw 'Stop' }
    $Session.Busy = $true
    fastboot -s $Serial set_active b
    Check-Exit 'set_active b'
    Check-Var 'current-slot' 'b'
    Check-Var 'slot-unbootable:b' 'no'
    $Session.Active = 'b'; $Session.Busy = $false
}
```

读回 `current-slot = b`、`slot-unbootable:b = no` 后，单独执行重启：

```powershell
& {
    if ($Session.Active -cne 'b' -or $Session.Busy -or $Session.Inspected -cne $Serial) { throw 'B not confirmed' }
    Check-Var 'serialno' $Serial
    Check-Var 'current-slot' 'b'
    Check-Var 'slot-unbootable:b' 'no'
    fastboot -s $Serial reboot
    Check-Exit 'reboot B'
}
```

## 8. 首次启动、验收和回退

- 先选默认 **`xnu`**。这一版在正常写入模式下会初始化真正空白的持久化窗口。已有安装、种子不匹配或损坏不是“空白”。**不要点 `Install and boot`**，它的确认参数 `data-reset=1` 会重置 iOS Data，不是日常启动或修复步骤。
- 记录 Run ID、提交号、菜单、首次启动表现和再启动结果。确认能否进入桌面、触控是否可用、USB 是否枚举；更新还要确认原数据保留。能进引导菜单不等于进了 iOS。失败时保留屏幕信息及[启动日志](../hardware/diagnostics.md)，不要先重刷 `cust`。
- 以下回退**只适用于整套写入和切 B 已成功，但 B 启动失败**，且仍在同一窗口、确认原 A 槽健康。先用按键回到 bootloader。若已自动回到 A，不再切槽；如果写入中途失败或 A 状态不明，停下按自己的备份方案恢复。

```powershell
& {
    if ($Session.Active -cne 'b' -or $Session.Busy -or $Session.Inspected -cne $Serial) { throw 'Rollback not confirmed' }
    Check-Var 'serialno' $Serial
    Check-Var 'product' 'nuwa'
    Check-Var 'is-userspace' 'no'
    Check-Var 'current-slot' 'b'
    Check-Var 'slot-unbootable:a' 'no'
    if ((Read-Host 'Original Android A is healthy? Type RETURN-A') -cne 'RETURN-A') { throw 'Stop' }
    $Session.Busy = $true
    fastboot -s $Serial set_active a
    Check-Exit 'set_active a'
    Check-Var 'current-slot' 'a'
    Check-Var 'slot-unbootable:a' 'no'
    $Session.Active = 'a'; $Session.Busy = $false
}
```

确认读回 A 且可引导，才单独重启 Android：

```powershell
& {
    if ($Session.Active -cne 'a' -or $Session.Busy -or $Session.Inspected -cne $Serial) { throw 'A not confirmed' }
    Check-Var 'serialno' $Serial
    Check-Var 'current-slot' 'a'
    Check-Var 'slot-unbootable:a' 'no'
    fastboot -s $Serial reboot
    Check-Exit 'reboot A'
}
```

## 常见卡点

| 现象 | 处理 |
| --- | --- |
| 找不到 `Run workflow` | 核对写权限、Actions 开关及默认分支上的工作流文件，确认已将 `a-track-ios18` 推到自己的仓库。 |
| runner 未分配，取消且没有任何 step | 先确认旧运行已经结束，再在网页改用 `macos-15-intel` 发起一次新构建。已开始编译而失败则先看首个失败步骤。 |
| 找不到制品、同名文件不唯一 | 核对 Run ID、保留期和下载层级。用新目录完整下载，不把不同运行的目录合并。 |
| `prelink` 非零、编译参数或 SHA 不匹配 | 停止；检查是否拿错 4K 提交、是否勾了调试参数、文件是否完整。不要改报告、删检查或刷原件。 |
| Data 身份不匹配 | 恢复原仓库的安装种子与平台种子，对照原始 `inputs.json`、`data.dbr`，不要重置 Data。 |
| 设备没有 `unixnu`、容量不对、getvar 无结果 | 暂停刷入，先按[分区准备与恢复](nuwa-4k-partitions.md)核实原厂表或双系统表，不能用同名分区或别人的 GPT 替代。 |
