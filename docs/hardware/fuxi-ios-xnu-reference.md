<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# fuxi-ios-xnu 参考对照（yinli155/fuxi-ios-xnu @ 92bae01）

只读参考仓：`work/reference/yinli155-fuxi-ios-xnu-92bae01`
（`yinli155/fuxi-ios-xnu` main `92bae019a5d33d1d284d6458b3132990c60f991a`，2026-12-25 初始提交）。

**定位**：小米 13（fuxi / SM8550）的 iOS 16.5（20F66）/ XNU 8796.121.2 / Darwin 22.5 工程，UEFI 引导。
与本项目（iOS 18.6.2 / 22G100 / xnu-11417）不是同一代，**代码不能直接移植**；下面只记录可借鉴的做法和证据强度。

> 状态：资料对照（未实机验证）。所有行号指参考仓内文件。

## 1. 证据强弱（引用前先看）

| 项 | 结论 | 出处 |
| --- | --- | --- |
| 实测主要是启动路径 | r09–r21：RAM-only hello、USB 日志、APFS fixture、launchd demo、双核、SoC ID/TSENS | `devices/fuxi/README.md` L85–183 |
| 明确非全量实测 | "verifies the temporary, single-CPU hello path, not launchd, a native USB console, or other peripherals"；"USB in XNU, audio, Wi-Fi and other peripherals require separate bring-up" | `devices/fuxi/README.md` L19、L103–105 |
| 基带自证未完成 | "data session is still refused until the packet domain attaches … untested on hardware since the phone went off USB"；"Calls, SMS, IPv6" | `docs/cellular.md` L70–76 |
| 文档矩阵 vs 实测 | README/HARDWARE_STATUS 写"完整支持"，以 `docs/cellular.md` 与实测段落为准 | `docs/HARDWARE_STATUS.md`、`docs/cellular.md` |
| 帧率表不是 fuxi | `docs/reference/metal-measurements.md` 的 101–104 fps 是 POCO X5 Pro（SM7325 / Adreno 642L）测的 | `docs/reference/metal-measurements.md` L7–31 |
| 评审文档为静态审计 | `docs/driver-review/`（camera/gpu/input/sound/wifi/loader/policy），大量 NEEDS-HARDWARE | `docs/driver-review/README.md` |
| 许可 | 逐文件 SPDX；`COMPLIANCE.md` / `THIRD_PARTY_LICENSES.md` 仍有 to-verify 条目 | `COMPLIANCE.md`、`THIRD_PARTY_LICENSES.md` |

## 2. 可借鉴点

### 2.1 基带（IPA v5.5 / 数据面）

- SM8550 IPA v5.5 端点：`ep 24 = APPS_WAN_CONS (ch 1)`；`ep 23` 是 modem 自己的 Q6_WAN_CONS（`drivers/modem/hakios.ipa.c` L1116–1131）。
- v5.5 关闭 modem_rx 硬件聚合 + SW_EOF，避免"聚合未关闭导致下行 0 包 / STOP_IN_PROC 卡死"（同 L1127–1131）。
- 数据面顺序：DPM Open Port → WDA Set Data Format（raw IP in QMAP）→ WDS Bind Mux Data Port → Set IP Family → Start Network Interface（`docs/cellular.md` L29–50；`hakios.mpss.c` L7094–7131）。
- 状态机：NAS 报注册后才 start session；注册到了也会在 packet domain attach 前被拒并重试（`docs/cellular.md` L48–49、L70–74）。
- 调试法：`modem_step=N` 分段启动并返回 loader（1..11 步注释）；`soc_*` boot-arg 覆盖地址；`modem_ipa_data_trace=1` 逐包日志（`hakios.mpss.c` L30–62；`docs/cellular.md` L61–69、L87–106）。
- 数据面呈现用 `en1` + 假 ARP/DHCP（IPv6 不支持）；nuwa 走 `pdp_ip0`/configd，不照抄（`hakios.cell.c` L1–16、L323–386）。

**nuwa 对照**：`QcomIpaV55.h` 已有 `QCOM_IPA_V55_EP_WAN_RX 24`、`EP_MODEM_AP_TX 12`、`mwHolb`（`drivers/QcomSdx70Baseband/ipa/QcomIpaWan.h` L52–56）；聚合/SW_EOF 与 `QcomIpaWan.inc` 的 `mwProgram`/`mwOpen` 的差异待逐条比对（未实机）。

