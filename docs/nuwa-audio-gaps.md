# Nuwa (SM8550) Batch 18 audio gaps: host-testable scaffolds

Host-verified scaffolds only; no device flashing, no CI dispatch, no push.
Worktree `work/UniXNU-nuwa-audio-gaps`, branch `batch18-audio-gaps`, base
`2498790` (Batch 16/17 mainline). Defaults preserve the existing production
audio paths and ABI (`ShengAudioAbi.h` unchanged, 4-channel speaker telemetry
and 2-channel tap unchanged, `kernel_args` 976/1000 B unchanged).

## 1. Microphone route and opt-in `audio-mic` (`NuwaMicRoute.h`, `NuwaWcd938xMic.h`)

Boot argument `audio-mic` (opt-in, parsed in `sheng_audio_probe()`):

| `audio-mic` | Route | Channels / mask | Notes |
|---:|---|---|---|
| `0` (default) | AMIC1 / ADC1 mono | 1ch, mask `0x1` | Byte-compatible existing production path (`AudioProbe.cpp` AMIC1 block and capture graph unchanged) |
| `1` | AMIC5 / ADC4 mono diagnostic | 1ch, mask `0x1` | Host contract only; hardware mapping unverified |
| `2` | AMIC1 + AMIC5 dual capture | 2ch, mask `0x3` | Host contract only; 2ch interleaved graph/diagnostics; HAL input ring remains mono and copies channel 0 (AMIC1) without synthesis |
| other / invalid | falls back to `0` | 1ch, mask `0x1` | Sanitized via `nuwa_mic_mode_sanitize()` |

Hardware evidence used:

- DTS overlay `nuwa-audio-mtp.dtsi`: generic AMIC1-5 / MIC BIAS1-4 routing,
  `wcd938x-codec` micbias 2750 mV, BOB1 `cdc-vdd-mic-bias` 3.296-3.96 V, reset
  GPIO108, TX slave `0x0D:0x1170223`; DMIC GPIOs disabled; WSA/WSA2 disabled.
- Vendor `mixer_paths_kalama_mtp.xml`: `amic1` (ADC1, TX DEC2/SWR_MIC4,
  `SWRM_TX2_CH1`, gain 8), `amic5` (ADC4 INP5, TX DEC3/SWR_MIC9,
  `SWRM_TX3_CH2`, gain 8), `handset-dmic-endfire` enables AMIC1+AMIC5,
  `speaker-mic`/`camcorder-main-mic` enables AMIC5 only, `headset-mic` enables
  AMIC2 (not implemented). AMIC3/AMIC4 have no enabled vendor path.
- Linux `wcd938x.h` register offsets/masks used by `NuwaWcd938xMic.h`:
  `MICBIAS4 0x3026` (`0x23` = 2.75 V, enable `0x40`), `ANA_TX_CH4 0x3011`,
  `CDC_TX_ANA_MODE_2_3 0x3411` bits 7:4 (TXD3 mode 3), `DIG_CLK_CTL 0x3409`
  bit 7 (`TXD3_CLK_EN`), `AMIC_CTL 0x345a` bit 3 (AMIC5 select), `ANA_TX_CH4`
  HPF4 init bit 5 (`0x20`).
- Unverified scaffold assumptions: SoundWire slave/master channel assignment
  for AMIC5 uses channel 2 (second bit) based on the vendor `SWRM_TX3_CH2` hint
  and TX decimator 1 enable (`0x104` mask `0x3`) for dual mode. These values
  are not hardware-qualified; do not treat host checks as device evidence.

Mode 0 execution keeps the original inline AMIC1 sequence and capture graph
format `{48000, 16, 1}` / channel mask `1`; modes 1/2 reuse the same codec
startup and graph flow but build the codec steps from `nuwa_wcd938x_mic_plan()`.
Capture period size is `nuwa_mic_period_bytes(mode, 480)` (960 B mono, 1920 B
dual) within the second half of the DSP buffer (`kCapOffset = 32 KiB`, 8 slots
× 1920 B = 15360 B <= 32 KiB; static assertion added). The mono HAL ring takes
channel 0 for 2ch captures; returned offsets are aligned down to whole
interleaved frames (`nuwa_mic_align_offset`: 2 B mono, 4 B stereo) so a DSP
offset cannot select the wrong channel; diagnostics count all returned channel
samples.

