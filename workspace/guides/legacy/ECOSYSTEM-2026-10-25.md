# UniXNU 生态调研（2026-10-25）

> 材料来源：`unixnu.com/zh/devices` 设备页、`dipa-studio/ios-sweet`（MIT）、`pawlickerr/UniXNU-negroni`、
> `wochgn/UniXNU-guacamole`。本文只记录**可核对的事实**与推论，不把推论写成结论。
> 读者：接手 nuwa 移植的 agent（EAC）。

---

## 0. 三条结论

1. **生态里已经有人跑到真实用户态**，其中 negroni（SM8450）用的是**和我们完全相同的 donor**：
   iPhone X / iPhone10,3 / iOS 16.7.16 (20H392)，已到 SpringBoard。
2. **他们没有"破解"root auth，而是绕开**：根不用 Apple 的封印 APFS 卷，改成**自建 journaled HFS+ 卷**，
   再打一个 12 行补丁把 `rootvp not authenticated` 从 panic 降级为 printf。
3. **生态里存在两个血统**，我们继承了 A 系（iPad7,1 / iPadOS 17.7.11），而所有跑到用户态的都是 B 系
   （iPhone X / iOS 16 / xnu-8796）。这是一次**目标与基座错配**，不是技术难题。

---

## 1. 两个血统

| | A 系（官方 sheng 血统） | B 系（ios-sweet 血统） |
|---|---|---|
| donor | iPad7,1 / iPadOS **17.7.11** | iPhone10,3 / iOS **16.7.16** |
| 内核世代 | xnu-10063 / 10002（iOS 17） | **xnu-8796**（iOS 16） |
| 典型设备 | sheng、fuxi、vermeer、pipa、nuwa(wh1stl3) | negroni、guacamole、cheeseburger、asteroids |
| 最高进度 | 大多停在 MMU / 菜单 / BSD init / 根挂载前 | **多个到 SpringBoard 或用户态** |
| 根 | 倾向用 IPSW 原文卷（APFS/封印） | **自建 HFS+ 卷**（mkiosroot） |

我们（pubglite55/UniXNU-nuwa）在 A 系，但 handoff 里写的最终目标是 B 系的 donor。

---

## 2. 已到达用户态的移植（设备页摘录）

| 设备 | SoC | 记录 |
|---|---|---|
| **negroni** 一加 10 Pro | SM8450 | iOS 16.7.16 **SpringBoard**，触控/按键可用，已装 Sileo + Procursus，CPU 渲染，Wi-Fi 未通 |
| **guacamole** 一加 7 Pro | SM8150 | 到达 iOS 16.7.16 用户态；GPU/GMU 在 ios-sweet 树中受阻；用 `fastboot boot` 试跑，不改分区 |
| **oneplus13t** | SM8750 | 根卷 + 系统界面已运行 |
| **asteroids** Nothing 3a | SM7635 | UFS 根卷 + 用户态 |
| **zeta** Surface Duo 2 | SM8350 | APFS 根卷 + 重写后的 PID 1；共享缓存指针异常待解 |
| **caihong** 一加平板 Pro | SM8650 | APFS **恢复内存根卷** + launchd 已运行 |
| **zorn** Redmi K80 | SM8650-AB | XNU + APFS 恢复内存根卷，launchd 停在 PARSE |
| **cheeseburger** 一加 5 | MSM8998 | 根卷 + PID 1 + 内存 Data 运行 |

**SM8550 全员未到用户态**：fuxi（未上机）、vermeer（UEFI 菜单已验证）、pipa（XNU 启动但根挂载失败）、
nuwa/wh1stl3（IODTNVRAM 输出后重启原因待查）。

---

## 3. B 系的共同配方（7 条，按重要性）

### 3.1 根 = 自建 journaled HFS+，不是 Apple 的 APFS 卷

`dipa-studio/ios-sweet`（**MIT**）的 `tools/mkiosroot.sh`，在 Linux 上：

```
tools/mkiosroot.sh OS.dmg SystemOS.dmg AppOS.dmg ios16-root.img 16G
sudo fsck.hfsplus -fy ios16-root.img
sudo mount -t hfsplus -o loop,force ios16-root.img /mnt/iosroot
sudo python3 tools/sweet-root-tweaks.py /mnt/iosroot
```

