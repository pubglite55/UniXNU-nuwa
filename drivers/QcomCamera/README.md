# QcomCamera

Freestanding C11 core and XNU/IOKit kernel bridge for the Qualcomm SM8550 (Kailua) Titan 780 Camera Subsystem (CAMSS).
Board profiles are selected at runtime (`QcomCamBoard.h`): **Xiaomi 13 Pro (`nuwa`)** is the default build profile; the original
**Xiaomi Pad 6S Pro (`sheng`)** profile remains available for upstream regression tests and fallback builds.

## Supported Sensors

### nuwa (Xiaomi 13 Pro, SM8550) -- default `QCOM_CAM_BOARD_NUWA`, 4 streams

| Stream | Sensor | Bus | PHY / Pipeline | Mode (RAW10) | Bayer | Hardware chip ID probe | Status |
| ---: | --- | --- | --- | --- | --- | --- | --- |
| 0 Wide | Sony IMX989 | CCI0 M1 `@ 0x10` | CSIPHY2 (3 C-PHY trios) -> CSID_LITE0 -> VFE_LITE0 | 4096x2304 | RGGB | `0x0989` `@ 0x0016` | ID unverified |
| 1 Front | OmniVision OV32C | CCI1 M1 `0x18 -> 0x10` | CSIPHY4 (4-lane D-PHY) -> CSID_LITE1 -> VFE_LITE1 | 3264x1836 | BGGR | `0x563243` `@ 0x300A` | Candidate ID only |
| 2 Tele | Samsung S5KJN1 | CCI0 M0 `@ 0x2D` | CSIPHY3 (4-lane D-PHY) -> CSID_LITE0 -> VFE_LITE0 | 4080x2296 | GRBG | `0x38E1` `@ 0x0000` | ID unverified |
| 3 Ultra | Samsung S5KJN1 | CCI1 M0 `@ 0x3D` | CSIPHY5 (4-lane D-PHY) -> CSID_LITE1 -> VFE_LITE1 | 4080x2296 | GRBG | `0x38E1` `@ 0x0000` | ID unverified |

These are 7-bit bus addresses. Enumeration does not imply four concurrent captures or a successful probe.
CoreMedia stream port IDs `0x0703` (wide), `0x0514` (front), `0x0713` (tele), `0x0772` (ultra) are D64 logical IDs, not hardware chip IDs.
On nuwa there is no depth sensor (`QCOM_CAM_REAR_DEPTH` resolves to `NULL`).

### sheng (Xiaomi Pad 6S Pro) -- `QCOM_CAM_BOARD_SHENG`, 2 streams

| Role | Sensor | Bus | PHY / Pipeline | Mode | Bayer | Chip ID |
| --- | --- | --- | --- | --- | --- | --- |
| Rear Main (50 MP) | Samsung S5KJN1 | CCI0 M1 `@ 0x10` | CSIPHY3 (4-lane) -> CSID_LITE0 -> VFE_LITE0 | 4080x2296 RAW10 | GRBG | `0x38E1` `@ 0x0000` |
| Front (32 MP) | OmniVision OV32D40 | CCI1 M1 `@ 0x10` | CSIPHY4 (4-lane) -> CSID_LITE1 -> VFE_LITE1 | 3264x1836 RAW10 | BGGR | `0x563244` `@ 0x300A` |
| Rear Depth (2 MP, probe) | OmniVision OV02B1B | CCI1 M0 `@ 0x3C` | CSIPHY1 (1-lane) | 1600x1200 RAW10 | BGGR | `0x002B` `@ 0x0002` |

## Hardware Alignment

Register maps, clocks, power domains, interrupts, and SMMU stream IDs align with upstream Linux (`torvalds/linux`) and the
nuwa DTBO / LineageOS camera DTSI (see `.tmp/camera-evidence/nuwa-camera-evidence.md` in the research workspace):

