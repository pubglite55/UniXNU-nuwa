# 内核那条线：macOS runner

> workflow：`ports/UniXNU-nuwa/.github/workflows/kernel.yml`
> 这一步**只在 macOS 上成立**，Linux 怎么折腾都不行，原因在代码里写死了。

## 为什么绕不开 macOS

| 位置 | 硬依赖 |
|---|---|
| `scripts/unixnu/kernel.py:72` | `tool('xcodebuild', 'the kernel step builds with the Xcode iphoneos SDK')` |
| 同上，目标串 | `SDKROOT=iphoneos`、`-miphoneos-version-min=17.0`、`ARCH_CONFIGS=ARM64`、`MACHINE_CONFIGS=BCM2837` |
| `scripts/unixnu/ipsw.py:210` | `subprocess.run(['/usr/bin/compression_tool', '-decode', '-a', 'lzfse', ...])` —— **绝对路径写死**，`prelink` 解 kernelcache 靠它 |

`unixnu build kernel` 会做三件事，缺一不可：

1. **bootstrap pass**：先跑一遍 XNU 编译（预期在链接阶段失败），只为留下 `osfmk/DEVELOPMENT/startup.o.json` 这类编译记录；
2. **archive builders**：按 `board.toml [kernel] archives` 顺序跑 19 个脚本，产出静态库；
3. **正式链接 + prelink**：再跑一遍 XNU，然后用 `emit_prelink.py` 把原始 kernelcache 和自己的内核拼起来。

所以一次完整构建是**两遍 XNU 编译**，macOS runner 上大概 40–70 分钟。

## 它产出什么

| 产物 | 说明 |
|---|---|
| `out/nuwa/kernel/kernel.macho` | 预链接内核，后面 `build payload` 吃的就是它 |
| `out/nuwa/kernel/kernel.macho.json` | 预链接报告（根列表、slide、early_security_init 的落地情况） |
| `out/nuwa/logs/kernel-bootstrap.log` | 第一遍；**真正的编译错误藏在这里**，别只看 kernel.log |
| `out/nuwa/logs/archive-NN-*.log` | 每个静态库一个 |
| `out/nuwa/logs/kernel.log` | 正式链接 |
| `out/nuwa/logs/prelink.log` | kernelcache 下载、sha256 校验、emit_prelink |

`kernel.macho` 的 sha256 会打在日志末尾，和 board.toml 里 `[kernel.prelink] kernelcache_sha256`
是两回事（后者校验的是苹果原厂 kernelcache）。

## 怎么跑

**Actions → kernel → Run workflow**，参数：

| 参数 | 作用 |
|---|---|
| `unixnu_ref` | UniXNU 主仓 ref，默认 `main` |
| `jobs` | XNU 编译并行度，默认 `3`（macos-14 是 3 核，别写大） |
| `assemble` | 勾上会追加 `payload + bootimg`（见下） |

## 可选：一次跑完「固件 + 内核 + 负载 + 启动镜像」

勾 `assemble` 后，会多一个 ubuntu job：

```text
① 用 gh 找到最近一次成功的 stage1-firmware 运行
② 从那次运行下载 SILICIUM_UEFI.fd        ← 不在 macOS 上重编固件（省 30 分钟）
③ 下载本次的 kernel.macho
④ ubuntu 上跑 build payload + bootimg    ← mtools + llvm-nm，Linux 完全够
→ nuwa-boot-payload-<run>.zip（含 boot.img）
```

**前置条件**：stage1-firmware 至少成功跑过一次，否则 ② 会报
`no successful stage1-firmware run yet`。

这一版 `boot.img` 里就有 payload 卷（ESP），但**没有 Data ramdisk / trust cache**——
那两样要等 userdata 和 `--trust-cache`，属于阶段 6/8 的活。

## 实跑踩到的坑（macOS 侧，2026-10-21）

这三条都是**冷启动**才会遇到的：干净 checkout、没有缓存、共享 runner IP。
上游默认你在有缓存、有认证的机器上跑，所以文档里一个字都没提。

### 坑 1：crypto 档案的顺序死锁（静默失败）

`scripts/build-xnu-4k-baseline.sh` 里：

```bash
if [ "${XNU_SOURCE_CORECRYPTO14:-0}" = 1 ]; then
  CRYPTO_ARCHIVE=$ROOT/build/corecrypto-2023/libcorecrypto_kernel_noasm-namespaced.a
  test -f "$CRYPTO_ARCHIVE"      # set -e，文件不在就退出，且不打任何字
```

而这个 `.a` 是 `board.toml [kernel] archives` 里的 `build-corecrypto-14.py` 产出的，
驱动**只在 bootstrap 通过之后**才跑 archives。干净树上 bootstrap 必然停在这一行。

**症状**：`unixnu: bash failed (1)`，没有堆栈、没有错误行，`--log-failed` 只能看到驱动的 30 行尾部。

