# nuwa iOS 项目长期笔记

## 项目定位
- **nuwa = Xiaomi 13 Pro**（2210132C），SM8550（骁龙 8 Gen 2），Adreno 740，触控 FocalTech。
- 平台事实：**GKI / Android 17**，slot_a，bootloader 已解锁 + KernelSU root，12 GB DRAM。
- 目标：UniXNU（XNU 移植）。**最终目标是 iOS 手机形态（例如 iPhone 11 / `iPhone12,1`），不是 iPadOS**；
  当前 `board.toml` 的 `[ipsw]` 仍是 `iPad7,1` / iPadOS 17.7.11（21H461），那是 bring-up 阶段的过渡 donor。

## ★ 2026-10-22 里程碑：内核入口跑通
```
ABL → BootShim → UEFI(SEC/DXE/BDS) → UniXNU boot manager
  → Fat 挂载 NUWAESP（payload）→ 读到 \EFI\UniXNU\unixnu.toml
  → boot entry「nuwa first boot: source 4K XNU to console」
  → DarwinBoot handoff → EL1 → 退出 boot services（绿条）
  → "boot: the kernel entry code"
```
屏上实证：kernel va 0xFFFFFFF00427C000 / pa 0x8E3F7000 / entry pa 0x8C3F1488 / arg pa 0x8C0C8000 / window 0x8000000。

## 三条决定性结论（改代码前必读）
1. **GKI 设备不加载 boot_a 的 ramdisk**。ABL 把 `/chosen` 的 `linux,initrd-start` 写成 `0xAA685000`，
   它落在 MemoryMapLib 的 **Kernel 保留区（0xA8000000 + 256 MB）**，不是 ramdisk。flash 与 fastboot boot 一样。
2. **payload 必须放 UFS 分区**：做成 **4 KiB 扇区 FAT16** 的 payload.img，**dd 裸写进 boot_b**（192 MiB）。
   Fat 驱动自动挂成 NUWAESP。mformat 用 `-M 4096 -T size_mib*256`，**不要 `-F`**（4K 扇区下簇数不足 65525）。
3. **ShengBootMemoryDxe 在 bring-up 阶段必须完全不碰 DRAM**：`mBringUpTouchMemory = FALSE`。
   FindPayload 的 GCD 扫描与 initrd remap 都会 data abort（GCD 称 SystemMemory 的区域仍可能跨 MMU 未映射边界）。

## 其它必须知道的坑
- **AVB**：`vbmeta_a` 必须刷 flags=0x3（禁用 verity/verification），否则刷完 boot_a ABL 拒绝启动、回 fastboot。
- **刷写方式**：boot_a 用 `fastboot flash`（需重新进 fastboot；dd 后 ABL 不认）；
  boot_b 的 payload **必须 dd**（`fastboot flash:raw` 会包 boot image header（+2 KB），Fat 认不出）。
- **USB 异常降速**（194 MB 发 172 s）时写入失败，直接重试通常 6 s 完成。
- Windows 上**不要用 bash heredoc 写含 `\n` 的 Python 补丁**（多层转义写成真实换行 → 编译失败）。
  改用：下载到本地 → Edit 工具改 → `.tools/upload-file.py` 上传。

## 真机数据（已核对）
- GPT：`userdata` start=3110976 end=61850618（224.1 GiB）；`boot_a`=/dev/block/sde14、`boot_b`=sde44(192MiB)、`userdata`=sda32。
- MemoryMapLib（`refs/nuwaPkg/MemoryMapLib.c`）：FD 0xA7100000+0x300000；Display Reserved 0xB8000000+0x2B00000；
  DXE Heap 0xBAE00000+0x4500000；**0xBEE00000 以上未映射**（越界访问必 data abort）。
- 原厂 boot_a 备份：`downloads/boot_a_stock.img`（201,326,592 B）。

## 仓库 / fork 地图
| 仓库 | 用途 | 关键改动 |
|---|---|---|
| `pubglite55/UniXNU-nuwa` | 板级配置 | board.toml(kit=sheng, size_mib=188, panic_screen=false, 已删 serial=3)、kernel.yml、LegacyDisplayStubs.c、build-ufs-original-bindings.py |
| `pubglite55/uefi-nuwa` | Mu-Silicium fork | nuwaPkg：DarwinBoot + UniXNUDxe + UniXNU.efi + ShengBootMemoryDxe（`mBringUpTouchMemory=FALSE`）；SiliciumPkg SEC x0→HOB |
| `pubglite55/UniXNU` | 构建驱动 fork | payload.py（4 KiB 扇区）、kernel.py（CONFIG_XNU_BUILD_ARCHIVES）、Config.c 卷诊断 |
| `pubglite55/NativeUfs` | UFS 驱动 fork | timerTicks 移出 verified guard |

## 已提上游
- PR #50（docs 加 nuwa 第二个社区移植）：https://github.com/UniXNU/UniXNU/pull/50
- Issue #55（设备报告，到 boot manager + 内核入口）：https://github.com/UniXNU/UniXNU/issues/55

