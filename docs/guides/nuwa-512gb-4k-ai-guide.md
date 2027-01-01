# 小米 13 Pro 512GB（nuwa）4K 双系统适配与刷机教程

> **状态：512GB 适配任务书，不是已适配代码。** 当前 `a-track-ios18` 只验证了 256GB 布局；512GB 必须按本文先只读探测 GPT、修改代码、运行测试和重新构建。未取得手机所有者明确确认前，不得写入设备。

> 给执行 AI 的任务书。目标设备**不属于当前对话用户**。任何真机写入前，必须取得手机所有者明确确认。

## 0. 授权与硬边界

开始前先确认：

- 设备是 Xiaomi 13 Pro `nuwa` / SM8550，已解锁 bootloader；
- 机主接受修改 GPT、重建 Android 数据卷，以及 **Android 数据可能全部丢失**；
- 机主已有可恢复备份，并能进入适配 `nuwa` 的 Recovery；
- 机主明确同意写入 GPT 和刷入 iOS。

**未获得机主明确确认前，只允许：**

- 只读采集 GPT；
- 离线计算和离线测试；
- 修改代码、运行合成数据测试。

**未获得确认前禁止：**

- `fastboot flash`、`set_active`、`reboot`；
- 修改、擦除、挂载或格式化 `userdata`；
- 修改 GPT、`super`、`boot_a`、`recovery_*`；
- 替机主输入确认词；
- 绕过 bootloader、Recovery 权限或现有校验。

不要把真实序列号、GUID、原始 GPT 或备份内容提交到公开仓库、公开聊天或公共网盘。

---

## 1. 基线与 512GB 最小改动方案

仓库：

```text
https://github.com/pubglite55/UniXNU-nuwa
分支：a-track-ios18
参考提交：3a0cf34687821c8dbb1b542b8dab5b051eea9c7d
```

已核实的 **256GB 参考布局**：

- UFS LUN0：61850624 个 4096 B 逻辑扇区；
- 原厂 GPT：32 项，32 项全部占用；
- 双系统 GPT：128 项；
- `userdata`：LBA 3110976…31946751；
- `unixnu`：LBA 31946752…61850618；
- `unixnu` 大小：122486239232 B，约 114.074 GiB；
- `data_gib = 100`。

512GB 采用**最小改动方案**：

- 保持 `unixnu` 大小为 **122486239232 B**；
- 保持 `data_gib = 100`；
- 保持 32 个根分片；
- 多出来的空间全部留给 Android `userdata`；
- 只根据 512GB 实机 GPT 重新计算 LBA 和相关常量。

**前提：512GB 原厂 GPT 的前 31 个分区与 256GB 完全一致，`userdata` 起点仍是 LBA 3110976，只是结束 LBA 变大。**

这个前提必须由实机 GPT 验证。不成立就停止，不能按比例缩放，也不能直接套用 256GB 的 LBA。

---

## 2. 先备份

在 Android 正常工作时备份：

- 照片、微信、聊天记录、应用数据；
- 原厂完整包；
- `boot_a/b`、`init_boot_a/b`、`vendor_boot_a/b`、`dtbo_a/b`、`vbmeta_a/b`、`vbmeta_system_a/b`、`recovery_a/b`、`metadata`、`misc`、`devinfo`、`cust`；
- 一份能够恢复 Android 的完整方案。

分区改造后需要重建 Android 数据卷，不能假设原 Android 数据会保留。没有可恢复备份就停止。

---

## 3. 只读探测 512GB GPT

进入**适配 nuwa 且已授权 root ADB 的 Recovery**，确认 `/data` 已卸载。不要进入 fastbootd。

在电脑上运行下面脚本。它只读，不写手机：

