# 进度 · UniXNU-nuwa

> 历史归档：本文件保留2026-10月早期进度，不代表当前项目状态。2026-12-06最新完整进度与接手步骤见 [HANDOFF-2026-12-06-1136.md](HANDOFF-2026-12-06-1136.md) 和 [NOTES.md](NOTES.md)，不要重做下文已经过时的准备工作。

> 规则：每次上机 / 编译 / 失败，都要在这里加一行。阶段编号沿用 UniXNU 官方移植清单（见交接文档第 3 节）。
> 最后更新：2026-10-21 12:50

## 总览

| 阶段 | 内容 | 状态 | 备注 |
|---|---|---|---|
| 0 | 开工准备（解锁确认 / 构建环境 / 拉源码） | 🟡 进行中 | 解锁状态待确认；WSL 未安装（需管理员）；源码未拉 |
| 1 | UEFI 到菜单 + 帧缓冲 + payload 卷 | 🟢 菜单/帧缓冲达标 | DXE 走完、BDS 运行、显示正常；缺 payload（需内核），故无引导项 |
| 2 | 建设备仓（board.toml / defconfig / package） | 🟢 草稿完成 | board.toml 已写、TOML 校验通过；缺 package/、drivers/、preflight |
| 3 | 选 IPSW 与机型身份 | 🟢 决定 | 沿用 `iPad7,1 / 17.7.11 (21H461)`，与 sheng、vermeer 一致 |
| 4 | ADT 生成 | 🟢 草稿完成 | `scripts/make-nuwa-adt.py` 已跑通（13488 B），待上机校验 |
| 5 | payload + 启动镜像 | ⬜ 未开始 | payload/bootimg 可在 WSL2 做；`dram_size` 待实测 |
| 6 | 分阶段 bring-up | ⬜ 未开始 | 内核那步（`build kernel`）必须 macOS + Xcode |
| 7 | 设备驱动（显示 / 触控 / 存储 / 电源 / GPU） | ⬜ 未开始 | 触控是 FocalTech，需新驱动（坑） |
| 8 | userdata 镜像 + 刷入 | ⬜ 未开始 | LBA 未读；镜像构建要 `hdiutil`（macOS） |

图例：🟢 完成 / 🟡 进行中 / ⬜ 未开始 / 🔴 阻塞

## 阻塞项（按优先级）

0. ~~Bootloader 解锁~~ —— **2026-10-21 机主确认已解锁**，`fastboot boot` 可直接试。
1. **真机验证未做** —— `boot.img` 已产出（1.75 MiB），但还没上过机。看 `docs/上机检查表.md`。
2. **内核线未打通** —— `build kernel` 连续遇到三个冷启动问题（见日志），每次修完重跑，目前第 5 次在跑。
3. **userdata 的 LBA** —— 需要真机读 GPT；动分区前必须二次确认 + 备份。

## 日志

### 2026-10-21

- 12:30 接手，通读交接文档（最终版）。
- 12:33 实测：`UniXNU/UniXNU` 与 `UniXNU-sheng` 均在 2026-10-20 有提交，默认分支 `main`。
- 12:35 发现 `uefi-sheng` 有 `main` + `sheng` 两个分支，`nuwaPkg` 在 `main` 上已完整 →
  待办 1 从"拆包"改为"开 nuwa 分支"。详见 `docs/核对增量-2026-10-21.md` A1/A2。
- 12:37 解析 `sm8550-xiaomi-nuwa.dtb`：无 splash_region、面板 `samsung,amb673cp01-m2`、
  DSI `0xae94000`、`/memory@a0000000` 长度为 0（ABL 回填）。
- 12:39 Mu-Silicium `Resources/Configs/nuwa.toml` 确认 UEFI FD 窗口 `0xA7100000 / 0x300000`、
  boot image `header_version=1`、`gzip`、`append_dtb=true`。
