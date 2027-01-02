<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# Apple ID、iCloud、APNs、App Store 与 FairPlay 兼容栈

## 1. 六态状态摘要

| 子功能 | 已实现 | 宿主测试 | `#16` 已编译 | `#16` 已刷入 | `#16` 实机验证 | 历史实机证据与开放现象 |
| --- | --- | --- | --- | --- | --- | --- |
| Apple 账户登录、Anisette（`fuxi-anisetted` `:6969`）与 NAC（`redwood_nacd` `:19836`） | 是 | 是（`check-nuwa-redwood-nacd-host` 134 项、`anisetted_http_host`） | 是 | 是 | **未验证** | `#8`/`#13`/`#15` 实机账户可登录、`redwood_nacd` 签出、照片可同步；但 `#15` 反馈**端到端加密数据提示未同步且点「继续数据同步」无效**（`9f3463f` 已合入 `#16` 保护 `accountsd` 空 `dsid`） |
| 独立推送（APNs + `apsd` `kRoleKeychain \| kRolePush`） | 是 | 是（`check-nuwa-redwood-nacd-host`） | 是 | 是 | **未验证** | `#13` 实机日志确认 `apsd` 连接 `courier.push.apple.com:5223`（`connection-ok`） |
| App Store SAP v1（`fuxi-sapd` `:8099`）与下载（`NuwaFairPlayStore`） | 是（依赖 CI `FUXI_FP_ENGINES_URL`） | 是（`check-nuwa-fairplay-hooks-host`） | 是 | 是 | **未验证** | `#8` 实机首次直通苹果实网完成 SAP v1 握手签出 501 B；`#15` 用户确认**商店已可下载 App** |
| FairPlay 加密 App 启动解密（`redwood_fpd` `:19837` + 核内页解密器） | 是（`#14`/`#15` 放宽 `auto_enroll` 与 `store_guid` 补全） | 是（`check-nuwa-redwood-fp-host` 231 项、`check-nuwa-fairplay-kernel-host`） | 是 | 是 | **未验证** | `#13` 实机确认 `hw.nuwa_fp_stats` `reg=0 miss=33`；**`#15` 用户反馈商店下载的 App 安装后启动仍闪退（开放缺陷）** |

> **安全与能力边界**：本兼容栈用于非苹果硬件上的账户与商店协议适配，**不等同硬件 SEP / Secure Enclave**，不能由此推论硬件密钥保护或 Apple Pay 可用。

---

## 2. 组件架构与服务端口

22G100 不使用上游 `apple-auth-compat`（仅支持 iOS 26/27，`board.toml` 显式设 `apple_auth_compat = false`），而是由设备仓自有兼容栈构成（全部采用进程/许可证隔离，GPL 组件 `redwood_nacd` 与 APSL/BSD 内核严格隔离）：

