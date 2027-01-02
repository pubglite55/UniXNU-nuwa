<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->
# iPhone 16 Pro donor: 18.6.2 / 22G100 / D93AP

This is a **host preflight**, not a bootable package. The default is `ios-18.6.2-22G100-d93ap`. With `unixnu-patches/0015` applied, `--os ios-18`, `ios-18.6` and `ios-18.6.2` resolve to this same device profile. The unsuffixed full name `ios-18.6.2-22G100` is a retired D64AP reference. D94AP is the 16 Pro **Max** on a different OS. The three outputs are separate; use a dedicated `--out` for D93 because UniXNU also has an IPSW cache keyed only by build number.

## What is pinned

- The [device profile](../../os-profiles/ios-18.6.2-22G100-d93ap/profile.toml) identifies the Apple **Customer Erase Install (IPSW)** manifest entry for `iPhone17,1`, `0x8140/0x0c`. Original member SHA-256 pins are for the four IM4Ps. Decoded KC SHA-256 is for the arm64e fileset, not the archive. No retail model, regulatory identifier or region is taken from D64AP. The board's synthetic test serials are unchanged.
- Original KC: XNU `11417.140.69`, 295 fileset entries. The 41 positive roots exist, with two exclusions. `IOHIDEventDriver` is not a standalone D93AP fileset entry. Presence of `IOHIDFamily` is not a test of event delivery. v2 static/system trust modules: 3276/95 records. This checks structure and file identity, not signing or runtime qualification.
- The [board](../../board.toml) retains an 8 GiB software window and 4 KiB peripheral SMMU / UFS blocks. It **requests** native 16 KiB CPU pages; see [the page evidence requirements](native-pages.md). D93AP uses the shared 22G100 defconfig **after** the profile fragments. No 12 GiB change. The [series](../../os-profiles/ios-18.6.2-22G100-d93ap/patches/xnu/series) is a preflight subset, not the D64AP runtime stack. The original ten-patch preflight at `f5bef93` tested stack sizes under injected page macros. It did not verify which page size the board actually selected. The replacement `check-d93-xnu.py` now uses the [shared XNU host check](native-pages.md) with the complete D93AP subset. Its 4 KiB mode also needs the bootstrap-capacity, 8 GiB table-pool and user ABI patches. This is not the D64AP runtime or camera series.
- Stock DT: `mav24`, `baseband,n41`, AID8016, artwork subtype 2622, scale 3, island location 144, large-format 0 and `aod-max-mem=300`. The five selected baseband and three haptics properties match the shared values. The 1206×2622 canvas uses a 1180×2622 center crop at x=13 on the 1440×3200 physical panel. Color and corners use nuwa's sRGB policy and physical radius scaled to 39 points. The mode/geometry tests do not certify a D93AP framebuffer ABI, AOD, HID, radio, speaker or haptics.

## What the preflight covers

The local D93AP preflight has **23 patches**: 20 ordered D64AP references, a single D93AP-only board-header adaptation, `offline-legacy-start.patch` to start the late probes, and `nuwa-d93-platform-sleep.patch` appended after it to supply the platform-sleep hook, rootDomain gate and bounded signal recovery. `6068a2c` shared 19 entries; `3eb8b7b` appended the board adaptation. This stage inserts one existing SM8550 hardware selection in the shared portion. The 139-entry D64AP series is unchanged. Both iOS 18 profiles have `board.example = true`: D93AP is not yet qualified and D64AP is retired. Bitrise #38 and its offline component checks belong only to the D64AP build at `dc72f2c`; they do not qualify this follow-up. The [high-physical-address fix](../../patches/xnu-11417/zzx-pmap-sync-64bit-pa.patch) already existed on D64AP. In the earlier 15-entry subset, shifting the 32-bit `ppnum_t` before widening truncated `0x8c0004000` to `0xc0004000` in both page modes. The common fix widens before shifting. The host test compiles the real `flush_dcache` arguments at 13 addresses per mode, including endpoints, carries and same-low-word aliases. BCM2837 selects `osfmk/arm/pmap/pmap.c` (`nos_arm_pmap`); the SPTM expression is checked only for arithmetic consistency. This is not a cache-coherency or boot test.

### Secondary CPU identity at reset