```python
#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
# read_gpt512.py — 只读探测 512GB nuwa 的 GPT 几何，不写设备
import hashlib
import json
import struct
import subprocess
import sys
import zlib
from pathlib import Path

SECTOR = 4096
USERDATA_START = 3110976
UNIXNU_BYTES = 122486239232
UNIXNU_SECTORS = UNIXNU_BYTES // SECTOR
REF_256GB_TOTAL = 61850624

REF_NAMES = [
    "switch", "ssd", "dbg", "bk01", "bk02", "bk03", "bk04",
    "keystore", "frp", "countrycode", "misc", "bk05", "logfs",
    "ffu", "devinfo", "oops", "metadata", "persist", "mtdblk",
    "crash_history", "minidump", "rawdump", "bk010",
    "vbmeta_system_a", "vbmeta_system_b", "mem", "opconfig",
    "mbnconfig", "rescue", "cust", "super"
]

REF_STARTS = [
    6, 8, 16, 24, 32, 64, 128, 256, 384, 512, 1024, 2048,
    4096, 6144, 8192, 12288, 16384, 32768, 49152, 57344,
    72192, 96768, 173568, 180224, 180256, 180288, 181312,
    186432, 194624, 227392, 751680
]


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def run(serial, *args, raw=False):
    p = subprocess.run(["adb", "-s", serial, *args], capture_output=True)
    if p.returncode != 0:
        raise SystemExit(p.stderr.decode("utf-8", "replace"))
    return p.stdout if raw else p.stdout.decode("utf-8", "replace").strip()


def header(buf, lba, total):
    if len(buf) != SECTOR:
        raise SystemExit("GPT header size mismatch")
    (sig, rev, hlen, crc, reserved, here, other, first, last, disk_guid,
     table_lba, count, width, table_crc) = struct.unpack_from(
        "<8sIIIIQQQQ16sQIII", buf
    )
    if sig != b"EFI PART" or rev != 0x10000 or hlen != 92 or reserved != 0:
        raise SystemExit("invalid GPT header")
    if here != lba:
        raise SystemExit("GPT header LBA mismatch")
    if other != (total - 1 if lba == 1 else 1):
        raise SystemExit("GPT alternate LBA mismatch")
    if width != 128 or not (1 <= count <= 4096):
        raise SystemExit("unsupported GPT entry layout")
    blocks = (count * width + SECTOR - 1) // SECTOR
    expected_table_lba = 2 if lba == 1 else total - 1 - blocks
    if table_lba != expected_table_lba:
        raise SystemExit("GPT table LBA mismatch")
    if not (2 + blocks <= first <= last < total - 1 - blocks):
        raise SystemExit("invalid GPT usable range")
    check = bytearray(buf[:hlen])
    check[16:20] = b"\0" * 4
    if zlib.crc32(check) != crc:
        raise SystemExit("GPT header CRC mismatch")
    return {
        "first": first,
        "last": last,
        "count": count,
        "width": width,
        "blocks": blocks,
        "table_lba": table_lba,
        "table_crc": table_crc,
        "disk_guid": disk_guid,
    }


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: read_gpt512.py SERIAL NEW_OUTPUT_DIR")

    serial, out = sys.argv[1], Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=False)

    if run(serial, "shell", "getprop", "ro.product.device") != "nuwa":
        raise SystemExit("not nuwa")
    if run(serial, "shell", "id", "-u") != "0":
        raise SystemExit("recovery ADB is not root")

    disk = "/dev/block/sda"
    for name, idx in (("cust", 30), ("super", 31), ("userdata", 32)):
        got = run(serial, "shell", "readlink", "-f", f"/dev/block/by-name/{name}")
        if got != f"{disk}{idx}":
            raise SystemExit(f"unexpected mapping: {name} -> {got}")

    if int(run(serial, "shell", "blockdev", "--getss", disk)) != SECTOR:
        raise SystemExit("unexpected LUN0 sector size")

    size = int(run(serial, "shell", "blockdev", "--getsize64", disk))
    if size % SECTOR:
        raise SystemExit("LUN0 size is not sector-aligned")
    total = size // SECTOR

    if total <= REF_256GB_TOTAL:
        raise SystemExit("not larger than 256GB reference; use the 256GB guide")

    def dd(skip, count):
        data = run(
            serial, "exec-out", "sh", "-c",
            f"dd if={disk} bs={SECTOR} skip={skip} count={count} 2>/dev/null",
            raw=True,
        )
        if len(data) != count * SECTOR:
            raise SystemExit("short GPT read")
        return data

    head = dd(0, 6)
    tail = dd(total - 5, 5)

    (out / "primary.bin").write_bytes(head)
    (out / "backup.bin").write_bytes(tail)

    if head[510:512] != b"\x55\xaa":
        raise SystemExit("missing protective MBR")
    types = [head[446 + i * 16 + 4] for i in range(4)]
    if types.count(0xee) != 1 or any(t not in (0, 0xee) for t in types):
        raise SystemExit("unexpected MBR partition types")

    hp = header(head[SECTOR:2 * SECTOR], 1, total)
    hb = header(tail[-SECTOR:], total - 1, total)

    if hp["count"] != 32 or hb["count"] != 32:
        raise SystemExit("expected 32 GPT entries")
    if hp["width"] != 128 or hb["width"] != 128:
        raise SystemExit("expected 128-byte GPT entries")
    if hp["first"] != 3 or hb["first"] != 3:
        raise SystemExit("unexpected first usable LBA")
    if hp["last"] != total - 3 or hb["last"] != total - 3:
        raise SystemExit("unexpected last usable LBA")
    if hp["table_crc"] != hb["table_crc"]:
        raise SystemExit("primary/backup table CRC mismatch")
    if hp["disk_guid"] != hb["disk_guid"]:
        raise SystemExit("primary/backup disk GUID mismatch")

    tp = head[2 * SECTOR:3 * SECTOR]
    tb = tail[-2 * SECTOR:-SECTOR]
    if tp != tb:
        raise SystemExit("primary/backup GPT tables differ")
    if zlib.crc32(tp) != hp["table_crc"]:
        raise SystemExit("GPT table CRC mismatch")

    # 扩表到 128 项需要使用的空隙必须全零
    if any(head[3 * SECTOR:6 * SECTOR]):
        raise SystemExit("primary expansion gap is not zero")
    if any(tail[0:3 * SECTOR]):
        raise SystemExit("backup expansion gap is not zero")

    entries = []
    for i in range(32):
        e = tp[i * 128:(i + 1) * 128]
        if e[:16] == b"\0" * 16:
            raise SystemExit("empty GPT entry; expected 32 occupied entries")
        name = e[56:128].decode("utf-16le").split("\0", 1)[0]
        start, end = struct.unpack_from("<QQ", e, 32)
        entries.append((name, start, end))

    for i in range(31):
        name, start, end = entries[i]
        if name != REF_NAMES[i] or start != REF_STARTS[i]:
            raise SystemExit(f"partition {i + 1} differs from 256GB reference")
        expected_end = (
            REF_STARTS[i + 1] - 1
            if i + 1 < len(REF_STARTS)
            else USERDATA_START - 1
        )
        if end != expected_end:
            raise SystemExit(f"partition {i + 1} end differs from 256GB reference")

    name, start, old_end = entries[31]
    if name != "userdata" or start != USERDATA_START:
        raise SystemExit("unexpected userdata partition")

    if old_end > total - 6:
        raise SystemExit("userdata overlaps the GPT tail expansion area")

    unixnu_start = old_end - UNIXNU_SECTORS + 1
    if unixnu_start <= USERDATA_START:
        raise SystemExit("userdata is too small for this unixnu size")
    if unixnu_start % 256 != 0:
        raise SystemExit("unixnu_start is not 1 MiB aligned")

    new_userdata_end = unixnu_start - 1
    if new_userdata_end < USERDATA_START:
        raise SystemExit("invalid new userdata range")

    report = {
        "total_lbas": total,
        "sector_bytes": SECTOR,
        "old_userdata_start": USERDATA_START,
        "old_userdata_end": old_end,
        "old_userdata_bytes": (old_end - USERDATA_START + 1) * SECTOR,
        "unixnu_start": unixnu_start,
        "unixnu_end": old_end,
        "unixnu_sectors": UNIXNU_SECTORS,
        "unixnu_bytes": UNIXNU_BYTES,
        "new_userdata_end": new_userdata_end,
        "new_userdata_bytes": (new_userdata_end - USERDATA_START + 1) * SECTOR,
        "primary_sha256": sha256(head),
        "backup_sha256": sha256(tail),
    }

    print(json.dumps(report, indent=2))
    (out / "layout512.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
```