- `arch/arm64/boot/dts/qcom/sm8550.dtsi` (bases, sizes, GIC SPIs, `apps_smmu` SID `0x800` / mask `0x20`)
- `drivers/clk/qcom/gcc-sm8550.c` & `camcc-sm8550.c` (Lucid OLE PLL0, Rivian EVO PLL2, `TITAN_TOP_GDSCR` `0x14058`)
- **nuwa MCLK**: all four sensors request `19.2 MHz`; `MCLK1..4` use `BI_TCXO` (`src=0, hid=1`), branches stay gated until per-sensor power.
  sheng keeps `24 MHz` from Rivian EVO (`src=5, hid=19, m=1, n=4`) on MCLK2/MCLK4.
- **nuwa clocks added**: `CAMCC_MCLK1/3` (`0x15130/0x1525C`, `0x15390/0x154BC`), `CSI2PHYTIMER` (`0x15BEC/0x15D18`) and
  `CSIPHY2_CBCR` (`0x15D1C`), `CSI5PHYTIMER` (`0x15F88/0x160B4`) and `CSIPHY5_CBCR` (`0x160B8`).
  CSI2/CSI3 timers use `PLL0_EVEN/1.5` (`src=2, hid=2`); CSI4/CSI5 timers use `PLL0_ODD/1` (`src=3, hid=1`).
- **nuwa CSIPHY bases/SPIs**: CSIPHY2 `0x0ACE8000` SPI 479 (INTID 511); CSIPHY5 `0x0ACEE000` SPI 89 (INTID 121).
- **nuwa GPIO map**: MCLK1..4 = 101/102/103/104; RESET_N = 117 (ultra) / 118 (wide) / 119 (tele) / 120 (front);
  active-high LDO enables = 69/66/6 (wide AVDD1/AVDD2/VAF), 57 (tele AVDD), 91 (ultra AVDD);
  CCI0 M0 = 110/111, CCI0 M1 = 112/113, CCI1 M0 = 114/115, CCI1 M1 (AON) = 208/209.
  GPIO104 uses selector 1 (`cam_aon_mclk4`) with TLMM `egpio_enable` (bit 12); GPIO208/209 also claim egpio + I2C pull-up (bit 13).
- **nuwa rails** (14 RPMh votes): `bobb2 3104`, `smpg4 1350`, `smpg6 1900`, `ldoe1 880`, `ldoe3 1200`, `ldom5 1800`,
  `ldom2 1056`, `ldom1 1104`, `ldom3 2800`, `ldom4 2800`, `ldoc1 1056`, `ldoc2 1056`, `ldob14 3104`, `ldob16 3104` mV.
  The CCI2 controller exists in the base DTB but is disabled by the nuwa overlay (`fragment@45`), so only CCI0/CCI1 are used.
- **CAMNOC BCM votes**: CN0 `0x60004001`, MM0 `0x61000400` (DPU9 MNOC_HF floor), MM1 `0x60000001`; shared TCS 2 never touches `RSC_DRV_IRQ_ENABLE`.
- **SMMU**: `SCR0.CLIENTPD` bit 0 = 1 selects global bypass; otherwise SIDs `0x800` and `0x820` use existing compatible mappings or a free low context bank
  allocated bottom-up below USB (66) and TZ/HYP (67-68). SMRs remain unmasked, top-down, with no TLBSYNC.
- **Power sequencing**: Iris and camera share MM1; last release retains MMCX/MXC and the MM0 floor. This driver
  uses CSID/VFE Lite directly. There is no ICP firmware load or IPE0/BPS embedded CDM reset path to reorder.
- **CSID/VFE sharing**: SM8550 has two lite engines. On nuwa wide+tele share `CSID_LITE0/VFE_LITE0`, front+ultra share
  `CSID_LITE1/VFE_LITE1`; the shared ping-pong DMA pool permits one streaming sensor at a time.
  `csidIrqDispatch` scans active streams for the matching CSID region; `CSID_LITE0/1` attach at INTID 637/408 with `edge=true`.