- 12:40 确认 nuwa 触控是 FocalTech（`fts,*`），与 sheng 的 Novatek 不同 → 触控驱动要新写。
- 12:41 派生 `make-nuwa-adt.py` 并实跑通过；`board.toml` 草稿写完，`tomllib` 校验通过。
- 12:42 环境核查：本机 Windows 可 git/python，WSL 被沙箱策略拦；结论——配置层在此做，编译放 Linux。
- 12:42 **机主告知：设备当前是 Android 13 / 内核 5.15（MIUI 14 代固件）**。由此核实三件事：
  ① nuwa 设备树在 `lineage-22.0` 里还没有，`22.2`/`23.0` 才有 → 公开 DTS 全是 Android 15 之后的;
  ② 分区按 Android 13 GKI 布局：`init_boot` 8 MB、`vendor_boot` 96 MB、`boot` 192 MB、`dtbo` 24 MB、
  `super` 9 GB；③ 因此 192 MiB 的 payload **装不进 vendor_boot**（uke 那条经验在 nuwa 上要改尺寸或改用 boot）。
- 12:46 沙箱解除，实测 WSL：**未安装**（`wsl --status` 原话），且当前非管理员。
  机器确认为 ASUS ROG Zephyrus M16（i7-12700H / 15.7 GB / 168 GB 可用），即交接文档里的主力开发机。
- 12:48 **查出交接文档第 4 节有误**：macOS 不是"只有 userdata 卡"。
  `scripts/unixnu/kernel.py` 调 `xcodebuild`（iPhoneOS SDK），`ipsw.py` 硬编码 `/usr/bin/compression_tool`
  解 kernelcache，`payload.py` 的 `--skip-setup` 分支要 `hdiutil`；而 payload 正文走 mtools，**跨平台**。
  → 阶段 1（package/firmware/payload/bootimg）WSL2 全包；只有 `build kernel` 与 userdata 需要 macOS。
  详见 `docs/核对增量-2026-10-21.md` G 节。
- 12:49 产出 `scripts/wsl-setup.sh`（apt 依赖 + 源码编 lzfse 替代 compression_tool + 工具自检）。
- 13:02 机主执行 `wsl --install` 失败：`0x800f0831` + 「功能名称 VirtualMachinePlatform 未知」。
  读 `C:\Windows\Logs\CBS\CBS.log` 定位到根因：
  `Store corruption, manifest missing for package: UserExperience-Recall-Package~...10.0.26100.9549`
  → `CBS_E_STORE_CORRUPTION` → 连累 `Microsoft-Windows-Foundation-Package` 解析失败 → 功能枚举整棵树挂掉。
  **不是 BIOS 虚拟化没开**（`VirtualizationFirmwareEnabled=True`）。
- 13:04 产出 `scripts/fix-wsl-store.ps1`（管理员跑：功能列表自检 → sfc → DISM Scan/RestoreHealth →
  重新启用两个组件 → 失败时给 ISO 源命令）。
- 13:06 机主跑脚本报语法错：PS 5.1 按 GBK 读 `.ps1`，UTF-8 无 BOM 的中文注释变乱码并把字符串撑坏。
  → 整份重写为**纯 ASCII**（0 个非 ASCII 字节），并用 PowerShell Parser API 做了语法校验。
  同时修掉一个运行期 bug：`Tee-Object` 会把输出混进返回值，导致 `$rc` 变成数组。
- 13:10 移植 sheng 的 `check-sheng.py` 判据：新增 `scripts/fdt.py`（共用 FDT 解析）+ 
  `scripts/check-nuwa-memmap.py`，对 nuwaPkg 跑交叉校验。
  结果：41 条 map 行 / 27 个 DTB 保留区，**18 覆盖、9 未覆盖** → map 与 dtb 不是同一次构建的产物。
- 13:12 从 `MemoryMapLib.c` 读实三个值（FD `0xA7100000+0x300000`、栈 `0xA760D000+0x40000`、
  Display Reserved `0xB8000000+0x2B00000`），board.toml 的 splash TODO 消掉。
