<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# 沙箱对齐、MiniMAC、AppSync 与 22G100 静态/启动策略

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据 |
| --- | --- | --- | --- | --- | --- | --- |
| MiniMAC 原厂环境对齐（面向金融/银行 App 兼容） | 是（4 补丁完整栈） | 是（`check-nuwa-minimac-host` 747 项） | 是 | 是 | **未验证** | `#13` 离线核验确认内核含全部 5 个符号；银行 App 实机兼容尚未验收 |
| `NuwaAppSync`（脱壳/自签 App 安装与信任） | 是（`PE_builtin` `appsync=1`） | 是（`nuwa_appsync_host`、`check-appsync-host`） | 是 | 是 | **未验证** | 早期 22G100 完成架构重写，当前 `#16` 侧载流程待复测 |
| 22G100 `text_fixups`（听写风暴 + VirtualAudio 绕过） | 是（3 + 8 处） | 是（配置与构建校验） | 是 | 是 | **未验证** | 历史 22G100 依赖这两组绕过消除键盘听写风暴与扬声器静音保护 |
| `BootWatchdogPolicy`（`lite=1` 精简守护与占位符清理） | 是 | 是（`check-boot-watchdog-policy`） | 是 | 是 | **未验证** | 12-19 `58e3255` 验证 38 个系统 App placeholder 清理生效；`storeSystem.db` 隔离待复测 |

---

## 2. MiniMAC 原厂环境对齐（`patches/xnu-11417/nuwa-minimac-01..04`）

在不替代真 AMFI 的前提下，向 App Store 进程提供与原厂一致的 VFS/网络/权限视图：

- **代码入口**：`patches/xnu-11417/added/bsd/kern/MiniSandboxPolicyCore.h`、`kern_minimac.c` 及 4 个内核补丁 `nuwa-minimac-{01-policy-core,02-csops-category,03-vfs-hide,04-stock-parity}.patch`。
- **早期引导修正（`57bed95`）**：将 `nuwa_minimac_init()` 从 `bsd_init.c`（`machine_lockdown()` 锁只读之后）迁至 `osfmk/kern/startup.c` 紧随 `mac_policy_initmach()`，并修正 `namei()` 钩子位于 `copyinstr()` 与 `mac_vnode_check_lookup_preflight()` 之后以保证 `vnode` 引用计数正确释放。
- **核心策略（`#13` `d92f603` 升级）**：
  - VFS 隐藏路径：`/.procursus_strapped`、`/jb`、`fuxi-redwood-adi`、`redwood_*`、`org.unixnu.*`、`libFuxi*`/`libNuwa*`、apt/cydia/substrate 等；
  - `.mpo_vnode_check_create` 禁写敏感父目录；`vnode_check_open` 禁止 `VDIR` 打开 `/Applications`、`/Library/Ringtones`、`/usr/libexec`、`/bin`、`/sbin`（返 `EPERM`）；
  - `.mpo_socket_check_connect` 拦截 `APP_STORE` 进程探测 IPv4/IPv6 loopback 端口 `22/44/2222/2223/6969/8099/19836/19837/27042`（返 `ECONNREFUSED`）；
  - `.mpo_iokit_check_filter_properties` 激活 IOKit 属性过滤；`.mpo_priv_check` 阻断 `PRIV_GLOBAL_PROC_INFO`（返 `EPERM`）；`statfs("/")` 置 `MNT_RDONLY`。

---

## 3. AppSync 与用户态沙箱授权

- **AppSync**：`package/NuwaAppSync.m` + `scripts/build-appsync.py` + `patches/xnu-11417/{sheng-appsync-runtime,sheng-appsync-user-trust,nuwa-adhoc-appbundles}.patch`，由 `PE_builtin_boot_args` 中 `appsync=1` 开启，配合 `board.toml` `appsync = true`。
- **细粒度内核沙箱授权**：`patches/xnu-11417/{zzw-native-adreno-sandbox-grant,zzwb-native-sandbox-grant-set-properties}.patch` 允许特定 `IOService` 通过 `NativeSandboxGrantProcess` 白名单授权指定系统守护进程（例如相机 `cameracaptured,mediaserverd`、方向传感器 `backboardd,locationd`）。
- **其他 22G100 兼容补丁**：`nuwa-virtual-timebase-24m.patch`（24 MHz 虚拟时基）、`nuwa-vmm-present-proc-filter.patch`（`vmm-present=1` 进程过滤）、`nuwa-dataprotect-create.patch`（未加密 Data 卷 `owner-dataprotect=1` 模拟，服务 PosterBoard/小组件）、`zzyc-owner-skip-launch-constraints.patch`（`no-lc=1`）。

---

## 4. `board.toml` `text_fixups`（22G100 D64AP 专用）

| 目标二进制 | 修补数量 | 用途 |
| --- | ---: | --- |
| `dyld_shared_cache_arm64e.03` | 3 处 | 修复 `UIKitCore` 听写可用性查询风暴（`UIKeyboardInputModeController` / `UIDictationController`） |
| `VirtualAudio` | 8 处 | 绕过内置扬声器 Apple AOP 保护前置检查与 `IsVirtualized()` 判定（配合 `acoustic-id = 8004`） |

---

## 5. `BootWatchdogPolicy.c` 启动服务策略

每次开机在 `launchd` 启动前重写 `/private/var/db/com.apple.xpc.launchd/disabled.plist`（受 `disable-watchdogd=1` 与 `lite=1` 驱动）：
- **始终禁用（`always_disabled_jobs`）**：`nearbyd`、`lskdd`、`filesystems.fskitd`、`aonsensed`、`centaurid`（本板无对应苹果硬件后端）。
- **`lite=1` 禁用（`lite_jobs`）**：`CommCenter`（仅在 `baseband=0`/缺省时禁用，`baseband!=0` 时自动放行）、后台重分析/无硬件服务（`photoanalysisd`/`mediaanalysisd`/`mstreamd`/`searchpartyd`/`findmybeaconingd`/`familycircled`/`financed`/`softwareupdateservicesd`/`ndoagent`/`biomesyncd`/`maild`/`eyereliefd`）、崩溃循环守护（`fairplayd.A2`/`fairplayd.H2`/`passd`/`mobile.obliteration`/`coreduetd`/`PerfPowerServices*`/`siri*`/`modelcatalogd`/`voicemail.vmd`/`airplayd`）。
- **明确保留启用**：`locationd`（指南针与方向）、`duetexpertd`（PosterBoard 画廊）、`mobileassetd`（系统 App 注册）、`iconservicesagent`（桌面图标）、`identityservicesd`（除非传入 `nuwa-ids=0`）。
- **运行时覆写**：支持 `disable-jobs=<label,...>` 与 `enable-jobs=<label,...>`（`enable-jobs` 优先于 `disable-jobs`）。