运行：

```bash
python -B -X utf8 read_gpt512.py <recovery-adb-serial> <new-output-dir>
```

如果任一检查失败，停止，不要修改脚本强行通过。把 `layout512.json` 中的数值记录下来：

- `total_lbas`
- `old_userdata_end`
- `old_userdata_bytes`
- `unixnu_start`
- `new_userdata_end`
- `new_userdata_bytes`

---

## 4. 新建 512GB 分支并改代码

不要修改 256GB 已验证分支。从 `a-track-ios18` 新建：

```text
512gb-4k
```

### 4.1 `board.toml`

把 `[userdata]` 改为探测脚本输出：

```toml
[userdata]
"first_lba" = <unixnu_start>
"last_lba" = <old_userdata_end>
"lba_bytes" = 4096
```

保持 `[payload.runtime]` 中的：

```toml
data_gib = 100
```

### 4.2 `scripts/dual-system-gpt.py`

修改文件顶部常量：

```python
OLD_USERDATA_END = <old_userdata_end>
NEW_USERDATA_END = <new_userdata_end>
UNIXNU_START = <unixnu_start>
UNIXNU_END = <old_userdata_end>
TOTAL = <total_lbas>
```

以下保持不变：

```python
OLD_USERDATA_START = 3110976
NEW_USERDATA_START = 3110976
NEW_ENTRY_COUNT = 128
UNIXNU_BYTES = 122486239232
```

