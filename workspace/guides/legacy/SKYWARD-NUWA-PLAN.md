# skyward → nuwa 适配计划

> 2026-10-26。项目切换：从 UniXNU（把 iOS 跑在 nuwa 上）转到
> [kirklin/skyward](https://github.com/kirklin/skyward)（Rust 写的 recovery）的 nuwa 适配。
> 本文记录适配面、已完成的初稿、阻塞项与构建步骤。

---

## 1. skyward 是什么

一个用 Rust 从零写的 recovery（TWRP 那一类），装进 **recovery 分区**代替官方 recovery：

- 解密 data 分区、安装 zip / 系统更新包 / 分区镜像（内置存储、U 盘、adb sideload）
- 在线系统更新、备份恢复、清数据、挂载/修复/格式化分区
- 文件管理器、终端、WLAN、MTP / adb / fastbootd
- 重启到系统 / recovery / fastboot / bootloader / EDL，切 slot
- 亮暗主题，简繁中 + 英文

**安装模型**：`fastboot flash recovery <img>` → `fastboot reboot recovery`。
镜像不是从零构建，而是**以官方 recovery 为底座**：`skyward-pack stock` 从小米 OTA 全量包中
按需读取并校验 SHA-256 取出 recovery 分区，`skyward-pack recovery` 再把 Skyward 的二进制
替换掉里面的 recovery 服务 —— 官方 init、adbd、SELinux 策略、库全部保留。

已支持设备：Xiaomi 17 Ultra（`nezha`，OS4.0.4.0 / Android 17）、Xiaomi 13 Ultra（`ishtar`，OS3.0.308.0 / Android 16）。

**nuwa 的关键优势**：ishtar 与 nuwa 同为 **SM8550**，面板同为 6.73" 1440×3200 LTPO，
WLAN 同为 WCN7850 + `qca_cld3_kiwi_v2`。`devices/nuwa.toml` 因此可以从 `ishtar.toml` 派生，
而不是从零填。

许可：**GPL-3.0**（fork 与分发必须同许可）。

---

## 2. 设备配置的适配面

`devices/<codename>.toml` 的段，按"是否板级相关"分类：

| 段 | 板级相关 | nuwa 初稿状态 |
|---|---|---|
| `[device]` | codename/model/soc | ✅ 已填 |
| `[display]` | 分辨率/密度/圆角 | ⚠️ 猜自 ishtar，需实测确认 |
| `[modules]` | 模块搜索源 + 需加载的驱动 | ⚠️ `fts_touch_spi` 待确认 |
| `[[service]]` ×7 | 面板触控、qseecomd、keymint、gatekeeper、boot control | ⚠️ 继承 ishtar（Android 16），nuwa 是 13，需逐个核对 |
| `[wlan]` | 模块名 + 固件路径 | ⚠️ `qca_cld3_kiwi_v2` 待确认 |
| `[update]` | 更新服务器（通用） | ✅ |
| `[stock]` | OTA 版本 / 包 URL / recovery SHA-256 | ❌ **空，阻塞** |
| `[haptics]` | 马达驱动 | ❌ 待确认，可省略 |
| `[backup]` / `[wipe]` | EFS 分区清单 / 日志路径 | ✅ 已填 |
| `[firmware]` / `[partitions]` | 固件在 modem、需挂 persist | 故意省略（见文件内注释） |

配置由 `crates/skyward-config` 反序列化，未知键不报错；`codename` 是唯一必填项。

---

## 3. 已完成：`devices/nuwa.toml`

已写入 `work/skyward/devices/nuwa.toml`（183 行），派生自 `ishtar.toml`，与原版的差异只有：

1. `codename` / `model` 改成 nuwa / Xiaomi 13 Pro；
2. 注释改成 nuwa 的语境，并把每个待确认项标成 `TODO(nuwa)` 附**具体的取证命令**；
3. 去掉 `[stock]` / `[haptics]`（值未知，留着会误导），改成注释块说明怎么取；
4. 服务顺序按 ishtar 的：触控两条 → qseecomd → keymint → hwservicemanager → gatekeeper → boot control
   （无依赖的先起，某个服务卡住也不影响触控）。

TOML 已用 `tomllib` 验证可解析，段结构与 ishtar 一致。

---

## 4. 三个阻塞项（需要设备在线才能解）

### 4.1 nuwa 到底有没有 `recovery` 分区

skyward 的安装模型建立在"有独立 recovery 分区"上。Xiaomi 13 Pro 是 A/B 设备，
`boot_a` 有 192 MiB（偏大，通常意味着 recovery ramdisk 也在 boot 里），因此**必须先确认**：

```bash
fastboot getvar partition-size:recovery_a      # 或 recovery
# 或进 Android 后
adb shell ls -l /dev/block/by-name | grep -i recovery
```

- 若有 → 现有安装模型直接可用。
- 若无 → skyward 需要改造成"装进 boot"（它有 `skyward-pack boot` 子命令可以把内核与
  ramdisk 合成为一个 boot 镜像，但底座从哪里取、init 怎么起，需要读 `crates/skyward-pack`
  与 `crates/skyward` 再定）。**这种情况下适配成本会显著上升，先确认再动手。**

### 4.2 `[stock]` 的三个值

```bash
adb shell getprop ro.mi.os.version.incremental   # 版本
# 用该版本去小米下载服务器找全量包，形如
# https://bkt-sgp-miui-ota-update-alisgp.oss-ap-southeast-1.aliyuncs.com/<版本>/nuwa-ota_full-<版本>-user-13.0-<hash>.zip
skyward-pack stock --config devices/nuwa.toml --out target/stock/nuwa/recovery.img   # 打印并校验 SHA-256
```

nuwa 出厂是 MIUI 14 / Android 13，包名里的 `user-13.0` 对应 Android 13。
**取到的包必须仍带 recovery 分区**（若 4.1 的答案是"没有"，这条也要重新设计）。

### 4.3 三个驱动名

```bash
adb shell ls /vendor/lib/modules | grep -i fts      # 触控
adb shell ls /vendor/lib/modules | grep qca_cld     # WLAN
adb shell ls /sys/class/qcom-haptics                # 马达（没有就删掉 [haptics]）
adb shell getprop ro.sf.lcd_density                 # 显示密度
```

---

## 5. 构建与刷写

工具链（Windows 上可交叉编译）：

```bash
# Rust stable（版本见 rust-toolchain.toml）+ Android NDK r29 + cargo-ndk
cargo install cargo-ndk
rustup target add aarch64-linux-android

cargo ndk -t arm64-v8a --platform 30 build --release -p skyward
cargo build --release -p skyward-pack

target/release/skyward-pack stock --config devices/nuwa.toml --out target/stock/nuwa/recovery.img
target/release/skyward-pack recovery \
  --stock target/stock/nuwa/recovery.img \
  --binary target/aarch64-linux-android/release/skyward \
  --config devices/nuwa.toml \
  --font resources/fonts/MiSansVF.ttf \
  --mono resources/fonts/KirkMono-Regular.ttf \
  --mono-license resources/fonts/KirkMono-OFL.txt \
  --out target/skyward-nuwa.img

fastboot flash recovery_a target/skyward-nuwa.img
fastboot reboot recovery
```

---

## 6. 前置条件：设备必须先能回到 Android

skyward 的触控、WLAN 解密**都依赖"已安装系统"里的二进制**（`/mnt/system/system/lib64/...`、
`/mnt/system_ext/bin/hwservicemanager`、`/odm/bin/touch_report`）。没有可启动的 Android，
skyward 仍能起来（屏、键、adb、sideload、fastbootd），但触控/WLAN/解密不可用。

当前设备状态：`boot_a` / `boot_b` 是我们刷的 UniXNU UEFI payload，Android 起不来。
**适配 skyward 之前必须先把 boot 恢复成官方镜像**：

```bash
fastboot flash boot_a downloads/boot_a_stock.img     # 原厂 boot 备份，201,326,592 B
fastboot flash boot_b <stock boot_b>                 # 或直接用官方 fastboot 包重刷
```

`downloads/boot_a_stock.img` 已在本地。`boot_b` 目前是 payload（197 MB 裸写），
需要从官方 ROM 再取一份，或者用 `fastboot flash boot_b ${空的stock}` 覆盖。

---

## 7. 与旧项目的关系

- 两个项目互不冲突：UniXNU 用 `boot_a/boot_b`，skyward 用 `recovery`。
- 但**同一台机器上不能同时验证**：Android 必须可用（skyward 前置），
  而 Android 可用意味着 boot 是官方镜像（UniXNU 不可用）。
- 建议：先把 boot 恢复成官方、确认 Android 与 `[stock]` 信息，再谈 skyward 落地；
  UniXNU 那套（HANDOFF / EAC-BRIEF / ARCHIVE）整体归档，不删。

---

## 8. 下一步

1. **设备回 Android**（刷回 stock boot），拿 §4.1 与 §4.2 的答案 —— 这是所有后续工作的前提。
2. 按答案二选一：
   - 有 recovery 分区 → 填 `[stock]` → 构建 → 刷 `recovery_a` → 进 skyward。
   - 没有 → 停下来重新评估安装模型（可能需要改 skyward 本体，属另一量级的工程）。
3. 跑通后再逐项补 `[display]` / `[modules]` / `[wlan]` / `[haptics]` 的实测值。
