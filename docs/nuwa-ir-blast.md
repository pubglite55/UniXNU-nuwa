# Nuwa (Xiaomi 13 Pro, SM8550) IR blaster — pure-kernel GENI SPI + encoder

Batch 17 hardware adaptation. No vendor blob, no GPI DMA channel, no device-side
action was taken in this worktree; host tests and reference inspection only.

## Hardware facts (from device tree / Linux SM8550 references)

| Item | Value | Source |
| --- | --- | --- |
| SPI serial engine | `spi@884000`, 0x4000 bytes | `.tmp/camera-phase2/upstream/lineage-devicetrees/qcom/kalama-qupv3.dtsi:654` |
| QUPv3_2 wrapper | `qcom,qupv3_2_geni_se@8c0000`, 0x2000 bytes (`QUPV3_HW_VER_REG` +0x4) | `kalama-qupv3.dtsi:519` |
| Interrupt | `GIC_SPI 583` level high -> XNU vector 615 (kept masked in polled mode) | `kalama-qupv3.dtsi:660` |
| SE clock branch | `GCC_QUPV3_WRAP2_S1_CLK` (halt `0x1e13c`, enable `0x52010` bit 5) | `gcc-sm8550.c:2387` |
| QUPv3_2 votes | `0x52010` bits 0/1/2/3/5 = core, s_ahb, m_ahb, core_2x, s1; halts `0x233d4/0x233d0/0x233cc/0x23004/0x1e13c` | `gcc-sm8550.c:2343-2404,2543-2570` |
| SE RCG | `gcc_qupv3_wrap2_s1_clk_src`, `cmd_rcgr=0x1e148`, DFS 16-bit MND, 5-bit HID; 19.2 MHz from BI_TCXO (`P_BI_TCXO=0`) is in `ftbl_gcc_qupv3_wrap1_s0_clk_src` | `gcc-sm8550.c:145,678,875` |
| Pins | GPIO60..63 = `qup2_se1` (TLMM function index 1), drive-strength 6 mA, bias-disable | `kalama-pinctrl.dtsi:1518-1585`, `pinctrl-sm8550.c:1558-1561` |
| Board node | `&qupv3_se9_spi { ir-spi@0 { compatible = "ir-spi"; reg = <0>; spi-max-frequency = <19200000>; }; }` | `.tmp/camera-phase2/upstream/lineage-devicetrees/qcom/xiaomi-sm8550-common.dtsi:68-76` |

Notes:

- The vendor DTS compatible is `"ir-spi"` (Linux's mainline `drivers/media/rc/ir-spi.c`
  matches `"ir-spi-led"`). This driver is a direct kernel driver and does not parse DT.
- `qupv3_se9_i2c`/`i3c0` share base `0x884000` in `kalama-qupv3.dtsi:607,630` but are
  disabled; only `&qupv3_se9_spi` is enabled by the Xiaomi common DTSI.
- `nuwa` currently has no `KeyboardProbe.cpp` in the 22G100 archive (its I2C setup on
  the same SE was only gated by `keyboard=1`), so `qup2_se1` is unused before this driver.
- `gcc_qupv3_wrap2_s1_clk_src` is DFS-managed (`DEFINE_RCG_DFS` in `gcc-sm8550.c:3294`).
  The driver checks `SE_CMD_DFSR` (0x14) bit 0: with DFS enabled it scans the
  hardware DFS table (`nuwa_ir_choose_rcg_source()` in `NuwaIrCore.h`, same
  `tb_src_hz()`/`tb_dfs_level_hz()` math) for a 19.2 MHz level and writes that
  level index to `SE_GENI_CLK_SEL` (0x7c); if no exact 19.2 MHz level exists it
  falls back to the valid level with the closest actual carrier (e.g. 600 MHz
  GPLL0 main / 987 -> 37.993 kHz at 38 kHz). With DFS disabled it reads the
  direct RCG CFG/M/N registers (+0x4/+0x8/+0xc) and uses that source rate
  (`SE_GENI_CLK_SEL=0`), rather than trusting a stale DFS table.

## Software layout