并更新 `edit_dual_system()` 中的几何断言：

```python
require(
    UNIXNU_BYTES == 122486239232 and
    NEW_USERDATA_BYTES == <new_userdata_bytes>,
    "unexpected plan geometry constants",
)
require(
    (OLD_USERDATA_END - OLD_USERDATA_START + 1) * SECTOR
    == <old_userdata_bytes>,
    "old userdata geometry constant mismatch",
)
```

`check_geometry()`、`decode_windows()` 和 `plan_windows()` 使用这些常量以及 `board.toml`，不需要另写 512GB 分支逻辑。

### 4.3 `scripts/prepare-usb-flash.py`

修改精确 LBA 检查：

```python
require(
    (userdata["first_lba"], userdata["last_lba"],
     userdata.get("lba_bytes", 4096))
    == (<unixnu_start>, <old_userdata_end>, 4096),
    "Unexpected unixnu LBA layout",
)
```

`EXPECTED_UNIXNU_BYTES` 保持：

```python
122486239232
```

### 4.4 更新测试

`tests/test_dual_system_gpt.py`：

- 将 `stock_pair()` 的默认 `total` 改为 `gpt.TOTAL`；
- 将原厂结束边界改为 `gpt.UNIXNU_END + 1`；
- 将 `test_exact_split()` 中预期的 `userdata`、`unixnu` LBA 改为 512GB 数值；
- 将“错误容量”测试改为 `stock_pair(61850624)`，确保 512GB 工具拒绝 256GB 布局；
- 保留损坏 GPT、非零空隙、主备表不一致、重复拆分等拒绝测试。

`tests/test_prepare_usb_flash.py`：

- 如果存在 256GB 固定 LBA，一并更新；
- `unixnu` 容量断言保持 `122486239232`。

运行：

```bash
python -B -X utf8 tests/test_dual_system_gpt.py -v
python -B -X utf8 tests/test_prepare_usb_flash.py -v
python -B -X utf8 scripts/check-board-overrides.py
```

全部通过后再继续。

### 4.5 同步文档与移植记录

512GB 分支合并前，更新以下文档中与新 LBA、容量有关的内容：

