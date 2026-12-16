# nuwa 未适配功能工作表（2026-12-15 交接版）

- 记录时间：2026-12-16 00:03 UTC+8
- 设备：Xiaomi 13 Pro（`nuwa`，SM8550，序列号 `3705933`）
- 目标系统：iOS 18.6.2（`22G100`）/ `iPhone14,3`（D64AP）
- 仓库：`C:\Users\L1872\Desktop\nuwa ios\work\UniXNU-nuwa`，分支 `a-track-ios18`
- 本地/远端源码基线：`a568d8b`（`nuwa: add iOS 18 metal2vulkan 4B buffer alignment patch [skip ci]`）
- 最近完整 CI：[49554180570](https://github.com/pubglite55/UniXNU-nuwa/actions/runs/49554180570)，`headSha=f495a78`，`package` 已成功（2026-12-15 23:16 UTC+8），尚未下载离线核验；`a568d8b` 尚无 CI 产物。

> 口径说明：**未适配**指尚无完整实现或真机验收；**待验证**指代码/宿主测试已有，但当前 `22G100` + `3705933` 尚无最终证据；**受阻/冻结**指硬件或系统限制、用户暂停或尚未解冻。

## 1. 未适配 / 尚未落地的计划项

| 优先级 | 编号 | 模块 | 当前状态 | 缺口与下一步 |
|---|---|---|---|---|
| P2 | B2-1 | 内存窗口扩容（4.75 GiB → 8 GiB） | `planned` | `uefi-nuwa/Platforms/Xiaomi/nuwaPkg/Library/MemoryMapLib/MemoryMapLib.c` 静态表只到 `0xD8800000`，`board.toml` 仍为 `owned_memory_size=0x130000000`。需先读取真机 UEFI `DDRInfoDxe`/启动内存图确认高位连续空闲区，再评估 `0x200000000`、`BOOTSTRAP_TABLE_SIZE` 与 `jetsam-min-mb=128`。 |
| P2 | B2-2 | Metal 4B 对齐补丁 | `host-verified`（待 CI/实机） | `unixnu-patches/0008-nuwa-ios18-metal-buffer-4b-alignment.patch` 已提交 `a568d8b`；`metal2vulkan` `87a869f` 的 `memory::plan::tests` 49/49 通过（含 16→4、2 不抬高、threadgroup/global 不变）。需基于 `a568d8b` 触发 CI 重编 `gpuaddon`/`trustcache` 并实机验证；`NativeAdrenoMetal` 已签名不可本地热更。 |
| P2 | B2-3 | 120 Hz LTPO 面板点亮与切换 | `planned` | 已有 `package/NuwaPanelProbe.cpp` / `NuwaPanelCore.h` 探针及 120 Hz DCS 表；尚未在 `22G100` 实机确认 120 Hz、60 Hz 空闲协同、低亮度闪烁与功耗。 |
| P2 | B2-4 | 硬件视频解码（`QcomIris` VPU30） | `planned`（本地有未提交预备） | 本地已为 `drivers/QcomIris/kernel/{IrisMedia,VtHost,VtParavirt}.cpp` 做 `__DATA` 瘦身和沙盒桩（未提交、未接入构建）；仍需从 `nuwa` 提取量产签名 `vpu30_4v.mbn`、接入 `VideoProbe.cpp`/`VideoToolboxProbe.cpp` 并核验 `22G100` paravirt 协议。 |
| P2 | B2-5 | 排错工具链补齐 | 本地已实现、未提交 | 本地新增 `package/fuxi-logdump.m`、`scripts/pre-push-check.py`、`.github/workflows/symbolicate.yml` 及 `scripts/build-wifi-userspace.py` 接线；`pre-push` 前 6 阶段通过（`--skip-porting-record`），需本地完整复跑、提交推送并通过 CI 验证 `fuxi-logdump` 与 `symbolicate`。 |
| P3 | B3-1 | 相机（Phase 1 → Phase 2） | `planned` | Phase 1：按 `22G100` D64AP 提取 `CMCapture` PAC vtable 与消毒 plist 跑通 `ISP.mediacapture`；Phase 2：前摄 OV32C、后主摄 IMX989、超广角/长焦需要 SM8550 CCI/CSIPHY/CSID/IFE 完整驱动。当前无实机相机。 |
| P3 | B3-2 | 独立双 LED 手电筒 | `planned` | 尚未实现；基于 SPMI `pm8550_flash0/1` 可不等相机链路单独落项。 |
| P3 | B3-3 | ADSP 传感器（QSH/SEE） | `planned` | 加速度计/陀螺仪（自动旋屏）、环境光 ALS（自动亮度曲线）、距离传感器均未接入 iOS `IOHIDEventService`。 |
| P3 | B3-4 | 完整休眠唤醒（Suspend/Resume） | `planned` | `board.toml` 仍保留 `sleep-disabled=1`。目前只有息屏降频等基础，需补齐 Wi-Fi/BT/GPU/DSI/Touch 深度休眠与电源键恢复状态机。 |
| P3 | B3-5 | Wi-Fi 5 GHz / Wi-Fi 6 / 6 GHz / WPA3 | `frozen` | 按当前约定保持冻结；2.4 GHz 可用，完整 DHCP/吞吐/断线重连尚未最终验收。解冻后先采新 SHLOG，再改 `Ath12kWifi`。 |
| P3 | B3-6 | 苹果安全芯片/框架受限项 | `out_of_scope` | Goodix 光学指纹（缺 Apple SEP）、NXP NFC（缺 Apple SE）、红外遥控（iOS 无框架）、蜂窝基带/eSIM（MPSS+CommCenter 体量极大），仅作硬件记录，不排期。 |

## 2. 已知受阻 / 未通过项

| 项目 | 当前状态 | 证据与边界 |
|---|---|---|
| Apple 账户 / iCloud 最终登录 | 未通过 | 已取得头像与 GSA/2FA 前置成功记录，但 `setup.icloud.com/setup/signin/v2/login` 返回 `HTTP 400 reason=3005`。不再使用 macOS `AAAbsintheSigner` 中继/伪造设备认证绕过服务端校验；官方可尝试“使用另一台 Apple 设备”辅助登录，但非官方移植设备不保证通过。完整登录、iCloud 同步尚未验证。 |
| 第三方 FairPlay 加密 App 启动 | 受阻 | 爱思安装的抖音/汽水音乐包 `cryptid=1`，内核报 `set_code_unprotect() error 4`、`EBADEXEC (85)`。无 Apple SEP 无法解密，需合法未加密 IPA/开发构建验证；不做 DRM 解密绕过。 |
| App Store / 商店链路 | 未端到端验证 | B1-5 第一阶段钩子与 AppSync 已有宿主测试，完整商店浏览、下载、安装到启动链路未验证。 |
| AirDrop 隔空传送 | 受阻 | BLE 发现可用，但日志报 `AWDL is not supported`、`no AWDL interface`、`Failed to find interface index for awdl0`；当前只有 `en0` STA，尚无 AWDL 实现。 |
| 蓝牙进阶场景 | 部分验证 | 开关、BLE 发现、控制器/固件工作已恢复；A2DP 音频、HID 键鼠、完整配对流程尚未独立完成 `22G100` 真机验收。 |
| Wi-Fi 2.4 GHz 完整链路 | 部分可用 | 可搜索/连接/联网；关联完成事件、吞吐、断线重连性能未做最终验收。 |

## 3. 已完成源码/CI 但待实机验收项

| 项目 | 状态 | 备注 |
|---|---|---|
| B1-1 电源/手持温控（ThermalPolicy/ThermalLevel、CPUFreq/GPU DCVS） | `host-verified` | 需实机复测亮/息屏降频、温控阶梯、续航与整机发热。 |
| B1-2 WCD9385 主麦 + CS35L41 双扬声道 | `device-verified` | 2800 mV 版本已确认双扬声器与主麦正常；后续改 `f495a78`/`a568d8b` 后需回归。 |
| B1-3 PM8550B 马达 | 2800 mV 已确认；2200 mV 用户确认“刚刚好” | 实机最后刷入 `local-fix-haptics-2200mv`（基于 `1241e0c` 热补丁）；用户于 2026-12-16 确认 2200 mV 手感“刚刚好”；长时间震动温升/机械可靠性未测。 |
| B1-4 显示圆角、E6 亮度曲线、电池、按键 | `host-verified` / 部分待验证 | 42 pt 圆角、`0xbff` 亮度曲线、单电芯电池、按键防漏按需在当前版本实机回归；后续本地未提交的背光自动锁屏/预调暗改动也需验证。 |
| B1-5 App Store 第一阶段钩子 | `host-verified` | 需实机验证商店请求与下载启动流程。 |
| B1-6 CI 门禁 | `ci-passed` | 旧基线 `1241e0c` CI `49499589857` 已验过；`f495a78` CI `49554180570` 成功但尚未下载离线核验；`a568d8b` 待新 CI。 |
| B2-5 诊断/预检/符号化 | 本地 `pre-push` 部分通过 | 需本地提交、CI 构建 `fuxi-logdump` 后验证串口输出；`symbolicate.yml` 需核对 `ipsw` 下载/文件输出。 |

## 4. 当前本地未提交改动（交接重点）

仓库 `work/UniXNU-nuwa` 当前有未提交修改，交接后应先决定是否复核提交：

- `drivers/QcomIris/kernel/IrisMedia.cpp`（`gTable`/`gRing` 延迟 `IOMallocZero`、`RingSize=64`）
- `drivers/QcomIris/kernel/VtHost.cpp`（`vt_host_trace[8][112]`）
- `drivers/QcomIris/kernel/VtParavirt.cpp`（`vt_paravirt_hostless`、`NativeSandboxGrantProcess="*"`、`native_vt_connect_granted()`）
- `drivers/QcomIris/tests/kernel-stub/IOKit/IOLib.h`（宿主 `IOMallocZero`）
- `package/AppleARMBacklight.cpp`（`gDisplayOnTs`、`copyProperty("displayOnContinuousTimestamp")`、`gLastLit`、`nuwa-dim-factor`/`fuxi-dim-factor` 预调暗）
- `package/GpuPowerProbe.cpp`（移除 `zapEnd()` 2 s 与 probe 10 s 固定 `IOSleep`，改可选 `gpu-delay-ms`；导出 `native_gpu_metal_stage`/`native_gpu_probe_done`；可选 `gpu-dcvs-display-top`）
- `scripts/build-wifi-userspace.py`（接入 `package/fuxi-logdump.m` 编译签名）
- `package/fuxi-logdump.m`（新增）
- `scripts/pre-push-check.py`（新增）
- `.github/workflows/symbolicate.yml`（新增）
- `porting.toml`（记录 B2-2/B2-5/背光/GPU/QcomIris 进展）
- 根目录未跟踪的 3 个蓝牙基线脚本保持不动：`scripts/check-bluetooth-22G100-sites.py`、`scripts/data/bluetooth-22G100-sites.json`、`scripts/test-bluetooth-22G100-sites.py`

`work/uefi-nuwa` 在工作区中无本地未推送改动。

## 5. 交接前必看

1. 先下载并离线核验 CI `49554180570`（`f495a78`）产物，确认 `prelink.log` 为 0 unresolved / 0 stubbed、payload 与 `0x32189c4` APFS 补丁/FIPS HMAC 正确，再考虑刷入；`a568d8b` 尚需另触发单次 CI。
2. 保持 `userdata` 零写入、不触碰原始基线与 `84cb96e2`；仅操作 `3705933`。
3. 后续提交用 `[skip ci]`，手动单次 `workflow_dispatch`（`os=ios-18.6.2-22G100`、`init_data=false`，必要时 `runner=macos-15-intel`）。
4. 继续冻结 Wi-Fi 5/6；不做 FairPlay/Apple 账户认证绕过；新增功能必须区分宿主测试、CI、离线核验和真机验收。
