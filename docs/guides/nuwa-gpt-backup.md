<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 小米 13 Pro（nuwa）：在 Recovery 中备份分区表（GPT）

本文只讲**只读备份**：从手机的 UFS LUN0 头尾各读一小段扇区，保存原始主/备 GPT。它不修改分区表、不挂载或擦除数据、不刷写任何分区。

| 你需要知道 | 说明 |
| --- | --- |
| 分区表在哪里 | UFS LUN0 `/dev/block/sda`，逻辑扇区 4096 B；头尾各一份 GPT（主 + 备） |
| 为什么要备份 | 分区改造、回退、排查异常前保留原始 GPT；256 GB 参考机原厂 GPT 为 32 项全占用，没有 `unixnu` |
| 备份包含什么 | 保护 MBR、主/备 GPT 头与分区项、扩表所需空隙扇区 |
| 备份不包含什么 | 文件系统、用户数据、加密元数据或各分区镜像；恢复 GPT 不会恢复文件 |
| 256 GB 与 512 GB | 256 GB 可直接用仓内 `scripts/dual-system-gpt.py capture`；512 GB 的 LBA 不同，且该工具目前只接受 256 GB 布局（`TOTAL = 61850624`），必须用本文第 4 节的通用方法 |

> [!IMPORTANT]
> 备份文件含本机磁盘 GUID 与分区 GUID，属于设备私有数据。不要提交到公开仓库，不要发到公开聊天或公共网盘；至少另存一块物理磁盘。

## 1. 前置条件

- 已解锁 bootloader 的小米 13 Pro（`nuwa`，SM8550），能进入**适配 nuwa 且提供已授权 root ADB 的 Recovery**（历史样机使用适配版 Skyward；TWRP 亦可，只要具备所需能力）。
- 电脑已装 [Android SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools)（`adb`）和 Python 3.11+；如需 256 GB 仓内工具，已克隆 `a-track-ios18`。
- 只连接这一台手机；关闭 MTP；**`/data`、`/metadata` 及其解密映射未挂载**。备份 GPT 只读 LUN0 头尾扇区，但仍应在数据分区离线时操作。

在 Recovery 中先确认：

```powershell
$Serial = '<recovery-adb-serial>'   # 用 adb devices -l 核对，不要假设与 fastboot 序列号相同
adb devices -l
adb -s $Serial shell getprop ro.product.device    # 必须 nuwa
adb -s $Serial shell id -u                        # 必须 0
adb -s $Serial shell cat /proc/mounts             # /data、/metadata 不应出现
```

若 `/data`、`/sdcard` 绑定或 `metadata` 仍在使用，先卸载/退出恢复环境，不要继续。

## 2. 先读 LUN0 几何（256 GB 与 512 GB 的关键差异）

```powershell
adb -s $Serial shell blockdev --getss /dev/block/sda       # 必须 4096
adb -s $Serial shell blockdev --getsize64 /dev/block/sda   # 实际字节数
```

计算：

```powershell
$Size  = [int64](adb -s $Serial shell blockdev --getsize64 /dev/block/sda)
$Total = [int64]($Size / 4096)   # total_lbas
$Skip  = $Total - 5              # 备表窗口起始 LBA
$Size; $Total; $Skip
```

| 容量 | `blockdev --getsize64` | `total_lbas` | 备表窗口起始 LBA | 原厂 GPT |
| --- | ---: | ---: | ---: | --- |
| 256 GB 参考机 | 253340155904 | 61850624 | 61850619 | 32 项（3+2 扇区） |
| 512 GB | 以实机回显为准 | 以实机回显为准 | `total_lbas - 5` | **未知，必须实测** |

**不能把 256 GB 的 `61850619` 用到 512 GB 上，也不能按容量比例推算。** 512 GB 必须先只读采集并核对，再按 [512 GB 适配任务书](nuwa-512gb-4k-ai-guide.md) 处理。

## 3. 256 GB 参考布局：用仓库工具（推荐）

在 `a-track-ios18` 仓库根目录执行。工具只读，会核对型号、LUN0 容量、`cust/super/userdata` 节点映射与扇区大小，读两次头尾窗口并比较，输出到仓库之外的新目录：

```powershell
python -B -X utf8 scripts/dual-system-gpt.py capture `
  --serial $Serial `
  --out D:\nuwa-backup\gpt-before
```

预期输出首行类似：

```text
PASS layout=stock LUN0=61850624x4096 GPT=32 CRC=OK
```