- `docs/guides/nuwa-4k-partitions.md`
- `docs/guides/ios18-4k-build-and-flash.md`
- `porting.toml` 的 `storage` 区域

不要把 512GB 数值写回 `a-track-ios18` 默认分支。若把 `read_gpt512.py` 加入仓库，还需要补 SPDX 头、`docs/AGPL-FILES.md` 和 `porting.toml`；否则只作为本地只读探测工具。

---

## 5. GitHub Actions 构建与离线封包

把 `512gb-4k` 推送到**私有仓库**。在仓库 **Settings → Secrets and variables → Actions** 设置：

```text
UNIXNU_UNIQUE_CHIP_ID
```

值为这台 512GB 设备自己的非零 8 位十六进制平台种子，不是 fastboot 序列号。不要复用 256GB 设备的种子，也不要打印出来。

首次构建：

```bash
gh workflow run package.yml \
  -R <私有仓库OWNER/REPO> \
  --ref 512gb-4k \
  -f os=ios-18.6.2-22G100 \
  -f init_data=true \
  -f build_userdata_root=true \
  -f usb_debug=false \
  -f baseband=false \
  -f runner=macos-15 \
  -f redwood_nacd=true
```

等待完成，记录本次真正的 `Run ID`（不是运行序号），然后保存 `run.json` 并下载全部制品：

```powershell
. {
    $ErrorActionPreference = "Stop"
    $Repo = "<私有仓库OWNER/REPO>"
    $RunId = "<数字RunID>"
    $Rev = "<512gb-4k提交完整SHA>"
    $Raw = "<新的下载目录>"

    $Meta = gh run view $RunId -R $Repo --json databaseId,headBranch,headSha,workflowName,status,conclusion,event,url
    if ($LASTEXITCODE -ne 0) { throw "run view failed" }
    $Json = $Meta -join "`n"
    $Run = $Json | ConvertFrom-Json

    if ([string]$Run.databaseId -cne $RunId -or
        $Run.headBranch -cne "512gb-4k" -or
        $Run.headSha -cne $Rev -or
        $Run.workflowName -cne "package" -or
        $Run.event -cne "workflow_dispatch" -or
        $Run.status -cne "completed" -or
        $Run.conclusion -cne "success") {
        throw "Wrong or failed run"
    }

    New-Item -ItemType Directory -Path $Raw -Force | Out-Null
    [IO.File]::WriteAllText(
        (Join-Path $Raw "run.json"),
        $Json,
        [Text.UTF8Encoding]::new($false)
    )

    gh run download $RunId -R $Repo -D $Raw
    if ($LASTEXITCODE -ne 0) { throw "artifact download failed" }
}
```

离线封包：

```bash
python -B -X utf8 scripts/prepare-usb-flash.py \
  --actions-dir <Raw目录> \
  --revision <512gb-4k提交完整SHA> \
  --run-id <RunId> \
  --mode new \
  --output <新的输出目录>
```

检查 `_verification.json`：

- `verified_offline = true`
- `hardware_verified = false`
- `automatic_flash = false`
- `outputs.unixnu_pieces` 为 32 项
- `outputs.cust.bytes = 2147483648`
- `outputs.boot_b.bytes <= 201326592`
- `flash_plan.commands` 为 34 项
- `unixnu` 总容量仍为 `122486239232`

`--mode new` 只用于空白首装。已有安装更新时：

```bash
python -B -X utf8 scripts/prepare-usb-flash.py \
  --actions-dir <新下载目录> \
  --previous <原安装下载目录> \
  --revision <新提交> \
  --run-id <新RunId> \
  --mode update \
  --output <新的输出目录>
```

`update` 只生成 `boot_b` 和 `cust`，绝不写 `unixnu`，绝不重新分区。

---

## 6. 写入 GPT（需要机主明确确认）

### 6.1 重新采集并生成方案

使用已经改成 512GB 常量的 `dual-system-gpt.py`：

```bash
python -B -X utf8 scripts/dual-system-gpt.py capture \
  --serial <recovery-adb-serial> \
  --out <before-dir>

