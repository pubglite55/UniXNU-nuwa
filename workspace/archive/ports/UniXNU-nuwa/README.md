# UniXNU-nuwa（设备仓骨架）

## 先说结论：真建仓不要"新建"，要 fork

这里只放了**设备专属的四个文件**（board.toml、defconfig、ADT 生成器 + 本文）。
真正建仓请直接用 `UniXNU-sheng` 打底，理由是一手比对出来的：

- sheng 仓有 100+ 个 `scripts/*.py`、60+ 个 `package/*`、`patches/` —— 这些是**设备和 SoC 共用的**，
  从零写没有意义。
- vermeer（红米 K70，同样是一个人从零做的手机移植）的仓里 `scripts/` 目录与 sheng **逐文件名相同**，
  证明他就是 fork 后改标识的。

```bash
git clone --recurse-submodules https://github.com/UniXNU/UniXNU-sheng UniXNU-nuwa
cd UniXNU-nuwa
git remote set-url origin git@github.com:<你>/UniXNU-nuwa.git
cp <本目录>/board.toml .                    # 覆盖
cp <本目录>/configs/nuwa_defconfig configs/
mkdir -p scripts && cp <本目录>/scripts/make-nuwa-adt.py scripts/
rm configs/sheng_defconfig                  # 可选，清掉免得误用
```

改完先别急着编，先 `grep -rn "sheng" . --include=*.toml` 看还剩哪些该改、哪些不该改
（`sheng-*` 内核参数要**保留**，见 board.toml 里的注释）。

## 现有文件

| 文件 | 状态 |
|---|---|
| `board.toml` | 草稿，`tomllib` 校验通过；4 处 `TODO(必改)` 待真机/固件核对 |
| `configs/nuwa_defconfig` | sheng 的 defconfig 原样复制作基线 |
| `scripts/make-nuwa-adt.py` | 从 sheng 派生，已实跑（13488 B，含 `xiaomi,nuwa` + `iPad7,1`） |

## 还缺什么（fork 之后自然就有了，列出来是为了知道自己在改哪里）

| 缺件 | 来源 | 说明 |
|---|---|---|
| `package/`（sheng kit） | fork 自带 | 第一版原样跑 sheng 的驱动代码 |
| `drivers/NativeNovatekTouch` | fork 自带 | ⚠️ nuwa 是 **FocalTech**，这个驱动用不上；触控要另写 |
| `drivers/ShengPreflight` | fork 自带 | 预检逻辑可参考，board.toml 里指向的 `scripts/check-nuwa.py` 仍需照它改一份 |
| `patches/` | fork 自带 | XNU 侧补丁，SoC 级，直接沿用 |
| `assets/`、`LICENSE`、`.gitattributes` | fork 自带 | |
| `.gitmodules` | 需要更新 | 换掉 touch 驱动那一条 |

## 上机前必须解决的 4 个 TODO

1. `[userdata] first_lba / last_lba` —— 现在是 sheng 的占位值，必须从 nuwa 真机 GPT 读。
2. `[payload] dram_size` —— 先用 `0x80000000` 保守启动，上机后用 SMEM RAM 表实测替换。
3. `touch` —— FocalTech FTS，`sheng-touch=4` / `sheng-touch-hid=1` 不要指望直接生效。
4. `[payload] size_mib = 192` —— **装不进 vendor_boot（只有 96 MiB）**。机主是 Android 13 的 GKI 布局
   （boot 192 / init_boot 8 / vendor_boot 96 / dtbo 24），payload 要么压到 64 以内，要么走 boot。
   uke 的"payload 放 vendor_boot"经验在这台机上要先换算分区大小。

（原第 2 项 splash 地址已解决：`0xb8000000 + 0x2b00000` 在 nuwaPkg 的 `MemoryMapLib.c` 里有明确出处。）
