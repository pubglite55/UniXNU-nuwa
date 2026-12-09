# GENI error completion — 2026-12-09

## Result

The GENI state machine returned `GeniFailed` and reset its software phase to `GeniIdle` on any error IRQ, even without a command-completion IRQ. The new regression reproduces that defect against `61f86bc`; the working-tree fix keeps ownership until a terminal event or the existing timeout ladder.

**This fixes an error-lifecycle defect, not the cause of the amplifier NACK. USB stability, amplifier identity and playback remain unverified.** No clock, GPIO, regulator, USB patch, ABI fixture or boot argument changes accompany it.

## Device evidence

Source: [61f86bc SHLOG](file:///C:/Users/L1872/Desktop/nuwa%20ios/downloads/ios-18.6.2-22G100-61f86bc/ci-48242504252/shlog-capture-20261209-1602/decoded/untagged-1358d559/latest.txt). `boot_id=0x1358d559`, `st=-40`, `amps=0`, `i2cfail=2`.

| Amplifier | IRQ status | Meaning |
|---|---|---|
| 0 / 0x40 | `0x40000409` | TX watermark + generic NACK + CMD_FAILURE + CMD_DONE |
| 1 / 0x42 | `0x40000400` | TX watermark + generic NACK; **neither CMD_DONE nor CMD_FAILURE** |

Both records have original phase 2 (`GeniWriteDone`), raw GP_LENGTH=0 and IOS=7. Phase 2 means software already supplied the register-address payload; GP_LENGTH=0 does not independently establish address-phase NACK. Bit30 is the TX watermark, not completion.

Linux v6.12 [geni_i2c_irq reference](file:///C:/Users/L1872/.gemini/antigravity/brain/4cb2635b-ec82-4559-ad93-5fe3c83dba05/scratch/i2c-qcom-geni.c#L230-L328) explicitly waits for completion/abort or timeout when an error lacks DONE. The mainline clock table also differs from this port (5/12/24 versus 5/11/22), but no timing change is bundled: actual CLK_SEL/DFS source and electrical supply remain unmeasured.

## Implementation

- [GeniI2c.h](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/package/GeniI2c.h): append `GeniErrorWait`; retain numerical values of the existing diagnostic phases.
- [GeniI2c.c](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/package/GeniI2c.c): latch the first failure before changing phase, disable TX watermark on a nonterminal error, reject new starts while busy, and never feed FIFO/start the read half after failure. DONE/CANCEL/ABORT terminates the failed command. Cancel/abort timeout recovery preserves the original bus error and IRQ snapshot.
- The pre-existing final timeout fallback remains bounded and unchanged: if cancellation and abort are both unacknowledged, software eventually releases the command. This change does **not** guarantee hardware quiescence in that case or add a new hardware-reset policy.
- This is shared GENI code. Audio, keyboard/backlight and USB-retimer callers already provide timeout progression; their hardware behavior is not newly qualified by model tests.

## Verification

[Reproducible local validation](file:///C:/Users/L1872/.gemini/antigravity/brain/4cb2635b-ec82-4559-ad93-5fe3c83dba05/scratch/verify-geni-error-wait.py) and [report](file:///C:/Users/L1872/.gemini/antigravity/brain/4cb2635b-ec82-4559-ad93-5fe3c83dba05/scratch/geni-error-wait-validation/report.json):

- Baseline `61f86bc` fails the new pending/busy assertion; patched GENI passes **3270 checks**.
- [GENI model](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/package/tests/geni_i2c_host.c): delayed DONE, refusal of a second command, no FIFO feeding after error, immediate error+DONE, cancel/abort and unacknowledged-timeout cases.
- [Diagnostic tests](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/package/AudioI2cDiagTests.c): first evidence survives destructive IRQ clears/cancellation across TX-wait, write-done and read-done phases; per-amp isolation and successful paths remain covered.
- GCC C11 tests and G++ C++17/gnu++2b core compilation pass with `-Wall -Wextra -Werror`.
- Existing SMMU, UCSI, PM, TouchBoard, 105 private XDCI-slot discriminator checks, actual C++ failure function, BootLog row checks and 995-byte arguments pass.
- [CI workflow](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/.github/workflows/package.yml) now calls the existing complete GENI host runner with ASan/UBSan, in addition to the diagnostic tests. **CI and sanitizers have not run for this change.**
- Full BootLog host and full porting-record checks are not claimed. TOML parsing and `git diff --check` pass.

## USB evidence corrections

[Structured timeline](file:///C:/Users/L1872/.gemini/antigravity/brain/4cb2635b-ec82-4559-ad93-5fe3c83dba05/scratch/usb-audio-61f86bc-evidence.json) preserves event line numbers and both clocks.

- Retained msgbuf: 8 suspend events (#2..#9), 8 reset/connection/address events and 7 set-configuration events. Resets occur around 120.5–150.5 s and once at 943.0 s, not continuously at a fixed interval. A quiet log gap does not establish a healthy data session.
- Slot `t=0` starts at the log writer, not kernel uptime. Its absolute counter is approximately 16.908 s; align using each slot's timebase, not its relative timestamp. Mixed msgbuf lines can have an earlier line-start timestamp.
- `props=c` means configuration-string + AppleUSBCableType present, **not** controller/provider IOPowerManagement present.
- PM `ret=8` applies to the explicit cable PM call, while `on=1`, IRQ activity and actual enumeration prove another family startup path ran. It is not evidence that the hardware never powered on.
- `evcount=0` is a sampled pending-event count, not a cumulative count. It is not an enumeration failure criterion by itself.
- `smmu=0x40004` encodes **bank 4, slot 4** (`bank << 16 | slot`). `fsr=0x400` remains unexplained here; do not assign a fault meaning without the right architectural/vendor definition.
- `usb=2` diagnostics only sample; the deliberate role cycle is gated by `usb=3`, which is absent. No diagnostic-thread reset race has been established.

## Next qualification

First resolve the remaining NACK cause using evidenced clock-source/readback and board power information; do not bypass `setupAmps()`. A later full build must use `init_data=false`, pass the image checks, and obtain a separate explicit flash instruction. Require real DEVID/REVID, nonzero amps, audio service startup and user-confirmed volume/playback. USB needs sustained enumeration and working host communication, not just a momentary PnP device.