python -B -X utf8 scripts/dual-system-gpt.py verify \
  <before-dir> --state stock

python -B -X utf8 scripts/dual-system-gpt.py plan \
  <before-dir> --out <plan-dir>

python -B -X utf8 scripts/dual-system-gpt.py verify \
  <plan-dir> --state dual --stock <before-dir>
```

`plan-dir` 中包含：

```text
backup.bin
primary.bin
layout.json
```

不要拿 256GB 分支生成的 `plan` 或 `before` 目录用于 512GB。

### 6.2 写入前的现场检查

确认 Recovery 仍能访问同一台设备、`/data` 未挂载、LUN0 大小未变：

```bash
python -B -X utf8 scripts/dual-system-gpt.py check-live \
  --serial <recovery-adb-serial> \
  --stock <before-dir> \
  --plan <plan-dir> \
  --expect stock
```

预期返回：

```text
MATCH checkpoint=stock
```

### 6.3 两段 GPT 窗口

使用已经在该机型验证过、支持按 LBA 精确写入并读回的维护环境。**不要用 `fastboot flash` 猜测 GPT 分区名。**

| 顺序 | 文件 | 目标 | 起始 LBA | 扇区数 | 结束 LBA（含） | 字节数 |
|---|---|---|---:|---:|---:|---:|
| 1 | `plan/backup.bin` | `/dev/block/sda` | `total_lbas - 5` | 5 | `total_lbas - 1` | 20480 |
| 2 | `plan/primary.bin` | `/dev/block/sda` | 0 | 6 | 5 | 24576 |

如果使用 Recovery 的 `dd`，必须满足：

- 写入的是整盘 `/dev/block/sda`，不是 `sda32` 或 `sda33`；
- 块大小 `bs=4096`；
- 写入偏移用 `seek`，读取回读偏移用 `skip`；
- 不使用追加模式、不忽略 I/O 错误；
- 写入后执行 `sync`，再从物理盘独立读回。

**先写备表**，完成后必须立即读回并比较 SHA-256，再运行：

```bash
python -B -X utf8 scripts/dual-system-gpt.py check-live \
  --serial <recovery-adb-serial> \
  --stock <before-dir> \
  --plan <plan-dir> \
  --expect backup-only
```

必须看到：

```text
MATCH checkpoint=backup-only
```

此时设备是“旧主表 + 新备表”的中间状态，**不要重启，不要自动修复 GPT，不要挂载文件系统**。

只有上一步完全通过，才允许写**主表**。写完后再读回并运行：

```bash
python -B -X utf8 scripts/dual-system-gpt.py check-live \
  --serial <recovery-adb-serial> \
  --stock <before-dir> \
  --plan <plan-dir> \
  --expect dual
