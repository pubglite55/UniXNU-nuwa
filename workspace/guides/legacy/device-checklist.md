# 上机检查表：`fastboot boot` 试菜单

> 前置：CI 已产出 `boot.img`（`UniXNU/out/nuwa/boot/boot.img`，1.83 MB）。
> 本文只覆盖「第一次让手机执行这个镜像」，不含分区与 userdata。

## 0. 三件必须先确认的事

| 项 | 怎么确认 | 不满足的后果 |
|---|---|---|
| Bootloader 已解锁 | 设置 → 我的设备 → 全部参数 → 连点「MIUI 版本」→ 开发者选项 → 设备解锁状态（流程见 `docs/BL解锁.md`） | 直接拒刷，无解 |
| 数据已备份 | 解锁会清空数据（如果还没解锁，**先备份再解锁**） | 不可逆 |
| platform-tools 可用 | `fastboot --version` | 装 Android SDK platform-tools（不需要装完整 SDK） |

检查设备是否被识别：手机进 fastboot 后 `fastboot devices` 要能看到序列号。

## 1. 原厂 boot 镜像必须留一份

`fastboot boot` 不写分区，理论上重启即恢复。但如果后面不得已改成 `flash`，没有原厂镜像会很麻烦。

```bash
# 优先：从官方 fastboot 包解出 boot.img（版本与手机当前固件一致）
# 次选：设备支持 fetch 的话直接抓
fastboot fetch boot boot-original.img
```

> `fastboot fetch` 不是所有机型都支持，失败就回退到官方包。

## 2. 进 fastboot 并临时启动

```bash
adb reboot bootloader
fastboot devices            # 确认能看到设备
fastboot boot boot.img
```

### 结果 A：提示 `OKAY` 并开始启动

正常流程。看屏幕：

- **出现 UniXNU 菜单 / 帧缓冲有画面** → 阶段 1 达成，拍照记录。
- **黑屏但有反应（如按键后亮度变化）** → 帧缓冲路径有问题，但固件跑起来了。
- **完全黑屏无反应，几秒后自动重启回 MIUI** → 固件在早期崩了，看第 4 节取证。

### 结果 B：`FAILED (remote: 'unknown command')`

小米 ABL 禁用了 `fastboot boot`。这是**已知限制**，不是你操作错。两条路：

1. **临时 flash**（有风险，先做第 1 节的备份）：
   ```bash
   fastboot flash boot boot-original.img    # 先确认能刷回，再往下
   fastboot flash boot boot.img
   fastboot reboot
   ```
   出问题就 `fastboot flash boot boot-original.img` 刷回。
2. **改走 vendor_boot**：payload 与内核放进 vendor_boot（uke 的经验），nuwa 的 96 MiB 够放。

### 结果 B2：命令返回 OK，但设备自动弹回 fastboot

**这是 2026-10-21 首次上机的实际现象。** 含义：ABL 收下了镜像但没能跳进去、
或者跳进去后立刻失败触发回退，于是回到 fastboot。

这和「黑屏但停在 UEFI 里」是**完全不同**的两类问题：

| 现象 | 含义 |
|---|---|
| 自动回 fastboot | ABL 层面的**镜像解析/校验/跳转**没通过（header 版本、加载地址、ARM64 头） |
| 黑屏不动 | ABL 跳过去了，是 UEFI 早期挂住或显示没点亮 |

首个怀疑对象是 boot image header 版本：`Mu-Silicium` 的 `nuwa.toml` 写 `header_version = 1`，
而 sheng 的实测配置是 **0**。v1 多出 `recovery_dtbo` 等字段，ABL 若按 v0 解析就会错位。

### 结果 C：`FAILED (remote: 'Flashing is not allowed in Lock State')`

没解锁。回第 0 节。

## 3. 一次成功之后

`fastboot boot` 是纯内存启动，**重启就回 MIUI，不动任何分区**。所以这一步可以反复试，风险很低。

真正往下走（payload、userdata）才涉及分区，那些都要单独确认和备份。

## 4. 失败怎么取证

`board.toml` 里内核参数有 `serial=3` 和 `debug=0x14e`，但阶段 1 还没有内核，所以**没有内核日志**。
这个阶段能拿到的证据只有：

| 证据 | 怎么取 |
|---|---|
| 屏幕现象 | 拍照/录像（黑屏？花屏？有 logo？） |
| 是否自动重启 | 计时，看多久回到 MIUI/小米 logo |
| 是否进 EDL | 设备管理器里有没有出现 `QDLoader 9008`（进了 EDL 说明固件把自己搞崩了） |
| fastboot 是否还在 | `fastboot devices` 还有反应说明 ABL 没死 |

把这些给我，比猜有用。**不要把 `debug=0x14e` 之类的东西当成能出日志**——那个是内核参数，固件阶段还没到。

## 5. 回退

```bash
# 什么都没刷，直接重启
fastboot reboot

# 如果做过临时 flash
fastboot flash boot boot-original.img
fastboot reboot
```

真进了 EDL（9008）也别慌，小米官方线刷工具（MiFlash）能救，但要先有匹配的官方包。