**定位方法**：下载 artifact 里的 `kernel-bootstrap.log`，看它**最后一行**停在哪。
本次停在一句正常输出（firehose 的 `lipo -info`）上，说明是下一行命令静默失败。

### 坑 2：`--namespace` 必须先有 plain 档案

`build-corecrypto-14.py --namespace` 会检查 plain 版本存在，否则直接
`Build the plain provider once before creating its namespace`。
`board.toml` 里那两条的顺序（先 plain 再 namespace）**是有意义的**，不能当成无序清单。

顺带一个结论：`[kernel] archives` 整体是一份**有序的构建配方**，不是"要编哪些库"的列表。
自己加步骤时别打乱。

### 坑 3：DriverKit 头文件清单的 GitHub API 限流

`scripts/prepare-xnu-source.py` 用**不带 token** 的 `urllib` 请求：

```python
URL = f'https://api.github.com/repos/apple-oss-distributions/xnu/contents/iokit/DriverKit?ref={TAG}'
```

共享 runner 的 IP 共用每小时 60 次的匿名配额，撞上就是
`HTTP Error 403: rate limit exceeded`，整个 bootstrap 直接崩。

**修法**：脚本在 `.cache/sources/xnu-driverkit-<version>.json` 和
`xnu-driverkit-crypto-<version>.json` 存在时会跳过请求。workflow 里用 job token 预填这两个文件
（tag 从 `feeds.toml` 的 `driverkit_tag` 读，别写死）。

`workflow` 里这三条合并成了一个前置步骤 **Break the cold-build deadlock**：
先跑一次 `build kernel || true`（预期失败，作用是 fetch 源码 + 组装构建树），
再补缓存和档案，再跑真正的 `build kernel`。

### 坑 4：corecrypto 需要 XNU 头文件，而头文件由 bootstrap 自己安装

补完上面三条之后仍然报：

```
fatal error: 'kern/clock.h' file not found     (corecrypto/cc_absolute_time.h)
fatal error: 'kern/assert.h' file not found    (corecrypto/cc.h)
```

原因是一层更隐蔽的顺序：脚本里 `installhdrs`（把 XNU 的 `kern/*.h` 装进
`.cache/fakeroot/.../Kernel.framework`）排在 `prepare-xnu-source` **之后**。
第一遍如果卡在 DriverKit 限流，就根本没走到 `installhdrs`，fakeroot 里自然没有 `kern/`。

**所以预热要跑两遍**：

```text
pass A  → 组装构建树、拉源码（会在 API 限流处停）
补缓存  → 写 xnu-driverkit-*.json
pass B  → 过限流、执行 installhdrs、停在 crypto gate
编档案  → build-corecrypto-14.py（plain → namespaced）
正式编  → build kernel
```

pass B 之后加了一条断言（`Kernel.framework/*/kern/clock.h` 必须存在），
这样下次出错时会直接指出是哪一环，而不是又抛一句 `bash failed (1)`。

## 已知风险

1. **磁盘**。macos-14 标准 runner 的可用空间不宽裕，而这一趟要装：Apple 源码浅克隆（2–3 GB）+
   XNU 目标树（数 GB）+ IPSW 的 kernelcache 分片下载（可能上 GB）。如果报 `No space left on device`，
   第一步是把 `Cache the XNU object tree` 那两步删掉再跑（缓存和解压同时占盘）。
2. **IPSW 下载**。`prelink` 会按 `board.toml [ipsw] url` 用 range 请求取 kernelcache 所在的分片，
   这是对 Apple CDN 的访问，第一次会慢；后续走 runner 本地缓存的话同一次运行内不重复下载。
   如果 CI 出网被限，改成先手动下载 IPSW 传到 release，再用 `--ipsw` 指本地文件。
3. **缓存**。两个 `actions/cache` 用 `github.run_id` 做主键、`restore-keys` 兜底，等于"每次存档、
   下次取最近的"。它对**改了 defconfig 却命中旧缓存**这种情况是安全的（主键含 defconfig 与
   board.toml 的哈希），但如果怀疑缓存脏了，改一下 key 前缀即可失效。
4. **私有仓计费**。macOS 分钟按 10 倍计。一次 60 分钟 = 600 分钟配额。公开仓免费。
5. **排队**。macOS arm64 runner 容量紧张，`workflow_dispatch` 后可能要等几分钟才真正开始。
   注解里那句 `Due to capacity constraints...` 就是这个，不是失败。

## 失败排查顺序

```text
kernel-bootstrap.log     第一遍的编译错误（最常见）
archive-01..19-*.log     哪个静态库挂了；顺序即 board.toml [kernel] archives
kernel.log               正式链接，通常是 undefined symbol
prelink.log              kernelcache 没下下来 / sha256 不匹配 / emit_prelink 报错
```