依赖 `apfs-fuse` + `hfsprogs` + loop mount。产物 img2simg 稀疏化后刷进 `userdata`
（negroni README：`fastboot -S 512M flash userdata ios16-root.simg`）。

这一步同时消除两个死结：
- 自建卷**不可能是封印卷** → root auth 变成"打一行日志"；
- dyld 共享缓存**被一起拷进同一卷** → 不需要挂 SystemOS，也不需要把 OS 卷扩容 10 GB。

### 3.2 root auth 降级补丁（12 行）

negroni `0029-negroni-unsealed-root-volume.patch`（ios-sweet 的 `0029-sweet-*` 同名）：

```c
int autherr = VNOP_IOCTL(rootvnode, FSIOC_KERNEL_ROOTAUTH, NULL, 0, vfs_context_kernel());
#if defined(ARM64_BOARD_CONFIG_NEGRONI)
    if (autherr) printf("NEGRONI: root volume is not authenticated (error %d); continuing unsealed\n", autherr);
#else
    if (autherr) panic("rootvp not authenticated after mounting");
#endif
```

注释原文解释了理由：内核本身未签名启动、没有 Image4/AMFI、HFS 根不可能是封印卷。

**这与我们对内核字符串的独立发现一致**：APFS 的 `handle_eval_rootauth` 需要 iBoot 传入的
`system-volume-auth-blob`（Image4 签名），我们永远拿不到 → 真 Apple 卷也过不了。

### 3.3 内核补丁集（ios-sweet，85 个，MIT）

与我们卡点直接相关的：

| 补丁 | 作用 |
|---|---|
| `0022-*-ramdisk-root-without-iomedia` | 绕开 IOKit 匹配（我们踩过的 `waitForService` 只扫一次） |
| `0026-*-builtin-hfs` | 内置 HFS+，不依赖闭源 `com.apple.filesystems.hfs` |
| `0028-*-ufs-root-device` | UFS 根设备 |
| `0029-*-unsealed-root-volume` | 根鉴权降级 |
| `0031-*-read-write-root` | 读写挂载根 |
| `0042-*-short-exec-log` | exec 失败打印细节（正对我们的 errno 8 / ENOEXEC） |
| `0043/0044-*` | console crash log + 崩溃原因落盘 |

### 3.4 持久 console log（不用拍照）

ios-sweet README 原文：

> There is no serial port. The kernel draws its console into the framebuffer, and keeps a
> persistent 4 MiB log ring at the end of `userdata`. You read that log from recovery with
> `tools/sweet-log-pull.sh`, so you don't have to film the screen.

实现要点（negroni `0047`）：钩 `_cnputs`（内核 printf 与守护进程 `/dev/console` 都经过它）→
4 MiB 环形缓冲 → 后台线程约每秒把新块刷到分区最后 4 MiB + 4 KiB →
头 `NEGRONILOG | u32 ver | u32 ring_size | u64 total | u64 seq`，环偏移 `n % ring_size`。

### 3.5 payload 小、试跑不落盘

B 系 payload 普遍 **32/64 MiB**（negroni `NEGRONIESP` 64 MiB、guacamole `GUACESP` 64 MiB FAT32），
14–16 GB 的根镜像放 userdata，不进 payload。

试跑统一用 `fastboot boot boot.img`：**临时启动，不改任何分区**，失败自动回 Android。
guacamole 设备页明确写了这一点。

### 3.6 Darwin 窗口按目标给

negroni：`rd=ufsroot0`、`rootrw=1`、`ufsrw=1`。
guacamole：r15 镜像请求 **3 GiB** Darwin 窗口。
我们目前 `owned_memory_size = 0x130000000`（4.75 GiB），比他们大，不是瓶颈。

### 3.7 bootimg 头版本

negroni 用 **header_version = 4**；我们被 nuwa 的 ABL 逼到 v3（v0/v1 直接黑屏停 fastboot）。
这一点上两边的板子行为不同，不能照搬。