输出目录：

| 文件 | 范围（256 GB） | 大小 | 内容 |
| --- | --- | ---: | --- |
| `primary.bin` | LBA 0..5 | 24576 B | 保护 MBR、主 GPT 头、主分区项、扩表空隙 |
| `backup.bin` | LBA 61850619..61850623 | 20480 B | 扩表空隙、备分区项、备 GPT 头 |
| `layout.json` | — | — | 布局状态、LBA 范围、字节数、SHA-256 |

若输出 `PASS layout=dual ... GPT=128 CRC=OK`，说明该机已经完成双系统分区，**不要再分割**；直接按第 5 节校验并保存。其他任何结果（容量不符、主备不一致、CRC 错、映射不同、访问被拒）都停止，不要改参数继续。

## 4. 通用方法（512 GB 或没有仓内工具时）

`scripts/dual-system-gpt.py capture` 目前只接受 256 GB 参考布局（`TOTAL = 61850624`），在 512 GB 上会按设计报错停止。**不要修改主分支常量来绕过。** 用下面任一方式只读备份；两者都不写手机。

### 4.1 Python + `adb exec-out`（推荐，Windows 二进制安全）

保存为 `backup_gpt.py`，用第 2 节读到的 `$Serial` 运行：

```python
# backup_gpt.py — 只读备份 nuwa LUN0 的头尾 GPT 窗口，不写设备
# 用法: python -B -X utf8 backup_gpt.py <recovery-adb-serial> <new_output_dir>
import subprocess
import sys
from pathlib import Path

SECTOR = 4096
HEAD_SECTORS = 6
TAIL_SECTORS = 5


def check(ok, message):
    if not ok:
        raise SystemExit(message)


def sh(serial, *args):
    result = subprocess.run(["adb", "-s", serial, "shell", *args], capture_output=True)
    check(result.returncode == 0, "adb shell failed: " + result.stderr.decode("utf-8", "replace"))
    return result.stdout.decode("utf-8", "replace").strip()


def read_window(serial, skip, count):
    result = subprocess.run(
        ["adb", "-s", serial, "exec-out", "dd", "if=/dev/block/sda",
         f"bs={SECTOR}", f"skip={skip}", f"count={count}"],
        capture_output=True,
    )
    check(result.returncode == 0, "adb exec-out dd failed: " + result.stderr.decode("utf-8", "replace"))
    check(len(result.stdout) == count * SECTOR, "short or contaminated read")
    return result.stdout


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: backup_gpt.py SERIAL NEW_OUTPUT_DIR")
    serial, out = sys.argv[1], Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=False)

    check(sh(serial, "getprop", "ro.product.device") == "nuwa", "not nuwa")
    check(sh(serial, "id", "-u") == "0", "recovery ADB is not root")
    check(sh(serial, "blockdev", "--getss", "/dev/block/sda") == str(SECTOR),
          "unexpected LUN0 sector size")
    size = int(sh(serial, "blockdev", "--getsize64", "/dev/block/sda"))
    check(size % SECTOR == 0, "LUN0 size not sector aligned")
    total = size // SECTOR
    check(total > HEAD_SECTORS + TAIL_SECTORS, "unexpected LUN0 size")

    head = read_window(serial, 0, HEAD_SECTORS)
    tail = read_window(serial, total - TAIL_SECTORS, TAIL_SECTORS)

    (out / "primary.bin").write_bytes(head)
    (out / "backup.bin").write_bytes(tail)
    print(f"total_lbas={total} sector={SECTOR}")
    print(f"primary.bin  LBA 0..{HEAD_SECTORS - 1} ({len(head)} B)")
    print(f"backup.bin   LBA {total - TAIL_SECTORS}..{total - 1} ({len(tail)} B)")


if __name__ == "__main__":
    main()
```

```powershell
python -B -X utf8 backup_gpt.py $Serial D:\nuwa-backup\gpt-before-512
```

### 4.2 Recovery `/tmp` + `adb pull`

以下命令沿用第 2 节同一 PowerShell 窗口中的 `$Serial`、`$Skip`；新窗口请重算。先确认 `/tmp` 是 tmpfs（`/proc/mounts` 中 `/tmp` 一行是 `tmpfs`），且 Recovery 提供 `dd`、`sync`、`sha256sum`。只把两个小文件写到内存盘，再拉回电脑：

