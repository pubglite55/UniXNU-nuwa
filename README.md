# UniXNU nuwa

## ❤️ 感谢名单

> [!TIP]
> 特别感谢 [**huangjunsen0406**](https://github.com/huangjunsen0406) 赞助 **Codex Token**，支持本项目的开发与维护！

Board support for **Xiaomi 13 Pro (`nuwa`, Qualcomm SM8550)** under UniXNU Format 2. This repository owns board configuration (`board.toml`), board DTS (`dts/nuwa.dts`), kernel/driver patch stacks, board probes (`package/`), embedded drivers (`drivers/QcomCamera`, `drivers/QcomSdx70Baseband`, `drivers/QcomIris`, `drivers/QcomQshSensors`, `drivers/QcomGeniSpi`), camera HAL (`camera/`), and packaging/host-verification scripts (`scripts/`).

Shared SM8550 platform code lives in [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) (pinned in `feeds.toml`); generic tooling and OS profiles live in [UniXNU](https://github.com/UniXNU/UniXNU).

## Targets and Version Boundaries

| Target OS | Donor Identity | XNU Source | Defconfig | Role & Boundary |
| --- | --- | --- | --- | --- |
| **iOS 18.6.2 (`22G100`) — [iPhone 16 Pro](docs/status/d93ap.md)** | `iPhone17,1` / `D93AP`, arm64e, 16 KiB target | `xnu-11417.140.69` | `nuwa_ios18_defconfig` | Default on `16k`: `ios-18.6.2-22G100-d93ap` (also `--os ios-18` with the patched tools). Host preflight only; no release or flash image. |
| iOS 18.6.2 (`22G100`) — retired | `iPhone14,3` / `D64AP`, arm64e | `xnu-11417.140.69` | `nuwa_ios18_defconfig` | Explicit `--os ios-18.6.2-22G100` for historical comparisons only. Packaging disabled. Bitrise #39 is D64AP, not D93AP. |
| iOS 27.0.1 (`24A446`) | `iPhone17,2` / `D94AP`, arm64e | `xnu-12377.121.6` | `nuwa_ios27_defconfig` | Retained explicit OS override (`--os ios-27.0.1-24A446`); historical tag `ios27-24A446-stable` (`7fc961c`) |
| iOS 16.7.16 | Legacy B-track | Separate tree | See `ios16` | Preserved legacy baseline; do not merge Format 2 changes into `ios16` |

> **Evidence boundary**: Source presence, host test PASS, macOS CI compilation, zero-stub prelink, offline verification, and flashing are distinct stages. None of them substitutes for on-device hardware qualification of the specific revision. Historical iOS 27 or older iOS 18 device results do not qualify newer revisions.

## Baseline Snapshot (`a-track-ios18` @ `6e93e6f`) and 16K Migration

> **[CPU-page evidence and checks](docs/status/native-pages.md):** #30 is a 4 KiB control. In #32–35 the standalone kernel and both embedded copies select 4096-byte native and user page tables; startup writes shift 12. Their component and prelink results do not prove the requested page size. #16 below is historical 4 KiB evidence, not a 16 KiB boot result.

- **XNU patch stack**: [D93AP preflight](os-profiles/ios-18.6.2-22G100-d93ap/patches/xnu/series) (23 patches), not the [D64AP reference series](patches/xnu-11417/series) (139 today, 137 in #16 and #35); independent `prelink` requirement: `0 unresolved closure references; 0 stubbed functions`.
- **Page size & memory**: The build requests native 16 KiB CPU and user pages (`[arch] page_size = 16384`, `CONFIG_XNU_ARM64_16K_PAGES=y`, `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`) with 4 KiB GPU/peripheral SMMU (`ArmSmmu4K`); 4 KiB UFS logical blocks; 8 GiB software DRAM window `[0x8c0004000, 0xac0004000)`. This window is not the phone's installed RAM capacity.
- **Dual-system partition layout**:
  - Android remains untouched on `boot_a`, `super`, `recovery_*`, and Android `userdata`.
  - iOS uses `boot_b` (192 MiB Android v3 boot container: BootShim + UEFI FD + payload ramdisk), `cust` (2 GiB: 2032 MiB 4 KiB FAT32 `NUWAESP` + 16 MiB raw SHLOG001 tail), and `unixnu` (~114 GiB SHNGROOT v2 + SHNGDATA; referenced in `board.toml [userdata]` LBA `31946752..61850618` — **not** Android `userdata`).
- **Kernel boot-arg budget (`< 1000 B`)**:
  - The resolved D93AP default uses `678 B` (`691 B` with confirmation). The raw D64AP reference uses `712 B`. Do not add `baseband=1` to the board defaults.
  - Always-on kernel-only switches live in `package/BootWatchdogPolicy.c` (`PE_builtin_boot_args[]`, `< 1024 B`), including `nuwa-panel-hz=120`, `nuwa-te-sync=1`, `gpu-dcvs-display-wake=2`, `gpu-coherent=0`, `gop-fence-missed-global=1`, `armcpu-psci-idle=1`, `nuwa-ir=3`, `nuwa-nfc=2`, and the 12 `offline-*` flags.

## Hardware Adaptation Overview (`6e93e6f`)

All on-device items below reflect **historical 22G100 evidence**; revision `6e93e6f` itself has passed host checks and macOS arm64e compilation/prelink (`0/0`) and awaits full on-device qualification.

- **Implemented & compiled (`22G100`), with historical 22G100 device evidence (re-test required on `6e93e6f`)**:
  - Boot / SMP (3E+5P) / CPUFreq / 8 GiB window / UFS (`ShengUfs`) / `SHNGROOT v2` + `SHNGDATA`.
  - Display basic scanout & aspect-fit geometry (`GopFramebuffer` / `NativeLegacyDisplay`, Samsung E6 1440×3200 → 1284×2778), backlight slider (`AppleARMBacklight`), `NativeMetal` (`NativeAdrenoMetalV2`, Adreno 740).
  - ST FTM5 SPI4 multitouch & PON/GPIO buttons; PM8550B HAP525_HV haptics (130 Hz, 2200 mV stream / 3600 mV tap); PM8550 dual-LED torch (lock-screen verified historically; Control Center toggle missing).
  - Dual CS35L41 speakers + WCD9385 bottom AMIC1 microphone (`AudioProbe`); WCN7850 Wi-Fi 2.4 GHz STA (`Ath12kWifi`); QCA Bluetooth UART14 + BLE scan (`QcaBluetooth`); ADSP SSC/QSH 9-HID sensors (`sensors=1011`, historical compass / orientation log / ALS); USB 2.0 device mode (`QcomDwc3`, `NUWA_USB2_ONLY=1`); Battmgr battery/thermal reporting; X70 baseband Stage 1B boot probe only (`baseband=1`, no cellular registration/data/voice/IMS); SHLOG001 / `BootDiagExport` / `unixnu-shd`.
- **Implemented, host-tested & compiled (`22G100`), awaiting first real-device qualification**:
  - Four-camera SM8550 CAMSS + `H16ISP.mediacapture` ABI v2 (Wide IMX989, Front OV32C candidate ID, Tele & Ultra S5KJN1 — 0/4 real captures verified).
  - Wi-Fi 5 GHz regulatory snapshot sync; 120 Hz LTPO mode switches & EM-cycle backlight debounce; NativeMetal YCbCr 420 swizzle (`0007`) & 500/501 shadow (`0006`); fixed-point audio DSP (`audio-eq`) & EINT step-down; Tap-to-Wake (`tap-to-wake=0` default); GENI SPI IR blaster (`nuwa-ir=3`); NXP SN-NCI probe (`nuwa-nfc=2`); QcomIris VPU30 video (`vpu30_4v.mbn`); PMK8550 RTC offset persistence; platform sleep; X70 Stage 3/4 control gates (`baseband-data`/`baseband-ims`/`baseband-ims-sim2`, default off).
- **Not adapted**:
  - Fingerprint / Face ID / biometrics; hardware SE / SEP / Apple Pay; wireless & reverse wireless charging; barometer; USB 3.x / OTG / USB-C UAC audio; earpiece handset routing, dual-mic noise cancellation & USB-C analog headset (FSA4480 is host-only scaffold); camera AF actuator / OIS / EEPROM / flash strobe; HDR/PQ & full multi-layer DPU9 backend (`Sm8550Dpu9Nuwa.h` is not linked into the kernel archive); AWDL / AirDrop (`awdl=1` frozen/off).

## Technical Documentation & Project Ops

- **Full documentation index**: [docs/README.md](docs/README.md) (six distinct evidence levels)
- **Current baseline & open issues**: [docs/status/current-status.md](docs/status/current-status.md)
- **27-item hardware adaptation matrix**: [docs/status/hardware-matrix.md](docs/status/hardware-matrix.md)
- **Build & historical device evidence index**: [docs/status/evidence-index.md](docs/status/evidence-index.md)
- **Structured porting record**: [porting.toml](porting.toml) (validated by `porting-record.py`)
- **Project Wiki**: [GitHub Wiki](https://github.com/pubglite55/UniXNU-nuwa/wiki)
- **Security policy**: [SECURITY.md](SECURITY.md)

## Repository Layout

| Path | Responsibility |
| --- | --- |
| `board.toml`, `feeds.toml`, `unixnu.lock`, `.gitmodules` | Board configuration, pinned SoC/upstream sources, and submodules (`ShengUfs`, `ShengHidInput`, `QcomDwc3`, `Ath12kWifi`) |
| `porting.toml` | Structured 15-area porting record validated by `porting-record.py` |
| `configs/`, `dts/nuwa.dts` | Kernel defconfigs (`nuwa_ios18_defconfig`, `nuwa_ios27_defconfig`) and board DTS |
| `patches/` & `unixnu-patches/` | Ordered XNU (`xnu-11417`, `xnu-12377`), driver submodule, and UniXNU tooling patch stacks |
| `drivers/` | In-tree drivers (`QcomCamera`, `QcomSdx70Baseband`, `QcomIris`, `QcomQshSensors`, `QcomGeniSpi`, `Sm8550Dpu9`) + 4 submodule gitlinks |
| `package/`, `camera/`, `hal/` | Board probes, core C/C++ state machines, host tests (`package/tests/`), `H16ISP.mediacapture` HAL, and `ShengAudioPlugIn` |
| `scripts/` | Archive/userspace/firmware builders (`build-nuwa-legacy-display-27.py`, `build-camera-hal.py`, etc.), ABI fixtures, and `pre-push-check.py` |
| `bitrise.yml`, `.github/workflows/` | macOS CI build (`build_nuwa` / `package.yml`), porting-record, ABI extraction, and symbolication workflows |
| `proprietary-files.txt` | Firmware SHA-256 provenance manifest (no vendor blobs, ODM camera bins, or IPSW/SDK assets are committed) |

## Host Validation & Packaging

Run local host verification before pushing (validates patches, Python scripts, host C/C++ tests, boot-arg budgets, and `porting.toml` — does not compile arm64e or qualify hardware):

Set `U` to the pinned, patched UniXNU checkout, `BASE` to the comparison commit and `XNU` to the XNU `43a9088` Git checkout. Run the standalone process-probe and memory SDK suites separately:

```sh
python3 -B scripts/pre-push-check.py --unixnu "$U" --base "$BASE" --xnu "$XNU"
python3 -B tests/test_probe_pages.py
python3 -B tests/test_memory_sdk.py
```

For the [seven D64AP/D93AP XNU host checks](docs/status/d93ap.md#run-all-seven-xnu-host-checks), also supply trusted UniXNU, ArmCpu, XNU and hardware-DTB inputs to `tests/run_xnu_host.py`. This separate runner covers MPIDR, idle accounting, L2 splits, E/P registration and CPU counter selection in addition to pages and memory. It is not invoked by the generic pre-push suite or CI.

The [optional SM8550 frame-floor experiment](docs/status/adaptive-frame.md) is separate from the XNU scheduler and **off by default**. It uses existing CPU, thermal and display activity hints. The host comparison checks off/observe/apply behavior; it does not establish frame rate, battery life or a working D93AP startup path. Run `python3 -B tests/test_nuwa_adaptive_frame.py --device . --cxx g++` separately on trusted sources.

If no XNU checkout is found, the generic host suite can report the source checks as **NOT RUN**. That is not validation of a native-page candidate. The D64AP [generated and packaged page evidence](docs/status/native-pages.md) is historical. D93AP needs independent page evidence and is still preflight-only. Both iOS 18 profiles block packaging.

Full arm64e packaging requires macOS with Xcode 16.4, `UNIXNU_UNIQUE_CHIP_ID` (never committed), and the installation's preserved Data seed (`data.dbr` + `inputs.json`; do **not** use `--init-data` on an existing installation). Push topic branches with `[skip ci]` and open a pull request. Do not dispatch an iOS 18 package job or reuse a D64AP seed. Check the saved Bitrise Cloud configuration separately; changing the repository alone does not update that graph.

## Device Safety & Hygiene

- Never flash without offline verification (`prelink` 0 unresolved / 0 stubbed, unique APFS 1-byte patch outside FIPS range with unchanged HMAC, `cust` 4 KiB FAT32 + zero 16 MiB log tail).
- Never mount, erase, format, or write Android `userdata`, `boot_a`, `super`, or `recovery_*`; routine iOS updates write `boot_b` and `cust` only.
- Never commit `.tmp/`, ODM camera module binaries, proprietary vendor blobs, IPSW/SDK extracts, credentials, or raw device logs containing personal identifiers.
- `nuwa` has no wired UART: never add `serial=3`.

## Attribution & Licensing

This board support is derived from and builds on the [UniXNU](https://github.com/UniXNU/UniXNU) project and [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) (pinned in `feeds.toml`). Root license: BSD-2-Clause-Patent (see `LICENSE`).

Original files by pubglite55 listed in [docs/AGPL-FILES.md](docs/AGPL-FILES.md) are licensed under AGPL-3.0-or-later (full text: [docs/LICENSE-AGPL.txt](docs/LICENSE-AGPL.txt)); their SPDX headers state this. AGPL covers only pubglite55's original work. All other files and subdirectories remain under their original licenses (BSD-2-Clause-Patent, MIT, GPL-2.0, GPL-3.0, APSL-2.0, etc.) as stated in their SPDX headers and per-directory `LICENSE` files; those terms govern those parts. Original copyright and attribution notices are retained throughout. Proprietary firmware provenance is recorded in `proprietary-files.txt`.

Thanks to the upstream UniXNU and UniXNU-sm8550-common contributors, to upstream authors bluseliu50, rponeawa, rpone, and Jelly10086 whose code arrived via upstream sync, and to everyone whose work this port builds on or learned from. Thanks also for the BC1.2 CDP work in wh1stl3/UniXNU-nuwa (ported in `package/NuwaUsbHotplugCore.h`, attribution retained in its header) and OddlyLabs' fuxi work.

This project is maintained and driven solely by pubglite55.