---

## 4. 许可证（合规）

| 来源 | 许可 | 能否复用 |
|---|---|---|
| `dipa-studio/ios-sweet` | **MIT** | 可以（保留署名）。85 个 xnu-8796 补丁、`mkiosroot.sh`、`mkadt.py`、`mkpayload.py` |
| `pawlickerr/UniXNU-negroni` | **无 license** | **不可抄代码**，只能读思路（其补丁是 ios-sweet 改名而来） |
| `wochgn/UniXNU-guacamole` | 需单独确认 | 同上 |

---

## 5. 对我们项目的含义

### 5.1 现状回顾

- 引导链全通：ABL → UEFI(Mu-Silicium) → DarwinBoot → XNU → AMFI → IOKit → BSD init。
- **根挂载两条路都实测成功**：`rd=md0`（ramdisk，HFSX）与 `rootdev=disk0s1`（UFS）。
- 卡在两处：① `rootvp not authenticated`（UFS 根）；② 镜像里没有 launchd / dyld 缓存（ramdisk 根）。

### 5.2 判断

- 我们**不需要**再解决 root auth 的密码学问题 —— 生态已证明那是死路（SVAB 签名拿不到）。
- 我们**不需要**把 Apple 的 APFS 卷塞进 userdata —— 那条路还会撞上 dyld 缓存位置问题。
- 真正要换的是**根的类型**：自建 HFS+ + 未封印补丁。这与我们现在的工作**正交**，不冲突。

### 5.3 两条路径

**路径 A｜留在 xnu-10063，只搬三个通用补丁**
`unsealed-root` + `short-exec-log` + `persistent-log`。
- 收益：立刻解锁 root auth、拿到完整日志；一轮构建即可验证。
- 风险：17.7.11 内核 + 16.x 用户态版本错配。prelink 进去的 Apple kext ABI 跟着内核代际走，
  launchd 未必跑得动。**但值得先用日志验证，成本低。**

**路径 B｜切到 xnu-8796 + ios-sweet 全套**
换 donor 到 iPhone10,3 / 16.7.16，采用 85 补丁集与 mkiosroot 产物。
- 收益：内核、用户态、共享缓存、设备身份全部对齐，等于站在已验证的栈上。
- 成本：一次真 bring-up（`[kernel.prelink]` 的 roots/slide/early_security_init、ADT、panic 屏地址全要重算）。
- 但最贵的部分（UEFI 固件 + payload 链 + DarwinBoot 交接）我们已经做完，这部分 B 系也要用。

### 5.4 建议顺序

```
① unsealed-root 补丁（boot-arg 门控，不学 negroni 硬编码板名）
② 持久 console log（4 MiB 环，写 payload/cust 分区末尾 + 一个 pull 脚本）
③ 一次构建 → 刷机 → 拉日志
④ 用日志回答路径 B 的前置问题：16.7.16 用户态能否跑在 17.7.11 内核上
⑤ 若不能 → 启动 donor 切换（B 系）
```

---

## 6. 可直接取用的 MIT 资产清单

来自 `dipa-studio/ios-sweet`：

```
tools/mkiosroot.sh        OS/SystemOS/AppOS → 16G HFS+ 根镜像（Linux）
tools/sweet-root-tweaks.py 根镜像内容调整
tools/mkadt.py            ADT 生成（12 KB 级别，参考对照我们自己的 make-nuwa-adt.py）
tools/mkpayload.py        payload 打包
tools/sweet-log-pull.sh   从分区末尾拉持久日志
xnu/patches/              85 个 xnu-8796 补丁（0021–0116 命名空间）
```

---

## 7. 协作边界提醒

`pubglite55/UniXNU-nuwa` 近期有另一路提交在动 `.github/workflows/os-image.yml`
（把 dyld 缓存塞进 OS 卷并扩容到 10 GB）。按本文结论，**这条路可能整条作废**：
正解是自建 HFS+ 根，而不是修补 Apple 的 APFS 卷。

建议约定：镜像/CI 归一边，内核参数与 `patches/` 归另一边，避免同时改 `board.toml` 与 workflows。
