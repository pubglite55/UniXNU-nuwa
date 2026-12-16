# 给接手 agent 的作战简报（nuwa / UniXNU → iOS）

> 写给 **DeepSeek Harness EAC 里接手本项目的 agent**。
> 你不需要读历史对话：`HANDOFF.md` 是项目状态与结论，`ARCHIVE-2026-10-24.md` 是同一时刻的细节快照，
> 本文件是**你的工具箱、你的纪律、以及别人已经替你踩过的坑**。
>
> 读的顺序：本文件（10 分钟）→ `HANDOFF.md` §0/§6/§7/§8 → 动手。

---

## 1. 你是谁，接到的是什么

你在**一块真手机**上把一个 XNU 移植（UniXNU）推到能跑 iOS userland。
设备是小米 13 Pro（`nuwa` / SM8550），bootloader 已解锁，可以随意刷 `boot_a`/`boot_b`/`cust`，
`userdata`（Android）已被用户授权清空给 iOS。

**已经跨过的门槛**（不要重新验证，除非你怀疑设备状态）：
内核从 UEFI 交接、使能 MMU、跑完 AMFI/IOKit/BSD init，并**成功挂载过根文件系统**（ramdisk 与 UFS 两种）。
现在卡在「真实 iOS 根放哪 + AMFI 根封印」。

**你手上的判断依据只有一个**：手机屏幕上的 panic 文字。没有串口、没有 USB 日志、没有 kdb。
所以**每一个动作都要先想好"屏幕上会看到什么"，再动手**。

---

## 2. 你的工具（全部已验证可用）

### 2.1 Python 3.11+（本项目在 3.13.14 上跑）

```bash
pip install pyimg4 pyyaml        # pyimg4 自带 lzfse 原生绑定；tomllib 是标准库
```

| 包 | 用途 | 备注 |
|---|---|---|
| `tomllib`（内置） | 读 `board.toml`、校验参数 | **不要**自己写 TOML 解析 |
| `pyimg4` | 解 IPSW 的 `IMG4/IM4P` kernelcache（LZFSE）、LZFSE 解压 | `IM4P(x).payload.decompress()` 是**原地**解压，返回 None，结果在 `.payload.data`；`.payload` 不是 bytes |
| `pyyaml` | 改完 workflow 立刻 `yaml.safe_load` 验证 | 曾经的 YAML 事故见 §5.3 |

### 2.2 GitHub CLI（构建全在这里跑）

```bash
export HTTPS_PROXY=http://127.0.0.1:7890      # 本机必须走代理，否则 gh/git 全超时
gh auth status                                 # 需要 repo + workflow 两个 scope
gh auth token                                  # .tools/upload-file.py 就是用它取 token
```

本会话实际用过的命令，**照抄即可**：

```bash
# 触发构建（内核 + payload + boot.img 一条龙）
gh workflow run kernel.yml --repo pubglite55/UniXNU-nuwa --ref main -f assemble=true

# 看最近几次运行（注意：没有 runNumber 这个 json 字段，用 number）
gh run list --repo pubglite55/UniXNU-nuwa --workflow kernel.yml --limit 2 \
  --json databaseId,status,conclusion,headSha

# 看进度 / 哪个 step 挂了
gh run view <run-id> --repo pubglite55/UniXNU-nuwa \
  --json status,conclusion,jobs \
  --jq '.status, (.jobs[] | .name + " : " + .status + " / " + (.conclusion // "-"))'

# 列 artifact（名字是 nuwa-kernel-<n> / nuwa-root-ramdisk / nuwa-boot-payload-<n>）
gh api repos/pubglite55/UniXNU-nuwa/actions/runs/<run-id>/artifacts --jq '.artifacts[].name'

# 下载产物
gh run download <run-id> --repo pubglite55/UniXNU-nuwa -n nuwa-boot-payload-<n> -D downloads/boot-payload-<n>

# 远端最新提交（比本地 origin/main 可靠，见 §5.4）
gh api repos/pubglite55/UniXNU-nuwa/commits/main --jq '.sha[0:7] + " " + .commit.message'
```

**提交代码的方式**（两种都在用）：
- 本地 clone 后 `git push`（`HTTPS_PROXY` 要设）；
- 或者 `.tools/upload-file.py <repo-path> <local-file> <message> [repo]` —— 走 contents API，
  直接提交到 main，**不需要本地 clone**，适合只改一两个文件的场景。

### 2.3 adb / fastboot

```bash
F=./.tools/platform-tools/fastboot.exe
A=./.tools/platform-tools/adb.exe
$F devices; $A devices
$F getvar current-slot
$F getvar partition-size:userdata      # 0x3804BBB000
$F getvar partition-size:boot_a        # 0xC000000 (192 MiB)
```

Linux 上把 `.exe` 去掉；`platform-tools` 官方包即可。

### 2.4 项目自带脚本

