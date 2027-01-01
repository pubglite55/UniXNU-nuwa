<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# iOS 27.0.1（`24A446` / D94AP）历史覆盖与版本隔离说明

## 1. 定位与隔离红线

本项目的 Format 2 架构**最早从 iOS 27.0.1（`24A446` / `iPhone17,2` / D94AP / XNU `12377.121.6`）起步，随后转向 iOS 18.6.2（`22G100` / XNU `11417.140.69`）**。早期供体 `iPhone14,3` / D64AP 已停用打包。当前默认是 [iPhone 16 Pro / D93AP](../status/d93ap.md) 宿主预检；即使构建号相同，根卷、策略、缓存和 ABI 也不能混用。

> **不可逾越的隔离准则**：
> 1. **历史 iOS 27 实机证据绝不能用来验收 iOS 18（`22G100`）**，也不能直接证明当前 `a-track-ios18` 分支上的 `ios-27.0.1-24A446` 覆盖项未经重新构建与实机测试即可用。
> 2. **两套 OS 的根镜像（`SHNGROOT v2`）、验证策略（`scripts/policies/<os-profile>/`）、Data Seed（`data.dbr`）和启动镜像对严禁混用**。
> 3. **严禁触碰或删除**本地保留的 iOS 27 安装备份及历史源码标签 `ios27-24A446-stable`（`7fc961c`）。

---

## 2. 历史里程碑与源码边界

| 标识 | 提交 / 版本 | 含义与限制 |
| --- | --- | --- |
| Tag `ios27-24A446-stable` | `7fc961c426ecf94d935e12bd2ebaa290f9fe9f4a` | 引入 iOS 18 目标前的纯 iOS 27 源码快照；不代表曾测试过的每一个历史二进制 |
| 历史实机记录 | `cea9aa7` / `ff754ba`（2026-11） | 曾验证 `SHLOG001 v5`、FTM5 触控解锁与 `SHNGDATA` 恢复；仅限当时 iOS 27 镜像 |
| `a-track-userdata` | `5bbaada` | iOS 27 `SHNGROOT v2` 根镜像构建工作流，不是 iOS 18 根镜像 |
| `main` / `b-track-ios16` | `6625ba8` | 早期独立 iOS 16.7.16 B-track 基线，与 Format 2 体系无关 |

---

## 3. `board.toml` 中保留的 `24A446` 覆盖差异

在 `board.toml` 的 `[os_overrides."ios-27.0.1-24A446"]` 中，明确保留了与 `22G100` 不同的配置：

| 配置项 | `ios-18.6.2-22G100`（D64AP 历史对照） | `ios-27.0.1-24A446`（显式覆盖） |
| --- | --- | --- |
| Defconfig / XNU | `nuwa_ios18_defconfig` / `xnu-11417` | `nuwa_ios27_defconfig` / `xnu-12377`（联合 arch/soc/os/device 4 段 patch series） |
| ADT `chip_id` | `8110` | `8142` |
| 逻辑分辨率 | `1284×2778`（D64AP） | `1320×2868`（D94AP） |
| 传感器参数 | `sensors=1011 sensors-prox-on=1`（含 22G100 `hid-event` 钩子与 FastRPC） | `sensors=115`（无 24A446 `hid-event` 固件夹具，`NUWA_HID_EVENT_ABI=0`） |
| 蓝牙 / 相机 / 视频 / 基带 / Apple ID 22G100 栈 | 全部在 `22G100` 分支编译接线 | `build-nuwa-legacy-display-27.py` 中 `if BUILD == '22G100':` 隔离，**24A446 不编入这些 22G100 专属模块** |
| `trust_components` | `StaticTrustCache`, `Cryptex1,SystemTrustCache` | 另含 `Cryptex1,AppTrustCache` |
| 命令行预算 | 基表 `712 B`（历史 #16 为 `714 B`） | `690 B`（`+confirm` `703 B`，`xnu-usb-debug` `693 B`） |

---

## 4. 重新启用 `24A446` 前的已知阻塞

- 继承的 `scripts/usb-xdci-24A446.json` 与 `usb-xhci-24A446.json` 指向的 kernelcache SHA（`38e6d9fa...`）与 D94AP profile（`fa07057b...`）不一致，需按目标 donor 重新核验 USB ABI 绑定后，方可将其视为可验证构建。
- 构建时必须显式传入 `--os ios-27.0.1-24A446` 并匹配独立的 iOS 27 安装种子，仅切换 `nuwa_ios27_defconfig` 不会覆盖 `board.toml` 默认的 `ios-18.6.2-22G100-d93ap` profile。
