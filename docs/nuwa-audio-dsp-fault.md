# Nuwa audio DSP, CS35L41 EINT fault step-down and headset/USB audio notes

Batch 16 audio adaptation on `batch16-audio` (base `d3d32ef`, isolated worktree
`work/UniXNU-nuwa-audio`). Host-verified only; device playback, acoustic response
and amplifier fault injection remain device work.

## Speaker fixed-point 48 kHz enhancement (`package/NuwaAudioDsp.h`)

- Pure integer Q30/Q8, no floating point, no allocation, no libc calls; safe for
  `-mgeneral-regs-only`.
- Band 0 is a 48 kHz second-order Butterworth high-pass at 95 Hz
  (`[1064341580, -2128683160, 1064341580, -2128600863, 1055023634]`, Q30), followed
  by the sheng balanced/dialogue voicing biquads, a complementary 220 Hz split,
  stereo-linked 2:1 dB compressor (5 ms attack / 150 ms release, reduction only,
  threshold normalized by `volume_gain_q24`), optional upper-band width 1.2 in
  mode 3, and a stereo-linked -1 dBFS peak limiter with about 100 ms release.
- Modes: 0 bypass (default, bit-exact when settled), 1 balanced, 2 dialogue, 3
  balanced + width. Mode changes crossfade over 480 frames (10 ms); a timeline
  jump resets history.
- Kernel wiring (`package/AudioProbe.cpp`): `submit()` runs the DSP on each 480
  frame period copied from the playback ring before the DSP buffer copy. The boot
  test tone bypasses processing. Boot argument `audio-eq=0..3` selects the mode;
  default is 0 (off). Invalid values stay 0. The board `kernel_args` list is not
  changed.
- HAL wiring (`hal/ShengAudioPlugIn.c`, `package/ShengAudioAbi.h`): the HAL writes
  its linear output gain to `volume_gain_q24` (Q24) for level-normalized dynamics.
  `reserved0` is now `effects_mode`, kept 0; the retired generic mode property is
  not re-enabled. Existing control-page offsets and the 4-channel speaker
  telemetry / 2-channel tap streams are unchanged. `ShengAudioControl` remains
  within the 256-byte route offset.

## CS35L41 EINT fault step-down (`package/NuwaCs35l41.h`, `NuwaCs35l41.c`)

- EINT1 mask `0x800281c0`: AMP_SHORT (bit 31), TEMP_ERR (17), TEMP_WARN (15),
  BST_SHORT (8), BST_DCM_UVP (7), BST_OVP (6).
- Hard faults stop output immediately. TEMP_WARN lowers `CS35_AMP_GAIN` by 2 dB
  from the 18 dB board gain to an 8 dB floor; another warning at the floor stops
  output. Eight consecutive clean 1-second health polls restore one 2 dB step
  (hysteresis).
- `cs35_gain_program()` emits one read-modify-write for `CS35_AMP_GAIN`
  (`0x6c04`, mask `0x3e0`, bits 9:5) and preserves all other bits.
- `AudioProbe.cpp` polls `readAmpStatus()` at the existing 10-period check and
  every 1000 ms while output is running. Step-down/recovery updates the gain,
  records `native_audio_stats[7]`/`[8]` and logs `[audio-fault] amp=... action=...`
  without adding a new BootLog row or ABI field. A fault stops the graph and
  powers down both amplifiers, blocks auto-restart until the HAL output request
  clears, and leaves the stepped-down gain intact. The CS35L41 core count, slots,
  boost settings and 4-channel telemetry remain the nuwa dual-amplifier path (no
  HALO firmware or 6-amplifier swap).

## AudioReach correction (`package/ShengAudioReach.c`)

- `RD_SH_MEM_EP_DATA_BUFFER_DONE_V2` words at payload offsets 20/24 are
  `timestamp_lsw/msw`, not a byte offset; `ar_parse()` now reports `offset = 0`
  so captured PCM always starts at buffer offset 0. This matches the newer sheng
  parser; the host test feeds non-zero timestamp words and checks `offset == 0`.
- `ar_parse()` rejects null input/answer pointers. Speaker/mic graph commands,
  PRM votes and token/layout encoding are unchanged.

## Headset / USB / BTAudioHAL notes

- **Bluetooth audio**: `board.toml` stages `BTAudioHALPlugin.driver`; this change
  does not add a Bluetooth route or codec firmware. Device qualification still
  needs pairing, A2DP playback and HFP/SCO capture evidence; QCA Type0 audio
  path is unverified. The built-in speaker output continues to be the
  only kernel-fed PCM path.
- **Wired headset**: nuwa has no 3.5 mm jack; WCD9385 headset detection/MBHC and
  headphone output routing are not implemented.
- **USB-C audio (UAC)**: no UAC route or HAL endpoint exists in `hal/ShengAudioPlugIn.c`,
  and the prelink roots include USB host/HID/mass-storage but no USB Audio class
  driver. USB audio requires a separate UAC driver/HAL endpoint and prelink
  budget decision; it is not a boot-argument toggle.
- **Microphone**: bottom WCD9385 AMIC1 route (MICBIAS1 2.75 V, ADC1, SoundWire
  Master DP2 CH1 lane 2, TX decimator 0) is unchanged and still host-covered by
  the existing audio checks; only the bottom mic is qualified.

## Host verification

- `python scripts/check-audio-mix.py --cc <c-compiler>` now runs the HAL mix test
  plus `check-audio-dsp-host.py`, `check-audioreach-host.py` and
  `check-cs35l43-host.py`.
- `package/tests/audio_dsp_host.c`: bypass bit-exactness, mode transitions,
  95 Hz HPF/Q30 spectral response, voicing response, M/S width, compressor law
  and stereo linking, -1 dBFS limiter, gain program read-modify-write, fault
  step-down/stop/recovery. `check-audio-dsp-host.py` also extracts the production
  `AudioProbe.cpp::readAmpStatus()` and executes it in C++17 and gnu++2b against
  substituted I2C programs.
- `package/tests/audioreach_host.c`: added non-zero timestamp READ_DONE offset
  check and null-argument rejection.
- Local host checks on Windows used GCC/G++ because `cc`/`clang` are absent;
  CI/macOS supplies `clang`/`clang++` and sanitizers where supported.

## Device / vendor dependencies and suggested porting updates

Device-only: `audio-eq=1..3` A/B listening and sweeps (must stay opt-in until
verified), limiter/EQ effect on real speakers, amplifier EINT/thermal behavior
under load, and long-duration playback / mic capture. Vendor firmware (ADSP,
WCD9385 SoundWire, CS35L41 init values) is unchanged.

Porting record and build wiring (applied): the `audio` area paths and Batch 16
findings/evidence cover `package/NuwaAudioDsp.h`, `package/NuwaCs35l41.h`,
`package/ShengAudioReach.c`, `package/tests/audio_dsp_host.c`,
`package/tests/audioreach_host.c`, `scripts/check-audio-dsp-host.py`,
`scripts/check-audioreach-host.py`, `scripts/check-cs35l43-host.py` and this
document; the `diagnostics` area paths/findings cover the new pre-push gate and
the `packaging` area finding records the build-report source manifest update.
`scripts/build-nuwa-legacy-display-27.py` now hashes `NuwaAudioDsp.h` and
`NuwaCs35l41.h`, and `scripts/pre-push-check.py` step 5 runs
`scripts/check-audio-dsp-host.py`.