```

必须看到：

```text
MATCH checkpoint=dual
```

任何一步断电、回读不一致、`check-live` 不匹配或工具报错，立即停止。

### 6.4 可选：通过 Recovery 内存盘暂存文件

只有确认 `/tmp` 是 `tmpfs`、Recovery 提供 `mktemp`、`sha256sum` 时才使用。此步骤只传文件，不写分区：

```powershell
. {
    $ErrorActionPreference = "Stop"
    $Device = "<recovery-adb-serial>"
    $Plan = "<plan-dir>"

    $Mounts = adb -s $Device shell cat /proc/mounts
    if ($LASTEXITCODE -ne 0) { throw "mount list failed" }
    if (!($Mounts -match '^\S+\s+/tmp\s+tmpfs\s+')) { throw "Need verified RAM /tmp" }

    $Ram = adb -s $Device shell mktemp -d /tmp/nuwa-XXXXXXXX
    if ($LASTEXITCODE -ne 0 -or $Ram -cnotmatch '^/tmp/nuwa-[A-Za-z0-9]{8}$') {
        throw "Bad RAM directory"
    }

    foreach ($Name in "backup.bin", "primary.bin") {
        $File = Join-Path $Plan $Name
        adb -s $Device push $File "$Ram/$Name"
        if ($LASTEXITCODE -ne 0) { throw "push failed: $Name" }

        $Digest = adb -s $Device shell sha256sum "$Ram/$Name"
        if ($LASTEXITCODE -ne 0) { throw "sha256sum failed: $Name" }

        if (($Digest -split '\s+')[0] -ne
            (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash) {
            throw "Transfer digest mismatch: $Name"
        }
    }

    Write-Host "RAM files verified in $Ram"
}
```

如果使用独立维护工具直接读取电脑文件，可以跳过这一段。

---

## 7. 处理 Android 数据卷

GPT 修改后，旧 Android 文件系统不能直接按新边界启动。

重新进入适配 nuwa 的 Recovery，刷新分区表后检查：

```bash
adb -s <recovery-adb-serial> shell readlink -f /dev/block/by-name/userdata
adb -s <recovery-adb-serial> shell blockdev --getsize64 /dev/block/by-name/userdata
adb -s <recovery-adb-serial> shell readlink -f /dev/block/by-name/unixnu
adb -s <recovery-adb-serial> shell blockdev --getsize64 /dev/block/by-name/unixnu
```

预期：

```text
userdata -> /dev/block/sda32
userdata 大小 = <new_userdata_bytes>
unixnu   -> /dev/block/sda33
unixnu 大小 = 122486239232
```

然后：

1. 使用该 Recovery 支持的 Android 数据卷重建功能；
2. 历史 256GB 样机使用适配版 Skyward 的 Rebuild Data 流程，512GB 是否可用必须由该 Recovery 的说明和实测确认；
3. 没有经过验证的 Android 数据卷重建能力时，停止，不要用普通 `fastboot -w`、格式化 `unixnu` 或未调整的旧文件系统代替；
4. 启动 Android A 槽，确认：
   - 能进入桌面；
   - 存储容量正确；
   - 能写入文件；
   - 重启后文件仍存在。

Android A 槽异常时，不继续刷 iOS。

---

## 8. 刷入 iOS（需要机主明确确认）

确认 Android A 槽正常后，进入 bootloader fastboot。

先核对封包输出：

```powershell
$Out = "<封包输出目录>"
$V = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $Out "_verification.json") | ConvertFrom-Json

if ($V.verified_offline -ne $true -or
    $V.automatic_flash -ne $false -or
    $V.hardware_verified -ne $false -or
    $V.outputs.unixnu_pieces.Count -ne 32) {
    throw "Invalid offline receipt"
}
```

写入 `boot_b` 和 `cust`：

```bash
fastboot -s <Serial> flash boot_b <Out>/boot.img
fastboot -s <Serial> -S 256M flash cust <Out>/cust.img
```

每次必须返回 `OKAY` 且退出码为 0。`cust` 使用 `-S 256M` 分段传输，所有分段都要成功。

首装按 01 到 32 的顺序写 `unixnu` 分片。分片路径来自 `_verification.json` 的 `outputs.unixnu_pieces[i].file`，不要自行拼接或重排：

```powershell
for ($i = 0; $i -lt 32; $i++) {
    $Piece = $V.outputs.unixnu_pieces[$i]
    $Path = $Piece.file
    if ([IO.Path]::GetFileName($Path) -cne ("piece-{0:D2}.simg" -f ($i + 1))) {
        throw "Wrong piece order"
    }
    fastboot -s $Serial flash unixnu $Path
    if ($LASTEXITCODE -ne 0) { throw "piece $($i + 1) failed" }
}
```

全部写入成功后才切换槽位：

```bash
fastboot -s <Serial> set_active b
fastboot -s <Serial> getvar current-slot
fastboot -s <Serial> getvar slot-unbootable:b
fastboot -s <Serial> reboot
```

确认：

```text
current-slot = b
slot-unbootable:b = no
```

确认后再重启。

首次启动选择默认 `xnu`。**不要点 `Install and boot`**，它会带 `data-reset=1`，可能清空 iOS Data。

---

## 9. 更新和回退

### 9.1 已有安装更新

```bash
python -B -X utf8 scripts/prepare-usb-flash.py \
  --actions-dir <新下载目录> \
  --previous <原安装下载目录> \
  --revision <新提交> \
  --run-id <新RunId> \
  --mode update \
  --output <新的输出目录>