| 脚本 | 用途 |
|---|---|
| `scripts/dmg-to-raw.py <dmg> <out.img> --verify` | 解 UDIF（zero/raw/zlib/bzip2/lzfse）→ 裸盘，打印 GPT + APFS 头。**不需要 macOS** |
| `scripts/inspect-payload.py <payload.img>` | 列 payload 卷内容、算 sha256 并与 `payload.json` 对照、打印 `unixnu.toml` 与 ADT 摘要 |
| `scripts/check-bootimg.py <boot.img>` | 校验 v3 boot image 头（`unixnu` 自带的 verify 会误判 v3） |
| `scripts/check-nuwa-memmap.py` | 用 nuwa 自己的 DTB + MemoryMapLib 复核内存窗口 |
| `scripts/dump-dtb.py` | 拆 DTB |
| `.tools/macho-symbols.py` | 从内核 Mach-O 里取 `_panic` / `_vinfo` 等地址（改 panic 屏时要重算） |
| `.tools/upload-file.py` / `.tools/upload-branch.py` | 走 GitHub API 提交 |

---

## 3. 一次典型迭代长什么样（约 15 分钟）

```bash
# 1) 改 board.toml 或 workflow，先在本地把能验的都验掉（§4）
python3 -c "import tomllib,yaml; tomllib.load(open('work/UniXNU-nuwa/board.toml','rb')); yaml.safe_load(open('work/UniXNU-nuwa/.github/workflows/kernel.yml'))"

# 2) 提交 + 触发
cd work/UniXNU-nuwa && git commit -am "board: ..." && git push && \
  gh workflow run kernel.yml --repo pubglite55/UniXNU-nuwa --ref main -f assemble=true

# 3) 等（预热缓存 ~9 分钟；冷启动 ~20 分钟）—— 用轮询，别 sleep 死等
for i in $(seq 1 10); do
  s=$(gh run view <id> --repo ... --json status,conclusion --jq '.status+" "+(.conclusion//"-")')
  echo "$s"; case "$s" in completed*) break;; esac; sleep 70
done

# 4) 下载 + 离线校验（这一步能省掉一次无效刷机）
gh run download <id> --repo ... -n nuwa-boot-payload-<n> -D downloads/boot-payload-<n>
python3 scripts/inspect-payload.py downloads/boot-payload-<n>/payload/payload.img

# 5) 刷
fastboot flash boot_a downloads/boot-payload-<n>/boot/boot.img
fastboot flash boot_b downloads/boot-payload-<n>/payload/payload.img   # 裸写，见 §5.1
fastboot reboot

# 6) 观察：45~90 秒后 adb/fastboot 都不出现 = 停在 panic 屏，要用户拍照
```

---

## 4. 工作纪律（比技术更重要）

1. **判据先行**：改之前先写下"如果成功屏幕会显示 X，失败会显示 Y"。没有判据的构建是浪费。
2. **离线能验的绝不刷机**：sha256、GPT、APFS 头、ADT 里的节点、FAT 里的文件名、kernel_args 长度……
   这些都能在本地一两秒内验完。本会话里正是靠这个抓到了两个致命错误（见 §5.2、§5.5）。
3. **一次只改一个变量**。同时改参数和驱动，panic 变了也不知道是谁的功。
4. **不确定就停下来问用户要屏幕照片**。设备的唯一输出是屏幕，猜没有意义。
5. **不向 `UniXNU/UniXNU` 提 PR**（用户明确要求）。issue 也只保留已有的 #50/#55。
6. **破坏性操作先确认**：`userdata` 会被清空是用户 2026-10-24 16:32 的明确决定；但每次真要写之前再确认一次。
7. **别信"看起来对了"**：`fastboot` 报 OKAY 不代表镜像对；1 GiB 镜像走 sparse 只发 132 KB 也会报成功。

---

## 5. 已经踩过的坑（每条都花过一次代价，别重犯）

### 5.1 刷写
- `boot_a` 只能 `fastboot flash`（dd 进去 ABL 不认）。
- `boot_b` 必须**裸写**：`fastboot flash boot_b payload.img`（**不带** `:raw`）→ 输出 `Sending 'boot_b' (192512 KB)`
  正好等于文件字节数才正确；带了 `:raw` 会多 2 KB 头，FAT 认不出。
- `vbmeta_a` 要 flags=0x3（禁 verity），否则 ABL 拒绝启动回 fastboot。
- boot.img 头必须 **v3**；v0/v1 被 nuwa ABL 拒绝（黑屏停 fastboot）。
- payload 必须 < 512 MiB，`size_mib=188` 是为了塞进 192 MiB 的 boot_a。
- USB 偶发降速（194 MB 发 172 s）会写失败，**直接重试通常 5 秒就过了**。

### 5.2 `hdiutil create -fs "Case-sensitive HFS+"` 默认会加 GPT
生成的像是 offset 512 = `EFI PART`，HFSX 卷头被推进第一个分区。而 `rd=md0` 是整设备挂载、没有分区扫描，
必然挂不上。必须 `-layout NONE`。workflow 里已加断言（offset 1024 必须是 `4858`/`482b`）。