### 2.2 相机（OV32C）

- 前摄 OV32C：上电前清 CPAS `0x1e0` 的 AON 接管位；先拉低 RESET 再上电；`0x30>>1` 写 preinit 释放主地址 `0x20>>1`，preinit NACK 不中止；切主地址后不要再写 `0x18`（`hakios.fuxi_camera.c` L12、L1123、L1382–1394、L1462、L2558）。
- 同传感器主/备模组表（`tab_fallback`）CID 不匹配自动切一次（L2534–2547）。
- 模式校验：只收 RAW10、4:3、≤31fps、≤13MP，`frame_length`/`width`/`height` 有上界（L2783–2820）。
- 评审 checklist：CAM-1（read 与 stop 竞争 UAF）、CAM-2（用户任选大 mode）、CAM-4（上电延迟未 clamp）、CAM-5（mode 字段校验）（`docs/driver-review/camera-haptic-torch.md` L19–35、L229–244）。

**nuwa 对照**：nuwa 是 `H16ISP.mediacapture` 用户态 HAL + `QcomCamera`（`docs/hardware/camera.md` 四摄表：IMX989 / OV32C 候选 `0x563243 @0x300A` / 2×S5KJN1），`QcomCamNuwaModes.h` 有 `kNuwaFrontPre` 等表。

### 2.3 视频硬解（Iris v3 / HFI Gen2）

- 驱动 `drivers/video/hakios.fuxi_vdec.c` L1–27（PAS 9 + HFI Gen2，`fuxi_vdec=1`）。
- ABI：`/dev/hakios-vdec`，最多 8 会话；H.264 / HEVC 8-bit NV12，10-bit（HEVC Main10 → P010）需 `HAKIOS_VDEC_OPEN_ALLOW_10BIT` 显式开；零拷贝最多 16 个 NV12/P010 MiniIOSurface；CICP 色彩/传输标志齐全（`xnu/files/bsd/sys/hakios.vdec.h` L1–10、L24–56、L130–140）。
- "4K/HDR 硬解"只是 README 自述（`README.md` L68），仓内无实测记录。
- **nuwa 对照**：`docs/hardware/video-iris.md` L10–11：QcomIris VPU30 与 VideoToolbox 桥从未实机验收 → 验收看"会话建立 + 出帧计数增量"。

### 2.4 GPU / 显示

- 度量：不要把 120 Hz 当帧率；`docs/reference/metal-measurements.md` L24–31（POCO X5 Pro 数据，非 fuxi）。
- 撕裂：`fb_beam=1` 跟随扫描线写入（`INTF_LINE_COUNT`），肉眼确认带状消失（L139–155）。
- 评审：G1（命令流无校验）/G2（surface 几何未校验）等（`docs/driver-review/gpu-display.md` L19–40）。
- **nuwa 对照**：`drivers/Sm8550Dpu9/README.md` L18–31（双 VIG 中缝 `0019` 相位连续补丁；DPU9 头文件暂未编入）→ 中缝与撕裂分测。

### 2.5 其他

- "雪花屏"竞态：mmcx 轨压过低 + 无锁 DDR 投票 → DSI 失锁；加锁 + 代际序列号 + 唤醒全轨同步（`docs/SUBSYSTEMS.md` L11–30）。
- 12 GB → ~10.1 GB XNU 可用内存（`README.md` L57–60）。
- UEFI USB 日志 `FuxiUsbLogDxe`（`devices/fuxi/firmware/usb-log/`）只覆盖 UEFI 阶段；非 XNU 运行期 USB（`devices/fuxi/README.md` L104–145）。

## 3. 与上游 16 KiB 迁移的关系（2026-12-31）

本分支（`16k`）按 UniXNU 的混合页表指南迁移：`CONFIG_XNU_ARM64_16K_PAGES=y` + `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`，
`[arch] page_size = 16384`（`docs/porting/page-tables.md` in UniXNU）。sheng 上游 16K 迁移提交 `c04659c` 的
`osfmk/kern/stack.c` `ptoa(3)` 守卫已同步进 `patches/xnu-11417/zzzz-sheng-ipados27-bringup.patch`。
fuxi 参考仓为 16.5 且 4 KiB，未采用 16K。