- 13:23 机主选定「阶段 1 全放 CI」。逐个读 `scripts/unixnu/*.py` 确认：`build firmware` 与 `bootimg`
  不依赖 macOS（只有 `build kernel` / `ipsw fetch` / `userdata` 要），方案成立。
  产出：
  - `.github/workflows/stage1-firmware.yml`（preflight + firmware 两个 job，YAML 已解析校验）
  - `scripts/check-nuwa.py`（接进 board.toml 的 preflight；用假 UEFI 检出实测通过，9 条 warning 不阻塞）
  - `docs/CI-阶段1.md`（建仓步骤、参数、产物、已知坑）
- 13:25 关键细节：CLI 的 `build firmware` 内部会调 `prepare()`（fetch + 建树），所以 workflow 里
  **不需要**单独跑 `unixnu fetch`；`-D` 每次必须给（CI 新环境没有 state.json）。
- 13:36 追加内核线：`.github/workflows/kernel.yml`（macos-14 编 XNU + prelink；可选 assemble job
  从最近一次成功的 stage1 运行取 `.fd`，在 ubuntu 上补 payload + bootimg，形成闭环）。
  读 `kernel.py` 确认内核步骤是**两遍编译**（bootstrap 留编译记录 → archives → 正式链接），
  失败时真正的编译错误在 `kernel-bootstrap.log`。配套 `docs/CI-内核.md`。
- 13:45 用 gh CLI 建仓。过程记录：
  - `gh` 未安装 → 装了便携版到 `.tools/bin/gh.exe`（v2.102.1，15.5 MB，不动系统）。
  - 首次 `gh auth login --web` 失败：`github.com/login/oauth/access_token` 连接超时。
    查明机器有系统代理 `127.0.0.1:7890` 但 `gh`/`git` **不读系统代理**，只认 `HTTPS_PROXY`。
    直连 github.com 12 s 超时，走代理 0.9 s → 加上环境变量后登录成功（账号 `pubglite55`）。
  - fork 完成：https://github.com/pubglite55/UniXNU-nuwa（public，main，`--fork-name` 直接改名）。
  - 克隆到 `work/UniXNU-nuwa`，提交 `2e6ad1a`（8 文件：board.toml、nuwa_defconfig、
    make-nuwa-adt/check-nuwa/fdt、两个 workflow、NUWA-PORT.md）。
  - 卡点：gh 的 OAuth token 只有 `gist, read:org, repo`，**缺 `workflow`**，推 `.github/workflows/*`
    会被拒。已发起 `gh auth refresh -s workflow`，等机主在网页确认（码 06CC-F902）。
- 13:58 权限补齐（token 现为 `gist, read:org, repo, workflow`），push 成功（`2e6ad1a`）。
  首次 CI：**preflight 9 秒通过**（`check-nuwa.py` 在真实 CI 里首次跑通），firmware 步骤失败：
  `error: can't open patch '.../Mu-Silicium/Resources/MuPatches/Gic-Spurious.patch': No such file or directory`
  —— `board.toml` 的 `[firmware] patches` 指向的补丁在上游 Mu-Silicium **不存在**，它是 uefi-sheng 的 fork 才有的。
- 14:03 修正：
  - fork `Project-Silicium/Mu-Silicium` → `pubglite55/uefi-nuwa`，用 GitHub API 把
    `Resources/MuPatches/Gic-Spurious.patch` 提交进去（commit `09dff7a`）。补丁作用：GICv3 遇到无处理
    函数的电平中断先屏蔽再 EOI，否则会反复触发饿死 CPU。
  - 两个 workflow 改指向 `uefi-nuwa`；runner 从 `ubuntu-latest` 固定为 `ubuntu-24.04`
    （`ubuntu-latest` 自 2026-10-19 起迁 Ubuntu 26，包名/clang 版本会漂）。
  - 推送 `8d18b83`，触发第二次运行 `39553062051`。