## 2. CS35L41 speaker / top-only handset scaffold (`NuwaAmpRoute.h`)

- Route `0` (default, `NUWA_AMP_ROUTE_DEFAULT`): existing stereo pair — bottom
  amp 0 at I2C `0x40` (slot 1, reset GPIO183) and top amp 1 at `0x42` (slot 0,
  reset GPIO182), both 18 dB, internal DSP bypassed, no fast-switch firmware.
- Route `1` (`NUWA_AMP_ROUTE_TOP_HANDSET`): host-only scaffold for the top
  amp (`0x42`/T, slot 0) as handset/earpiece. It powers only amp 1 and powers
  down amp 0, caps gain at 12 dB (below the 18 dB speaker default), and records
  that activation requires both explicit opt-in and a CS35L41 DSP firmware
  loader for `T-handset.txt` (vendor `handset` path uses T-only, ASP RX1,
  PCM gain 5; the kernel currently bypasses the CS35L41 DSP). It is NOT wired
  into production `AudioProbe.cpp` and cannot activate by default.
- `NuwaCs35l41.c` fault state is reused: `nuwa_amp_route_fault_init()` clamps
  the recovery ceiling to the route gain cap (12 dB top handset / 18 dB stereo)
  and `cs35_gain_program()` remains the single RMW step for `CS35_AMP_GAIN`.

## 3. Host-only USB-C analog headset / FSA4480 / MBHC / HPH scaffold (`NuwaHeadsetCore.h`)

Pure C state machine, default `opts = 0` (blocked): emits no I2C probe, no
GPIO7 level change and no RX macro/codec action. `AudioProbe.cpp` does not
include or call it. All four capability bits (`ENABLED | FSA_PROBE | GPIO7 |
RX_MACRO`) must be explicitly set before any action is generated.

Register/timing contract (placeholders to verify on hardware; not silicon
claims):

- FSA4480 at `i2c@988000` (`0x00988000`), 7-bit address `0x42` (write `0x84`,
  read `0x85`), DT node `fsa4480@42` under `qupv3_i2c_geni_se@9c0000`.
- SBU UART/audio select GPIO7 (`sbu_uart_en`): active high (`1`) for audio,
  idle low (`0`); shared with debug SBU UART.
- WCD938x HPHL/HPHR/AUX and headset mic AMIC2/ADC2 (vendor `headphones` path:
  RX_MACRO RX0/RX1 -> CLSH_DSM_OUT -> HPHL/HPHR RDAC, HPHL/HPHR volume 20,
  LOHIFI/CLS_AB; vendor `headset-mic`: AMIC2/ADC2/MBHC `SWRM_TX1_CH3`).
- No 3.5 mm jack; USB-C analog audio hardware presence is declared
  (`qcom,msm-mbhc-usbc-audio-supported = <1>`) but unverified. RX SoundWire
  is shared with PM8550B haptics (`swr_haptics@f0170220`).
- Timing constants: insert debounce 150 ms, remove debounce 200 ms, FSA probe
  20 ms, switch settle 10 ms, RX power-down 20 ms, MBHC poll 100 ms, error
  retry 500 ms.
- State transitions: blocked -> detached -> probing -> debounce-insert ->
  switching -> present-headphone/present-headset; remove goes through
  debounce-remove then safe teardown (codec/HPH/RX off, FSA off, GPIO7 idle
  low); a remove during switching tears down immediately and still requests the
  full 200 ms remove debounce delay; FSA/RX errors while present force safe
  teardown and enter error state.
- Placeholder FSA registers in the scaffold: device ID `0x00` (`0x01`),
  switch `0x05` (off `0x00`, headphone `0x01`, headset `0x03`), enable `0x06`
  (off `0x00`, on `0x01`). These are contract placeholders; verify against the
  FSA4480 datasheet before enabling.