The 16-entry D93AP preflight at `dc72f2c` masked MPIDR to its low byte, collapsing all eight hardware CPU identifiers (`0x000`, `0x100`, …, `0x700`) to zero. The added [existing secondary-reset patch](../../patches/xnu-11417/native-smp-secondary.patch) preserves Aff1 and Aff0 (`0xffff`) consistently with `ml_get_cpu_number`. No CPU count, topology, page size, private ABI or default donor changed.

[The host regression](../../tests/test_xnu_mpidr.py) checks the compiled hardware FDT, the generated ADT CPU `reg` fields, the ArmCpu registration and copy widths, and the actual preprocessed reset search loop. The modeled lookup runs D64AP and D93AP, DEVELOPMENT and RELEASE, 4 KiB and 16 KiB, in forward and reverse order plus sparse slots. It varies flag bits above Aff2, not Aff2 itself. Passing does **not** execute privileged instructions or validate the final `CPU_PHYS_ID` offset, hardware bring-up, wake or CPU idle.

### CPU idle accounting

The 17-entry subset at `78ec66c` lacked `sheng_cpu_idle_mach`. D93AP now selects the [same implementation as D64AP](../../patches/xnu-11417/zzye-sheng-cpu-idle.patch). The [idle regression](../../tests/test_xnu_idle.py) checks the selected defconfig, build recipe and both archive inputs, then compiles real fragments from `CpuFreqProbe` and `ThermalProbe` against one strong C definition. Omitting that definition must fail the host link. The test covers slots 0–7, including empty slots, busy and completed or ongoing idle periods, using a simulated clock and layout. An empty slot is not an out-of-range CPU index: invalid signed indices are outside the contract and are not executed.

This tests a dependency, not a full Darwin link. **The separate E/P registration host projection failed on the original 19-entry selection.** With the 3E/5P tree and the ArmCpu source used by D64AP #38 (`13a27d4`), the projected cluster IDs are 0 for the E cores and 1 for the P cores. With only the initial cluster-0 processor set, the first P core reaching registration needs a type conversion before set creation. The 17-, 18- and 19-entry D93AP source subsets expose only the SMP case there. That is a conditional incompatibility, not a confirmed D93AP target link, hardware crash or a page-size regression. The 19-entry result is preserved as a negative control for the separate test below.

### Inactive L2 block splits

The 18-entry subset at `ce69567` and its 17-entry predecessor omitted D64AP's [existing split handling](../../patches/xnu-11417/native-4k-block-split.patch). Its filename is historical. When a valid L2 block must be split in an **inactive** table to update only part of its range, neighboring L3 entries must keep their original physical addresses and attributes, not those of the requested mapping. The descriptor type is re-encoded and the block hint is not copied. An empty table must not gain mappings outside the request. An existing L3 table follows the previous path. The implementation, permission checks and assertions have not changed.

The [host regression](../../tests/test_xnu_block_split.py) checks both 512-entry (4 KiB) and 2048-entry (16 KiB) geometries, including cross-block updates, distinct old and new physical addresses, memory attributes and a synthetic hint bit. An overlap alone is not evidence that a block existed before a split. The D64AP #38 inner text layout did not exhibit the required prior full block in the 16 KiB projection. This does not qualify a D93AP layout or change the separate `__LAST` / `__LASTDATA_CONST` containment requirements.

### SM8550 topology and native E/P registration

`iPhone17,1` identifies the software donor, not the physical CPU. The [nuwa hardware tree](../../dts/nuwa.dts) selects Xiaomi nuwa / Qualcomm SM8550 and overlays E/P kinds on the CPU nodes from the pinned SoC tree (`69cbd21`). The reference nuwa DTB and Linux SM8550 tree agree on these labels. The downstream Kalama tree labels them Kryo, corroborating the domains rather than distinguishing the middle-core models. None of this is a live MIDR read.

| Logical CPUs | Hardware tree label | XNU scheduler | EPSS clock domain |
|---|---|---|---|
| 0–2 | Cortex-A510 | E | d0 |
| 3–4 | Cortex-A715 | P | d1 |
| 5–6 | Cortex-A710 | P | d1 |
| 7 | Cortex-X3 | P | d2 |