- Safe idle power-down asserts all sensor resets LOW, gates `MCLK1..4`, and drives the five LDO GPIOs LOW; wake reverses it.
- The nuwa pipeline powers one sensor at a time and parks it on stop/failure, releasing the shared DMA owner.
  `qcom_cam_pipeline_start()` clears `streaming` (ACQ_REL) before hardware teardown in `start_fail_cleanup()`, so an in-flight
  ISR bails out before `dma_pa/va` are cleared; early illegal-state failures (`ARGS`/`NO_DESC`/`DMA`) also release any shared
  DMA owner; VFE WM start failure still calls `vfe_wm_stop` on partially programmed registers. Return codes: `-6`
  (`QCOM_CAM_START_ERR_SENSOR`) for any sensor/CCI reset/write/timeout/missing-table error and `-7`
  (`QCOM_CAM_START_ERR_CSID_RESET`) for a CSID_LITE reset ack timeout, both with full cleanup before returning.
  `qcom_camera_start()` on an already-streaming stream is idempotent (`0`) and does not re-attach or zero live DMA buffers.
- Nuwa checks the physical ID again after reset. A mismatch records the actual `chip_id` and `probe_err=0xDEAD1000`,
  then aborts start with `-6` before programming the mode. Front first selects the gateway at 0x18. Its zero proxy ID
  is not an imager ID. Unsupported receiver configurations return `-8`.
- Kernel bridge DMA pool: `ensureSharedDma()` allocates only missing slots and rolls back both on failure (no leak);
  probe records stage `3` if pre-allocation fails and `qcom_camera_start()` retries lazily (`-2` on repeated failure).
- `qcom_cam_pipeline_isr()` only publishes completed buffers when capture is armed. It invalidates the ready token
  before switching DMA and then publishes the sequence and buffer index together. `qcom_camera_copy_raw_new()`
  compares the token before and after copying. A missing, stale or changed token returns `-2`; discard the copy.
  This check does not protect the older direct NV12/YUY2 conversion paths against DMA reuse during long reads.

## iOS live capture (ABI v2)

- The HAL requests mode 2 at 30 fps; the D64 graph may deliver more slowly. Each tick borrows one mapped RAW10
  frame for all eligible outputs of the active lens. Conversion finishes before RELEASE, and the HAL releases the
  frame before calling the graph. Each output carries its own mutable metadata with the same IRQ sequence and PTS.
  If the producer timestamp is zero, the HAL reads the host clock once, not the sensor exposure time.
- A FIFO holds up to eight shutter settings, not images. Each request carries its own ticket and enqueue time; only
  a primary StillImage callback or a successful still queue enqueue consumes it. Preview alone does not, and two
  shots sharing one immutable settings dictionary stay distinct. Stop cancels queued settings; a loan still in use
  delays hardware teardown until release. Failed grabs do not produce test patterns or replay cached pixels.
  A request expires after `NUWA_LIVE_STILL_TIMEOUT_NS` (5 s) on admission and on every delivery tick, even with
  no valid frame or primary still sink; a request that goes stale during RAW conversion is not delivered.
- `NuwaCameraStreaming` turns true on the first validated GRAB, not on START. Confirm an increasing IRQ sequence,
  changing scene content, primary still delivery and clean lens switches separately on device.

## Known Gaps / Vendor Dependencies

- `src/QcomCamNuwaModes.h` contains ordered register writes and delays from four pinned QTI 3.5 modules. Compare
  with local originals from the repository root using `python drivers/QcomCamera/tools/nuwa-modes.py <odm-camera-dir> --check`.
  The wide 3.0 Gsym/s PHY bin is inferred from PLL settings. Confirm sensor IDs (especially OV32C), PHY timing and
  Bayer phases on device. Do not substitute earlier mismatches (tele 0x5b38, ultra 0x7b38) for expected IDs.
- There is no calibrated 3A readback, StillImageRaw delivery, or graph-level capture-failure notification. A
  shutter request lacking a valid frame or primary still sink expires in the HAL after `NUWA_LIVE_STILL_TIMEOUT_NS`
  (5 s) and is released without emitting a buffer; verify how the graph times out the pending capture on device.
- **CSIPHY timer 400 MHz** sourcing for CSI2/CSI5 (and CSI3) follows mainline `camcc-sm8550.c` freq tables; the downstream
  `camcc-kalama.c` snapshot only lists 19.2 MHz for some timers while the base DTB requests 400/480 MHz. Verify clock rates on device.