```powershell
$Ram = adb -s $Serial shell mktemp -d /tmp/gptbak-XXXXXXXX
adb -s $Serial shell dd if=/dev/block/sda of=$Ram/primary.bin bs=4096 skip=0 count=6
adb -s $Serial shell dd if=/dev/block/sda of=$Ram/backup.bin bs=4096 skip=$Skip count=5
adb -s $Serial shell sync
adb -s $Serial shell sha256sum $Ram/primary.bin $Ram/backup.bin
New-Item -ItemType Directory -Force -Path D:\nuwa-backup\gpt-before-512 | Out-Null
adb -s $Serial pull $Ram/primary.bin D:\nuwa-backup\gpt-before-512\
adb -s $Serial pull $Ram/backup.bin  D:\nuwa-backup\gpt-before-512\
```

**不要用 PowerShell 的 `adb exec-out ... > file`**：Windows PowerShell 5.1 的 `>` 会破坏二进制。用 4.1 的 Python 方式或 4.2 的 `/tmp` + `pull`。

## 5. 离线校验

### 5.1 256 GB：仓内工具

```powershell
python -B -X utf8 scripts/dual-system-gpt.py verify D:\nuwa-backup\gpt-before --state stock
```

预期 `PASS layout=stock LUN0=61850624x4096 GPT=32 CRC=OK`。若机器已分区，把 `--state stock` 换成 `--state dual`。

### 5.2 任意容量：通用校验脚本

512 GB 请用下面脚本（它不依赖容量常量，从 GPT 头读取总扇区数）：

```python
# verify_gpt.py — 只读校验任意容量 nuwa 的 GPT 备份窗口
# 用法: python -B -X utf8 verify_gpt.py <primary.bin> <backup.bin>
import struct
import sys
import zlib
from pathlib import Path

SECTOR = 4096
HEAD_SECTORS = 6
TAIL_SECTORS = 5


def check(ok, message):
    if not ok:
        raise SystemExit(message)


def parse_header(buf, expected_lba, total):
    check(len(buf) == SECTOR, "GPT header size mismatch")
    (sig, rev, hlen, crc, reserved, here, other, first, last,
     disk_guid, table_lba, count, width, table_crc) = struct.unpack_from(
        "<8sIIIIQQQQ16sQIII", buf
    )
    check(sig == b"EFI PART" and rev == 0x10000 and hlen == 92 and reserved == 0,
          "invalid GPT header")
    check(here == expected_lba, "GPT header LBA mismatch")
    check(other == (total - 1 if expected_lba == 1 else 1), "GPT alternate LBA mismatch")
    check(width == 128 and 1 <= count <= 128, "unsupported GPT entry count/width")
    blocks = (count * width + SECTOR - 1) // SECTOR
    check(table_lba == (2 if expected_lba == 1 else total - 1 - blocks), "GPT table LBA mismatch")
    check(2 + blocks <= first <= last < total - 1 - blocks, "invalid GPT usable range")
    body = bytearray(buf[:hlen])
    body[16:20] = b"\0" * 4
    check(zlib.crc32(body) == crc, "GPT header CRC mismatch")
    check(disk_guid != bytes(16), "missing disk GUID")
    return dict(first=first, last=last, count=count, blocks=blocks,
                table_crc=table_crc, disk_guid=disk_guid)


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: verify_gpt.py PRIMARY BACKUP")
    head = Path(sys.argv[1]).read_bytes()
    tail = Path(sys.argv[2]).read_bytes()
    check(len(head) == HEAD_SECTORS * SECTOR, "primary window must be 6 sectors")
    check(len(tail) == TAIL_SECTORS * SECTOR, "backup window must be 5 sectors")

    total = struct.unpack_from("<Q", head, SECTOR + 32)[0] + 1
    hp = parse_header(head[SECTOR:2 * SECTOR], 1, total)
    hb = parse_header(tail[-SECTOR:], total - 1, total)
    check((hp["count"], hp["first"], hp["last"], hp["disk_guid"]) ==
          (hb["count"], hb["first"], hb["last"], hb["disk_guid"]),
          "primary/backup headers disagree")

    check(head[510:512] == b"\x55\xaa", "missing protective MBR signature")
    mbr_types = [head[446 + i * 16 + 4] for i in range(4)]
    check(mbr_types.count(0xee) == 1 and all(t in (0, 0xee) for t in mbr_types),
          "unexpected MBR partition types")

    count, blocks = hp["count"], hp["blocks"]
    table_bytes = count * 128
    primary_table = head[2 * SECTOR:2 * SECTOR + table_bytes]
    backup_offset = len(tail) - SECTOR - blocks * SECTOR
    backup_table = tail[backup_offset:backup_offset + table_bytes]
    check(primary_table == backup_table, "primary/backup GPT tables differ")
    check(zlib.crc32(primary_table) == hp["table_crc"], "GPT table CRC mismatch")

    entries = []
    for i in range(count):
        raw = primary_table[i * 128:(i + 1) * 128]
        if raw[:16] == bytes(16):
            check(raw == bytes(128), f"empty entry {i + 1} has nonzero payload")
            continue
        name = raw[56:128].decode("utf-16-le", "replace").split("\0", 1)[0]
        start, end, attrs = struct.unpack_from("<QQQ", raw, 32)
        check(hp["first"] <= start <= end <= hp["last"], f"entry {i + 1} outside usable range")
        entries.append((i + 1, name, start, end, attrs))

    print(f"PASS total_lbas={total} sector={SECTOR} GPT={count} entries={len(entries)} CRC=OK")
    for idx, name, start, end, _ in entries[-3:]:
        print(f"  #{idx} {name}: {start}..{end} ({(end - start + 1) * SECTOR} B)")
    users = [e for e in entries if e[1] == "userdata"]
    check(len(users) == 1, "userdata not unique")
    print("userdata bytes:", (users[0][3] - users[0][2] + 1) * SECTOR)


if __name__ == "__main__":
    main()
```