These are **two scheduling clusters (3+5)** but **three frequency domains (3+4+1)**. [CPU frequency](../../package/CpuFreqProbe.cpp) and [thermal](../../package/ThermalProbe.cpp) both start their domains at CPUs 0, 3 and 7. CPU 7 belongs to the P cluster and has its own frequency domain. The inherited `edge-prime-cpu=7` argument is not evidence that D64AP's Prime policy is active: D93AP does not select that patch, its Edge matrix or its preference/stealing modifications.

The [D93AP-only patch](../../patches/xnu-11417/nuwa-d93-amp.patch) derives the native `__ARM_AMP__` board selection from the existing BSD-2-Clause-Patent header hunk. It does not change core IDs, set `HAS_CLUSTER`, force an Edge policy in the test or remove an assertion. The 20-entry selection enables the E/P cases and native Edge defaults. Only the boot E processor set initially exists. The first P core needs to create and publish the P set. The completion callback is not proof of CPU online state. Registration, idle accounting and clock voting are distinct checks.

**Evidence limits.** The 20-entry configuration at `3eb8b7b` still selected Apple-specific counter paths; its registration result could not qualify those paths for SM8550. Changing AMP also changes scheduler and accounting layouts. Use a clean, separate D93AP build tree and OBJROOT, fresh SDK/exported headers, bootstrap and dependent archives, and regenerate DEVELOPMENT and RELEASE reference objects and `assym.s` independently. The patched C++ dependency stamp already includes C and C++ flags; that is not a guarantee that same-version SDK headers, bootstrap products and archives were invalidated. Do not reuse D64AP offsets or infer `TH_KSTACKPTR`, `TH_THREAD_ID` or `CPU_PHYS_ID` from host fragments.

### SM8550 CPU counter capabilities

