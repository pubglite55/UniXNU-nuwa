# nuwa ios 工作区

Xiaomi 13 Pro（`nuwa` / Qualcomm SM8550）的 UniXNU 移植工作区。

**历史顺序：B-track iOS 16 → A-track Format 2 iOS 27 → 当前 iOS 18。** 版本名称、开发分支、源码标签和实测镜像必须分开记录。此目录本身不是 Git 仓库；当前设备源码在 [`work/UniXNU-nuwa/`](work/UniXNU-nuwa/)。

## 当前入口

- [设备仓 README](work/UniXNU-nuwa/README.md)：完整分支清单、双版本配置、构建/验证命令和安全边界。
- [NOTES.md](NOTES.md)：最新状态、证据索引及当前任务；顶部新记录优先于下方历史条目。
- [HANDOFF-2026-12-06-1136.md](HANDOFF-2026-12-06-1136.md)：最新完整交接，包含全部分支/CI核验、五级探针实测、屏幕诊断链、待刷包完整哈希、工具与操作边界，以及可直接发给新对话的文案；2230及更早文件仅作历史。
- [结构化适配记录](work/UniXNU-nuwa/porting.toml)：已发布的主机/实机历史记录；尚未同步本轮五级探针结果，其旧next_action不代表当前状态，以最新交接和NOTES为准。
- GitHub：[pubglite55/UniXNU-nuwa](https://github.com/pubglite55/UniXNU-nuwa)。只上传经审阅的设备仓文件，不整包上传这个工作区。

### 当前状态（2026-12-06 11:36复核）

| 项目 | 结果 |
| --- | --- |
| 分支/上传 | `a-track-ios18` 从 `ed7a6ad` 创建并发布；本地/远端HEAD=`0277246437a9d60d0457985045b1fa39b5d5516a`，工作树干净；9远端/10本地分支和2标签保持 |
| CI | package `47534314700`、文档 `47534314624`、ABI `47533884267`均success，无仍需等待的构建 |
| 基座与验包 | 原CI `47524691834/5ac4cc8`为97 reviewed /0 unresolved /0 stub；构建kernel与部署kernel分阶段SHA校验已修复；两处指令修复+密封后的BASE kernel为`33d01a15…` |
| 已验证启动路径 | 五轮终止式探针均收到用户阳性反馈：arm_init入口、cpu_init返回、arm_vm_init返回、PE_create_console返回、kernel_bootstrap入口 |
| **最后成功上机** | **`zero-stub-kernel-bootstrap-probe/`，kernel `86007f76…`；约8秒主动重启，不是正常启动包** |
| **下一包，未上机** | **`zero-stub-panic-screen-probe/`，kernel `b12d6410…`；完整校验通过，固定文字屏幕自检，预期停屏而非定时重启** |
| 当前阻塞 | 01:09刷前devices为空安全退出，未写任何分区；11:36 Fastboot/ADB仍空 |
| 待验收 | 原44s默认surface/IOReport问题与新内核用户态/桌面仍未复测通过 |

新CI产物已于11:42独立归档到 `downloads/ios18-22G100-0277246/`（36文件）和 `downloads/ios18-abi-c255ec1/`（11文件），各有逐文件哈希报告；安装seed仍是原f4ce1659…，未切换诊断基座或刷机。现有七组诊断包仍在 `downloads/ios18-22G100-5ac4cc8/`，本轮14份整镜像重新校验哈希/长度均匹配。

下一步：手机进入Fastboot后核对身份/容量及待刷包哈希，只刷屏幕自检双boot，选第一个Boot并拍完整屏幕，观察 `NUWA diagnostic only / kernel_bootstrap reached`。本次不应继续问“是否8秒重启”。不直接访问userdata，不选Install/Erase Data；详细判断边界及每一代完整哈希见最新交接。

## 版本与基线

| 维护线 | 版本与身份 | 当前定位 |
| --- | --- | --- |
| B-track | iOS 16.7.16 | `main` / 本地 `b-track-ios16` 同指 `6625ba8`；保留不动 |
| A-track 历史目标 | iOS 27.0.1 / `24A446`，`iPhone17,2` / `D94AP`，xnu-12377 | 源码保留标签 `ios27-24A446-stable` → `7fc961c`；历史实测产物另有独立记录 |
| A-track 当前目标 | iOS 18.6.2 / `22G100`，`iPhone14,3` / `D64AP`，xnu-11417 | 已迁至 `a-track-ios18`，内核变更检查点仍为 `5ac4cc8`；默认 iOS 18，显式保留 iOS 27 override |
| 独立维护线 | `a-track-ios18` | 已创建并上传；c255ec1完成入口及seed隔离，0277246修正首次分支文档检查基线 |

iOS 18 ABI 提取从 `7b4d7d5` 开始；`5dee1c9` 增加完整目标并切换 board/CI 默认值。`a-track-format2` 不是“永远只表示 iOS 27”的分支名，当前已经承载两代历史。整理不重写该历史，也不将其强制退回旧标签。

### 全部分支分类（2026-12-05 盘点）

整理后 GitHub 9 分支，本地 10 分支；原8个远端分支及2标签不变：

- **当前维护**：`a-track-ios18`；`a-track-format2` 保留在 `ed7a6ad` 作为混合历史检查点。
- **专用工具**：`a-track-userdata` @ `5bbaada`，iOS 27 SHNGROOT v2 构建，不能当作 22G100 根镜像工具直接使用。
- **保留基线**：`main`、`b-track` @ `128ab75`、本地 `b-track-ios16`。其中 `b-track` 比 `main` 少两个提交。
- **历史 donor 实验**：`donor-iphone-x` @ `0f80e8a`。
- **早期启动实验**：`probe-hdr-v3` @ `90d517c`、`probe-no-gic` @ `3804b99`、`probe-qrd8550` @ `7192e5a`。

另外两个已发布标签：`ios27-24A446-stable` 和 `b-track-lockscreen-2026-11-27`（后者指向 `128ab75`，不是后来的 `6625ba8`）。`upstream-sheng/*` 是上游参考远端，不是我们的 nuwa 分支，不批量上传。

## 工作区目录地图

| 路径 | 用途 | 整理策略 |
| --- | --- | --- |
| `work/UniXNU-nuwa/` | 当前设备源码仓 | 当前 A-track 修改的权威位置 |
| `work/UniXNU/` | 较早的 UniXNU checkout | 不凭目录名认定与当前 CI 同版；构建前核对 revision/profiles |
| `work/UniXNU-upstream/` | 历史 Format 2 主机验证 checkout | 不覆盖、不把旧验证结果当作当前结果 |
| `work/UniXNU-validate-5ac4cc8/` | 本轮隔离主机验证环境 | UniXNU `1377404` + 五个设备 profile/tool 补丁；结果在 `validation-logs/` |
| `work/UniXNU-sm8550-common/` | 共享 SoC checkout | 设备 feed 固定 `2dc650ca…`；不无依据升级 |
| `work/uefi-nuwa/` | nuwa 固件源码 | 与设备仓相邻路径有关，暂不移动 |
| `work/gen8-rechain/` | iOS 18 本地重链、等长修复和验包脚本 | 含写死路径/版本的实验脚本，逐个识别，不批量运行 |
| `work/shenglog/` | 已提取的设备日志及解码结果 | 保存原始日志与解析结果，不覆盖不同 boot 的证据 |
| `ports/UniXNU-nuwa/` | 早期设备骨架 | 历史参考，不作为现行 A-track 编辑入口；尚未逐文件去重 |
| `downloads/` | IPSW、CI 产物、seed、根镜像、修复包 | 依赖现有路径，保留不动；不将固件/用户数据上传 GitHub |
| `docs/` | 早期调研与阶段说明 | 按日期和适用阶段阅读，不覆盖历史实录 |
| 根 `scripts/` | 工作区辅助脚本 | 不等于设备仓 `scripts/`；部分含路径绑定或刷写行为，先读再用 |
| `.tmp/`、`.tools/`、`refs/`、`dl-*` | 历史实验、工具、参考与早期下载 | 未核实唯一性/引用前，不批量删除或搬迁 |
| `HANDOFF-*.md`、`ARCHIVE-*.md`、`PROGRESS.md` | 时间点交接与历史记录 | 保留原始事实，用最新 NOTES 指引，不把旧状态改写成新状态 |

“整理”优先建立权威入口和版本索引，而不是移动整个目录树。大量脚本使用绝对路径，目录重命名可能让验包、密封和回退引用失效。

## 构建与验证分工

- **Windows**：源码/配置编辑、GitHub CI 操作、Python 主机验证、镜像解析和哈希核对。
- **macOS + 匹配 Xcode**：当前完整 XNU / runtime / UEFI 打包的已用 CI 路线；不把 Windows 主机检查描述为内核编译成功。
- **设备**：独立验收启动、显示、存储与按键等行为；CI 和静态检查不能替代。

本轮隔离环境的显式目标命令示例（Git Bash，工作区根执行）：

```sh
(cd work/UniXNU-validate-5ac4cc8 && \
  python -B unixnu defconfig nuwa_ios18_defconfig -D ../UniXNU-nuwa --os ios-18.6.2-22G100 && \
  python -B unixnu status --json -D ../UniXNU-nuwa --os ios-18.6.2-22G100 && \
  python -B unixnu defconfig nuwa_ios27_defconfig -D ../UniXNU-nuwa --os ios-27.0.1-24A446 && \
  python -B unixnu status --json -D ../UniXNU-nuwa --os ios-27.0.1-24A446 && \
  python -B scripts/porting-record.py check --device ../UniXNU-nuwa)
```

必须显式传 `--os`。只指定 `nuwa_ios27_defconfig` 不会自动切换默认 OS；曾实际生成过“iOS 18 profile + iOS 27 defconfig”的混合检查目录。当前显式检查已通过：iOS 18 106 条有序补丁、iOS 27 102 条、适配记录 13 区；这不是编译或实机结果。

## 不得误删的物料

先保留、后核验；本轮不进行二进制去重或磁盘清理：

1. `downloads/route-a-1377404-scaler/`：iOS 27 原始 CI 包、`8b85a24` boot 与有桌面验收的 `2x-inline0` payload，以及配套证据。`3x-inline0` 不能自动替代该实测组合。
2. `downloads/ios18-22G100-6419ed9/root-22g100-offline/`：22G100 根镜像、SHNGROOT manifest、报告和校验数据。
3. 对应 OS 的原始 IPSW、安装 seed（`data.dbr` / `inputs.json`）、verified-root policies、trust cache 和构建日志。
4. 历史实测的 `downloads/ios18-22G100-a945d0a/surface-slots-repair-banner/`，以及当前 `downloads/ios18-22G100-5ac4cc8/` 的原CI、BASE和全部探针包/独立报告/刷写回执；前者不是当前机内版本。
5. `work/shenglog/` 的原始数据及与 boot_id 对应的解码结果。

保留 boot 镜像不等于拥有跨版本完整回退能力：设备当前是 iOS 18 根安装，不能直接把 iOS 27 双 boot 包刷回后宣称安全回退。

## 操作边界

- `main`、B-track 和已发布基线标签不改写；不删除分支、不强推、不批量推送所有本地 refs。
- 用户已授权本轮整理后上传 GitHub；只上传审阅过的设备仓源码/文档。凭据、seed、设备日志、IPSW、根镜像和本地私有路径不随工作区整体公开。
- 分支拆分已执行，当前工作分支为 `a-track-ios18`；用户已授权新分支修改和上传。旧主会话的仅限 `a-track-format2` 范围不适用于本次会话，未修改AGENTS。
- 整理完成后已恢复iOS18测试，并将经过独立验包的零stub修复镜像写入 `boot_a` / `boot_b`；始终不直接访问或改写 `userdata`，不选 `Erase Data`。
- 普通 OS 启动可能自行写持久数据；“不直接刷 userdata”不等于运行中的系统只读。
- nuwa 没有有线 UART，不添加 `serial=3`。FAT OEM、内核修复位置和 FIPS 窗口每代重新核验，不照抄历史偏移。

## 历史文档导航

以下文件仍有历史价值，但不作为当前构建和分支入口：

- `docs/交接文档-2026-10-21.md`、`docs/核对增量-2026-10-21.md`：最初调研与平台分工修正。
- `docs/CI-阶段1.md`、`docs/CI-内核.md`：早期固件/内核 CI 阶段记录。
- `docs/上机检查表.md`、`docs/上机实录.md`：早期启动现场与风险记录。
- `docs/BL解锁.md`：历史解锁流程，不表示当前设备仍需解锁，也不授权执行清数据操作。

官方资料：[Porting](https://unixnu.com/porting/)、[设备仓](https://unixnu.com/porting/device-repository)、[组件](https://unixnu.com/reference/components)、[设备树](https://unixnu.com/porting/device-tree)、[记录](https://unixnu.com/porting/records)。