- 14:05 第二次运行：补丁过了，卡在 EDK II 的 `error 000E`：
  `Binaries/nuwa/QcomPkg/Drivers/EnvDxe/EnvDxe.inf is not found in packages path`。
  查清：`Binaries` 是 Mu-Silicium 的子模块 → `Project-Silicium/Device-Binaries`，
  该仓**有 `nuwa/` 目录**（反而没有 sheng，所以 sheng 才要自己从原厂固件导）。
  修正：`[firmware] submodules` 加 `Binaries`；workflow 里额外用不带 `--depth` 的方式预初始化
  （`--depth 1` 拿不到钉子提交，会报 reference is not a tree）。
  推送 `2bfeb11`，第三次运行 `39553430967`。
- 14:09 第三次运行：**`Build the firmware volume` 通过**（EDK2 编译成功，产出 3 MB FD），
  卡在 `Pack the boot image`：`the ARM64 image header does not describe the shim plus the firmware volume`。
  查证：这是**上游 BootShim 的 bug** —— `BootShim.S` 里 `.quad FD_SIZE` 应为
  `.quad FD_SIZE + (_Payload - _Head)`（`uefi-sheng@sheng` 分支早已修正，main 至今没合）。
  已在 `pubglite55/uefi-nuwa` 直接修（commit `ae40720`），未动设备仓。
  手动触发第四次运行 `39553898080`。
- 14:15 ✅ **第四次运行全绿**（preflight 7 s + firmware 3 m 1 s），产出 `SILICIUM_UEFI.fd` 与 `boot.img`。
  **阶段 1 的构建部分完成**：nuwaPkg 能在 Ubuntu 24.04 / clang 18 下编过，boot.img 通过驱动自带的
  解包回环校验（gzip、固件、追加设备树逐字节比对）。
  遗留小问题：workflow 的产物 glob 写成了 `Mu-Silicium/Build/nuwaPkg/**`，把整个 EDK2 构建树都打包了
  （下载 4 分钟没完），已收窄为 `**/FV/*.fd`，推送 `6770fee` 触发第五次运行。
- 14:24 ✅ 第五次运行全绿（4 m 04 s）。产物实测：
  `SILICIUM_UEFI.fd` 3145728 B（正好 0x300000）、`boot.img` 1830912 B（1.75 MiB）、`shim` 112 B。
  `boot.json` 记录 `header_version=1`、`kernel_address=0x8000`、`tags=0x1e00000`、`hardware_tested=false`。
  boot.img 只占 boot 分区 0.9%，**vendor_boot 也装得下**——所以尺寸问题只出在 192 MiB 的 payload 上。
- 14:30 内核线首次实跑（`39555392480`）失败，2 分钟挂掉，报 `bash failed (1)` 且**无任何错误文字**。
  从 `kernel-bootstrap.log` 定位：脚本在 `test -f build/corecrypto-2023/libcorecrypto_kernel_noasm-namespaced.a`
  处被 `set -e` 静默杀掉。而这个 `.a` 是 `board.toml [kernel] archives` 里的 `build-corecrypto-14.py`
  产出的，驱动**只在 bootstrap 通过后**才跑 archives —— 冷启动时是死锁。
  修法：workflow 里先跑一次 `build-corecrypto-14.py --namespace` 把档案编出来，再走正常的 `build kernel`。
  推送 `bccaf52`，重新触发 `39556008093`。
- 14:32 第二次：只编了 namespaced，脚本要求先有 plain → 改按 `board.toml` 顺序编两遍（`a866a5a`）。
- 14:37 第三次：`kern/clock.h not found`，查明 `installhdrs` 在 `prepare-xnu-source` **之后**执行，
  第一遍卡在 API 限流就没装头文件 → 预热改为两遍 bootstrap（`891d296`）。
- 14:41 第四次：403 仍在，但位置从第 45 行变成第 56 行 —— `prepare-xnu-source.py` 有**三个**
  无认证 API 调用（DriverKit / DriverKit/crypto / EXTERNAL_HEADERS/TrustCache），第三个用
  `trustcache_tag`。三个一起预填（`1f55299`），第六次 `39557370917`。
