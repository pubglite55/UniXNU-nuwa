# refs —— 只读参考快照

不是源码，是从上游抠下来的**关键片段**，用途是离线比对、不依赖网络。
需要更新时跑 `python scripts/fetch-refs.py`（走 GitHub API，比 raw 链接稳）。

| 文件 | 来源 | 为什么留它 |
|---|---|---|
| `board-sheng.toml` | `UniXNU/UniXNU-sheng@main` | 设备仓配置的唯一完整范本：所有段、所有必填项都在这里 |
| `board-vermeer.toml` | `yyx2025/UniXNU-vermeer@main` | **同 SoC 手机**的移植实证，证明只需换 6 处标识 |
| `board-uke.toml` | `Allenwdk/UniXNU-uke@main` | 不同 SoC 的流程模板：defconfig 分层、GPU 差异表、Adreno732 参数写法 |
| `sheng/make-sheng-adt.py` | `UniXNU-sheng@main/scripts/` | ADT 生成器原型，nuwa 版就是从它派生的 |
| `sheng/sheng_defconfig` | `UniXNU-sheng@main/configs/` | `nuwa_defconfig` 的基线 |
| `nuwaPkg/nuwa.dsc`、`nuwa.fdf` | `Project-Silicium/Mu-Silicium@main` | UEFI 平台包；dsc 里有帧缓冲 1440×3200、栈地址、SOC_TYPE 等平台参数 |
| `nuwaPkg/DeviceBuild.py` | 同上 | Mu-Silicium 的构建脚本，看它怎么调 edk2 |
| `nuwaPkg/nuwa-Resources-Configs.toml` | `Mu-Silicium/Resources/Configs/nuwa.toml` | **FD 窗口 0xA7100000 / 0x300000** 的出处，board.toml 的 `[firmware]` 靠它 |
| `nuwaPkg/sm8550-xiaomi-nuwa.dtb` | `nuwaPkg/FdtBlob/` | 已编好的 nuwa 设备树；解析它得到面板型号、DSI 地址、reserved-memory 布局 |
| `nuwa/nuwa-sm8550.dtsi` | `LineageOS/...-devicetrees@lineage-22.2` | 整机节点：触控（FocalTech `fts,*`）、指纹、稳压器 |
| `nuwa/nuwa-pinctrl.dtsi` | 同上 | GPIO 复用，写显示/触控驱动时查 |
| `nuwa/nuwa-sde-display-mtp.dtsi` | 同上 | 面板双供应商与 DSI PHY 时序 |

| `nuwaPkg/MemoryMapLib.c` | `nuwaPkg/Library/MemoryMapLib` | UEFI 内存映射表；FD 窗口、栈、Display Reserved 的**权威出处** |

读 DTB 不用装 dtc：

```bash
python scripts/dump-dtb.py refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb --list
python scripts/dump-dtb.py refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb "panel@0"
```

交叉校验 nuwaPkg 的内存表与设备树是否自洽（对应 sheng 的 `scripts/check-sheng.py`）：

```bash
python scripts/check-nuwa-memmap.py --dtb refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb \
                                    --memmap refs/nuwaPkg/MemoryMapLib.c
```
