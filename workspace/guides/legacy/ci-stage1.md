# 阶段 1 全 CI 方案：UEFI 固件 + 启动镜像

> 目标：不装 WSL、不装 Linux，在 GitHub 上点一下就能拿到 `SILICIUM_UEFI.fd` 和 `boot.img`。
> 对应 workflow：`ports/UniXNU-nuwa/.github/workflows/stage1-firmware.yml`

## 为什么这件事能全放 CI

我把 `scripts/unixnu/*.py` 逐个看过了，阶段 1 用到的步骤**没有一个依赖 macOS**：

| 步骤 | 依赖 | Linux runner |
|---|---|---|
| `build firmware` | EDK II + clang/lld/nasm/iasl + make | ✅ |
| `bootimg` | clang、llvm-objcopy、llvm-nm、dtc、python3 | ✅ |
| `build package` | 同上（EDK II） | ✅ |
| `build kernel` | **xcodebuild + iPhoneOS SDK** | ❌ 另一条 macOS workflow |

所以 workflow 只做前两步。内核不进这个流程，也就绕开了本机装不了 macOS 的问题。

## 一、先建仓（10 分钟，只做一次）

workflow 假设两件事：

1. 设备仓是 **UniXNU-sheng 的 fork**（不是从零建的空仓）——因为 `package/`、
   `scripts/`、`patches/` 那一百多个文件是设备和 SoC 共用的，缺了 `build package` 会直接报
   `no package module`。
2. 有一个 **`uefi-nuwa`** 仓，即 Mu-Silicium 的 fork，额外带一个补丁
   `Resources/MuPatches/Gic-Spurious.patch`。上游 `Project-Silicium/Mu-Silicium` 没有这个文件，
   而 `board.toml` 的 `[firmware] patches` 会去那儿找——缺了就是
   `error: can't open patch ...: No such file or directory`（首次实跑就是这么挂的）。

这个补丁干的事：GICv3 收到没有处理函数的电平中断时，先屏蔽再 EOI，否则该中断会立刻重新触发、
把 CPU 饿死。症状是「卡住、屏幕无反应」，最难排查的一类。

```bash
# 设备仓：fork UniXNU-sheng，改名为 UniXNU-nuwa
gh repo fork UniXNU/UniXNU-sheng --fork-name UniXNU-nuwa --clone=false
# UEFI 仓：fork Mu-Silicium，改名为 uefi-nuwa，然后把补丁放进去
gh repo fork Project-Silicium/Mu-Silicium --fork-name uefi-nuwa --clone=false
```

> fork 出来的仓默认是 **public**（跟上游一致）。公开仓的 Actions 分钟数免费，而内核那条线用
> macOS runner（私有仓按 10 倍计费），所以别改成私有。

```bash
# 设备仓本地准备
git clone --depth=1 https://github.com/<你>/UniXNU-nuwa.git
cd UniXNU-nuwa

cp "<本项目>/ports/UniXNU-nuwa/board.toml" .
cp "<本项目>/ports/UniXNU-nuwa/configs/nuwa_defconfig" configs/
mkdir -p scripts .github/workflows
cp "<本项目>/ports/UniXNU-nuwa/scripts/make-nuwa-adt.py" scripts/
cp "<本项目>/ports/UniXNU-nuwa/scripts/check-nuwa.py"   scripts/
cp "<本项目>/ports/UniXNU-nuwa/scripts/fdt.py"          scripts/
cp "<本项目>/ports/UniXNU-nuwa/.github/workflows/stage1-firmware.yml" .github/workflows/
cp "<本项目>/ports/UniXNU-nuwa/.github/workflows/kernel.yml"          .github/workflows/

git add -A && git commit -m "nuwa: board file, defconfig, ADT generator, stage 1 CI"
git push -u origin main
```

> 子模块是 https 协议（`gitmodules` 已核实），CI 里 `submodules: recursive` 能正常拉，不需要额外的 SSH key。
> 推 `.github/workflows/*` 需要 token 带 `workflow` 权限：`gh auth refresh -s workflow`。

## 二、跑

