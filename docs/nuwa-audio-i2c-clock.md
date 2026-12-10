# nuwa audio I2C clock contract

## Candidate and evidence

The nuwa audio path now checks and sets a 19.2 MHz source with a documented 400 kHz GENI timing profile, instead of accepting any enabled/nonzero boot-loader clock settings. This is a **candidate for the first-transfer NACK**, not a claim of successful amplifier communication.

- [61f86bc AudioProbe](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/package/AudioProbe.cpp) previously selected a 19.2 MHz DFS level only if CLK_CFG was disabled or SCL_COUNTERS was zero. A nonzero but wrong source or timing skipped that configuration entirely.
- Captured iOS timing was `CLK_CFG=0x21`, `SCL_COUNTERS=0x502c16` (5/11/22). No CLK_SEL/DFS source record existed. These values alone do not prove the actual bus frequency.
- [Linux v6.12 reference:129-182](file:///C:/Users/L1872/.gemini/antigravity/brain/4cb2635b-ec82-4559-ad93-5fe3c83dba05/scratch/i2c-qcom-geni.c#L129-L182) defines 400 kHz at 19.2 MHz as divider 2, high 5, low 12, cycle 24. Firmware overhead means the previous counts alone cannot establish an exact overspeed.
- Read-only recovery capture on the same nuwa reports `880000.i2c: Bus frequency is set to 400000Hz`. Unlike mainline's missing-property default of 100 kHz, this vendor driver uses 400 kHz. We therefore retain the 400 kHz target.
- Recovery has I2C nodes 2-0040 and 2-0042, but neither is bound to an amplifier driver and no soundcard exists. This is **not** evidence of ACK/identity/audio success. Clock/regulator/GPIO debug summaries are absent; an attempted module attribute read was denied and was not bypassed. No debugfs mounting, memory-device access, driver binding or I2C probing was performed.

## Implementation

[NuwaAudioI2cClock.h](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/package/NuwaAudioI2cClock.h) is header-only and used only by `NUWA_AUDIO_CS35L41` in the actual `setupBus()`.

1. Require I2C firmware, available FIFO interface and inactive main/secondary engines before writes.
2. If DFS is enabled, retain a selected 19.2 MHz entry or locate one in the existing table. Do not assume level zero or rewrite the table.
3. If DFS is disabled, require the current RCG CFG/M/N to describe 19.2 MHz; do not retune GCC.
4. Preserve the existing cold-engine setup. Configure the private SE with `CLK_CFG=0x21`, `SCL_COUNTERS=0x503018`, then check selector/divider/timing readback and inactivity before `geni_i2c_prepare()`.
5. Publish a one-time 16-word snapshot. `[audio-i2c-clock]` records result, before/after registers, DFSR, selected level, table-derived source Hz, CFG/M/N and activity. This is configuration/readback evidence, **not a measured waveform**.

Result codes: 0 configured, 1 wrong protocol or unavailable FIFO, 2 busy, 3 no validated 19.2 MHz source, 4 readback/activity mismatch. Failure returns through audio stage `-31` without attempting amplifier transfers. `level=ffffffff` denotes non-DFS mode (or no selection on failure).

The service deliberately already owns the exported `native_audio_clock[4]` ABI for AudioHAL IPC. Reusing that symbol name for I2C diagnostics with a different element type/count produced the five compiler errors observed in CI run 48478203129. The I2C array is now named `native_audio_i2c_clock[16]`, and its log row is `[audio-i2c-clock]`; the existing four-word Audio Service symbol and its legacy `[audio-clock]` row are unchanged.

The clock checker verifies both declarations coexist and confirms the former conflicting `uint32_t[16]` / `uint64_t[4]` declaration pair is rejected by the compiler. Production `setupBus()` tests cover nuwa and legacy branches at C++17/gnu++2b; all local gates pass after the rename. CI 48478203129 obtained a runner and passed the package's initial three host-test steps, then failed during `archive-07-build-sheng-source-storage`. Its archived compiler output omitted the individual error text, but the duplicate/conflicting symbol ABI was present in the submitted source and is independently reproduced by the negative compile test. No XNU image was emitted.


## Tests and qualification

[NuwaAudioI2cClockTests.c](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/package/NuwaAudioI2cClockTests.c) covers stale nonzero settings, source selection, non-DFS fallback, protocol/busy rejection before any write, cold setup and injected write failures.

[check-nuwa-audio-clock.py](file:///C:/Users/L1872/Desktop/nuwa%20ios/work/UniXNU-nuwa/scripts/check-nuwa-audio-clock.py) extracts and compiles the **actual** production `setupBus()` for both nuwa and legacy paths under C++17 and gnu++2b with `-Werror`. It also checks the actual BootLog row at maximum field widths and its audio log group. The previous production function fails the new register-configuration assertion; the new one passes. The new header is in the build-report source hash list, and the check is in package CI.

All previous GENI (3270 checks), per-amplifier diagnostics, USB SMMU/UCSI/PM, TouchBoard, XDCI discriminator and 995-byte argument gates remain required. Local model success does not qualify hardware. On-device acceptance requires clock result 0, true amplifier IDs, nonzero `amps`, service startup and user-confirmed volume/audio. If NACK remains with validated clock readback, inspect the first-failure records and obtain board-level supply/electrical evidence rather than modifying unknown rails.

Recovery evidence: [capture report](file:///C:/Users/L1872/.gemini/antigravity/brain/4cb2635b-ec82-4559-ad93-5fe3c83dba05/scratch/recovery-hardware-audit/report.json). Its `passed` records completion of the collection and `/data`-unmounted checks, not availability of every optional source; per-command failures remain explicit.
