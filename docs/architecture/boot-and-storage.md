<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 引导链路、双系统分区与 UFS 存储架构

## 1. 六态状态摘要

| 子项 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| ABL v3 + UEFI + DarwinBoot 引导 | 是 | 是（封包/镜像检验） | 是 | 是（`boot_b`+`cust`） | **未验证** | 22G100（`d1c2a75`/`2868920`/`f5257e3`/`db9736a`/`6a21166`）多次进桌面 |
| `ShengUfs` + `SHNGROOT v2` / `SHNGDATA` | 是 | 是（patch apply、`offline-owner-devvp`、`build-unixnu-root --self-test`） | 是 | 仅更新 `boot_b`+`cust`（复用既有 `unixnu`） | **未验证** | 22G100 历史版本完成 UFS 接管、根卷挂载与数据持久读写 |

---

## 2. 引导链路（ABL → UEFI → DarwinBoot → XNU）

Xiaomi 13 Pro（`nuwa` / SM8550）的 Qualcomm ABL 要求 Android boot header **v3**（`[bootimg.image] header_version = 3`、`ramdisk_compression = "none"`）。

1. **固件与 `boot.img` 容器**：
   - `boot.img` 不是裸 XNU 内核，而是 **BootShim + UEFI FD + payload ramdisk** 打包体（`#16` 大小 `195,858,432 B` < `boot_b` `192 MiB` / `0xC000000`）。
   - UEFI 工程位于 `work/uefi-nuwa`（`Platforms/Xiaomi/nuwaPkg/nuwa.dsc` → `SILICIUM_UEFI.fd`），前置脚本 `scripts/prepare-nuwa-firmware-dtb.py` 准备板级 DTB，并注入 `/reserved-memory/splash_region`（`cont_splash_region`, `0xb8000000`, `0x2b00000`）。
   - 编译定义：`ENABLE_SECUREBOOT=1`、`DEVICE_MODEL=nuwa`、`MEMORY_PROTECTION=TRUE`、`SHIP_MODE=FALSE`、`BUILDID_STRING=nuwa-research`。
2. **DarwinBoot 与 `EFI\UniXNU\unixnu.toml`**：
   - `DarwinBoot`（`#16` 锁定 `28bf7aea`）从 FAT32 载荷卷（`NUWAESP`）读取 `EFI\UniXNU\unixnu.toml`、`EFI\UniXNU\Payloads\kernel.macho`、`kernel.macho.adt`、`kernel.macho.gpuaddon`、`kernel.macho.trustcache` 与 `root-policies.bin`，随后加载 XNU `11417.140.69`（4 KiB 页，arm64e）。
   - 启动菜单支持默认 `xnu`、调试项 `xnu-usb-debug`（去 `usb`/`log-gpu`/`wallpaper-freeze`，加 `qcom-usb-debug=1 qcom-usb-ctl=1`）、隔离项 `xnu-ids`（加 `nuwa-ids=0`）以及带确认提示的 `install`（`data-reset=1`，**切勿在已有安装上误选**）。

---

## 3. 双系统分区布局（2026-12-19 起启用）

下表描述**改造后的项目样机**，不是小米出厂布局。参考机原厂 GPT 32 项已满，独立 `unixnu` 来自原 `userdata` 尾部。首次准备与回退见 [4K 分区指南](../guides/nuwa-4k-partitions.md)。完成改造后，Android 和 iOS 分开存放，取代早期 `boot_a`/`boot_b` 同写 iOS 的方案：

| 分区 | 归属 | 规格与内容 | 写入策略 |
| --- | --- | --- | --- |
| `boot_a` | **Android（Slot A）** | 原生 Android 引导镜像 | **严禁触碰** |
| `super` / `recovery_a` / `recovery_b` | **Android** | Android 系统与恢复分区 | **严禁触碰** |
| `userdata`（头部约 110.000 GiB） | **Android** | Android 用户数据 | **严禁挂载、擦除、格式化或写入** |
| `boot_b` | **iOS（Slot B）** | 192 MiB（`0xC000000`）；承载 Android v3 `boot.img` | 日常 iOS 内核/驱动更新写入目标 |
| `cust` | **iOS 独立载荷与日志区** | 2 GiB（`0x80000000`）：头部 2032 MiB 为 FAT32（4 KiB 扇区、OEM `MTOO4043`、卷标 `NUWAESP`），尾部 16 MiB 为 raw log 区（封包前须全零） | 日常 iOS 更新同步写入目标（`fastboot -S 256M flash cust`） |
| `unixnu`（尾部约 114.074 GiB） | **iOS 根卷与持久数据** | `122,486,239,232 B`（LBA `31,946,752..61,850,618`，4 KiB/LBA）；存放 `SHNGROOT v2` 根镜像 + `SHNGDATA` 持久层（`data_gib=100`） | 仅首次建根或明确重刷根镜像时写入；常规内核更新**不得触碰** |

