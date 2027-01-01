<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->
# Optional frame-floor experiment on nuwa

**Off by default.** This optional XNU governor change is a host-tested experiment, not a deployed service. Do not count the presence of code, a boot argument or an old D64AP link as an active policy on a phone. The default boot menus, existing thermal limits, hardware protections, core-mask algorithm and GPU policy are unchanged.

## What the reference does and does not establish

The design reference is [yinwanxi/Uperf-Game-Turbo at f1e8c0b](https://github.com/yinwanxi/Uperf-Game-Turbo/commit/f1e8c0b4d8cf0ebee236f63c965a5027b53a2561). Its [v3 activity and exit rules](https://github.com/yinwanxi/Uperf-Game-Turbo/blob/f1e8c0b4d8cf0ebee236f63c965a5027b53a2561/config/README.md#L14-L71) and [time-scale documentation](https://github.com/yinwanxi/Uperf-Game-Turbo/blob/f1e8c0b4d8cf0ebee236f63c965a5027b53a2561/config/README.md#L267-L308) motivated separate responses to transient and sustained activity. Both static [8 Gen 2](https://github.com/yinwanxi/Uperf-Game-Turbo/blob/f1e8c0b4d8cf0ebee236f63c965a5027b53a2561/config/sdm8g2.json#L19-L110) and [module](https://github.com/yinwanxi/Uperf-Game-Turbo/blob/f1e8c0b4d8cf0ebee236f63c965a5027b53a2561/magisk/config/sdm8g2.json#L19-L110) configurations enable CPU handling but disable their separate scheduler module. The [initial CPU budgets](https://github.com/yinwanxi/Uperf-Game-Turbo/blob/f1e8c0b4d8cf0ebee236f63c965a5027b53a2561/config/sdm8g2.json#L463-L535) are not interchangeable with all presets. That repository names no nuwa-specific profile and does not provide the controller's implementation source at the pinned revision. Its [older scenario description is not a v3 contract](https://github.com/yinwanxi/Uperf-Game-Turbo/blob/f1e8c0b4d8cf0ebee236f63c965a5027b53a2561/README.md#L120-L122).

The nuwa implementation is independent. It neither runs Android components nor copies code, parameters, package rules or per-app settings. It does not implement Android's power model, budget exceptions, a foreground-game detector, FPS targeting, affinity changes or a replacement XNU scheduler. No watts, joules or frame-rate gains are implied.

## Hardware and inputs

- The [board's two E/P scheduling clusters](d93ap.md#sm8550-topology-and-native-ep-registration) differ from EPSS frequency domains d0 (CPUs 0–2), d1 (3–6) and d2 (7, X3). Only the existing d2 non-Turbo heavy-frame floor is eligible. Use the device's original LUT and arbiter. No new frequency table, separate boost request, GPU override or alternate thermal mechanism.
- [Adreno method counters](../../package/CpuFreqProbe.cpp) at indices 5 and 19 indicate method activity, including retries or failures. They miss Flex-only work. Do not read index 21 through a shorter array. An independent [display progress hint in the CPU path](../../package/CpuFreqProbe.cpp), direct-scanout `swapstat[10]`, advances after the confirmed slot changes; `[7]` and `[9]` may precede failed work. None of these is a frame rate or proof that two events represent the same frame.
- The backlight off notification can be delayed. A power-on notification, a completed blank or a platform-sleep transition invalidates the previous observation window. A pulse entirely between samples with no corresponding notification can be missed. More generally, scalar hints do not form an atomic multi-source snapshot. A zero panel-off flag alone cannot confirm a lit panel.
- Weak symbols may be absent or resolve to zero-filled fallbacks. Require positive evidence: a real HID event history, display and method progress, live sleep registration, valid fresh thermal input, known LMh status, trustworthy per-domain previous votes and frequency feedback. HID attach count is not proof of input delivery. Loss of evidence stops floor adaptation rather than inventing demand. The pre-existing busy, touch, hold, thermal, LMh and mask logic retains precedence.

## Decision boundaries

The [pure helper](../../package/NuwaAdaptiveFrame.h) uses the actual elapsed interval, not a poll count. Admission is limited to `cpufreq=4`, non-legacy thermal mode and the existing heavy-frame path with a nonzero frame window. There must already be HID activity in slots 4–6 and no startup failure in slot 7; a new event or boost prevents a continuing relaxation. It needs sustained d1 activity of at least 400‰ and d2 below 150‰ initially. A d2 rebound to 300‰ or above or d1 falling below 400‰ resets it. Each hint must show progress, without a gap above 64 ms. A reset, implausible counter jump or new sleep, blank or wake generation requires a new baseline. A small forward unsigned wrap is accepted.

| Qualified interval | Candidate d2 floor |
|---|---|
| Under 160 ms | Existing Prime percentage |
| 160 ms to under 640 ms | Rounded-up midpoint between the Prime and regular frame percentages |
| At least 640 ms | Existing regular frame percentage |

The regular percentage must be positive and below the Prime percentage, which cannot exceed 100. A lower candidate is not a forced lower vote: demand, LUT rounding, the existing decrease hold and all original limits still apply. The thresholds are design constants, not a calibration from phone traces.

The [governor](../../package/CpuFreqProbe.cpp) checks a fresh sample no older than three declared periods, thermal service readiness, no pressure, no active memory limitation, and enabled LMh with no pending limitation on each domain. CPU readings must be positive and below both 68 °C and the configured boost ceiling; memory below 75 °C and GPU below 76 °C, both positive. This conservatively excludes even an otherwise valid zero-temperature reading. For all three domains a missing or inconsistent prior vote, an EPSS reading below 88% of that vote, `0`, `0xff` or a reading above the domain's credible raw LUT peak vetoes adaptation. The peak includes Turbo before cap or floor filtering, uses only the rows before the repeated-frequency sentinel and rounds up to a 19.2 MHz state tick. An all-zero table or unusable upper bound supplies no authorization. This bound is used for validation, not to raise a vote. Low state while idle does not by itself establish clipping. Weak fallback zeros and stale cached caps cannot authorize entry.

## Before comparing modes

D64AP has a historical #38 build at `dc72f2c`. It predates this experiment. The old symbols are not a new target build, and an old archive cannot validate the header. A fresh build must register and hash the header alongside its consumer, rebuild the archive, verify the actual link, and show that the governor starts and receives usable inputs.

The guarded D93AP series is not a smaller working D64AP runtime. The earlier 21-entry subset lacked late-probe and platform sleep links despite `cpufreq=4` and `platform-sleep=1`. The [23-entry preflight](d93ap.md#reproduce-the-startup-and-platform-sleep-dependency-report) now supplies those source links, not proof of governor execution. The [legacy probe source](../../package/LegacyDisplayProbe.cpp) calls `sheng_cpufreq_probe` before thermal and other services become ready. The D64AP DEVELOPMENT+legacy reference calls the late probe after `IOKitBSDInit`; that historical path cannot establish D93AP runtime behavior. This is a multi-device startup sequence, not a CPU-only switch. The iOS configuration defaults to a 200 ms thermal period and mode 0 for `thermal-level` without additional overrides; the 100 ms setting in the macOS-only arguments does not apply. The current 22G100 builder still selects D64-specific display and HID inputs. Selecting an archive or finding a symbol does not establish execution. HID, direct scanout, sleep and thermal providers must each be proven independently. Do not add unrelated early/late calls or replace missing services with test stubs to claim the policy is active.

## Modes and comparison order

For normal operation leave the option absent. In an independently qualified future experiment, first obtain a **0/off** baseline; then run **1/observe** to compare candidate-only output against the same baseline; **2/apply** is a separate, deliberate experiment only after checking eligibility, protection and recovery results. Use explicit `cpufreq-adaptive=0`, `cpufreq-adaptive=1` or `cpufreq-adaptive=2`. Avoid a bare key: the platform parser can normalize a flag without a value to `1`. Do not infer that the software changed the selected boot entry or that a new mode has been deployed.

`[nuwa-frame] mode=… d2 min_candidate_pct=… min_applied_pct=…` reports minima sampled by the existing low-rate window logger. The two minima need not come from the same sample. A lower floor is neither proof of a lower written vote nor a power measurement. Missing lines do not imply zero demand or even that the thread started. The optional CPF1 ring records a post-decision state, not the matching pre-decision feedback. The iOS 22G100 main entries do not explicitly enable `log-power`.

Historical DPU totals, aggregated window votes and occasional thermal or GPU totals cannot fit per-window thresholds. Even a nominal two-second SHLOG sample does not align with changing governor intervals. Do not interpolate per-frame or per-window data. A future A/B collection must align elapsed time and mode, deltas for methods 5/19 and latch 10, blank, HID, display and sleep generations, per-domain busy levels, previous vote and pre-decision state versus the actual resulting vote, thermal sample age and per-domain temperatures, pressure, LMh, floor decision and recovery state. Presentation times and energy need independent measurements. These are requirements, not a claim that the existing traces provide those fields.

Compare on the same build, root, thermal envelope, input cadence, page size, display mode and workload. Match requested and effective CPU votes, masks and protection decisions separately. Off and observe must preserve the baseline decisions for identical histories; observe may produce diagnostics. Apply must never raise the frame floor for the same current inputs and state. Histories diverge after a real lower vote. The prior vote affects the next thermal/boost decision, so identical final clocks or masks across different histories are not an invariant.

### Recovery and known risk

A synthetic comparison before the recovery guard showed a specific risk: after d2 falls, a busy rebound can look unclipped against its own previous low vote while the baseline sees a shortfall against a higher one. This is not a physical trace. An application-only recovery guard must be armed by an actual lower d2 vote, not by a hypothetical candidate. If the old arbiter would otherwise select Turbo while feedback is pending, cap that request at the original non-Turbo maximum **before the other caps**. If it would not request Turbo, do not force a higher ticket. Only two consecutive eligible readings in the same wake generation with the previous maximum non-Turbo vote and EPSS feedback in the inclusive **98–102%** interval can requalify a pending Turbo request. An invalid second reading or an intervening wake epoch breaks the pair; the first new sample alone cannot restore it. If the original arbitration does not request Turbo or further limits apply, this is not a promise of a higher vote. Missing feedback may suppress it for an extended period; do not create a timeout that fakes confirmation. Dropping the adaptive window differs from clearing the recovery guard.

To restore baseline behavior, omit the experimental option or select explicit `0` in an independently qualified build configuration; do not carry experimental state between runs. Recheck the baseline and existing limits. This is not a hot-switch, flashing or rollback procedure for an installed device.

## Demand lookup

The governor's `busy<850` demand lookup no longer scans the sorted non-Turbo table from index 0 on every evaluation. A small helper returns the first row for a first-row request, otherwise binary-searches the same sorted table and clamps the result to the last row. This changes lookup cost only: LUT construction, sampling cadence, I/O order, the floor, quiet, boost, off and cap loops, every vote and the Turbo path are unchanged, and identical inputs select the same row as the previous scan.

Run the separate differential check (not one of the seven XNU preflights and not wired into pre-push):

```sh
python3 -B tests/test_nuwa_cpufreq_lookup.py --cxx g++
python3 -B -O tests/test_nuwa_cpufreq_lookup.py --cxx g++
```

It compares the current lookup with the `bd6aa29` linear scan over synthetic tables, replays the governor projection and rejects semantic mutants. Fewer key inspections are not a measurement of CPU time, energy or frame rate, and they say nothing about a device. A `d0` framing threshold outside the synthetic LUT rows is not covered by this test.

## Offline checks and controls

With trusted local source checkouts, run the [seven independent XNU preflights](d93ap.md#run-all-seven-xnu-host-checks) separately. The [host comparison](../../tests/test_nuwa_adaptive_frame.py) is an additional check, not part of the seven:

```sh
python3 -B tests/test_nuwa_adaptive_frame.py --device . --cxx g++
python3 -B -O tests/test_nuwa_adaptive_frame.py --device . --cxx g++
```

The old reference is the unmodified `2d7792f` CPU source; a source archive without the corresponding Git blob needs `--baseline` pointing to that exact file. A missing input is not a valid negative control. Verify C++17 and GNU++2b with warnings as errors. Include off/observe equivalence, a reachable applied-floor change, short and sustained activity, rebound and stale feedback, real touch and boost precedence, no or invalid providers, heat and LMh vetoes, sleep and wake, jumps and resets, modulo wrap, and old counterexamples. Keep per-window comparisons separate from closed-loop differences. Synthetic inputs prove neither real displays nor power use. The early implementation (`c9fe9d8`) is a **negative control**, not a standalone release. It could interpret an impossible high EPSS reading as useful feedback. Run the final test with `--device` pointing to that unchanged source checkout: it must reject the d0 raw-peak-plus-one case (`r0:109` on the synthetic LUT), exit 2. The corrected source checks all three raw peaks and both recovery bounds. A missing-input error does not count.

The build must include the [header's source digest](../../scripts/build-nuwa-legacy-display-27.py) in a freshly built legacy archive. An older digest list is unaware of the new header. The CPU-frame test, the separate XNU host runner and the normal pre-push suite test distinct surfaces. None alone is proof of target loading, responsiveness, energy savings or a working D93AP startup path.