推送后自动触发（改 `board.toml` / `configs/` / `scripts/` 也会触发）。也可以手动：
**Actions → stage1-firmware → Run workflow**，参数：

| 参数 | 作用 |
|---|---|
| `target` | `DEBUG`（默认，带串口/调试输出，先跑这个）或 `RELEASE` |
| `unixnu_ref` | UniXNU 主仓的分支/提交，默认 `main` |
| `force_build` | 预检失败时仍强行构建（逃生阀） |

两个 job：

1. **preflight**（约 1 分钟）：跑 `scripts/check-nuwa.py`，核对 nuwaPkg 的
   `Resources/Configs/nuwa.toml`（FD 窗口）、`nuwa.dsc`（栈地址）、`MemoryMapLib.c`（内存表）
   三者是否自洽，外加内存表与设备树的覆盖关系（9 处已知缺口只报 warning，不阻塞）。
2. **firmware**（约 15–30 分钟，主要耗在第一次编 BaseTools）：defconfig → `build firmware`
   → `bootimg`，然后上传产物。

## 三、产物

2026-10-21 实跑（run 39554728824，DEBUG）的实测值：

| 文件 | 实测大小 | 用法 |
|---|---|---|
| `SILICIUM_UEFI.fd` | 3,145,728 B（正好 `0x300000`） | EDK II 固件卷；preflight 会校验它和 `[uefi_fd] size` 一致 |
| `boot.img` | 1,830,912 B（1.75 MiB） | `gzip(BootShim + 固件卷)` + nuwa 设备树，**只用于 `fastboot boot`** |
| `boot.json` | 524 B | 自检报告：`header_version=1`、`kernel_address=0x8000`、`tags=0x1e00000`、`shim_bytes=112`、各段 sha256 |
| `out/nuwa/logs/*.log` | 2.4 MB | `firmware.log`（EDK II，含全部编译输出）、`basetools.log`、`firmware-preflight.log` |

`boot.img` 只占 boot 分区（192 MiB）的 0.9%，**vendor_boot（96 MiB）也装得下**。
所以分区尺寸的限制只出现在后面 192 MiB 的 payload 上，与阶段 1 无关。

驱动会自己解包回环校验：把生成的 `boot.img` 拆开，gzip 解压后与固件、追加的设备树逐字节比对，
全部一致才会写出 `boot.json`。所以镜像结构是合法的；能否被 ABL 接受要上机才知道。

拿到之后上机：

```bash
fastboot boot boot.img      # 临时启动，不写分区；重启即恢复 MIUI
```

这一步能看到 UniXNU 菜单就算阶段 1 达成。**先不要 `fastboot flash`** ——`boot.img` 是给
`fastboot boot` 用的，写进 boot 分区反而会覆盖原厂内核。

⚠️ 小米的 ABL 在不少 Android 12+ 机型上禁用了 `fastboot boot`（返回
`FAILED (remote: 'unknown command')`）。真被拒的话只有两条路：临时 `fastboot flash boot`
（**必须先备份原厂 boot 分区**），或改走 vendor_boot。

## 四、这一版**没有**什么

- **没有 payload 卷**：`[payload]` 里那个 192 MiB 的 ESP 要一个内核（`build payload` 会检查
  `kernel.macho`）。阶段 1 只验证「固件能到菜单 + 帧缓冲」。
- **没有内核**：那一步要 macOS，另起一个 workflow（下一步做）。
- **没有触控**：sheng 的 Novatek 驱动不适用，nuwa 是 FocalTech。

## 五、实跑踩到的四个坑（按出现顺序）

这四个都是「照抄 sheng 的配置，却跑不起来」的那类问题——sheng 能跑，靠的是它配套 fork 里的
分支级修复，读文档看不出来，只能实跑暴露。

### 坑 1：`can't open patch .../Gic-Spurious.patch`

`sheng` 的 `board.toml` 有 `[firmware] patches`，指向 uefi 仓里的补丁。**上游 Mu-Silicium 没有这个文件**
（`main` 上 404），它只存在于 `uefi-sheng@sheng` 分支。