The D93AP 19- and 20-entry configurations selected a fixed Apple CPMU path even though the non-Apple KPC entry reports PMUv3 as unsupported. These are separate paths. The 21-entry sequence reuses [D64AP's existing non-Apple board selection](../../patches/xnu-11417/no-apple-cpu-counters.patch) **between** the high-PA and user-ABI patches. Appending it after all the existing patches does not match the board-header context. The native E/P selection remains last. No register access or execution on the phone is part of this check.

The [configuration regression](../../tests/test_xnu_counters.py) checks the actual preprocessed consumers as well as the options. In the 21-entry host projection the three options, `monotonic` pseudo-device and nine optional source units are no longer selected. The generated OSFMK feature `CONFIG_CPU_COUNTERS` is **defined as zero**: `#ifdef` still retains `kpc_buf`, while value checks omit `cpu_monotonic` and `pmi_cnt_wake`. Software time and idle accounting remain separate. The old ENERGY option retained fields and estimate arguments, but this board has no CPU DPE selection: `recount_add_energy` does not accumulate energy in either version. Neither configuration is a hardware energy measurement.

This changes the projected counter and accounting structures again. Rebuild the full target, exported headers, archives and both reference modes independently of the 20-entry run. Regenerate and check `CPU_STAT_IRQ`, `CPU_STAT_IRQ_WAKE` and `CPU_TPIDR_EL0` against their assembly consumers rather than copying an offset from a host fragment, a different page size or D64AP.

### Hardware evidence versus historical telemetry

- A saved nuwa reference DTB describes contiguous high regions of 3 + 6 GiB in `[0x8c0000000,0xb00000000)`. The 12 GiB span and shorter upper address in the existing DTS comments are incorrect. The selected `reg` still describes only `[0x8c0004000,0xac0004000)`, 8 GiB. This is neither total installed nor free RAM. No memory setting has changed.
- Reference panel timing supports 1440×3200. Older 1284×2778 logs showed two 720×3200 mixers and TE intervals near 16.48 and 8.24 ms. One trace latched 7890/7890 submissions; two others each had a timeout. This is not a game-frame-rate measurement. D93AP's 1206×2622 logical canvas and 13-pixel crop per side remain geometry checks.
- Common Adreno 740 GPU/GMU/SMMU and UFS controller/PHY addresses agree with the reference board; the ZAP selection is still shared with sheng. Older GPU jobs and UFS traffic records are not tests of #38 or of D93AP. Frequency-window reports summarize weighted levels or votes, not per-core peak clocks.

## Reproduce without a device

From this repository with Python 3.11+, point `U` at UniXNU `6a8a3639b16b2bae452034e3701b03d8d9a4b111` with this repository's `unixnu-patches` applied, `SOC` at `69cbd21c3b1172c7f5263ac5720302331170791c` and `XNU` at the XNU revision in the profile. `SAMPLES` is the directory containing `BuildManifest.plist` and the four original IM4Ps named by `[ipsw.sha256]`, flattened by basename. Only the sample check requires the Python `lzfse` module.

```sh
python3 -B scripts/check-board-overrides.py
python3 -B -m unittest discover -s scripts -p 'test*d93*.py' -v
python3 -B scripts/check-d93-xnu.py --xnu "$XNU"
mkdir -p "$U/out-d93"
dtc -I dts -O dtb -i "$SOC/dts" dts/nuwa.dts -o "$U/out-d93/hardware.dtb"
python3 -B scripts/d93_profile.py --unixnu "$U" --soc "$SOC" --samples "$SAMPLES" --dtb "$U/out-d93/hardware.dtb"
OS=ios-18.6.2-22G100-d93ap
python3 -B "$U/unixnu" defconfig nuwa_ios18_defconfig -D . --os "$OS" --out "$U/out-d93" --local-module "soc:sm8550=$SOC"
python3 -B "$U/unixnu" status --json -D . --os "$OS" --out "$U/out-d93" --local-module "soc:sm8550=$SOC"
```

The optional `--dtb` check uses the compiled **hardware** tree, not the different FDT appended to the Android boot image. It builds a test-only ADT in memory and reads it back: donor + hardware compatibility, 3E/5P, DRAM base `0x8c0004000`, 8 GiB size/ownership, synthetic board serials, chip/board IDs, AID, display and AOD settings. No generated ADT is saved or packaged. Omitted sample or archive checks are reported as null.

### Reproduce the CPU lookup checks separately

Use the hardware DTB produced above, a local `ArmCpu` source checkout (`13a27d44b1693cfe9073af6ab6264f8a307eccf7` for this host replay), and an unmodified device checkout of `dc72f2c` as `OLD`. This test is independent of the package workflow and should be run explicitly. A prior failure to read a file is not a valid negative control.

```sh
python3 -B tests/test_xnu_mpidr.py --xnu "$XNU" --cc gcc --unixnu "$U" --armcpu "$ARMCPU" --dtb "$U/out-d93/hardware.dtb"
python3 -B -O tests/test_xnu_mpidr.py --xnu "$XNU" --cc gcc --unixnu "$U" --armcpu "$ARMCPU" --dtb "$U/out-d93/hardware.dtb"
# Deliberate negative: expect exit 1 with four D93AP lookup failures; D64AP must still pass.
python3 -B tests/test_xnu_mpidr.py --xnu "$XNU" --cc gcc --unixnu "$U" --armcpu "$ARMCPU" --dtb "$U/out-d93/hardware.dtb" --device "$OLD"
```

The expected new result is eight passes, each selecting `0–7`, with 256/256 order-and-flag comparisons and 64/64 sparse matches. The old D93AP selection resolves to eight zeroes (32/256 and 8/64); both 4 KiB and 16 KiB show the same collision.

### Reproduce the idle dependency check

With XNU `43a9088`, GCC, G++ and `nm` on PATH, run both Python modes explicitly. Set `OLD_IDLE` to a separate, unchanged device checkout of `78ec66c` for the negative control.

```sh
python3 -B tests/test_xnu_idle.py --xnu "$XNU" --cc gcc --cxx g++
python3 -B -O tests/test_xnu_idle.py --xnu "$XNU" --cc gcc --cxx g++
# Expected exit 1: all four D93AP groups lack the provider; D64AP still passes.
python3 -B tests/test_xnu_idle.py --xnu "$XNU" --cc gcc --cxx g++ --device "$OLD_IDLE"
```

Each positive run covers D64AP/D93AP × DEVELOPMENT/RELEASE × 4/16 KiB × C++17/GNU++2b (16 combinations). The clock, per-CPU addressing and unrelated active accounting are modeled. The check does not exercise invalid indices or verify concurrency, scheduler behavior or actual power use.

### Reproduce the block-split check

Set `OLD_SPLIT` to a separate, unchanged device checkout of `ce69567` (18 entries) or `78ec66c` (17 entries).

```sh
python3 -B tests/test_xnu_block_split.py --xnu "$XNU" --cc gcc
python3 -B -O tests/test_xnu_block_split.py --xnu "$XNU" --cc gcc
# Expected exit 1 on either old subset: all four D93AP groups fail, D64AP passes.
python3 -B tests/test_xnu_block_split.py --xnu "$XNU" --cc gcc --device "$OLD_SPLIT"
```

Expect 55 cases in each of eight groups (both profiles, DEVELOPMENT and RELEASE, both CPU page sizes). The selected implementation must lose no neighboring pages. The unpatched comparison must reproduce the old loss. These are inactive, synthetic tables; the test cannot establish a target boot failure or a runtime fix.

### Reproduce the cluster registration check

Use the same trusted source pins and hardware DTB as for the CPU identity check. Set `OLD_CLUSTERS` to an unchanged `6068a2c` device tree. Run the checker from the current trusted tree; `--device` supplies board and patch inputs.

```sh
python3 -B tests/test_xnu_clusters.py --xnu "$XNU" --unixnu "$U" --armcpu "$ARMCPU" --dtb "$U/out-d93/hardware.dtb" --cc gcc --cxx g++
python3 -B -O tests/test_xnu_clusters.py --xnu "$XNU" --unixnu "$U" --armcpu "$ARMCPU" --dtb "$U/out-d93/hardware.dtb" --cc gcc --cxx g++
# Old D93AP: expect exit 2 specifically at the first P type conversion, not a missing input.
python3 -B tests/test_xnu_clusters.py --xnu "$XNU" --unixnu "$U" --armcpu "$ARMCPU" --dtb "$U/out-d93/hardware.dtb" --cc gcc --cxx g++ --device "$OLD_CLUSTERS"
```

The [test](../../tests/test_xnu_clusters.py) and [serial host harness](../../tests/xnu_cluster_harness.cpp) use the hardware FDT → ADT CPU handoff, projected MASTER options and real registration fragments with modeled service and lock behavior. Two profiles × two page sizes × DEVELOPMENT/RELEASE × C++17/GNU++2b give 16 combinations. Each exercises first P CPUs 3–7 and three negative controls (duplicate completion, unknown type and node). The old D93AP control must fail all 40 first-P cases. This is not a target compile, concurrent boot test or runtime scheduling measurement.

### Reproduce the counter selection check

From the current trusted checkout, set `OLD_COUNTERS` to `3eb8b7b` (20 entries) or `6068a2c` (19). This standalone check shares the cluster test's configuration parser. It does not execute target instructions.

```sh
python3 -B tests/test_xnu_counters.py --xnu "$XNU" --cc gcc
python3 -B -O tests/test_xnu_counters.py --xnu "$XNU" --cc gcc
# Expected exit 2 on each old tree: four D64AP passes, four D93AP selection failures.
python3 -B tests/test_xnu_counters.py --xnu "$XNU" --cc gcc --device "$OLD_COUNTERS"
```

A positive run checks all eight profile × page × mode combinations. In a valid negative run all four D93AP combinations must reach the old `1/1/1`, `monotonic=1`, nine-unit selection. An absent file, malformed input or unrelated failure is not the negative control.

### Run all seven XNU host checks

Use the [standalone runner](../../tests/run_xnu_host.py) from a trusted checkout. Set `U`, `XNU` and `ARMCPU` as above (`ArmCpu` `13a27d44b1693cfe9073af6ab6264f8a307eccf7`), `DTB` to the **nuwa hardware** DTB, and `DEVICE` to the trusted device source tree (default: this checkout). The runner imports UniXNU's device-tree module and compiles and executes host fragments from source inputs. Checkers and their helper files always come from the runner's tree, not the alternative `--device` directory.

```sh
python3 -B tests/run_xnu_host.py --xnu "$XNU" --unixnu "$U" --armcpu "$ARMCPU" --dtb "$DTB" --device "$DEVICE" --cc gcc --cxx g++ --nm nm
python3 -B -O tests/run_xnu_host.py --xnu "$XNU" --unixnu "$U" --armcpu "$ARMCPU" --dtb "$DTB" --device "$DEVICE" --cc gcc --cxx g++ --nm nm
# Test argument forwarding, missing-input handling and stopping at the first failure.
python3 -B tests/test_run_xnu_host.py
```

The sequence is page tables, 8 GiB startup memory, MPIDR, idle accounting, inactive L2 splits, E/P registration, then CPU counter selection. `1cb9b7f` has the complete 21-entry source configuration. With that tree as `DEVICE`, expect `PASS: 7 host regressions`. `6068a2c` must stop at step 6 with the old P-type failure; `3eb8b7b` must reach step 7 and reject the old D93AP counter selection. Both negative controls exit 2 **for those reasons**, not for missing files. If an input is missing or invalid, fix it before drawing a compatibility conclusion.

This optional command does not replace pre-push checks, the declaration and root checks, CI evidence, a clean target compile or on-device qualification. It neither changes the default workflow nor packages an image.

### Reproduce the startup and platform-sleep dependency report

Use the same XNU, ArmCpu, UniXNU and hardware DTB pins as above. This standalone report is separate from the seven-check runner and changes neither its count nor its order. It applies each profile's real XNU series to the four startup/sleep translation units in a temporary directory, reads the ArmCpu, board and DTB inputs, and compiles ArmCpu's real `ArmCpuSleep.h` with `ShengSleep.h` for the board-less wait. It edits no series, boot argument or sleep control.

```sh
python3 -B tests/test_nuwa_startup.py --xnu "$XNU" --armcpu "$ARMCPU" --unixnu "$U" --dtb "$U/out-d93/hardware.dtb" --cc gcc
python3 -B -O tests/test_nuwa_startup.py --xnu "$XNU" --armcpu "$ARMCPU" --unixnu "$U" --dtb "$U/out-d93/hardware.dtb" --cc gcc
# Expected exit 0 for the current 23-entry D93AP series: all 14 links present.
python3 -B tests/test_nuwa_startup.py --xnu "$XNU" --armcpu "$ARMCPU" --unixnu "$U" --dtb "$U/out-d93/hardware.dtb" --cc gcc --require-ready
```

The default run is a report and exits 0; `--require-ready` exits 1 while the D93AP chain is incomplete and 0 once the series supplies it, so a gap is not written in as a regression. Current result: the 23-entry D93AP series applies `offline-legacy-start.patch` to `bsd/kern/bsd_init.c` (late-probe call present) and `nuwa-d93-platform-sleep.patch` to `osfmk/arm64/cpu.c`, `osfmk/arm/cpu_common.c` and `iokit/Kernel/IOPMrootDomain.cpp` (D93AP 14/14 links; D64AP reference 14/14). The report names the provider patches in `patches/xnu-11417` and checks every touched checked file with `git apply --check --include=<file>` on the applied D93AP tree. A matching file is a per-file result, not a claim that the raw patch can be appended to the D93AP series:

- `nuwa-d93-platform-sleep.patch` is a rewritten D93AP-only patch that supplies the sleep hook, rootDomain `gSleepDisabledFlag` gate and bounded 100 ms signal wait against the already-applied D93AP context. The raw D64AP providers are still not appendable: `sheng-platform-sleep.patch` fails at `cpu_common.c:395` because the `sheng_sigp_recover` context is absent, and `zzzz-sheng-ipados27-bringup.patch` fails at `bsd_init.c:796`; the report's append control still checks that negative path.
- `offline-legacy-start.patch` (D64AP series line 46) supplies the `bsd_autoconf` call to `native_legacy_display_late_probe`, which starts the compiled late probes (USB, flash, baseband, camera, `sheng_sleep_probe` and the rest). With `nuwa-d93-platform-sleep.patch` appended after it, the host report shows the sleep hook, rootDomain gate, signal recovery and wake board links present.
- On nuwa `KeyboardProbe.cpp` is not compiled and there is no `keyboard=1`, so the selected board is the power-key-only `gBoardNoLid` (INTID 513). This host report proves only that the selected board and sleep dependency chain are present; it is not a target build, boot, sleep or device result.

The current 23-entry D93AP series reports READY and `--require-ready` exits 0. Comments and explicit `#if 0` branches are not live source; nested `#if 0`/`#else`, `#elif`, `#elif 0`, pseudo-directives inside comments and unterminated `#if` are covered by built-in controls, while conditions such as `#if defined(__arm64__)` keep both branches. The report also self-checks a disabled hook definition and a disabled `ShengSleep` register call against the D64AP reference, so neither can make a link appear present. This is a host source report: no target build, boot, sleep or device result.

### Read only the stock device declarations

This [separate preflight](../../scripts/check-d93-interfaces.py) uses a flat, trusted **local** `SAMPLES` directory containing only the two inputs it needs: the original `BuildManifest.plist` and `kernelcache.release.iphone17`. It does not need the complete restore archive, the other IM4Ps, a system volume or a device. The real sample run needs Python 3.11+ and `lzfse`. The [synthetic regressions](../../scripts/test_check_d93_interfaces.py) do not need either sample or `lzfse`.

```sh
python3 -B scripts/check-d93-interfaces.py --samples "$SAMPLES"
python3 -B -O scripts/check-d93-interfaces.py --samples "$SAMPLES"
python3 -B -m unittest discover -s scripts -p 'test*d93*.py' -v
python3 -B -O -m unittest discover -s scripts -p 'test*d93*.py' -v
```

A successful run reports `status=declarations-only` and `preflight_only=true`. Missing, mismatched or malformed inputs must fail (exit 2). The D93AP 22G100 sample has 295 fileset images and 313 prelink metadata records. The check compares eight executable bundles, 14 class-name markers in the corresponding images, and five declared dependencies. A ninth, metadata-only bundle, `IOHIDEventDriver`, has four `IOHIDInterface` personalities bound to the executable `IOHIDFamily`. It is not a standalone image. The requested dependency version `1.5` and the observed provider version `2.0.0` are recorded separately; comparing strings does not prove compatibility or incompatibility.

These are the stock donor's display, HID, USB and accelerator declarations, **not** confirmation that a nuwa driver binds or that a method ABI matches. The kernel record establishes identity only. The seven existing D64AP ABI or symbol fixtures are not retargeted.

Six new static D93AP fixtures cover legacy display (368 slots), IOHIDDevice (207), IOHIDEventDriver (220), AppleUSBXDCI (273), AppleUSBXHCI (308) and IOAcceleratorES (168), 1,544 chained slots total. `scripts/check-d93-abi.py --kernelcache <decoded KC> --kc-image <XnuPrelink>` checks them against the stock D93AP collection. `scripts/nuwa_abi.py` selects fixtures from `UNIXNU_OS_PROFILE`; `unixnu-patches/0016-nuwa-ios18-accelerator-donor.patch` makes the 22G100 accelerator plan profile-aware; `scripts/check-build-pages.py --profile ios-18.6.2-22G100-d93ap` requires the D93AP display/USB/HID and GPU build-report digests. `scripts/fileset-22G100-d93ap-symbols.json` supplies 99 reviewed `com.apple.kernel` function anchors (including `_panic_with_options` at `0xfffffff00890f20c` for D93AP `CONFIG_EXCLAVES`), 14 data anchors, and 1 AMFI `__DATA_CONST` GOT site (`0xfffffff007df05f0` -> `_unixnu_kernel_stack_shift`). On 2027-01-02 Bitrise #43 (`c92af96`) linked the full 138-patch D93AP 16 KiB kernel with `unresolved closure references: 0; stubbed functions: 0` and passed `check-build-pages.py --profile ios-18.6.2-22G100-d93ap --expect 16384` (`binary_cpu_page=16384`, `split_16k=true`), and Bitrise #44 (`7f4953e`, `build_d93_userdata`) produced all 32 deterministic `SHNGROOT v2` sparse pieces (`image_sha256=28939ee208b5c096c55d567340fb6e3477be17da331f029fa3f5519d8b3bb683`). Offline verification passed (`verified_offline=true`); on-device boot and hardware verification remain `false` (audio HAL and D93 camera mount remain disabled).

### Optional complete restore validation

```sh
python3 -B scripts/d93_profile.py --unixnu "$U" --soc "$SOC" --samples "$SAMPLES" \
  --dtb "$U/out-d93/hardware.dtb" --ipsw "$RESTORE_IPSW" --archives "$ARCHIVES"
```

The [public IPSW catalog](https://api.ipsw.me/v4/ipsw/iPhone17,1/22G100) identifies the original Apple CDN file by length and SHA-256. For the two `.aea` files the SHA-384 of the entire ZIP member **does not equal** the corresponding BuildManifest `Digest`. Keep those manifest fields as separately checked metadata; do not infer the byte range they cover. `--ipsw` first checks the entire file against the catalog pin and the embedded manifest against its pin. `--archives` additionally compares each extracted file to the byte stream in that validated ZIP. Neither test decrypts the members or authenticates their APFS contents.

A configured status is expected; `board.example = true` on the D93AP override instructs the upstream build and release commands to stop. Repository package workflows default to D93AP and reject both iOS 18 profiles before selecting a seed or root policy. On 2027-01-02 the saved Bitrise Cloud config was updated through MCP to `OS_PROFILE: ios-18.6.2-22G100-d93ap` with fileset-reference/runtime/uefi caches limited to `ios-27.0.1-24A446`; the update returned no config warnings, and a subsequent readback confirmed the saved `OS_PROFILE` and the fileset-reference/runtime/uefi cache conditions. No build was triggered. Build #39 was for D64AP. Never reuse its cache or output for D93AP. D93AP inherits the three extra entries: default 678 B, confirm 691 B, USB debug 694 B, IDS 689 B, daily 698 B.

## Remaining evidence

1. Both system archives **and** both trustcache digests differ from D64AP's same-build Customer Erase identity. The hashes of the two original members are not raw APFS SHA-256 values. The two volume UUIDs, policies, verified root header and whole image hashes, and 32 sparse pieces must come from a matching D93AP build. The installation seed is not a system image.
2. Qualify the D93AP kernel interfaces (display/HID, USB and accelerator), initialization, complete patch series, camera data, audio routing and memory pressure on their own evidence. There is no inherited D64AP private address, binary fixup list or camera mount patch here. A D64AP CI success cannot release this guard.
3. Require an independent prelink 0/0, final boot/runtime/ADT validation and hardware regression before treating the new target as usable. No device write is part of these checks.

### Read-only raw volume handoff

`python3 -B scripts/check-d93-root.py DIR` expects two **regular files** `OS.raw.dmg`, `SystemOS.raw.dmg` (raw APFS, not stock archives or block devices), one `apfs-list.plist` from the same read-only capture and an independently recorded `capture.json` in that directory. Example schema; device identifiers are illustrative only:

```json
{
  "manifest_sha256": "f757c62b79b1440bdbccfbe2f2af616638b3b9e9483320da1baf2cc4324994f8",
  "read_only": true,
  "apfs_list_sha256": "<capture-time SHA-256 of the APFS listing>",
  "windows": {
    "OS": {"member": "043-19259-102.dmg.aea", "store": "disk4", "volume": "disk5s1", "image_sha256": "<OS raw SHA-256>"},
    "SystemOS": {"member": "043-19349-102.dmg.aea", "store": "disk40", "volume": "disk41s1", "image_sha256": "<SystemOS raw SHA-256>"}
  }
}
```

Only explicitly selected System or role-less volumes in distinct single-store containers are accepted. The tool checks the full raw hashes, NXSB geometry, container UUIDs and the selected volumes in the listing. It does not infer volume UUIDs from container or trustcache UUIDs. A successful result means **candidate-only**: internal agreement does not independently authenticate the capture, verify APFS contents, or establish a root policy.

## Idle sampling across governor revisions

At `9793fc1` the ordinary pre-push check passed, but the [separate seven checks](#run-all-seven-xnu-host-checks) stopped at item 4. The old test expected `lastT` to be updated immediately after reading the clock. The new governor first resets adaptive history on a repeated or reversed timestamp. The fix changes the host test only. It checks complete legacy or adaptive sampling sequences, exercises clock resets and inconsistent idle readings, and uses the C++ preprocessor to select the active board header. An unused header on a legacy checkout is harmless. A missing, commented-out, conditional-off or duplicate include on the adaptive path must not pass.

Use the **current** [idle test](../../tests/test_xnu_idle.py) and the [commands above](#reproduce-the-idle-dependency-check) in both Python modes. Pass `--device` pointing separately to `6068a2c`, `3eb8b7b`, `1cb9b7f` and `9793fc1`: each must pass eight groups in both C++ dialects. `78ec66c` must still fail specifically for the missing D93AP provider in all four D93AP groups. Then rerun all seven checks on the integrated checkout. Neither the idle test nor the [separate frame-floor replay](adaptive-frame.md#offline-checks-and-controls) proves a target link or a running governor.