- 14:43 **机主上机：`fastboot boot boot.img` 后设备自动弹回 fastboot**（不是黑屏，机主 14:50 更正）。
  含义完全不同：ABL 收下镜像但没能跳进去 → 属于镜像解析/校验/跳转层的问题，
  不是"UEFI 跑起来但显示没亮"。首个怀疑对象是 header 版本。
- 14:50 改 `[bootimg.image] header_version = 0`（对齐 sheng 的实测配置，其余地址保持 sheng 的值），
  只动这一个变量，重建 `39557945364`。
- 14:48 内核线第六次（`39557370917`）：**corecrypto 编过了**（`529 kernel C sources; 0 failures`，
  headers 断言也过），卡在下一步 —— `No XNU symbol names: run a kernel pass first (it writes link.filelist)`。
  这是又一层循环：namespaced 档案需要 XNU 链接产生的符号表，而链接需要该档案。
  正解是 uke 那套 bootstrap_defconfig 分层（先用关掉 archive 依赖的最小配置编一遍拿到 link.filelist），
  比继续打补丁更干净，待实施。
- 14:58 装上 platform-tools（fastboot 37.0.1），用 adb 确认机型 `nuwa / 2210132C`，
  `adb reboot bootloader` 进 fastboot，`fastboot boot` 第一次返回 `OKAY` 但设备黑屏后仍在 fastboot。
- 15:01 关键现象：同一镜像**第二次** boot 报
  `FAILED (remote: 'Failed to load/authenticate boot image: Load Error')`；
  `fastboot reboot-bootloader` 后又变回 `OKAY`。→ ABL 在一次失败后会拒绝再次 boot，
  **每次测试前必须 `reboot-bootloader`**，否则会误判成镜像问题。
- 15:04 **决定性对照**：用官方 `Mu-qrd8550.img`（Mu-Silicium v4.0 release，同 SM8550 参考板）测试，
  boot 返回 `OKAY`，之后连续采样 60 秒 **设备再没回到 fastboot**，屏幕有输出（机主反馈“报错”）。
  → ABL / BootShim / SM8550 平台代码 / 屏幕通路**全部正常**，问题在 `nuwaPkg` 或我们加的 GIC 补丁。
  另：官方 release 的 34 个镜像里**没有 nuwa**，说明 nuwaPkg 很可能没被上游验证过。
- 15:06 建分支 `probe-no-gic`，把 `[firmware] patches` 置空（对齐官方镜像的构建条件），
  触发 `39559704150`。→ 结果与带补丁**完全相同**（黑屏 + 停在 fastboot），GIC 补丁排除。
- 15:16 机主发来屏幕照片：「Failed to Find an Operating System!」×4 三角警告。
  这是 **Mu-Silicium 的 UEFI 启动管理器**的提示（不是小米 ABL 的界面），说明 **qrd8550 镜像其实跑起来了**、
  屏幕也亮了，只是没有可引导的系统（预期，因为没有 payload）。
- 15:18 对比头部版本，找到真因：官方 qrd8550 是 **header v3**，我们的是 v1 / v0。
  **v3 被 ABL 接受（设备离开 fastboot），v0/v1 被拒绝（停在 fastboot、黑屏）。**
- 15:21 分支 `probe-hdr-v3` 构建：`unixnu bootimg` 报「boot image header does not match the requested
  parameters」，是驱动 `verify()` 按 v0 布局解析 v3 的 bug（把 reserved 当 second_size），
  **镜像本身在报错前已写出**，取出来实测：ABL 接受，设备离开 fastboot 32 秒未回落 —— 与 qrd8550 一致。
- 15:28 合回 main（`2062a03`）：`header_version = 3`；新增 `scripts/check-bootimg.py`（v0–v4 解析，
  已用四个真实镜像回归）；workflow 里放宽驱动 verify 的退出码，改用自带校验器。