> **命名防坑**：`board.toml` 中的 `[userdata]` 段（`first_lba=31946752`、`last_lba=61850618`、`lba_bytes=4096`）描述的是 iOS 根分区 **`unixnu`**（`29,903,867 × 4096 = 122,486,239,232 B`），**绝不是** Android 的 `userdata` 分区。

---

## 4. UFS 存储、SHNGROOT v2 与 1 字节 APFS 补丁

1. **驱动与组件**：
   - `drivers/ShengUfs`（git submodule，锁定 `d9cdb02c`）+ `patches/shengufs/*.patch`；通过 `build-sheng-source-storage.py --policy-dir scripts/policies/ios-18.6.2-22G100` 嵌入内核（`[kernel.embedded_components]`）。
   - `VerifiedRoot`（`974f043d`）校验只读根策略 `root-policies.bin`；`VirtioMmioBlock`（`4e1013eb`）保留块设备支持；`data-persist=2` 启用持久数据写回（常规开机即会写入 `SHNGDATA`，并非只读运行）。
   - `native-source-storage=1` 与 `native-ufs-root=1` 启用原生 UFS 根挂载，同时自动激活 `nuwa-swapin-io-priority.patch`（按需换入 Tier-0 I/O 优先）。
2. **复用根镜像基线**：
   - 当前 `unixnu` 根镜像复用 `f9e4f57`（Actions `50467005186`）根镜像的 32 个 sparse 分片：原始大小 `12,471,762,944 B`，`image_sha256=54afec58feeee6ce7d2e14b6b2412e551c24791b385a9f150512a452be0c9dcf`，`manifest_sha256=6c4769d2b1180f380965658ef0db417dce133fa415e3bdd16dde5a28af4411f7`。
3. **1 字节 APFS 补丁（离线上机前必须核验）**：
   - 本地离线封包工具（`prepare-usb-flash.py`） 通过唯一 128 字节指令特征签名定位 APFS 分支点（`22G100` 当前位于 `0x32189c4`，但不依赖硬编码偏移），将 `0x54000483` 改为 `0x5400048b`（1 字节差异），同时同步写入 `boot.img` 与 `cust.img` 内嵌的 `kernel.macho`，并校验修改点位于 FIPS 保护区间外、原 FIPS HMAC 逐字节不变。
4. **已知存储相关修复与观察项**：
   - Batch23（`2868920`）移除了 `offline-owner-{systemos-mount,root-binding-audit,cache-carrier}.patch` 中 6 处对 `vfs_devvp()` 返回值的错误 `vnode_put()`（针对关机卸载时的 `vnode_rele_ext` usecount 下溢 panic），并增设 `scripts/check-offline-owner-devvp-put.py` 宿主防回归门禁；长时关机无复现仍需在实机持续观察。
   - `nuwa-union-one-volume.patch`、`native-union-root-checkdirs.patch` 与 `nuwa-bindfs-volattr-uuid.patch` 支撑 22G100 单卷 unionfs / LaunchServices 卷 UUID 兼容。
   - `nuwa-staged-placeholder-cleanup.patch` 除隔离 38 个 placeholder 外，还在 `owner-staged-apps=1` 下一次性将遗留 `storeSystem.db{,-wal,-shm}` 重命名为 `*.placeholder-q`（防 `appstored` 35ms 僵尸循环）。

---

## 5. 缺口与验收标准

- **当前缺口**：`#16` 写入后尚未实机启动验证新内核挂载 `unixnu`、`SHNGDATA` 持久读写与正常关机无 `vnode_rele_ext` panic；`cust` 尾部 16 MiB raw log 的 `#16` 写盘与回读待确认。
- **验收标准**：实机从 `boot_b` 正常进入 iOS 18.6.2 桌面；`kern.osversion=22G100` 且匹配 `#16` 内核标识；重启前后用户数据文件可读且无文件系统异常；关机/重启无 `vnode_rele_ext` panic。不能以 fastboot 槽位回读或离线分片哈希代替实机挂载验收。
