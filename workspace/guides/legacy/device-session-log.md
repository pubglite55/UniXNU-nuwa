# 上机实录：从「黑屏弹回 fastboot」到 BDS 起来（2026-10-21）

这篇文章按**发生顺序**记录第一次把 UniXNU 的 UEFI 跑到 Xiaomi 13 Pro 上的完整过程。
四个问题互相掩盖，每个都只在真机上才暴露，文档里一条也没有。

机器：nuwa（2210132C），SM8550，Bootloader 已解锁，系统 MIUI 14 / Android 13。

---

## 起点：`fastboot boot` 后自动弹回 fastboot

第一版镜像（`header_version = 1`，照抄 Mu-Silicium 的 `Resources/Configs/nuwa.toml`）刷上去后，
设备**黑屏、几秒后自己回到 fastboot**。`fastboot boot` 返回 `OKAY`。

这里有个必须先知道的坑：

> **`fastboot boot` 失败一次之后，ABL 会拒绝后续 boot**，再试会报
> `FAILED (remote: 'Failed to load/authenticate boot image: Load Error')`。
> `fastboot reboot-bootloader` 之后才恢复。**不重置 ABL 会把同一个镜像误判成格式问题。**

### 怎么判断固件到底跑没跑

屏幕黑不等于没运行。可靠的判据是**设备是否离开 fastboot 协议**：

```bash
fastboot devices        # 持续为空 = 设备已离开 fastboot（在跑固件）
```

`scripts/fb-boot-test.sh` 就是做这件事的：boot 之后每 0.4 秒采样一次，输出状态时间线。

---

## 坑 1：boot image header 必须 v3 及以上

### 症状

- `fastboot boot` 返回 `OKAY`，设备黑屏并弹回 fastboot
- 刷到 `boot` 分区后同样黑屏
- 没有任何错误信息

### 怎么定位

找一个**同 SoC 的官方镜像**做对照：Mu-Silicium v4.0 release 的 `UEFI-Images.zip` 里有
`Mu-qrd8550.img`（SM8550 参考板）。

```bash
fastboot boot .tools/uefi-images/Mu-qrd8550.img
```

结果：设备**离开 fastboot 并停住**，屏幕显示 Mu 的启动管理器。

然后把两个镜像的 boot header 逐字段解析对比：

| 镜像 | header_version | 结果 |
| --- | --- | --- |
| 官方 qrd8550 | **3** | ABL 接受 |
| 我们的 v1 | 1 | 被拒 |
| 我们的 v0 | 0 | 被拒 |

### 结论与修法

```toml
[bootimg.image]
header_version = 3
```

`board.toml` 里覆盖。**v0/v1 被现代小米 ABL 静默拒绝，不报错**——这是最难的一点。

---

## 坑 2：`unixnu bootimg` 的校验函数不认 v3

改成 v3 之后，CI 报：

```
unixnu: boot image header does not match the requested parameters
```

### 原因

`scripts/unixnu/bootimg.py` 的 `verify()` 按 **v0 的字段布局**解析：

```python
if data[:8] != b'ANDROID!' or second_size or version != image['header_version'] or page != image['pagesize']:
```

v3 的 header 里 offset 24 是 `reserved[0]`，被当成了 `second_size`，非零就判定失败。

### 关键点

**镜像在 verify 之前就已经写好了**，所以失败运行里的 artifact 仍然含有可用的 `boot.img`。

### 修法

1. 新增 `scripts/check-bootimg.py`：支持 v0–v4，做结构自洽校验（gzip/FDT/ARM64 头、页对齐、版本可用性）
2. workflow 里 `unixnu bootimg ... || true`，再用自带校验器判定

校验器已用四个真实镜像回归：我们的 v3、我们的 v0（应失败）、原厂 v4、官方 qrd8550。

---

## 坑 3：`PILDxe` 在 `uefipil.cfg` 查不到条目时 panic

v3 之后设备真正跑起来了，屏幕打出完整 DEBUG 日志，最后停在：