```

`update` 只允许：

- `boot_b`
- `cust`

绝不重写 `unixnu`，绝不重新分区。

### 9.2 iOS 启动失败，Android A 槽健康

仅在 B 槽全部写入成功、iOS 启动失败、原 Android A 槽健康时：

```bash
fastboot -s <Serial> set_active a
fastboot -s <Serial> getvar current-slot
fastboot -s <Serial> getvar slot-unbootable:a
fastboot -s <Serial> reboot
```

确认 `current-slot = a` 且 `slot-unbootable:a = no` 后再重启。

### 9.3 GPT 中断或回退

| 状态 | 处理 |
| --- | --- |
| 只写完备表，主表仍是原厂 | 先读回确认；仅在需要回退时，用 `before/backup.bin` 恢复备表，再运行 `check-live --expect stock` |
| 两张表都已改，尚未重建 Android、尚未写 iOS | 按相反顺序恢复 `before/backup.bin`、`before/primary.bin`，每次读回，最后运行 `check-live --expect stock` |
| 已重建 Android 数据或已写 `unixnu` | **只恢复 GPT 不够**，必须按该机型的完整备份方案恢复分区、引导和加密数据 |
| 写入状态不明、设备重启、线松动、回读不一致 | 停止，不要继续写，不要自动修复 GPT |

从完整双系统表回退两份原表时，在恢复旧备表后、恢复旧主表前，可以运行：

```bash
python -B -X utf8 scripts/dual-system-gpt.py check-live \
  --serial <recovery-adb-serial> \
  --stock <before-dir> \
  --plan <plan-dir> \
  --expect rollback-backup
```

预期：

```text
MATCH checkpoint=rollback-backup
```

恢复完成后，再重新采集并验证：

```bash
python -B -X utf8 scripts/dual-system-gpt.py capture \
  --serial <recovery-adb-serial> \
  --out <restored-dir>

python -B -X utf8 scripts/dual-system-gpt.py verify \
  <restored-dir> --state stock --match <before-dir>
```

---

## 10. 停止条件与交付清单

遇到以下任一情况，立即停止并报告，不要绕过检查：

- 设备不是 `nuwa`，ADB 不是已授权 root，或不在 Recovery；
- LUN0 扇区大小不是 4096，或总容量不大于 256GB 参考值；
- 原厂 GPT 不是 32 项全占用；
- 前 31 个分区的名称、起点或终点与 256GB 参考不一致；
- `userdata` 起点不是 3110976；
- GPT 主备表、CRC、磁盘 GUID 不一致；
- 扩表空隙存在非零内容；
- `unixnu_start` 不是 1 MiB 对齐；
- 256GB 分支测试失败，或 512GB 代码误接受 256GB 布局；
- `prepare-usb-flash.py` 失败，`verified_offline` 不是 `true`；
- Recovery 不能按精确 LBA 写入、不能读回，或不能按新边界重建 Android 数据卷；
- 机主没有明确授权；
- 任一写入、读回、`check-live` 不匹配，或中途断电。

最终向机主报告：

1. 设备型号和 LUN0 总扇区数（不要公开序列号）；
2. 原厂 GPT 状态：表项数、前 31 项是否匹配、`userdata` 起止 LBA；
3. 计算出的 512GB 布局：
   - `unixnu_start`
   - `new_userdata_end`
   - `new_userdata_bytes`
   - `unixnu_bytes = 122486239232`
4. 离线测试结果；
5. GitHub Actions Run ID 和提交号；
6. `prepare-usb-flash.py` 的验收结果；
7. 是否已取得机主明确授权；
8. 哪些步骤已实测，哪些只有离线证据。