## 4. Vendor blobs / calibration status

Upstream vendor pin `d4757fe96ab3d3008a52902af4e998d1d11e2037` contains
`Forte_acdb_cal.acdb` (2,743,250 B), `Forte_workspaceFileXml.qwsp` (833,280 B),
CS35L41 `spk-cali`/`spk-prot` `.wmfw`/`.bin`, `T/B-handset/music/handfree`
delta files, `capi_cirrus_sp.so` and `radio/dsp.img` (64 MiB). There is no
iOS/kernel ACDB or CS35L41 firmware loader in this tree; these files are not
loaded, converted, or claimed as effective. `T-handset.txt` is 384 B and is
recorded only as the fast-switch contract for the top amp scaffold.

## 5. BTAudioHAL / Bluetooth / USB-C UAC

- **BTAudioHAL**: `board.toml` stages `BTAudioHALPlugin.driver` from the
  22G100 mount and hashes it; this change adds no kernel BT route. Device
  validation remains pairing, A2DP playback, HFP/SCO capture and `bluetoothd`
  / `BTAudioHALPlugin` / `audiomxd` log collection.
- **USB-C digital UAC**: no UAC route/endpoint exists; vendor resourcemanager
  uses `USB_AUDIO-RX/TX` (Android HAL backend), while the prelink roots have no
  USB Audio class kext. Requires a separate driver/HAL endpoint and prelink
  budget decision.

## 6. Host tests and verification

- New `scripts/check-nuwa-audio-gaps-host.py --cc <cc> --cxx <cxx>` builds and
  runs `package/tests/nuwa_mic_route_host.c`,
  `package/tests/nuwa_amp_route_host.c` and
  `package/tests/nuwa_headset_host.c` as C11 and C++17 with C-linkage objects
  (`ShengGpr.c`, `ShengAudioReach.c`, `NuwaCs35l41.c`), plus static checks that
  default mic mode is 0, default amp route is stereo, the host-only headset
  scaffold is not referenced by `AudioProbe.cpp`, and the production AMIC1
  path markers remain. Wired into `scripts/pre-push-check.py` step 5.
- `package/tests/audioreach_host.c` extended with 2-channel
  `ar_config_mic_device` (`channel_mask=3`) and `ar_config_capture_stream`
  assertions (`212` checks total).
- Existing audio checks remain green: `check-audio-dsp-host.py`,
  `check-audio-mix.py`, `check-audio-init-flow.py`, `check-nuwa-audio-pd.py`,
  `check-nuwa-audio-clock.py`, `check-audioreach-host.py`,
  `check-cs35l43-host.py`.
- `scripts/build-nuwa-legacy-display-27.py` source manifest includes the new
  audio headers and test file; no new C translation unit is linked into the
  kernel archive.

## 7. Device verification steps (pending; no flash performed)

1. Baseline boot with `audio=5 log-audio=1` and no `audio-mic`: verify
   `native_mic_stats`/`native_mic_capture` and existing speaker/4ch telemetry
   are unchanged.
2. Opt-in `audio-mic=1` and `audio-mic=2`: verify WCD9385 attach, capture
   graph acceptance, `native_mic_capture` peak/mean/nonzero and per-channel
   signals (speak/1 kHz near top vs bottom mic), no pops or codec reset.
   Confirm AMIC5 physical location and polarity before any HAL change.
3. Speaker regression: default stereo playback, `[audio-fault]` EINT
   step-down/stop/recovery; only if a future firmware loader exists, test
   top-only handset route with low-level 1 kHz sweep and thermal monitoring.
4. Headset scaffold remains disabled in production; if a future diagnostic
   selector is added, first verify no new I2C/GPIO7 activity when disabled,
   then USB-C analog insert/remove, SBU UART coexistence, charging, haptics,
   speaker playback and RX SWR sharing. If hardware is absent, record blocked.
5. Bluetooth: verify `BTAudioHALPlugin.driver` staging and device A2DP/HFP-SCO
   logs; do not add kernel routes without evidence.
