# 0005: minimal USB personality and per-amplifier I2C evidence

## Status

This is a diagnostic candidate, **not a demonstrated USB or audio fix**. No device operation is part of its host tests. The rejected gated-cable patch is removed rather than compiled or worked around.

## USB: one runtime variable

- Apply 0001 → 0005 unchanged, then `0006-ucsi-role-debounce.patch`.
- 0005 changes exactly one property value: `configuration-string=standardMuxOnly` → `standardBringup`, still 16 bytes including NUL. The 22G100 PRELINK_INFO evidence in the handoff contains the latter personality, not the former. That is a reason to test it, not proof of PM initialization.
- Restore the 0004 XDCI JSON names and signatures. Slot 177/204/205 retain opaque names with diversities `0xd017/0xada0/0x9e08`.
- The early host gate now reuses the actual builder discriminator to check **all 105 private XDCI entries**. It also rejects the known cross-OS guesses. The existing compiled-vtable authentication checks in the builder remain enabled and unchanged.
- Keep the 0004 cable/PM request and bounded retry policy for the 0005 comparison. 0005 itself adds no PM retries, direct initialization, power callbacks, or private virtual methods; 0006 is a separate UCSI role-stability follow-up.
- Restore `[usb pm] ret=` to `native_usb_pm[0]`. The invalid candidate's `bus=` label was not a different successful power measurement.

## Correcting the previous NACK interpretation

The earlier handoff mapped bit9 to ADDR_NACK and bit10 to DATA_NACK. That distinction is **not established by the inspected Linux driver**:

- [Linux v6.12 i2c-qcom-geni.c](https://github.com/torvalds/linux/blob/v6.12/drivers/i2c/busses/i2c-qcom-geni.c#L254-L259) maps `M_GP_IRQ_1_EN` to generic `NACK`.
- [geni-se.h](https://github.com/torvalds/linux/blob/v6.12/include/linux/soc/qcom/geni-se.h#L180-L185) defines that bit as bit10. It defines IOS at `0x908` and M_GP_LENGTH at `0x910`.
- `status=0x40000409` therefore supports NACK + CMD_FAILURE + CMD_DONE, not proof that the address was acknowledged. Do not use the absence of bit9 to rule out address NACK.
- GP_LENGTH is logged raw. Its firmware-specific interpretation must be established before declaring address-vs-data NACK. IOS input bits are logic levels, **not supply-voltage measurements**.

## Failure-only diagnostics

The transfer engine preserves first-failure GP_LENGTH, IOS and the **pre-finish phase** before its polling path clears IRQ and before timeout sends CANCEL/ABORT. An externally supplied `geni_i2c_event()` can only preserve values at that call; it cannot undo an IRQ clear already performed by its caller. Audio uses the polling path.

A newly accepted command resets the failure-valid flag and stale error status. Successful transfer behavior, I2C timing, reset GPIO strength and power votes are unchanged; the nuwa reset-release settle wait is increased from 5 ms to 10 ms.

`native_audio_i2c[16]` remains the latest-failure compatibility view. `native_audio_i2c_amp[6][24]` separately retains the latest failure for each amplifier; on nuwa the active entries are 0 (`0x40`) and 1 (`0x42`). This is not an unbounded history.

| Words | Meaning |
|---|---|
| 0 | valid:31, failure path:24..27, original phase:20..23, bus:16..19, address:8..15, error:0..7 |
| 1..7 | latched IRQ, timeout/stray counters, live TX/RX/IRQ status, FIFO depths |
| 8..15 | GPIO0/1/182/183 control and IO pairs; missing mappings are UINT32_MAX |
| 16..17 | GP_LENGTH and IOS latched at the first failure |
| 18..20 | amplifier index, first four command bytes as a big-endian register value, TX length / read length in low / high 16 bits |
| 21..23 | live M_CMD0, M_CLK_CFG and SCL_COUNTERS at snapshot time |

The old two `[audio-i2c]` rows are retained. Each valid amplifier adds two `[audio-i2c-amp]` rows. Snapshot helpers consume no FIFO data and perform no MMIO writes. Real error cleanup still performs the original engine writes.

## 0006 role debounce and first-read retry

- The QcomDwc3 role follower re-samples the cached UCSI role every 100 ms while a transition is pending. Three same-role observations spanning at least 200 ms are required before changing roles; a transient disconnected/zero status no longer immediately tears down the current role. The suppressed-transition count is exposed in `[usb ss] role-suppressed=`.
- On nuwa, the CS35L41 reset-release wait is 10 ms. Only the initial four-byte DEVID read is retried, at most three attempts with 10 ms between failures; later register writes and reads keep their original behavior. `[audio-i2c-first]` records attempt count, success, GENI phase and error; existing per-amplifier failure rows retain the lower-level snapshot.
- Host tests cover debounce timing, a transient disconnect, a stable DFP-to-UFP role change, stable disconnect, and first-read retry success/exhaustion. This remains a diagnostic candidate: neither the USB cable handshake nor amplifier communication has been re-verified on-device.

## Supply audit boundary

The local reference source `refs/nuwa/nuwa-sm8550.dtsi:218-263` and decompiled `nuwa.dts:21210-21275` both identify QUP2 SE0, addresses 0x40/0x42 and reset GPIO183/182. Neither amplifier node specifies a supply phandle or a separate rail-enable GPIO. AudioProbe has no dedicated amplifier-supply vote.

This does **not** identify a missing PMIC regulator: it may be fixed, inherited, or managed elsewhere. No schematic or direct VDD/VP/VA voltage measurement is available. Do not invent an RPMh resource or change unrelated rails. Further power diagnosis needs a documented board rail mapping or actual hardware measurement, alongside the new failure evidence.

## Verification and acceptance

CI runs SMMU/UCSI/PM host tests, TouchBoardTests, real GeniI2c diagnostic tests, and the ABI/actual-row checks before the full build. The diagnostic tests poison GP_LENGTH/IOS on IRQ clear and CANCEL to detect late snapshots; they cover per-amp isolation, bounds, refused starts, successful reads/buffered writes and direct event errors.

The 2026-12-09 run 48235173401 passed the macOS host gates but failed compiling AudioProbe.cpp: Apple Clang under the production `-std=gnu++2b` diagnosed the two volatile array parameters in `audio_i2c_publish` with `-Werror,-Wdeprecated-volatile`. The fix spells those parameters as `volatile uint32_t *last` and `volatile uint32_t (*per_amp)[24]`; the stored words remain volatile and publication ordering is unchanged. The actual failure-function host harness now builds and runs under **both C++17 and gnu++2b**, with a type assertion preserving pointee qualification and the amplifier stride. No compiler warning suppression or build authentication checks are changed. Windows GCC results do not substitute for the subsequent Apple Clang CI result.

Keep 995-byte kernel arguments and `init_data=false`. Do not change raw image baselines or userdata. Do not flash without a separate explicit user request.

USB acceptance still requires real device enumeration and family power/IRQ/endpoint activity. Audio acceptance still requires real DEVID/REVID, initialized amps, service startup and user-confirmed volume/sound. Host PASS does not satisfy those conditions. Keyboard is unchanged.