- `drivers/QcomGeniSpi/` — ported verbatim from pinned `UniXNU/QcomGeniSpi`
  `eac47baefe6a5d2368a70351e6ad1b6361bedbe2` (`GeniSpi.c`, `GeniSpi.h`,
  `Test/geni-spi.c`, `LICENSE`); only `README.md` was added. FIFO PIO mode is used
  (`poll_only=1`, `SE_IRQ_EN=0`, `allow_fifo_disabled=1` for the Linux FIFO fallback
  when firmware sets `FIFO_IF_DISABLE`; no GPI DMA path).
- `package/NuwaIrCore.h` — freestanding C11 encoder/parser:
  - Linux `ir-spi` rule: 1 carrier period = 16 SPI bits, requested SPI speed =
    `carrier_hz * 16`. On 19.2 MHz SE clock: `div = ceil(19.2e6 / (carrier*16))`;
    for 38 kHz `div=32` -> 600 kHz -> **37.5 kHz actual carrier** (-1.3%).
    For 40 kHz `div=30` -> 640 kHz -> 40.0 kHz exact.
  - Duty: `bits = duty*15/100`, `pulse = GENMASK(bits,0)`, `space = 0`
    (50% -> `0x00ff`/`0x0000`). Words are packed low-byte-first, matching Linux
    `u16 tx_buf` memory order on arm64; GENI SPI sends 8-bit words MSB-first (`0x00ff`
    -> bytes `0xff,0x00` -> on then off).
  - Duration to carrier words: `DIV_ROUND_CLOSEST(us * carrier_hz, 1e6)`.
  - NEC: 9 ms mark, 4.5 ms space, 32 bits LSB-first (`address, ~address, command,
    ~command`), 560 us mark + 560/1690 us space, 560 us trailing mark (67 durations);
    repeat = 9 ms / 2250 us / 560 us. Raw pulse lists up to 256 durations.
    Every request (`nec`/`repeat`/`raw`/`burst`) is validated before enqueue with
    `nuwa_ir_request_words()`/`nuwa_ir_request_fits()` against the current carrier's
    4096-word / 8192-byte cap; over-cap requests are rejected, never clamped
    (`EINVAL` from sysctl, `-22` from the C API, and the last `kern.nuwa_ir` string
    is left unchanged). Maximum single burst at the cap: 4096 words = 107.8 ms at
    38 kHz, 102.4 ms at 40 kHz, 68.3 ms at 60 kHz, 204.8 ms at 20 kHz. Thus
    `burst 100000` fits at 38/40 kHz (3800/4000 words) but is rejected at 60 kHz
    (6000 words), and `burst 200000` is rejected at 38 kHz (7600 words). NEC frames
    always contain 16 one-bits and 16 zero-bits, so they are 2566 words at 38 kHz
    and 4092 words at 60 kHz and fit at every allowed carrier. `raw` input via the
    sysctl is additionally limited by the 1023-character sysctl string
    (`NUWA_IR_CMD_MAX` = 1024): 256 durations fit only with short values; use the C
    API `nuwa_ir_send_raw()` for arbitrary 256-entry lists.