## 关键架构决策（沿用）
- **不照抄 sheng 完整配置**：sheng 的 Adreno 固件与 verified-storage 在纯 CI 跑不通；
  NativeUfs 用 `--unverified`，关掉 VirtIO/RamBlock/verified-root/owner-root/NATIVE_ADRENO。
- xnu **静态链接**，`weak_import` 对 undefined 不豁免——诊断符号要么有定义，要么省略 + weak stub。

## 当前卡点（2026-10-24 16:30，见根目录 ARCHIVE-2026-10-24.md）
- **两条根路都已证明能挂上**：
  1. `rd=md0` ramdisk 根 ✅ —— 屏幕 README `Process 1 exec of /sbin/launchd failed @kern_exec.c:7554`
     （payload-91）→ `md0` 上 HFSX 挂载成功，走到 exec。
  2. `rootdev=disk0s1` UFS 根 ✅ —— 屏幕 `rootvp not authenticated after mounting @bsd_init.c:1098`
     （payload-92）→ 名字匹配一次命中、卷挂载成功，只剩 AMFI 封印。
- `rootdev=ufsroot0` 那次失败**只是名字问题**（IOMediaBSDClient 把它改成 disk2），UFS 驱动本身没问题。
- **HFS+ 永远过不了 `FSIOC_KERNEL_ROOTAUTH`**：HFS+/APFS 都是闭源 kext（`com.apple.filesystems.*`），
  iOS 13+ 的封印由 APFS 对 Image4 策略校验，自制卷不可能过；只有 `bsd_rooted_ramdisk()` 为真才跳过。
- **尺寸账**：OS dmg 4.41 GiB / SystemOS dmg 2.55 GiB（压缩态），cust 只有 2 GiB、payload 188 MiB
  → 真 iOS 根只能放 userdata（会清 Android）。
- 判据（实测）：`dd if=/dev/block/by-name/boot_b bs=4096 skip=49151 count=1 | strings` → `NUWABOOT count=N`。

## 下一步（按顺序）
0. **项目正在迁往 DeepSeek Harness EAC**（2026-10-24 16:50）。入口文档：根目录 `HANDOFF.md`（392 行，
   含迁移清单）+ `EAC-BRIEF.md`（给接手 agent 的工具/纪律/踩坑简报）+ `ARCHIVE-2026-10-24.md`。
   新环境先做 `HANDOFF.md §13.3 第 1 步`。
1. 用户已选 **A：userdata 让给 iOS**（清 Android）。离线准备做了一半：
   IPSW 的 OS dmg 已展开为 `.tmp/os-raw.img`（5.25 GiB，GPT+APFS 容器，1,375,744×4096）；
   SystemOS 本身就是裸 APFS 容器（不用展开）。nuwa userdata 几何：first_lba=3110976 / last_lba=61850618 / 4096。
2. 缺 **OS 卷的 APFS Volume UUID**（`root_match_volume_uuid`）。手工解析 nx_superblock 失败，
   改用 CI macos `hdiutil attach` + `diskutil info -plist` 最省事。
3. 拼 SHNGROOT 镜像（1 MiB 头 + OS 5.25 GiB + SystemOS 2.55 GiB ≈ 7.8 GiB）→ `fastboot flash userdata`。
   格式硬约束见 `NativeUfs/RootLayout.h`（block_size 必须 512、flags 必须 1、窗口含 OS+SystemOS、
   发布顺序 SystemOS→其它→OS）。
4. 未解：真 APFS 卷能否过 FSIOC_KERNEL_ROOTAUTH；errno 8 (ENOEXEC)；屏幕旋转 90°。

## 换 iPhone donor（最终目标，独立大工程）
当前 donor 是 iPad7,1（A10X）。**目标已定：iPhone X = `iPhone10,3` / d22ap / iOS 16.7.16 (20H392)**，
IPSW 已下载（`downloads/ipsw/iPhone10,3_16.7.16_20H392.ipsw`），device 仓有 `donor-iphone-x` 分支。
换 donor 需要：
1. 选定型号 + iOS 版本，下载对应 IPSW。
2. 改 `board.toml [ipsw]`：url / product / version / build / device_class / chip_id / board_id / fetch / sha256。
3. 改 `[kernel.prelink]`：`kernelcache_sha256`、`slide`、`early_security_init`、`roots`（全部依赖新内核符号）。
4. 改 `[payload] trust_cache_sha256` 与 `[payload.adt] chip_id`。
5. 重新确认 boot-progress / panic 屏等地址（它们都是按内核布局硬编码的）。
**注意**：这等价于一次新的 bring-up，不要在当前内核还卡住的时候做。

## 工具与路径
- adb / fastboot：`./.tools/platform-tools/`
- gh：`./.tools/bin/gh.exe`（需 `HTTPS_PROXY=http://127.0.0.1:7890`）
- 上传：`.tools/upload-file.py <repo-path> <local> <msg> [repo]`、`.tools/upload-branch.py <repo> <branch> <path> <local> <msg>`
- CI：`gh workflow run stage1-firmware.yml`（固件 ~10 min）、`gh workflow run kernel.yml -f assemble=true`（内核+boot.img ~20 min）