- **Companion hardware not yet in the kernel driver**: EEPROM0..3, actuator0/2/3, OIS0/3 (CCI I2C devices), and PM8550
  `flash_led@ee00` (flash 1500 mA / 1280 ms, torch 500 mA; package/HAL path owns torch today). No ToF/IR camera node exists on nuwa.
- **Vendor blobs**: 83 proprietary camera entries (23 plugins, 4 sensor `.so`, 3 actuator, 4 EEPROM, 2 OIS + `aon_front.pb`,
  4 sensormodule bins, 6 tuned bins, 5 fdconfig, 6 OIS firmware, 25 CAMERA_ICP) are not part of this repository and must stay outside it.
- **Device-only validation**: real sensor probe IDs, power sequencing, link frequencies, RAW10 capture, and prelink/section layout
  need a flashed nuwa device / ARM64 CI build. Host tests use fake MMIO/CCI and prove policy, not hardware behavior.

## Layout

- `include/` -- Public C11 headers (`QcomCamBoard`, `QcomCamHw`, `QcomCamCci`, `QcomCamCsiphy`, `QcomCamCsid`, `QcomCamVfe`,
  `QcomCamSensor`, `QcomCamIsp`, `QcomCamPipeline`)
- `src/` -- Freestanding C11 implementation (`QcomCamBoard.c`, `QcomCamNuwa.c`, hardware core; large tables in `__DATA,__firmware`
  on macOS XNU, 0 B in `__TEXT,__const`; `kNuwaRails` is `QCOM_CAM_RO_DATA`)
- `kernel/` -- XNU/IOKit bridge (`QcomCameraDarwin.h/.cpp`) with 16 KiB-aligned 40-bit DMA, `AppsSmmuLock`, `armcpu_spi_attach`
  weak hooks, 4-stream `QcomCameraInfo` (ports, raw geometry, telemetry `native_camera_stats[24]`)
- `tests/` -- Host tests: `cam_hw_host`, `cam_cci_host`, `cam_csiphy_host`, `cam_csid_vfe_host`, `cam_sensor_host`, `cam_isp_host`,
  `cam_pipeline_host`, `cam_nuwa_board_host`, and `cam_darwin_host` (runs `sheng` and `nuwa` profiles)
- `tools/` -- `check.sh` (macOS/Linux gate), `verify-mainline.py` (register, rail, descriptor, and RO-section checks)

## Verification

Cross-platform (Windows MinGW / Linux / macOS):

```bash
python3 scripts/check-qcomcamera.py
# optional Linux reference cross-check:
python3 scripts/check-qcomcamera.py --linux-ref /path/to/linux-ref
```

On macOS/Linux with sanitizers and arm64e section-size checks:

```bash
drivers/QcomCamera/tools/check.sh
```

Build script: `scripts/build-qcom-camera.py <component> <output> --tree <UniXNU tree>` compiles `src/*.c` with the osfmk
iOS ARM64 recipe flags (`-Oz -Wall -Wextra -Werror -mgeneral-regs-only`) and prints `OBJ <path>` lines.

## Integration Notes (suggested, applied outside this component tree)

- `scripts/build-nuwa-legacy-display-27.py` camera section: call `scripts/build-qcom-camera.py` for `drivers/QcomCamera`, compile
  `drivers/QcomCamera/kernel/QcomCameraDarwin.cpp` with `compile_cpp` (`-I drivers/QcomCamera/include -I drivers/QcomCamera/kernel`),
  append all objects to `video_objects` and sources to `video_sources`.
- `.github/workflows/package.yml`: run `python3 scripts/check-qcomcamera.py` alongside the camera HAL host tests (or rely on the
  existing pre-push/CI host test step).
- `porting.toml` tracks this driver, the HAL and the camera build and host checks in the packaging area.
- No boot argument changes are required (`kernel_args` budget unchanged, below 1000 B).

## License

`BSD-2-Clause-Patent`