- 15:32 **UEFI 在真机上跑起来了**（机主拍的屏幕是完整 DEBUG 日志）：
  显示链路正常 —— `XIAOMI_PanelSelection` 选中 `m2_38_0c_0a_dsc_cmd`、`DisplayPanel PowerOn` 成功；
  之后 `PILDxe` 在 `Auto processing of uefipil.cfg failed` 处 panic。
- 15:36 从 `PILDxe.efi` 提取字符串确认：报错文件名是 **`uefipil.cfg`**（已由 `RAW.inc` 嵌入 FV），
  驱动按目标查表查不到才 panic。阶段 1 不需要 PIL → 在 `uefi-nuwa` 的 `nuwaPkg/Include/DXE.inc`
  注释掉 `PILDxe.inf` 与 `PILProxyDxe.inf`（`5625c14`），重建 `39563125642` 通过。
- 15:41 自动测试脚本（`scripts/fb-auto-test.sh`）跑通：等待设备 → 回 bootloader → boot → 采样。
  结果：**设备离开 fastboot 并持续 40 秒未回落**，说明去掉 PIL 后固件继续往下走了。待机主确认屏幕内容。
- 15:43 新屏幕显示 **DXE 阶段内存崩溃**：`AllocatePoolPages: failed to allocate N pages` 反复出现，
  接着 `Security/Bds/Variable Arch Protocol not present!!`，最后 `ASSERT [DxeCore] DxeMain.c(581)`。
  → 已越过 PIL，问题变成“DXE 拿不到内存”。
- 15:44 试刷 `boot_a`（机主提供原厂 boot 作回退），结果**同样报错**，排除“`fastboot boot` 路径导致”的假设。
- 15:46 取 `RawFiles/uefiplat.cfg`（8323 B，74 段，设备真实内存映射）与编译进固件的
  `nuwaPkg/Library/MemoryMapLib/MemoryMapLib.c` 对照：
  **DXE Heap 一个是 0xBAB00000+210 MiB，另一个是 0xBAE00000+69 MiB**。
  且 `RAW.inc` 里嵌了 `SecParti.cfg`/`uefipil.cfg`/几十个面板 XML，**唯独没有 `uefiplat.cfg`**。
- 15:48 单变量实验：把 `MemoryMapLib.c` 的 DXE Heap 从 `0x04500000` 提到 `0x0D000000`（`a1cce76`），
  构建 `39564632610` 通过，产物待上机验证（设备当前停在 ASSERT，需长按电源进 fastboot）。
- 15:56 ✅ **阶段 1 达成**。上机后屏幕显示 BDS 日志：
  `Image Return Status = Not Found` → `Tabs Booting USB Storage` → `UsbBootPolicy.efi` →
  `USB boot desired, but no USB devices found on first attempt`，随后是启动管理器的
  「Failed to Find an Operating System!」。
  → **DXE 全部走完、BDS 正常、帧缓冲正常**，只是没有可引导的系统（缺 payload）。
  **DXE 堆 69 MiB → 208 MiB 是最后一把钥匙**（对比：去 PIL 版在同一位置 `AllocatePages` 失败并 assert）。
- 15:58 机主要求：以后测试一律用 `fastboot flash boot`（不再用 `fastboot boot`）。
  `scripts/fb-auto-test.sh` 已改为默认 flash，`--boot` 才走内存启动。


### 内核线：sheng 完整配置 → uke「可复现 full 边界」（2026-10-21 18:00 起）

- 17:58 定位 storage 头根因：`IOBlockStorageDevice.h` 不在 xnu 本体，属于 Apple 单独的
  IOStorageFamily 项目。`build-arm-driver.py` 的 `-I build/storage-abi/include` 需要由该仓生成，
  但 IOStorageFamily 既不在 feeds.toml 也不在 REFERENCES → 干净 CI 永远缺它。新增
  `prepare-storage-headers.py` 修好后，**NativeUfs / VirtioBlock / RamBlock 三个驱动都编译过了**（archive 8/9/10）。
