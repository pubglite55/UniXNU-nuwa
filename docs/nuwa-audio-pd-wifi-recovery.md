# Nuwa audio process and Wi-Fi association candidate

## Scope and evidence

Baseline: `95e9c9d`, iOS 18.6.2 / 22G100, Xiaomi 13 Pro (`nuwa`).
The user reports working volume UI/buttons but silent speakers, and failure to join
Wi-Fi. No current SHLOG proves the failure stage. These are implementation candidates,
not a claim of successful hardware repair.

Reference: `Mrioosts/UniXNU-fuxi` `0c2e66b0496a19db7b50f8a013cb9d126846623c`.
Its normal FastRPC static `audiopd` initialization was absent from the nuwa source.
AudioReach source is identical after newline normalization. Host-generated CS35L41
power-up/down/status programs also match; board wiring and the first-ID retry remain
unchanged. No 24A446 binary offsets, security overrides or root-key logic are copied.

## Audio changes

- `NuwaAudioPd.h` encodes the 40-byte FastRPC request, three argument descriptors,
  and the static `audiopd` name; validates the response context and actual return value.
- A checked 4 KiB page at offset `0x6000` of the existing retained 64 KiB audio DMA
  buffer is used. Playback occupies `[0, 0x3c00)` and capture starts at `0x8000`.
  Compile-time and runtime checks prevent overlap. No additional hardcoded physical
  page or claim over occupied memory is introduced; the existing buffer reservation
  remains a hardware prerequisite. The page is retained even after a timeout.
- The firmware-managed compute streams use the existing checked mapping planner;
  conflicting mappings, write failures and missing clocks/transport are not ignored.
- If `adsp_apps` is already open, initialization uses that existing path. Otherwise,
  register `fastrpcglink-apps-dsp`, wait at most 60 s for the channel, then wait at
  most 10 s for the matching reply. A nonzero reply remains an error.
- Publish the nuwa shared audio service after all control/ring pages are initialized,
  before the long hardware bring-up. Start/Stop requests are recorded and consumed
  when serving begins; failed initialization rejects new requests. The output-ready
  bit is still set only after amplifier and DSP graph initialization succeeds.
- A request sequence interrupts an idle receive wait without interrupting actual
  DSP command waits. No unconditional StartOutput success or fake PCM is added.
- CS35L41 error and PLL masks replace the CS35L43 diagnostic mask in the nuwa branch.
  No change to amplifier gain, reset drive, I2C timing, output graph or volume UI.

### Diagnostic stages

`[audio-pd]` includes stage, channel up, RX, send result, actual DSP result, ignored
responses, stream mask, retained page address and elapsed time. Main audio `st=-49`
means the PD setup failed; `st=-51` still means channel/framework readiness failure.

| PD stage | Meaning |
|---|---|
| 1 / 2 / 3 / 4 | begin / wait channel / map page / request sent |
| 5 / 6 | matching successful reply / existing audio channel already open |
| -1 / -2 / -3 | invalid buffer window / channel unavailable / channel timeout |
| -4 / -5 | mapping lock not ready / stream mapping refused or readback failed |
| -6 / -7 / -8 | allocation / encoding / send failed |
| -9 / -10 / -11 | channel closed / reply timeout / DSP returned failure |

## Wi-Fi changes

- Repeated power-ON no longer calls `nw_wifi_power()` while the radio is already on.
  That lower API clears the station and pending control request even for unchanged
  input; the old wrapper could therefore cancel AUTH/KEYS/UP on a duplicate ON.
  A lower OFF state still triggers a real enable; genuine OFF transitions still run.
- Preserve the request's authentication type metadata; clear it when disconnected,
  and restore previous metadata only after a real authorized automatic reconnect.
- Report AUTH during an accepted pending join, without synthesizing link success.
- A link-loss callback during a pending join posts its association failure once.
  Nonpending duplicate failure completion no longer overwrites a visible result.
- Require `NW_STA_UP` for successful completion exactly as before. Passwords,
  security negotiation, channel tables and regulatory policy are unchanged.
- Add `log-wifi=1`; normal/debug boot arguments are 941/967 bytes (<1000).

## Verification

Commands in the device repository:

```text
python scripts/check-nuwa-audio-pd.py --work-dir OUT --cc clang --cxx clang++
python scripts/check-wifi-association.py --work-dir OUT --cxx clang++
python scripts/check-nuwa-audio-clock.py --work-dir OUT --cc clang --cxx clang++
```

The audio tests compile extracted production transport, shared memory/request APIs
and receive-wait functions in C++17 and gnu++2b, substituting time/GLINK/MMIO only.
They cover success, channel/reply timeout, mapping/allocation/send failures, actual
nonzero response, wrong context, unaligned response, page guards, and startup state.
The Wi-Fi tests execute production request/callback code with a fake station; they
cover duplicate ON, both request layouts, metadata, interruption, reconnect and
unauthorized callbacks. macOS CI retains ASan/UBSan for the association suite.
Windows validation without sanitizer runtimes is explicitly reported as such.

Existing GENI, first-ID retry, actual I2C setup, diagnostic snapshots, SMMU/touch and
USB ABI gates must remain green. The full Apple kernel build and zero-stub prelink
remain mandatory. Commit with `[skip ci]`, dispatch once on `macos-15` ARM64, retain
architecture-separated minimal caches and preserve the existing Data seed.

Only actual playback, scan/join, DHCP and traffic tests qualify hardware success.
Do not infer sound from volume UI, a completed build, or a successful service call.
