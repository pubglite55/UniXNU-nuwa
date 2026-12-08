# 0004 USB PM and audio I2C

## Scope / 范围

nuwa, iOS 18.6.2 22G100. Apply QcomDwc3 patches 0001 through 0004 to
pinned component d4e96f322ed9cbf32845d08db6da24e09bb77ca8. Keep 0001–0003
unchanged. The component-relative 0004 patch contains USB changes; audio and
BootLog changes live directly in the device package and ship in the same commit/CI.
Do not put paths outside the component into its git-apply patch.

补丁只修复寄存器基址偏移回归、加入 PM 有界重试/观测，并提升 nuwa 音频
reset 驱动强度、采集失败快照。无键盘改动，无设备操作；不代表 USB 枚举、
音量或出声已验证。0004 是组件相对路径，音频/BootLog 同提交直接改板级源码。

## USB

- Restore `XDCI_OFF_VA` in read/write; 22G100 is 0x240, not 0x450.
- Keep the optional `XDCI_DESIRED_POWER` guard; 22G100 has no such slot.
- One initial `cable(true)` call plus at most **20 retries**, at least 500 ms
  apart, only for `kIOPMNotYetInitialized` (8), per device-role entry.
- Same-role/spurious wakeups do not advance/reset the deadline or budget.
  Success/other errors stop retries. Leaving device role cancels; a genuine
  new entry starts a new budget. The role lock is not held across power calls.
- No direct PMinit/registerPowerDriver, family-slot substitution or hardware
  power-on calls. This distinguishes late PM initialization from missing PM.

`native_usb_pm[8]` / `[usb pm]`:

| Index | Field | Meaning |
|---|---|---|
| 0 | ret | Last cable IOReturn, hex |
| 1 | calls | Total cable calls, including disconnect and diagnostics |
| 2 | state | getPowerState after last cable call |
| 3 | props | Property presence: controller IOPowerManagement=1, provider=2, provider configuration-string=4, resource AppleUSBCableType=8 |
| 4 | retries | Retries in most recent device-role entry, 0..20 |
| 5 | pending | Retry policy remains pending |
| 6 | connected | Boolean argument of last cable call |
| 7 | entries | Device-role entries |

**Properties are evidence of presence, not proof of PMinit.** If ret stays 8
and retries reaches 20, investigate provider/personality/configd paths next.
`state=0` alone cannot distinguish an uninitialized object from powered off.

PM 共用原 roleThread；断线/host 切换唤醒后处理角色变更，不再继续重试。
一次请求已开始时仍可能收到并发断线通知，随后按正常离开设备角色路径处理。
属性位不能当作 PM 初始化成功；重试成功也不等于枚举成功。

## Audio

Only the NUWA reset configuration changes to `(1u << 9) | (7u << 6)` (16 mA).
GPIO183/182, bus 0x00880000, addresses 0x40/0x42 and +4 output writes/delays
are unchanged. Non-NUWA GPIO90 remains unchanged. `setupAmps` still requires
successful real transfers before setting found bits.

`native_audio_i2c[16]` holds the **last failed transfer**, not separate histories:

| Index | Meaning |
|---|---|
| 0 | bit31 valid; 24..27 failure path (1=start, 2=poll, 3=timeout); 20..23 GENI phase; 16..19 bus; 8..15 address; 0..7 g.error |
| 1 | latched g.error_status |
| 2,3 | cumulative g.timeouts, g.stray |
| 4,5,6 | TX_FIFO_STATUS, RX_FIFO_STATUS, M_IRQ_STATUS |
| 7 | TX FIFO depth low16, RX depth high16 |
| 8..15 | ctl/io pairs for GPIO0, GPIO1, GPIO182, GPIO183 |

Two `[audio-i2c]` rows report all 16 words. IRQ polling clears live IRQ before
returning failure, so use latched error_status even when live irq=0. Unmapped
pins use 0xffffffff. Snapshot only reads existing mappings and status registers;
it does not consume FIFO data or reprogram the engine. Start refusals count in
i2cfail too; use path=1/phase to distinguish them from a completed failed transfer.

快照取最近一次失败；两颗功放均失败时通常留下地址 0x42 的信息，不能据此
推断 0x40 一定相同。旧错误码可能在 start 拒绝时保留，因此须结合 path/phase。

## Validation / 验证

Fresh local clone: replay 0001→0002→0003→0004 with whitespace=error, then:

```sh
for test in smmu_host ucsi_host pm_host; do
  c++ -std=c++17 -Wall -Wextra -Werror -I. tests/$test.cpp -o "$OUT/$test"
  "$OUT/$test"
done
```

From the device repository:

```sh
cc -std=c11 -Wall -Wextra -Werror -Ipackage package/TouchBoardTests.c -o "$OUT/touch"
"$OUT/touch"
cc -std=c11 -Wall -Wextra -Werror -Ipackage package/AudioI2cDiagTests.c package/GeniI2c.c -o "$OUT/audio"
"$OUT/audio"
python3 scripts/check-usb-audio-0004.py --qcom "$PATCHED_QCOM" --work-dir "$OUT/diag"
```

The last check compiles the actual read/write accessors at 0x240 and 0x450,
checks actual BootLog format rows with maximum-width values and log groups,
pins old patch hashes, and guards 995-byte arguments and audio failure wiring.
It is **not** the full `check-boot-log-host.py` suite (not run on Windows due
to termios), nor a kernel build or device test. Historical porting-record
Ath12kWifi coverage failure remains separate and is not reported as passing.

CI includes all host tests, then the real arm64e build. Dispatch only once:
`os=ios-18.6.2-22G100 init_data=false runner=macos-15`; commit `[skip ci]`
prevents a second automatic push build. Keep original images and baselines.
No flashing in this task.