- `package/NuwaIrProbe.cpp` — kernel probe/thread (20 s init delay), board pins/GCC
  clocks/DFS scan, `geni_spi_init/setup/set_clock/transfer`, dynamic 8 KiB word and
  byte buffers (`IOMalloc`), sysctls and `native_ir_stats[16]` telemetry. Exports
  `nuwa_ir_probe()`, `nuwa_ir_available()`, `nuwa_ir_send_nec()`,
  `nuwa_ir_send_raw()`, `nuwa_ir_burst()`, `nuwa_ir_send_command()`, `nuwa_ir_row()`.
  `nuwa_ir_probe()` claims start with an atomic compare-exchange and resets the
  claim on thread-start or init failure; `enqueueRequest()` validates the clock plan
  and 4096-word cap under `gLock` using the current carrier; every `transmit()`
  failure (clock plan, encode/pack, `geni_spi_set_clock`, `geni_spi_transfer`)
  increments `err`, writes `native_ir_stats[15]`, refreshes stats and logs the first
  8 failures; init failure frees buffers, unmaps windows, rolls back the QUPv3_2
  wrap2 vote bits (GPLL0's shared enable bit stays on), frees `gLock` and resets the
  atomic start flag. The 20 s delay runs after haptics (18 s) and 1 s before flash
  (21 s).
- Boot wiring: `package/LegacyDisplayProbe.cpp` weak-imports `nuwa_ir_probe()` and
  calls it after `nuwa_camera_probe()`; `package/BootLog.c` weak-imports
  `nuwa_ir_row()` and emits the `[ir]` row even on init failure (`fail()` now
  snapshots `native_ir_stats` before cleanup, and includes `src=`/`dfs=`). The
  auto boot-test args `nuwa-ir=3 nuwa-nfc=2` are appended to
  `package/BootWatchdogPolicy.c` `PE_builtin_boot_args` (0 command-line bytes;
  `kernel_args` stays 976/1000 B; the builtin string is 477 B < 1024 B).
  `porting.toml` adds the `ir` structured area and Batch 17 findings for
  display/packaging/diagnostics.
- `scripts/build-nuwa-legacy-display-27.py` — compiles `GeniSpi.c` and `NuwaIrProbe.cpp`,
  adds them to the late archive and `sources` hash list, requires `_nuwa_ir_probe`.
- `package/tests/nuwa_ir_host.c` — 52281-check host suite: board/clock plan, RCG
  source/DFS selection (exact 19.2 MHz, nonzero level, no-19.2-MHz closest-carrier
  fallback, DFS-disabled direct CFG/M/N, invalid inputs), duty words,
  NEC bit layout, raw/encode limits, parser, request builder, pre-enqueue word-count
  and fits checks (`nuwa_ir_request_words`/`nuwa_ir_request_fits` for every kind,
  carrier and boundary including 4096/4097-word bursts and NEC at 60 kHz), and a GENI
  SPI TX FIFO model through the real `GeniSpi.c` (full NEC frame, 100 ms burst and
  exact 4096-word/8192-byte burst byte-exact, `FIFO_IF_DISABLE` fallback, error
  propagation).
- `scripts/check-geni-spi-host.py`, `scripts/check-nuwa-ir-host.py` — standalone host
  runners (auto-detect `cc`/`clang`/`gcc`, retry without ASan/UBSan when the toolchain
  lacks sanitizer runtimes, e.g. MinGW). Also wired into `scripts/pre-push-check.py`.

### Remaining shared-file suggestion (not applied: `package.yml`)

`package/LegacyDisplayProbe.cpp`, `package/BootLog.c` and `porting.toml` are wired in
this branch. `.github/workflows/package.yml` is still left to the integrator; add the
two host suites after the I2C gate:

```diff
--- a/.github/workflows/package.yml
+++ b/.github/workflows/package.yml
@@ -105,6 +105,8 @@
         run: |
           python3 ../scripts/check-geni-i2c-host.py
+          python3 ../scripts/check-geni-spi-host.py
+          python3 ../scripts/check-nuwa-ir-host.py
           python3 ../scripts/check-nuwa-audio-clock.py --work-dir "$RUNNER_TEMP/nuwa-audio-clock" --cc clang --cxx clang++
```

## Runtime control

`kern.nuwa_ir` (string, read/write; write queues a transmission to the `nuwa-ir` thread):

| Command | Effect |
| --- | --- |
| `off` | No-op (line returns idle low after the previous SPI transfer) |
| `nec <addr> <cmd>` | Standard NEC frame, decimal or `0x` hex, each `0..255` |
| `repeat` | NEC repeat frame (9 ms / 2250 us / 560 us) |
| `raw <us> <us> ...` | Alternating mark/space durations in us, `1..1000000`, at most 256 |
| `burst <us>` | Continuous carrier burst for `us` microseconds (e.g. `100000` = 100 ms); rejected if the encoded word count exceeds 4096 at the current carrier |

- `kern.nuwa_ir_carrier` (int, default 38000, range 20000..60000 Hz)
- `kern.nuwa_ir_duty` (int, default 50, range 1..100 %)
- Boot args: `nuwa-ir=0` disables; `nuwa-ir=1` (default) probe + sysctls; `nuwa-ir=2`
  sends NEC `0x00/0x00` after init; `nuwa-ir=3` sends a 100 ms 38 kHz burst after init.
  The next-build auto-test appends `nuwa-ir=3 nuwa-nfc=2` to
  `PE_builtin_boot_args` (`package/BootWatchdogPolicy.c`) so no userspace sysctl or
  shell tool is needed; command-line args still win (`nuwa-ir=0 nuwa-nfc=0`).
  `board.toml` `kernel_args` is unchanged at 976/1000 B.

### Boot auto-test budget (why `PE_builtin_boot_args`, not `kernel_args`)

`board.toml` default `kernel_args` has 24 B headroom (976 -> 1000 B). Adding
`nuwa-ir=3` (9 B) + `nuwa-nfc=2` (10 B) + 2 spaces adds 21 B:
- default: 976 + 21 = **997 B** (< 1000)
- default + `install.confirm_args=["data-reset=1"]`: 989 + 21 = **1010 B** (FAIL)
- `xnu-usb-debug`: 973 + 21 = **994 B** (< 1000)
- `xnu-ids`: 987 + 21 = **1008 B** (FAIL)
- iOS 27 override: 971 + 21 = **992 B**, +confirm 984 + 21 = **1005 B** (FAIL),
  `/xnu-usb-debug` 974 + 21 = **995 B**.

Moving `disable-watchdogd=1` (19 B + space = 20 B) out of `kernel_args` would make
all entries fit, but it changes tested board budgets and hard-coded
`scripts/check-board-overrides.py` sizes. `PE_parse_boot_argn()` has a builtin-args
fallback (`patches/xnu-11417/zzzz-sheng-ipados27-bringup.patch`), and the builtin
string is only 477 B (< 1024 B), so `PE_builtin_boot_args` gives 0 command-line bytes
and applies to every boot entry while keeping command-line override semantics.

### NFC boot-test gate fix

The stock nuwa ABL DTB (and the 212e711 `boot.img` DTB, which only adds
`/reserved-memory/splash_region`) has `/soc@0/geniqup@ac0000/i2c@a80000`
(`compatible="qcom,geni-i2c"`, `status="disabled"`) but **no `nq@28` child and no
`qcom,sn-nci` token**. The old `nfcGate()` required `qcom,sn-nci`, so `nuwa-nfc=2`
was denied with `kNuwaNfcGateDenyNoSnNci` before touching hardware. `NuwaNfcGateSignals`
now carries `hasSe0I2c`; on the nuwa board that SE0 I2C node satisfies the NFC bus
gate while the PS5169 USB retimer remains denied. `NuwaNfcProbe.cpp` also logs gate
signals and GCC failure details, and `BootLog.c` emits a persistent `[nfc]` row when
NFC stats are non-zero (stage/mode/state/error/last RX counters/pins/clock/rail).

## Host verification (run in this worktree)

```sh
python scripts/check-geni-spi-host.py
python scripts/check-nuwa-ir-host.py
python scripts/pre-push-check.py --base 212e711 --unixnu "C:\Users\L1872\Desktop\nuwa ios\.tmp\UniXNU-13774047"
# or without porting-record when only steps 1-6 are wanted:
python scripts/pre-push-check.py --base 212e711 --skip-porting-record
```

Results are recorded in the commit message / handoff. Note that the Windows host
toolchain is MinGW gcc (no ASan/UBSan runtime libraries); CI uses clang on macOS.

## Device-only carrier/range validation (not run here)

Do these only after coordinator merges and CI builds a flashable image, with explicit
user approval; never flash automatically.

1. Boot with the builtin `nuwa-ir=3 nuwa-nfc=2` (override on the command line with
   `nuwa-ir=0 nuwa-nfc=0` to disable). Check live serial/syslog or the persistent
   BootLog SHLOG rows:
   - `[nuwa-ir] ready: se=0x884000 wrapper=0x8c0000 level=<l> src=19200000 dfs=1 carrier=38000->37500
     div=32 fw=0x... qup=0x... fifo_dis=0|1`
   - `[nuwa-ir] boot test mode=3 rc=0` and BootLog `[ir] st=3 rc=0 ... tx=1 err=0
     car=38000->37500 div=32 lvl=<l> ... src=19200000 dfs=1`
   - If init fails: `st=-1` pins, `st=-2` clocks, `st=-3` SE/wrapper/DFS level,
     `st=-4` buffer alloc; `rc` records the failing detail, `[ir]` still carries the
     snapshot (fw/hp/qup/fl/lvl/src/dfs) and the unified log prints the failing
     step/register (`gpll0 unlock`, `gcc halt timeout`, `geni_spi_init failed`,
     `no usable RCG source` + DFS table).
   - NFC: `nuwa-nfc: mode=2 stage=<1..4> state=<n> error=<rc> tx=... rx=...` and BootLog
     `[nfc] st=... mode=2 sm=... err=... tx=... rx=... frag=... i2c=... proto=... pins=...
     clk=... rail=... cnt=...`. `stage=4, error=0` means RESET+INIT+RF_DISCOVERY
     completed; gate denial prints `nuwa-nfc: gate decision=<d> board=1 sn_nci=0 se0=1 usb=0 req=2`.
2. Verify LED emission with a phone camera (IR appears purple/white during the 100 ms
   burst) and measure carrier on GPIO61/MOSI or at the IR LED with a photodiode +
   oscilloscope / logic analyzer: expect 37.5 kHz (26.67 us period, 16 SPI clocks per
   period at 600 kHz). With `nuwa_ir_carrier=40000`, `div=30`, expect 40.0 kHz.
3. Confirm the register readback in `[nuwa-ir] ready`/`[ir]`: `fw` protocol field
   `(fw >> 8) & 0xff == 1` (SPI), `qup` major >= 3, `hp` FIFO depth >= 4 and width 32,
   and `fifo_dis` recorded (if 1, verify the FIFO fallback still transfers).
4. Range test with a real IR target (TV/STB/AC) or TSOP38238 demodulator:
   `sysctl -w kern.nuwa_ir="nec 0x04 0x08"` (adjust address/command per target) from
   0.5 m to 5 m; verify NEC frame decode and note usable range.
5. Raw waveform check: capture `sysctl -w kern.nuwa_ir="raw 9000 4500 560 560"`
   with the logic analyzer and verify 9 ms / 4.5 ms / 560 us / 560 us envelopes at
   37.5 kHz carrier; test `sysctl -w kern.nuwa_ir_duty=25` changes pulse width.
6. Error-path check: invalid commands return `EINVAL`; a second command while
   `EBUSY` returns busy; `nuwa-ir=0` leaves the SE untouched; ensure the GIC line for
   SPI 583 stays quiet (polled mode, no unhandled interrupt).
7. NFC boot auto-test (no userspace tools): with `nuwa-nfc=2` in `PE_builtin_boot_args`,
   `nuwa_nfc_probe()` -> `nfcGate()` should accept `board=1 se0=1` (stock DTB lacks
   `nq@28`/`sn-nci`) and log `nuwa-nfc: mode=2 stage=4 state=<n> error=0 tx=... rx=...`;
   place an NFC tag near the back to exercise RF_DISCOVERY (without a tag expect an
   NCI/RF timeout but transport/power/clock still logged). Capture the unified log
   early (serial/live syslog) if needed: the unified ring retains only the last few
   seconds, so the persistent BootLog `[ir]`/`[nfc]` SHLOG rows are the primary
   zero-tool evidence.

## Open items / limits

- Actual carrier is 37.5 kHz at the default 38 kHz request (1.3% low, well inside
  typical 38 kHz receiver tolerance); selecting a different carrier or a different
  RCG divider can be evaluated on device.
- No interrupt-driven transfer; GIC SPI 583 is masked (`poll_only=1`) and status is
  polled with 1 us `IODelay` in the kernel thread (~50 ms for a NEC frame).
- No IR receiver/decoder path (TX only).
- No userspace IR daemon or IOKit user client yet; control is via sysctls + boot
  args, and the boot test is the zero-tool device check.