```powershell
python -B -X utf8 verify_gpt.py D:\nuwa-backup\gpt-before-512\primary.bin D:\nuwa-backup\gpt-before-512\backup.bin
```

它输出 `PASS ... CRC=OK`、实际 `total_lbas`、GPT 项数和最后 3 个分区；512 GB 原厂可能是 32 项，也可能是别的项数，**以实测为准**。如果 `userdata` 不唯一、不是最后一个分区，或校验失败，停止，不要继续分区。

### 5.3 记录文件哈希

```powershell
Get-FileHash D:\nuwa-backup\gpt-before\*.bin -Algorithm SHA256
```

与 `layout.json`（256 GB 仓内工具）或 `sha256sum` 输出核对。

## 6. 保存与隐私

- 至少两份：电脑一份 + 另一块物理磁盘一份。备份目录保持只读，不要改名或与后续 `plan` 混放。
- **不要提交到公开仓库、公开聊天、公共网盘或 Release。** 文件含本机磁盘 GUID、分区 GUID；256 GB 仓内工具输出 `layout.json` 还含窗口 SHA-256。
- 备份 GPT 只是分区表；Android 数据、加密元数据和 `boot_a/b`、`cust`、`super`、`recovery_*` 等分区镜像要按 [4K 分区准备与恢复](nuwa-4k-partitions.md) 第 2 节另行备份。
- 恢复 GPT 本身不会恢复文件或加密状态。

## 7. 常见问题

| 问题 | 说明 |
| --- | --- |
| 能用 fastboot 备份 GPT 吗 | 不能。`fastboot getvar all` 只给分区大小，不是原始分区表；必须有带 root ADB 的 Recovery |
| 为什么读 6+5 扇区而不是 3+2 | 原厂 32 项 GPT 只占 3+2 扇区；扩到 128 项要写主表 LBA 3..5 和尾部 3 个空隙扇区。工具会先读并检查这些空隙，非零就拒绝生成方案 |
| 为什么 512 GB 跑仓内工具报错 | `scripts/dual-system-gpt.py` 只接受 256 GB 参考布局（`TOTAL = 61850624`）；这是防止误改 512 GB 的安全门。用第 4、5 节的通用方法备份和校验 |
| PowerShell 重定向备份文件很小或损坏 | PS 5.1 的 `>` 会把二进制转成文本；用 Python `exec-out` 写文件或 `/tmp` + `adb pull` |
| 备份完就能改分区了吗 | 不能。备份只是第一步；分区方案、回读、文件系统和回退条件见 [4K 分区准备与恢复](nuwa-4k-partitions.md) 与 [512 GB 适配任务书](nuwa-512gb-4k-ai-guide.md) |

## 相关文档

- [4K 分区准备与恢复](nuwa-4k-partitions.md)
- [512 GB 适配任务书](nuwa-512gb-4k-ai-guide.md)
- [4K 构建与刷机教程](ios18-4k-build-and-flash.md)