```
PIL: Object is read from partition
PIL: Failed to load ELF file
Auto processing of uefipil.cfg failed. Calling target panic
```

### 怎么定位

从 `Binaries/nuwa/QcomPkg/Drivers/PILDxe/PILDxe.efi` 里提取字符串，确认 panic 文案的来源和判据：

```
Auto processing of uefipil.cfg failed. Calling target panic
No %s cfg found in uefipil cfg file
```

注意：文件是 `uefipil.cfg`，**不是** `uefiplat.cfg`。两者名字只差一个字母，但性质完全不同：

- `uefipil.cfg` → PIL 固件加载表，**会被嵌进 FV**（`Include/RAW.inc` 里有）
- `uefiplat.cfg` → 移植期的配置源，路径里那些键（`DloadCookieAddr` 等）
  **已经被抄进 `nuwaPkg/Library/ConfigurationMapLib/ConfigurationMapLib.c`**，运行时不需要

### 修法

阶段 1 不需要 PIL（那是 modem/adsp 固件加载），直接在
`Platforms/Xiaomi/nuwaPkg/Include/DXE.inc` 注释掉两行：

```
// INF Binaries/nuwa/QcomPkg/Drivers/PILDxe/PILDxe.inf
// INF Binaries/nuwa/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
```

---

## 坑 4：DXE 堆太小（真正的最后一关）

去掉 PIL 后新报错：

```
AllocatePoolPages: failed to allocate 10 pages   （反复出现几十次）
Security Arch Protocol not present!!
Bds Arch Protocol not present!!
Variable Arch Protocol not present!!
ASSERT [DxeCore] DxeMain.c(581)
```

### 怎么定位

把设备自己的 `Binaries/nuwa/RawFiles/uefiplat.cfg`（8323 字节，74 段内存映射）
和编译进固件的 `nuwaPkg/Library/MemoryMapLib/MemoryMapLib.c` 逐项对照：

| 区域 | 编译进固件的 | 设备真实配置 |
| --- | --- | --- |
| DXE Heap | `0xBAE00000` + **69 MiB** | `0xBAB00000` + **210 MiB** |

172 个驱动要在堆里分配 PE 镜像和 pool，DEBUG 构建本身又大，69 MiB 不够。

### 修法

```c
{"DXE Heap", 0xBAE00000, 0x0D000000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
```

提到 208 MiB（`0x0D000000`）后，DXE 全部走完，BDS 正常接管。

---

## 成功的样子

屏幕先出一段 BDS 日志：

```
Image Return Status = Not Found
Tabs Booting USB Storage
Loading driver ... UsbBootPolicy.efi
No handle survived filtering
USB boot desired, but no USB devices found on first attempt
```

然后是启动管理器的提示画面：**「Failed to Find an Operating System!」**

**这句话不是错误，是"没有可引导系统"的正常提示。** 阶段 1 只有固件、没有内核和 payload，
所以必然出现它。看到这句话说明：

- PEI/DXE 全部执行完毕
- 显示驱动工作、面板点亮（`m2_38_0c_0a_dsc_cmd`）、帧缓冲能输出
- BDS 启动管理器正常接管

---

## 给后来者的检查顺序

上机出问题时按这个顺序判断，能少走很多弯路：

1. `fastboot devices` 还认不认设备 → 认 = 固件没跑起来（ABL 层）；不认 = 固件在跑
2. 认的话先 `fastboot reboot-bootloader` 再试，排除 ABL 状态
3. 换官方同 SoC 镜像对照，区分"我们的固件问题"和"启动路径问题"
4. 解析 boot header：**版本是否 ≥ 3**
5. 看屏幕有没有日志：有日志说明显示通路正常，问题在后面的驱动
6. 日志最后一行是哪个驱动 → 直接去 `Binaries/nuwa/.../<驱动>.efi` 提字符串找判据

## 测试方式（机主要求）

**一律用 `fastboot flash boot`**，不要用 `fastboot boot`：

```bash
fastboot flash boot boot.img && fastboot reboot
```

`scripts/fb-auto-test.sh` 已默认走 flash，`--boot` 才用内存启动。