补丁做的是：GICv3 收到**没有处理函数的电平中断**时，先 `GicV3DisableInterruptSource` 再 EOI。
不修的话该中断会立刻重新触发、把 CPU 饿死，症状是「卡住、屏幕无反应」，属于 bring-up 期最难定位的故障。

处置：fork Mu-Silicium 为 `uefi-nuwa`，把这个补丁放进去（不要删配置了事）。

### 坑 2：`Binaries/nuwa/QcomPkg/Drivers/EnvDxe/EnvDxe.inf is not found`

`Binaries` 是 Mu-Silicium 的**子模块**（`Project-Silicium/Device-Binaries`），而 `board.toml`
的 `[firmware] submodules` 里没有它。

为什么 sheng 也不需要列：**Device-Binaries 里没有 sheng 目录**——sheng 是用
`import-sheng-uefi.py` 从自己原厂 `uefi.elf` 里导出 `Binaries/sheng` 的。
而 **Device-Binaries 有 `nuwa/`**（`QcomPkg`、`MiPkg`、`Pdpkg`、`RawFiles` 都在），所以 nuwa 只要初始化就行。

处置：`submodules` 加 `"Binaries"`；workflow 里加一步 `git -C Mu-Silicium submodule update --init Binaries`
（**不能带 `--depth 1`**：子模块钉的是具体提交不是分支尖，深克隆会报 `reference is not a tree`）。

### 坑 3：`the ARM64 image header does not describe the shim plus the firmware volume`

**上游 BootShim 的 bug。** `bootimg.py` 校验 ARM64 头的 `image_size` 等于 `len(shim) + FD 大小`，
而 `BootShim/BootShim.S` 写的是：

```asm
_StackSize:
  .quad FD_SIZE         /* Image Size */                       ← 上游 main
```

少了 shim 自身那 112 字节，永远对不上。`uefi-sheng@sheng` 分支里早就改成：

```asm
  .quad FD_SIZE + (_Payload - _Head) /* Complete shim and payload */
```

处置：在 `uefi-nuwa` 里改这一行（commit `ae40720`）。改的是 UEFI 仓，**不会触发设备仓的 workflow**，
要手动 `gh workflow run stage1-firmware.yml`。

### 坑 4：产物把整个 EDK II 构建树都打包了

`path: Mu-Silicium/Build/nuwaPkg/**` 会把几十万个中间文件压进 artifact，下载 4 分钟都完不了。
改成只取固件卷：`Mu-Silicium/Build/nuwaPkg/**/FV/*.fd`。

## 六、其它注意事项

1. **`-D` 必须每次都给**：驱动把设备仓路径记到 `out/state.json`，CI 每次是新环境。
2. **LLVM 工具名**：EDK II 的 CLANGPDB 找无版本号的 `clang` / `lld-link` / `llvm-lib` / `llvm-rc`，
   Ubuntu 装在 `/usr/lib/llvm-<n>/bin/`。workflow 里建符号链接目录并塞进 `PATH`，否则报
   `lld-link not found`。
3. **runner 固定 `ubuntu-24.04`**：`ubuntu-latest` 自 2026-10-19 起迁 Ubuntu 26，包名和 clang 版本会漂。
4. **BaseTools 第一次要现编**（`make -C Source/C`），之后可走缓存；目前没开 `actions/cache`。
5. **免费额度**：公开仓的 Linux runner 不计费；私有仓 ×1，macOS ×10。设备仓建议公开。
6. **失败先看 `firmware.log` 尾部**：workflow 失败时会把日志目录一起上传，`unixnu` 只回显最后 30 行。

## 七、下一步

| 目标 | 做法 |
|---|---|
| 缓存加速 | 给 `Mu_Basecore/BaseTools/Source/C/bin` 和 `out/nuwa/refer` 加 `actions/cache` |
| 内核 | `kernel.yml`：`runs-on: macos-14`，跑 `build kernel` + `prelink`（见 `docs/CI-内核.md`） |
| 真机回归 | `fastboot boot` 成功后再考虑把 payload 压到 64 MiB 塞 vendor_boot |