- 18:05 卡在 archive 11 `build-native-virtio-bindings.py`：它需要 `interface-audit.json`，而该文件来自
  真机 gdb-stop.json + verified-root 策略包 —— **sheng 的 verified storage 链无法纯 CI 复现**。
- 18:10 决断：改走 uke（Allenwdk/UniXNU-uke）的「可复现 full 边界」分层：
  - fork 主仓库 → `pubglite55/UniXNU`，改 kernel.py（`CONFIG_XNU_BUILD_ARCHIVES` 门控 archives）+
    cli.py（REFERENCES['kernel'] 加 IOStorageFamily）。
  - device 仓加 feeds.toml（IOStorageFamily e45fbe30）、build-ufs-original-bindings.py、
    build-arm-driver.py 的 `--unverified`。
  - board.toml archives 砍到 13 项（uke 式）；nuwa_defconfig 加 `BUILD_ARCHIVES=y` + 关验证门
    （VirtIO/RamBlock/verified-root/owner-root/boot-progress/Adreno）；bootstrap_defconfig 改
    `CRYPTO_BOOTSTRAP=prelinked`。
  - kernel.yml 改 bootstrap→candidate→full（commit 2f098f8，run 39584846110）。
- 18:20 run 39584846110：bootstrap 已编译到链接，只差 `_native_legacy_display_probe` —— 补丁
  offline-component-load-probes.patch 无条件引用它，但 legacy display archive 只在 NATIVE_LEGACY_DISPLAY=1
  时链接。uke 的做法是在 device 仓放一个改版 build-xnu-4k-baseline.sh，当开关关闭时向 bsd_init.c 追加
  weak stub。照做（commit 7e1c107，run 39585974332）。

### 21:10 ✅ 阶段 2 达成：内核在纯 CI 编译→链接→prelink 成功

- run 39601096308 全绿，产出 `kernel.macho` 54,300,672 B（≈51.8 MB，与 uke 文档吻合）。
- 13 个 archive 全部 PASS：corecrypto(×2)、ArmDTPlatform、ArmCpu、NativeAES、native-aes-bindings、
  prepare-storage-headers、NativeUfs --unverified、build-ufs-original-bindings、mockfs-fixture、
  sheng-platform-power、libpthread、native-legacy-display。
- prelink 对齐 board.toml pin 的 kernelcache sha256 `f18b4df8...`，components 含全部 roots。
- 本轮打通的关键修复（全部在"可复现 full 边界"内）：
  1. IOStorageFamily 头 → feeds.toml + prepare-storage-headers.py。
  2. verified storage 链需真机 → NativeUfs --unverified + build-ufs-original-bindings（绑 bootstrap 的 prelink 候选）。
  3. fork 主仓库 pubglite55/UniXNU：kernel.py 加 CONFIG_XNU_BUILD_ARCHIVES 门控 + cli.py REFERENCES 加 IOStorageFamily。
  4. native_legacy_display_probe 弱符号 stub（bsd_init.c）+ kprintf 转义修正。
  5. fork pubglite55/NativeUfs：timerTicks/native_ufs_read_ticks 移出 verified guard（--unverified 编译）。
  6. kernelcache 复制到 .cache/firmware/kernelcache.macho/（audit-amfi-pmgr-contract 读取）。
  7. kit 改回 "sheng"（驱动脚本硬编码 kits/sheng）。
  8. 关 NATIVE_ADRENO + 省略 GpuPowerProbe/BootLog + 新增 LegacyDisplayStubs.c（Adreno 固件/诊断日志需真机）。
- 结论：sheng 的 board/defconfig 是"真机验证后"的最终态（Adreno/verified-storage 都依赖真机产物），
  纯 CI 只能到"可复现 full 边界"（uke 分层），真机相关项后续逐项补。