| 组件 / 进程 | 端口 / 作用 | 核心源码与构建脚本 |
| --- | --- | --- |
| `fuxi-anisetted`（`org.unixnu.fuxi.anisetted`） | `127.0.0.1:6969`：Redwood ADI / Store Anisette（`X-Apple-AMD-RINFO=17106176`）、`/store`、`/kbsync` 与 `/absinthe-sign` 转发 | `package/fuxi-anisetted.mm`、`scripts/build-fuxi-redwood-anisetted.py` |
| `redwood_nacd`（`org.unixnu.redwood.nacd`） | `127.0.0.1:19836`：端侧 NAC 签名、APNs 身份证书签发（`/healthz`、`/absinthe-sign`、`/v1/apns/*`）；`JetsamProperties` 提升至 `192/128/192` MiB 防 88 MiB 解压 OOM | `scripts/build-redwood-nacd.py`（Unicorn 2.1.1 + `WindySha/iOSStore@9883225c`） |
| `fuxi-sapd` | `127.0.0.1:8099`：FairPlay SAP v1 / Mescal 签名（`#9` 将 Unicorn 超时由 5s 提至 30s / 1B insns、校验 `pc==kRetSentinel`、异步冷启预热、失败自动重置引擎，解决 SM8550 上 `bsawCXd` 3,153 TB / 4.55M 块冷翻译超时截断 `-42151`） | `package/fuxi-sapd.mm`、`scripts/build-fuxi-sapd.py`（需 CI 私有 `FUXI_FP_ENGINES_URL` 提供外部 `.so`） |
| `redwood_fpd`（`org.unixnu.redwood.fpd`）+ `redwood_fpdec` | `127.0.0.1:19837`：零虚拟机机内授权 `/v1/fairplay/auto_enroll`、落盘 `0600 .cred` 至 `/private/var/db/fuxi-redwood-adi/fairplay/`、触发 `redwood_fpdec --scan-installed --json` 注册到内核；`JetsamProperties` `64/48/64` MiB | `package/redwood_fpd.mm`、`scripts/build-redwood-fp.py`（MbedTLS 3.6.2） |
| `libFuxiAppleID.dylib` | 注入 `akd`/`accountsd`/`cloudd`/`apsd`/`cdpd`/`com.apple.sbd`/`EscrowSecurityAlert`/`ProtectedCloudKeySyncing`/`photolibraryd`/`calaccessd`/`syncdefaultsd`/`gamed` 等进程；对齐 22G100 `AIASSession` 8 参选择器、`AKAnisetteProvisioningService` 14 XPC 选择器、`AKAttestationData`、国区 `.icloud.com.cn` / `gsa-gpk`、loopback 零 `poll()` 阻塞连接与 `9f3463f` `AALoginDelegatesResponse` 空 `dsid` 保护 | `package/FuxiAppleID.mm`、`patches/xnu-11417/nuwa-appleid-compat-inject.patch`、`scripts/build-appleid-userspace.py` |
| `libNuwaFairPlayStore.dylib` & `libNuwaFairPlayInstall.dylib` | 6 级下载瀑布流、剥离 `X-Apple-TA-*` thinning 头、捕获 token/cookie 触发 `auto_enroll`（`#14` 增 `ams_secureTokenForAccount:` 回退并解耦 `dpLen>0`）、`AppInstallDownloadTask`/`InstallTask` SINF 注入与双 marker 校验 | `package/NuwaFairPlayStore.mm`、`NuwaFairPlayHooksCore.h`、`NuwaFairPlayInstall.m`、`patches/xnu-11417/nuwa-fairplay-compat-inject.patch` |
| 内核 FairPlay 页解密器 | 拦截 `cryptid=1` 加密页缺页解密并统计 `hw.nuwa_fp_stats` | `patches/xnu-11417/{nuwa-vm-apple-protect-decrypt-err,nuwa-hakios-fairplay-pager}.patch` |

---

## 3. 启动参数与默认行为

- 仅历史 D64AP `22G100` 配置默认全部启用，不代表 D93AP 已验证；启动菜单提供 `xnu-ids`（加 `nuwa-ids=0`）作为隔离 `com.apple.identityservicesd` 的独立排错项。
- `BootWatchdogPolicy.c` 保持 `com.apple.mobileassetd` 与 `com.apple.duetexpertd` 启用（前者保障系统 App 清单，后者避免 PosterBoard `Nil gallery`）；`com.apple.fairplayd.A2` / `H2` 与 `com.apple.passd` 在 `lite=1` 下禁用以防无限崩溃循环。

---

## 4. 当前未闭环问题与后续取证重点

1. **已装 App 启动闪退（最高优先级系统问题之一）**：
   - `#13` 确认 `/private/var/db/fuxi-redwood-adi/fairplay/` 全空（`creds_loaded=0`、`reg=0 miss=33`）；`#15` 虽已合入 `#14` 的 `auto_enroll` 触发修复，但用户反馈仍闪退。
   - **待取证**：在 `#16` 上分别测试「已有加密 App」与「新下载 App」，只读采集 `sysctl hw.nuwa_fp_stats`、目录 `.cred` 文件存在性（不含内容）、`redwood_fpd` 日志与对应应用的脱敏崩溃异常类型/终止原因。
2. **iCloud 端到端加密数据未同步**：
   - `#15` 上照片可同步，但已存密码/健康/地图等提示未同步且点「继续数据同步」无效；`9f3463f` 已针对 `accountsd` 空 `dsid` 崩溃补保护并编入 `#16`。
   - **待取证**：复测 `#16` 是否消除 `accountsd` 崩溃并记录脱敏系统错误码、时间与同步项方向（严禁公开账号或原始 token 日志）。