### 5.3 YAML 里嵌多行 Python 会把 `run: |` 块切断
`run:` 块里的每一行都必须比 `run:` 缩进得更深；把 `import tomllib` 写在行首会直接让 YAML 解析失败
（报 `could not find expected ':'`）。**写成单行**：
```yaml
ramdisk=$(python3 -c "import tomllib; print('yes' if tomllib.load(open('$GITHUB_WORKSPACE/device/board.toml','rb'))['payload'].get('root_ramdisk') else 'no')")
```
改完立刻 `python3 -c "import yaml; yaml.safe_load(open(...))"`。

### 5.4 本地 `origin/main` 会过期
本会话里它落后 60 个提交（因为改用 contents API 提交，从不 fetch）。**以 `gh api repos/.../commits/main` 为准**，
不要用 `git log origin/main` 判断远端状态。

### 5.5 UDIF 的 run 扇区号是相对分区起点的
解 dmg 时如果不加 blkx 头 offset 8 的 `sectorNumber` 基址，所有分区会叠到 offset 0。
症状很隐蔽：文件大小对、但 `--verify` 报 `no GPT at LBA1`。

### 5.6 FAT 长名要按 LFN 序号**升序**拼接
降序只会得到名字的尾巴（`scratch-data.img` → `img`，`kernel.macho.adt` → `adt`），会让你以为构建错了。

### 5.7 `sheng-pmgr=2` 必须恰好一份
`native-ufs-root=1` 时 `payload.py` 的 `check_native_root` 会强制校验；加参数时重复写一遍，
payload 步骤直接失败（本会话踩过）。

### 5.8 屏幕上的 `SecurityLock` / `DBI` / `App Log Flush` **不是内核**
它们是 DarwinBoot 打的。曾据此误判一整天。内核里搜不到这些串。

### 5.9 别用 bash heredoc 在 Windows 上写含 `\n` 的 Python 补丁
多层转义会变成真实换行导致编译失败。走"Write 到文件 → Edit → 上传"。

---

## 6. 判断经验（读屏幕、读现象）

| 现象 | 结论 |
|---|---|
| 屏幕出 UniXNU 菜单 | UEFI + payload 卷（boot_b 的 FAT）正常 |
| 绿条 | DarwinBoot 交接完成，已退出 boot services |
| 蓝条 / 品红条 | 内核入口（MMU off）/ MMU 即将使能（探针） |
| 黑屏且 adb 不出现 | 比上次退步，先回滚上一版 payload |
| `Failed to mount root device` | 根设备没匹配上（要么名字错，要么 IOMedia 没被唤醒） |
| `Process 1 exec of /sbin/launchd failed` | **根已挂上**，只是根里没有 launchd |
| `rootvp not authenticated after mounting` | 卷挂上了，AMFI 封印不过（自制卷必失败） |
| `AMFI: No PMGR?` | 缺 `sheng-pmgr=2` |
| `Data abort` 在 BootMemoryDxe | DRAM 扫描越过未映射边界（`mBringUpTouchMemory` 必须 FALSE） |

**BootLog 计数器**（区分"死住"和"复位"）：
```bash
dd if=/dev/block/by-name/boot_b bs=4096 skip=49151 count=1 | strings   # NUWABOOT count=N
```
N 只在 UEFI 重启时 +1；内核卡住时不变。

---

## 7. 现在该干什么

按 `HANDOFF.md` §13.3 执行，第一件是**拿 OS 卷的 APFS Volume UUID**：

- 手工解析 `nx_superblock` 的 `nx_fs_oid[]` 偏移算错了（184 读到的 oid 指向 BTREE_NODE，
  `nx_max_file_systems` 读成 11 也不合理）—— 要么重算字段偏移，要么加一个短 CI job：
  `hdiutil attach -nomount` + `diskutil info -plist <卷>` → `VolumeUUID`。后者更省事，3 分钟。
- 拿到后写进 `board.toml [payload.adt] root_match_volume_uuid`，并把 kernel_args 里的
  `rootdev=disk0s1` 去掉（改用 UUID 匹配，双窗口下靠名字不可靠）。
- 然后拼 SHNGROOT 镜像（格式硬约束见 `HANDOFF.md` §13.2）、刷 `userdata`、看屏幕。

**这一轮真正想知道的**：真 Apple APFS 卷能不能自己过 `FSIOC_KERNEL_ROOTAUTH`。
乐观解释是这项检查用卷内的 sealed root hash 自校验，不依赖外部 Image4 策略；若不通过，
就要启用 owner-root 路径（`patches/xnu/offline-owner-root-binding-audit.patch` + `XNU_OWNER_ROOT_TRUST`）。

---

## 8. 项目铁律速记（贴墙）

1. 屏幕是唯一输出 → 每次动作都要有"屏幕会显示什么"的预期。
2. 离线能验就别刷机。
3. 一次一个变量。
4. `boot_b` 裸写、`boot_a` 用 fastboot、`vbmeta` flags=0x3、boot 头 v3。
5. payload 4 KiB 扇区 FAT16（`mformat -M 4096`，不加 `-F`），< 512 MiB。
6. `sheng-pmgr=2` 恰好一份。
7. 自制卷过不了 AMFI 根封印，只有 ramdisk 根会跳过。
8. 不提上游 PR。
9. 破坏性操作先确认。
10. 报 OKAY ≠ 镜像对；刷之前先算 sha256。