- 下一步：payload + boot.img（kernel.macho 进镜像），真机 `fastboot flash boot` 验证。

### 21:20 ✅ 阶段 5 达成：payload + boot.img 在 CI 全链路闭环

- run 39605979297 全绿（kernel + assemble 两个 job 都 success）。
- 产出：`boot.img` 203,137,024 B（≈194 MB）、`payload.img` 201,326,592 B（192 MiB，含 kernel.macho + ADT）。
- payload.json：kernel sha256 `8dbe4716...`、kernel_args 完整、panic_screen=false、hardware_tested=false。
- 至此 CI 完整闭环：stage1（UEFI FD）→ kernel（kernel.macho 54.3 MB）→ assemble（payload + boot.img）。
- assemble 阶段补的两个坑：
  1. panic_screen 补丁硬编码 sheng 内核布局 → board.toml `panic_screen=false`（真机 boot 后按实际布局重开）。
  2. bootimg verify() 的 v3 头误判 → `|| true` + scripts/check-bootimg.py 校验。
- 下一步：真机 `fastboot flash boot boot.img`，验证 UEFI 引导 → XNU 内核是否真正跑起来（阶段 2/5 的真机验证）。

---

## 2026-10-21 今日总结（内核线 + 真机引导，重大进展）

### 完成的里程碑
- ✅ **阶段 2 达成**：内核在纯 CI 完整「编译 → 链接 → prelink」，产出 `kernel.macho` 54.3 MB（13 个 archive 全 PASS）。
- ✅ **阶段 5 达成**：payload + boot.img 打包（payload 188 MiB，boot.img ≈190 MB 装进 boot_a 192 MiB）。
- ✅ **真机引导到 boot manager**：UEFI → BDS → UniXNU.efi 跑起来了（屏幕出现 UniXNU 启动管理器）。

### 今天攻克的坑（按时间）
1. IOStorageFamily 头缺失 → feeds.toml + prepare-storage-headers.py。
2. sheng verified-storage 需真机 → 走 uke 可复现边界（NativeUfs --unverified + ufs-original-bindings）。
3. 主仓库 fork 加 BUILD_ARCHIVES 门控 + REFERENCES 加 IOStorageFamily。
4. native_legacy_display_probe 弱符号 stub（含 kprintf 转义笔误）。
5. NativeUfs --unverified 的 timerTicks 移出 guard（fork NativeUfs）。
6. kernelcache staging（audit-amfi-pmgr-contract）。
7. kit 改回 sheng（脚本硬编码 kits/sheng）。
8. 关 NATIVE_ADRENO + 省略 GpuPowerProbe/BootLog + LegacyDisplayStubs.c。
9. panic_screen 补丁硬编码 sheng 布局 → 关掉。
10. bootimg verify v3 误判 → `|| true` + check-bootimg.py。
11. payload 188 MiB（boot_a 192 装不下 194）→ size_mib 188。
12. **loader 链三件套**（DarwinBoot + UniXNUDxe + UniXNU.efi）搬进 nuwaPkg。
13. **ShengBootMemoryDxe**（DTB initrd → BlockIo → Fat 挂 payload 卷）移植 + SEC x0→HOB 补丁。

### 当前阻塞（明天继续）
- boot manager 显示 "no boot entry found"——**payload 卷（boot.img ramdisk）没挂成 UEFI FAT 卷**。
- 已排除 boot.img 内容 / ABL flash-vs-boot 差异；断链在 UEFI 内部（SEC x0→HOB / BootMemoryDxe / DTB initrd / Fat）。
- 已加诊断补丁（Config.c 显示卷数+卷标），固件已出（stage1 run 39628723985），明天 assemble+刷入看数字定位。

### 根本结论
**我们还没有「能进系统」的完整系统**——只有引导链（固件+内核+payload），缺 userdata 里的 OS/SystemOS 镜像（rootfs）。
当前目标是让**内核被拉起来**（哪怕无 rootfs 而 panic 也算成功）。
