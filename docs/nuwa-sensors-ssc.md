# Xiaomi 13 Pro (nuwa, SM8550) SSC/ADSP sensors — Batch 17 + Batch 19 ALS/proximity follow-up

Status: **host-verified patch branch**, default still off in code (`sensors=0`/absent) but the board now sets
`sensors=371` (Phase 1.2 S1.3: `0x173 = 0x73 | 0x100` enables the sensor-PD FastRPC reverse file service; the iOS 27 override stays `sensors=115`); no device or CI run for this follow-up. Branch `batch19-sensors-als` in
`work/UniXNU-nuwa-sensors-als` from `8494b6b` (on mainline `212e711`). This follow-up qualifies the 22G100
`IOHIDEventDriver`/event ABI offline and adds ALS (type 12) and proximity (type 14) event dispatch, `copyEvent`
current-value replay, `setProperties` demand wiring and the MobileGestalt `ambient-light-sensor` gate. Real lux/proximity
still require the SSC QMI `0x190` stream and FastRPC file service on device, so auto-brightness/proximity/compass are
**not claimed working on device** until the device test below runs. `porting.toml` records the new input/display/
packaging/diagnostics paths and findings.

## What landed

| File | Purpose |
| --- | --- |
| `package/QcomQrtr.*` | Added non-announced local client ports (`qcom_qrtr_add_client`, `SHENG_QRTR_SENSOR_PORT = 2`); HELLO only announces real services; TX counters atomic for the sensor thread. Existing locator behaviour unchanged. |
| `package/ShengQrtr.h`, `package/ShengQrtr.c` | Tracks remote QMI service `0x190` (`sns_client`, `msm/adsp/sensor_pd`) from `NEW_SERVER`/`DEL_SERVER`/HELLO/BYE/link loss with a generation number; routes data on port 2 to a bound sensor client; exposes `sheng_qrtr_sensor_bind/send/status`. |
| `package/NuwaSensorsProto.*` | Portable QMI 0x190 / SSC protobuf codec: SUID lookup, sensor config/on-change/disable, responses, reports, SUID/attribute/sensor/proximity/error events, integer-only IEEE-754 conversions, axis maps. |
| `package/NuwaSensorsCore.*` | Single-threaded manager state machine: service transitions, SUID discovery, attribute negotiation/fallback, stream config/on-change/disable, sample conversion, proximity demand/replay, 250 ms orientation state machine. No samples are invented: callbacks happen only after a hub event. |
| `package/NuwaSensorsHid.*` | Portable HID policy: identities (`0xff00/3`, `0xff00/9`, `0xff00/0a`, `0x20/0x8a`, `0xff00/4`, `0xff00/8`), descriptors, combined keyboard-first descriptor, report packing (accel report 4 mg, gyro report 6 mrad/s, magnetometer report 7 mG, orientation report 5 + 64-bit timestamp child), stamping pairs, demand keys, MobileGestalt node mask and `sensors=` mode decoder. Batch19 ALS/prox helpers: event types 12/14, `nsh_event_replay`, `nsh_core_kind`, `nsh_gestalt_als_match`, light/prox `DeviceUsagePairs`. |
| `package/NuwaSensorHid.cpp/.h` | `IOHIDDevice` subclass (`NuwaSensorHid`) compiled with the pinned IOHIDFamily headers + source API; one device per kind, `Built-In` and `HIDDefaultBehavior` before start, event-driver stamping after attach, work-loop report dispatch, orientation replay, `'ashd'` `IOUserClient` for the orientation service and conditional `accel`/`gyro` IODeviceTree nodes. Batch19: on the qualified 22G100 build replaces the light/prox `IOHIDEventDriver` vptr with a PAC-resigned 220-slot copy whose `setProperties`/`copyEvent` slots call the hooks; dispatches original type 12/14 events via `dispatchEvent`; stamps `PrimaryUsagePage`/`PrimaryUsage` on the light/prox device itself for the MobileGestalt `ambient-light-sensor` property match. |
| `package/NuwaSensorsProbe.cpp/.h` | Kernel glue: one `nuwa-sensors` thread owns `NuwaSnsCore`, 8x1056 B ring from the ADSP thread (oversized packets rejected and counted as ring drops; `stats[2]` counts accepted packets only), service state snapshotted under the ring lock, `NuwaSnsMode` bitmask policy, magnetometer/ALS/prox stream setup, HID publish/unpublish and failure cleanup (unbind QRTR, free ring lock, release HID devices/work loop, reset `gStarted`). Batch19: forwards light/prox samples to `nuwa_sensor_hid_dispatch_light/proximity` and applies per-kind HID demand mailboxes from the `setProperties` hook to `nuwa_sns_core_demand`. |
| `package/NuwaSensorsRing.h` | Portable 8x1056 B packet ring: rejects >1056 B (including `NSP_QMI_MAX_JUMBO` jumbo reports) as `NSRING_OVERSIZED` before enqueue, never truncates; host-tested. |
| `package/HidInputProbe.cpp` | Registers `NuwaSensorHid` with the existing `preModLoad`/`postModLoad` sequence when `sensors` is set and starts the probe after `IOHIDResource` is up; touch/buttons path is byte-for-byte unchanged when `sensors` is absent. |
| `package/NuwaSensorsPack.*` | `SSCPACK1` read-only file-pack parser, canonicalizer/aliases (`/system/vendor`→`/vendor`, `/persist`→`/mnt/vendor/persist`), binary lookup, directory iteration, corruption checks. |
| `package/NuwaSensorsRpc.*` | FastRPC wire scaffolding: 40-byte invoke, 12-byte reply, context/SC helpers, buffer metadata layout (40 B/buffer + 128 B fds + 256 B crcs), read-only path policy. No kernel RPC listener yet (see blockers). SM8550 `kalama.dtsi` facts: `fastrpcglink-apps-dsp` intents `<0x64 64>`, ADSP compute CBs cb10..cb14 streams `0x1003/0x1063..0x1007/0x1067`, `qcom,fastrpc-adsp-sensors-pdr`; QRTR `qcom,no-wake-svc = <0x190>`. |
| `package/tests/nuwa_sensors_host.c`, `scripts/check-nuwa-sensors-host.py` | Host tests (1395 checks: Batch19 adds event-type/replay, core-kind mapping, Gestalt match and zero-lux checks) + runner, wired into `scripts/pre-push-check.py`. |
| `scripts/hid-event-22G100-d64ap.json` | Pinned 22G100 kernelcache event fixture: `IOHIDEventDriver` vptr and 220 `[target,diversity]` slots, method slots 44/198/201, constructor bindings, ambient-light/proximity body hashes and method prefixes. |
| `scripts/check-nuwa-sensors-22g100-abi.py` | Fixture validator; with `--kernelcache` + `--kc-image` re-qualifies all 220 chained-fixup slots, both constructor bodies and method prefixes against the 22G100 kernelcache. |
| `scripts/build-nuwa-legacy-display-27.py` | Compiles the C cores into the ADSP archive, builds `NuwaSensorHid.late.o` (same `__mod_init_func` strip/globalize as `NativeHidInput`), adds `NuwaSensorsProbe.o` to `libNativeLegacyDisplay.late.a`, adds any extra `IOHIDDevice` undefined symbols from `NuwaSensorHid.o` (e.g. `newUserClient`) to the generated bindings, and adds all new sources to the hash list. Batch19: emits `NuwaSensorEventAbi.h` + `hid-event-bindings.S`/`hid-event-addresses.S` trampolines only when the build's `hid-event` fixture exists (22G100); otherwise `NUWA_HID_EVENT_ABI 0` compiles the hooks out. |

## Data path

```
AdspProbe (adsp=2) ── GLINK "IPCRTR" ── ShengQrtr ── QRTR client port 2 ── remote QMI 0x190 (sensor_pd)
                                                   │  callbacks (ADSP thread): ring copy + wake
                                                   ▼
                                        NuwaSensorsProbe thread
                                        NuwaSnsCore ◄── QMI responses/reports
                                              │ sample/orientation callbacks
                                              ▼
                                        NuwaSensorHid (IOHIDDevice on IOHIDResource)
                                              │ handleReport (IOHIDEventDriver)
                                              ▼
                                        iOS HID event system
```

At boot `AdspProbe.cpp` already calls `sheng_qrtr_start()` when `adsp >= 2`; `ShengQrtr.c` advertises the existing
locator (`0x40`) and the new `msm/adsp/sensor_pd` entry was already in `kDomains`. No new ADSP client slot is consumed
(`AdspProbe` `kClients = 4` is already full: IPCRTR, fastrpcglink, adsp_apps, PMIC_RTR_ADSP_APPS).

The service callback writes node/port/instance/up/generation under `gRingLock`; the sensor thread snapshots all five
fields under the same lock before calling `nuwa_sns_core_server`, so a down→up transition cannot be split across reads.
`ShengQrtr.c` publishes a bound sensor client through two static slots (write the inactive slot completely, then
release-store the pointer); the immediate replay when binding to an already-up service runs synchronously on the
binding thread and must be non-blocking (the probe only records state and wakes its thread).

`NuwaSensorHid` uses the pinned `IOHIDFamily` headers in source-API mode (`-DNATIVE_HID_SOURCE_API=1`) and reuses the
existing `hid-bindings.S`/`hid-addresses.S` trampolines (same overridden `IOHIDDevice` methods as the pinned
`ShengHidInput`). `NativeHidInput` and its keyboard/buttons/touch device are untouched.

On the qualified 22G100 build, accelerometer/gyro/magnetometer/orientation still deliver input reports through
`handleReport`; ambient light and proximity instead build `IOHIDEvent` type 12/14 with the original 22G100
constructors and pass them to the attached `IOHIDEventDriver`'s original `dispatchEvent` (slot 198). The driver's
vptr is swapped to a PAC-resigned copy of the original 220-slot table with only `setProperties` (slot 44) and
`copyEvent` (slot 201) replaced: `setProperties` extracts `ReportInterval`/`DetectionMode` for the sensor thread, and
`copyEvent` returns the last real lux/near sample for CoreBrightness/backboardd and otherwise forwards to the
original method. No event is constructed without a real hub sample; copying a missing sample falls through to the
original `copyEvent`, which returns null for types 12/14.

## Boot arguments

The sensor path is **off by default** (`sensors` absent or 0: no allocation, no HID registration, no thread, no traffic).

| Argument | Meaning |
| --- | --- |
| `offline-hid-input=1` | Existing gate that loads `IOHIDFamily`, `IOHIDEventDriver` and waits for `IOHIDResource`; required for the sensor HID path. `offline-hid-home=1` is no longer required for sensors alone (touch/buttons still need it). |
| `adsp=2` | Existing ADSP/GLINK boot; without it the IPCRTR link never comes up. |
| `sensors=N` | Low 2 bits: 1 = publish HID + QRTR service tracking only; 2 = + SUID lookup and attributes; 3 = + streams, sample conversion and orientation. **0 coerces to 1.** Flags: `0x10` orientation service, `0x20` ambient light, `0x40` proximity, `0x80` sensor-only descriptor (debug; default is keyboard-collection first). So `113 = 0x71` is mode 1 (flags only, **no SUID lookup or streams**); full streams + orientation + light + prox is `3 | 0x10 | 0x20 | 0x40 = 0x73 = 115`; streams + light + prox without orientation is `0x63 = 99`; streams only is `3`. The board default is now `sensors=371` (`0x173 = 0x73 | 0x100`, bit `0x100` = FastRPC reverse file service, Phase 1.2 S1.3; the iOS 27 override stays `sensors=115`); the examples above reflect the Batch19 `sensors=115` baseline. |
| `sensors-mag=TYPE` | Magnetometer hub type (default `mag`; `sensors-mag=-` disables it; a type the hub lacks yields no samples). Always published/streamed when sensors run. |
| `sensors-hz=N` | Fixed motion rate (default 25, clamped 1..500; `sensors-hz=0` is clamped to 1 Hz, not demand-driven). `NuwaSnsCore` supports demand (`nsh_demand`/`nuwa_sns_core_demand`); Batch19 wires the `setProperties` hook (`ReportInterval` for motion, `DetectionMode` for proximity) through a per-kind mailbox to the sensor thread. |
| `sensors-axes=SPEC` | Placement map, e.g. `a-y+x+z,g+x+y+z,m+x+y+z`; identity default. |
| `sensors-als=TYPE` | ALS hub type (default `ambient_light`; a type the hub lacks simply yields no samples). |
| `sensors-prox=TYPE` | Proximity hub type (default `proximity`). |
| `sensors-als-scale=N` | ALS scale in permille (default 1000). |
| `sensors-prox-on=1` | Stream proximity at 5 Hz even without a detection demand (default: on-change on demand). |
| `sensors-log=0/1/2` | Trace verbosity (default 1, rationed; failures always print). |

Suggested bring-up: `sensors=3` first (accel/gyro/mag streams, no orientation/ALS/prox); then `sensors=0x13`
(19) for orientation only after reading the trap below, and `sensors=0x63` (99) / `sensors=0x73` (115) for ALS/prox
after event delivery is qualified. The board default is now `sensors=371` (0x173 = 0x73 | 0x100; iOS 27 override stays `sensors=115`).

### Diagnostics

* `native_sensors_stats[16]`: `[0]` stage (1 HID published, 2 thread running, 3 service up, negative error), `[1]`
  service transitions, `[2]` packets accepted into the ring, `[3]` core reports, `[4]` samples, `[5]` published HID mask,
  `[6]` ring drops (full or oversized >1056; never truncated), `[7]` core failures, `[8]` malformed, `[9]` requests sent,
  `[10]` responses, `[11]` last lux, `[12]` prox near, `[13]` prox raw ADC, `[14]` orientation state, `[15]` refused.
  Packets above 1056 bytes (e.g. QMI jumbo reports up to `NSP_QMI_MAX_JUMBO=10240`) are rejected before enqueue and
  counted in `[6]`; `nuwa_sns_core_receive` never sees a truncated packet. The IPCRTR GLINK channel offers 1024-byte
  intents, so jumbo support would require larger channel intents and ring slots (device-only).
* `native_sensors_text[96]`: last `[sensors] ...` line; the first 48 lines are also printed as `[nuwa-sensors] ...`.
* `native_sensor_hid[6][5]` (accel, gyro, orient, light, prox, mag): `[0]` 1 started / 2 refused / 3 driver stamped /
  4 bound with `IOHIDEvent` hooks (light/prox on 22G100), `[1]` reports accepted (light/prox: events dispatched),
  `[2]` refused (light/prox: hook qualification or event errors), `[3]` dropped (no event driver), `[4]` last IOReturn.
* `native_qrtr_stats[14]`: bit 0 sensor service up, bits 1..14 generation, bits 15..17 transition count;
  `native_qrtr_stats[15]`: data packets from a non-current sensor source dropped as stale. `BootLog.c` still prints only
  0..13 (untouched).

## HID publication shape

* Descriptor is keyboard collection first (73-byte report-1/2 keyboard collection, never sent), then the kind collection, so the generic
  keyboard personality takes the service and `IOHIDEventDriver` parses the sensor elements. `HIDDefaultBehavior=true`
  is set before `IOHIDDevice::start()` so the generic event personality matches; `Built-In=true` is also set before
  start because `IOHIDInterface` copies it at interface start (locationd looks it up only once). `sensors` bit `0x80`
  selects the sensor-only descriptor for comparison.
* Accelerometer: `0x20/0x73`, report 4, X/Y/Z `0x453..0x455` int16 mg, unit exponent -3. After the event driver attaches
  the driver and its `IOHIDInterface` parent are stamped `Built-In=true`, `PrimaryUsagePage=0xff00`,
  `PrimaryUsage=0x03`, `DeviceUsagePairs=[{0xff00,3},{0x20,0x73}]`.
* Gyroscope: `0x20/0x7a`, report 6, `0x457..0x459` int16 mrad/s, exponent -3; stamped `0xff00/9` with pairs
  `{0xff00,9},{0x20,0x7a}`.
* Magnetometer: vendor collection `0xff00/0x0a`, report 7, Sensor-page data fields `0x485..0x487` int16 mG (unit
  exponent -3; values are 16.16 uT × 10 rounded/clamped to int16), stamped `0xff00/0x0a` with pair `{0xff00,0x0a}`.
  This uses the reference descriptor shape for `IOHIDEventDriver`'s compass parser (event 21); 22G100 parser/scaling
  is not yet device-verified.
* Device orientation: `0x20/0x8a`, report 5, seven 1-bit flags page `0xff0c` usages `0x64..0x6a` (bit `1 << state`,
  states 1..6 in `UIDeviceOrientation` order) plus an AppleVendor Message physical collection `0xff00/0x23` with one
  64-bit `0xff15/2` timestamp element carrying `mach_absolute_time()` (10-byte report). Stamped `Built-In=true`,
  `PrimaryUsagePage=0x20`, `PrimaryUsage=0x8a`; a state decided before the driver attaches is replayed when it appears.
  Before start the device gets `IOCFPlugInTypes` (`7ACF5332-1A35-4893-87CB-BA64E1887FAE` → `AppleSPU.kext/PlugIns/AppleSPULib.plugin`),
  `NativeSandboxGrantProcess="backboardd,locationd"` (existing XNU grant patch), and `newUserClient` answers type `'ashd'`
  with an `IOUserClient` whose selectors 4/5/6 succeed (mirrors PaganiSensors). This avoids the `CLOrientationNotifier`
  null-dereference seen on 21H461; 22G100 still needs device verification.
* ALS/proximity: PaganiSensors policy descriptors (`0xff00/0x04`, `0xff00/0x08` with the Sensor-page
  report-interval/latency feature elements); proximity carries `Placement=1` and near mask `0x40`. On 22G100 the
  attached `IOHIDEventDriver` (generic class, not Apple's `AppleProxHIDEventDriver` / `AppleSPULib` personalities,
  because transport is `ADSP`, not `SPU`) is hooked through a PAC-resigned copy of its vtable. Real hub samples become
  `IOHIDEvent` type 12 (integer lux) and type 14 (`mask=0x40` near / 0 far, raw level), dispatched through the
  original `dispatchEvent`; `copyEvent` replays the cached last sample for clients (`-1` means no sample yet, while
  lux 0 is valid). Both devices also stamp `PrimaryUsagePage`/`PrimaryUsage` on themselves after start (and on the
  driver + `IOHIDInterface` parent in `stampDriver`) and emit `DeviceUsagePairs`; this satisfies the 22G100
  MobileGestalt `ambient-light-sensor` property match without any static device-tree claim.
* MobileGestalt: after a successful start with mode 3, IODeviceTree nodes `accel` and `gyro` are created under
  `/product` only for published services (never static in the board DT).
* Sample units: accelerometer m/s² → 16.16 g with iOS sign (rest face up = `-1 g` on Z), gyro rad/s → 16.16,
  magnetometer µT → 16.16, light lux rounded integer, proximity near=1/far=0 + raw ADC, axis maps applied after conversion.

## Qualified 22G100 `IOHIDEvent` ABI and MobileGestalt gate

Kernelcache pin: 22G100 `d64ap`, SHA-256 `56e7a9225d005eeccdde24de07a692b288e51b85de5e9525e2dcd2b8aa8af74d`.
`IOHIDEventDriver` vptr is `0xfffffff007db14a8`, 220 slots, each slot a chained authenticated fixup (IA key,
address-diversified, 16-bit per-slot diversity); header 16 bytes are zero. Verified slots:

| Method / constructor | Address | Diversity / type | Notes |
| --- | --- | --- | --- |
| `IOHIDEventDriver::setProperties` (slot 44) | `0xfffffff009cb8e5c` | `0x7c85` | hooked to read `ReportInterval` / `DetectionMode` then calls original |
| `IOHIDEventDriver::dispatchEvent` (slot 198) | `0xfffffff009c8f6dc` | `0x1134` | called unchanged via trampoline `(driver, event, 0)` |
| `IOHIDEventDriver::copyEvent` (slot 201) | `0xfffffff009cb956c` | `0xc748` | hooked for cached light/prox replay, then original (original handles only types 1/3/10) |
| ALS constructor (`IOHIDEvent` type 12) | `0xfffffff009c90a1c` | size `0x10c`, SHA-256 `3236a03f…` | `(ts, lux, ch0..ch3, options)`, integer lux |
| Proximity constructor (`IOHIDEvent` type 14) | `0xfffffff009c90c38` | size `0xf0`, SHA-256 `102477f8…` | `(ts, uint16 mask, uint32 level, options)` |

ARM64e PAC details used by `NuwaSensorHid.cpp`: object vptr is signed with DA key
(`ptrauth_key_asda`) and modifier `(0xcda1 << 48) | (driver_address & 0xffffffffffff)`; each method slot is signed
with IA key (`ptrauth_key_asia`) and modifier `(diversity << 48) | (slot_address & 0xffffffffffff)`. The replacement
table (`gDriverTable[2..221]`) copies the original two header words and re-signs all 220 slots for their new
addresses with the original per-slot diversities, replacing slots 44 and 201 with IA-stripped hook addresses
re-signed for those slots. Before swapping, `qualifyDriver` checks the original vptr and, for all 220 slots, both the
stripped target and that re-signing with the recorded diversity reproduces the original signed entry. On unbind the
original vptr is restored with the same DA modifier. Original methods and constructors are reached through
`bti c; b <target>` trampolines emitted into `hid-event-bindings.S` by the build script from the fixture. Fixture
`bindings` keys are Darwin Mach-O symbol names (leading `_` for the C `nuwa_*` trampolines) matching
`NuwaSensorHid.cpp`'s `extern "C"` declarations; the build script also asserts the generated object defines every
binding symbol before adding it to the archive.
`scripts/check-nuwa-sensors-22g100-abi.py --kernelcache … --kc-image …` re-verifies the fixture against the pinned
kernelcache (all 220 fixups, constructor body hashes, method prefixes).

For iOS 27 `24A446` no `hid-event-24A446*.json` fixture exists locally, so the build emits
`#define NUWA_HID_EVENT_ABI 0`, compiles out the hook code and keeps ALS/prox report-policy-only there. The `sensors=`
default-off and board budgets are unchanged.

**MobileGestalt `ambient-light-sensor` (22G100).** `Preferences +[PSBrightnessSettingsDetail
deviceSupportsAutoBrightness]` (and CoreBrightness's availability check) calls `MGGetBoolAnswer(@"ambient-light-sensor")`.
The obfuscated MG key is `lo3szoQ4sLy7o3+ZD0GcAQ` (base64(md5("MGCopyAnswer"+"ambient-light-sensor")) without `=`),
entry 366, bool callback `0x19e097ba0`. That callback builds
`IOPropertyMatch { PrimaryUsagePage = 0xff00, PrimaryUsage = 4 }` and calls `IOServiceGetMatchingService`, returning
true iff an `IOService` itself carries those properties. `NuwaSensorHid::start()` stamps them on the light device
after `IOHIDDevice::start()`, and `stampDriver()` stamps the event driver and its parent, so the MG gate is satisfied
as soon as the light service is published. `AppleARMBacklight.cpp` is untouched and has no ALS property role.

A separate MG question, key `Z+gc4OJwBMm2YaVtp4usig` (entry 794, int32 callback `0x19e09e41c`), reads
`IODeviceTree:/arm-io/aop/iop-aop-nub/als` under an obfuscated 97-character property key whose MG key form is
`SIC/2YcTF6ydv8Hfcn9THw` (the value is a 1..4 or 5..8 byte binary CFString read as int32/int64). That stock DT node
is not fabricated here; it is unrelated to the auto-brightness availability gate above.

## Host verification

```
python scripts/check-nuwa-sensors-host.py --cc gcc --no-sanitize
PASS nuwa sensors host: 1395 checks (protocol, float, axes, hid, pack, rpc, orientation, core, qrtr, ring)

python scripts/check-nuwa-sensors-22g100-abi.py --kernelcache <22G100 kernelcache.decompressed> --kc-image <kc_image dir>
PASS nuwa hid event 22G100 ABI: 220 slots, ambient light type 12, proximity type 14 (fixture + kernelcache)

python scripts/check-board-overrides.py
PASS: board.toml boot-arg budgets and iOS 27 override alignment (default=985, default+confirm=998,
      xnu-usb-debug=982, xnu-ids=996, ios-27.0.1-24A446=980, ios-27.0.1-24A446+confirm=993,
      ios-27.0.1-24A446/xnu-usb-debug=983 B)
```

`NuwaSensorHid.cpp` (both `NUWA_HID_EVENT_ABI=1` and `0`) and `NuwaSensorsProbe.cpp` also pass local host
`g++ -std=gnu++17 -fsyntax-only -Wall -Wextra` against stub IOHID/XNU headers (no `clang`/ARM build locally).

The host test runs a simulated hub (SUID/attribute/event exchanges, stream demand, timeouts, refusals, restarts,
malformed frames, reports without a SUID, per-kind lookup backoff, magnetometer sample conversion), a simulated DSP
on its own QRTR packet builder, ring boundary/oversize/wrap tests, synthetic `SSCPACK1` packs (including
zero/invalid header bounds), the FastRPC metadata layout/saturation, `sensors=` bitmask decode (including
113 vs 115), magnetometer HID descriptors/report packing/demand, ALS/prox event-type/replay/gestalt policy and
MobileGestalt node selection. Host tests do not prove that the nuwa ADSP sensor PD answers, that the 22G100
`IOHIDEventDriver` hooks install on hardware, or that the events satisfy CoreBrightness/backboardd.

`porting-record.py check` passes for the recorded base with 13 areas (see `porting.toml`).

## Review hardening (follow-up)

* **Ring/jumbo:** `NuwaSensorsRing.h` rejects packets >1056 bytes before enqueue (`NSRING_OVERSIZED`) and counts them in
  `stats[6]`; `stats[2]` counts accepted packets only. No truncation into malformed QMI and no 80 KiB ring BSS.
* **Service snapshot:** `sensorService` and the sensor thread snapshot node/port/instance/up/generation under
  `gRingLock`, preventing mixed-generation reads across a down→up transition.
* **Failure cleanup:** `nuwa_sensors_probe_start` calls `cleanupFailedStart()` on HID publish, ring-lock or thread-start
  failure: unbinds the QRTR sensor client, waits out in-flight callbacks, unpublishes HID devices
  (`nuwa_sensor_hid_unpublish`), frees `gRingLock`, clears service/ring/`gWakePending`/`stats[5]` state and resets
  `gStarted` for retry. `NuwaSensorHid::stop/free` clear `gDevice[kind]` and the unbound mask; the shared `gLoop` is
  released only after the last live device completes `IOHIDDevice::free()` (the exact teardown order is
  host-syntax-checked only and needs ARM CI/device validation).
* **Bind publication:** `ShengQrtr.c` uses two static sensor slots (write inactive slot, then release-publish pointer) and
  documents the immediate-replay thread contract; unbind stops delivery.
* **Bounds/policy:** reports without a SUID are dropped and counted `unexpected` (never routed to the first sensor);
  `lookup_tries` is per kind (`lookup_retry_at` remains the single global discovery backoff timestamp for the one
  in-flight lookup); `nspk_open` validates count/names/total before indexing; `nspr_metadata_size` saturates at
  `UINT32_MAX`; `qcom_qrtr_add_client` rejects port 0 in addition to the control port.

## Exact device-only / vendor dependencies (not in the repo)

1. **Sensor PD firmware and service.** `msm/adsp/sensor_pd` is already advertised by our locator, but the nuwa ADSP
   firmware (`adsp.mbn`/`adsp_dtb`) must actually host SSC and announce QMI service `0x190` on IPCRTR. On stock Android
   the sensor PD also expects the AP-side FastRPC file service (`/vendor/bin/sensors.qti`, listener
   `adsp_default_listener`) before physical sensor drivers get configs, calibration and registry — without it SUID
   enumeration may return no sensors. We implemented only the wire/pack/path policy scaffolding; the listener core,
   remotectl/apps_std/apps_mem serving and `next2` loop are still to be wired. The IPCRTR channel uses 1024-byte
   intents and the ring rejects packets >1056 bytes (`stats[6]`), so QMI jumbo reports above that are dropped rather
   than truncated; supporting jumbo needs larger channel intents/ring (device-only).
2. **FastRPC transport (device-only mapping).** GLINK channel `fastrpcglink-apps-dsp` is already opened by
   `AudioProbe.cpp` (`kClients=4` full in `AdspProbe.cpp`) and `QcomGlink.c` matches remote OPEN by name to the first
   local channel, so a second registration would conflict; sharing that channel requires audio-owned edits (suggested
   diff below). SM8550 `kalama.dtsi` facts: `fastrpcglink-apps-dsp` intents `<0x64 64>` (unlike Pagani's 385×24);
   ADSP compute CBs `cb10..cb14` map streams `0x1003/0x1063`, `0x1004/0x1064`, `0x1005/0x1065` (shared-cb=8, audio
   uses bank 5 in `NuwaAudioPd.h`), `0x1006/0x1066`, `0x1007/0x1067`. `cb11` (`0x1004/0x1064`) is the plausible
   sensors-PD bank (Pagani's provisional `bank=4` is unverified on SM8550); `qcom,fastrpc-adsp-sensors-pdr` is present,
   and `qcom,no-wake-svc=<0x190>` confirms sensor service 0x190. The arena must be physical memory below 4 GiB outside
   XNU's window and the chosen streams must be in pass-through; none of this has met the DSP yet.
3. **Stock vendor files (must come from the user's own nuwa dump; no blobs are committed).** From
   `proprietary-files.txt:1135-1195`:
   * `/odm/etc/sensors/config/`: `lsm6dso_0.json`, `sm8550_lsm6dso_0.json`, `ak991x_dri_0.json`,
     `sm8550_ak991x_0.json`, `sm8550_bmp5_0.json`, `sm8550_tcs3720.json`, `sm8550_tcs3720_fb.json`,
     `lightSensorConfig.json`, `sm8550_sx937x_0.json`, `sx937x_reg_0.json`, `sm8550_default_sensors.json`,
     `sm8550_dynamic_sensors.json`, `sm8550_irq.json`, `sm8550_power_0.json`, plus `sns_*.json` (e.g. `sns_mag_cal.json`,
     `sns_gyro_cal.json`, `sns_geomag_rv.json`, `sns_device_orient.json`, `sns_amd*.json`, `sns_hand_detect.json`,
     `sns_screen_down.json`, `sns_sar_algo*.json`).
   * `/vendor/etc/sensors/sns_reg_config` and `/vendor/etc/sensors/config/chre_dynamic_sensors.json`.
   * Runtime `/mnt/vendor/persist/sensors/` registry/calibration and `/sys/devices/soc0/*` identity. Stock HAL
     `sensors.xiaomi.v2.so` (`hals.conf` = `sensors.xiaomi.v2.so`, `device.mk` `sensors.xiaomi.v2`) and touch sensor
     virtual-proximity sysfs (`ear_sensor`/`hold_sensor`/`palm_sensor`) are the references for ALS curves/prox policy.
4. **Per-unit calibration/placement.** Default axes are identity and ALS scale 1000; the real LSM6DSO/TCS3720
   placement, lux curve and prox thresholds must be measured on device and supplied via `sensors-axes`/`sensors-als-scale`
   (or compiled policy after characterization). Nothing is faked.
5. **Orientation trap (mitigation added, 22G100 unverified).** On iOS 17.7 (21H461, J120) PaganiSensors found that
   publishing `0x20/0x8a` makes CoreMotion's `CLOrientationNotifier` open `AppleSPULib` on the service grandparent
   and null-dereference unless the device has `IOCFPlugInTypes` + an `'ashd'` `IOUserClient` (selectors 4/5/6) +
   a sandbox grant. T970 (iPadOS 17) worked with keyboard-first + the `0xff15/2` timestamp child without that user
   client. This branch adds `NuwaSensorSpuClient`, `IOCFPlugInTypes` and `NativeSandboxGrantProcess="backboardd,locationd"`
   (existing `zzw-native-adreno-sandbox-grant.patch`; no XNU change) before start. It has only been syntax-checked
   against stub headers; the 22G100 AppleSPULib plugin path/type and selectors remain device-verify-only. If the
   service crashes backboardd, boot without `0x10` (`sensors=99`) while keeping the mitigation in the tree.
6. **ALS/proximity event delivery (ABI qualified offline; device stream still blocked).** PaganiSensors reports that
   the original `IOHIDEventDriver` has no ambient-light parser and its proximity handler only knows masks 0/1, so it
   builds events with the original `IOHIDEvent` constructors and injects them through driver-table slots
   (`setProperties` 44, `dispatchEvent` 198, `copyEvent` 201). Batch19 now qualifies all of those for 22G100:
   constructor bodies/hashes, the 220-slot `IOHIDEventDriver` table, per-slot PAC diversities, vptr DA signing and
   hook installation with runtime re-qualification (`scripts/hid-event-22G100-d64ap.json`,
   `scripts/check-nuwa-sensors-22g100-abi.py`, `NuwaSensorEventAbi.h` generated at build). `NuwaSensorHid` dispatches
   type 12/14 events and replays them through `copyEvent`, and `NuwaSensorsProbe` wires `setProperties` demand to the
   core. Remaining blockers: real SSC QMI `0x190` sample flow (FastRPC file service/vendor configs/calibration),
   device verification of the PAC-signed copy and CoreBrightness/backboardd behavior, and 24A446 has no local
   event fixture so its hooks are compiled out (`NUWA_HID_EVENT_ABI 0`). Do not claim auto-brightness or proximity
   works until the device test below observes real samples and acceptance.
7. **MobileGestalt accel/gyro nodes (implemented, device-unverified).** `nuwa_sensor_hid_publish_gestalt` creates
   IODeviceTree `accel`/`gyro` nodes only after a successful mode-3 start and only for published services; the
   board's static DT is untouched.
8. **Auto-brightness Settings availability.** 22G100 `backboardd` disassembly shows
   `-[BKDisplayBrightnessController isAutoBrightnessAvailable]` calls
   `[brightnessSystem copyPropertyForKey:@"CBAutoBrightnessAvailable"]` and
   `-[BKDisplayBrightnessController isALSSupported]` calls `[brightnessSystem isAlsSupported]` (a selectors check
   via the BrightnessSystem/CoreBrightness object); it does not read an `AppleARMBacklight` property for ALS
   support. `AppleARMBacklight.cpp` publishes brightness controls (`backlight-control`, `force-brightness-control`,
   `IODisplayParameters`, calibration) but no ALS service/capability, and is not modified here. The Settings
   auto-brightness toggle is gated by `MGGetBoolAnswer(@"ambient-light-sensor")`, whose 22G100 callback
   (`0x19e097ba0`) matches an `IOService` with `PrimaryUsagePage=0xff00`, `PrimaryUsage=4`; `NuwaSensorHid` now
   stamps that identity on the light device and on the driver/parent once bound, so publishing the ALS descriptor
   (with `0x20`) enables the MG answer without AppleARMBacklight changes. Real auto-brightness still needs real lux
   values from SSC and type 12 event dispatch (`nuwa_sensor_hid_dispatch_light` + hook), which are implemented but
   device-unverified.
9. **Direct AP I2C/SPI is not the short path.** No LSM6DSO/AK0991x/BMP5/TCS3720/SX937x nodes exist in the local
   nuwa/kalama AP devicetrees; the vendor configs under `/odm/etc/sensors/config` and the sensor PD firmware own
   bus/IRQ/power configuration. Direct drivers would need those vendor configs, calibration and bus/power reverse
   engineering; the feasible path is SSC/QMI 0x190 + FastRPC file service.

## Boot-arg budget and the applied `board.toml` change

`PE_parse_boot_argn` parses decimal/0x/0b/octal values; `sensors=115` is 11 bytes, plus one separator space =
**12 B**. Before this follow-up: default 976, default+`confirm_args` (`data-reset=1`) 989, `xnu-usb-debug` 973,
`xnu-ids` 987, iOS 27 default 971 / +confirm 984 / `xnu-usb-debug` 974.

| Entry | Baseline | +` sensors=115` (12 B) | After dropping `-v` (-3 B) and adding `sensors=115` |
| --- | ---: | ---: | ---: |
| default | 976 | 988 | **985** |
| default + `confirm_args` | 989 | 1001 (FAIL >=1000) | **998** |
| `xnu-usb-debug` | 973 | 985 | **982** |
| `xnu-ids` | 987 | 999 | **996** |
| iOS 27 default | 971 | 983 | **980** |
| iOS 27 + confirm | 984 | 996 | **993** |
| iOS 27 `xnu-usb-debug` | 974 | 986 | **983** |

`113` (`0x71`) also costs 12 B (default+confirm 1001) and, worse, does **not** enable streams (its low two bits are
1); `99` (`0x63`) costs 11 B and still fails default+confirm (1000 B is not `<1000`); `3` costs 10 B and fits
(default+confirm 999) but omits orientation/ALS/prox. This branch therefore drops `-v` (3 B incl. separator) from
both base and iOS 27 `kernel_args` and adds `sensors=115` to both. `scripts/check-board-overrides.py` asserts the
new exact sizes and the `sensors=115` presence; `-v` was optional verbose console logging (the board keeps
`debug=0x14e`, `log*`, `log-sys=1`). Revert to `sensors=3` by removing the 12 B argument if orientation must stay off. **Phase 1.2 S1.3 update:** the 22G100 base default is now `sensors=371` (`0x173 = 0x73 | 0x100`; same 11 chars, budgets unchanged 985/998/982/996 B), the `ios-27.0.1-24A446` override still keeps `sensors=115`, and `scripts/check-board-overrides.py` asserts `sensors=371` in the base (rejecting `sensors=115`) and `sensors=115` in the iOS 27 override.

## Suggested diffs for shared/audio-owned files

### `porting.toml` (Batch19 updated)

`porting.toml` records:
* `input` area `paths` += `package/QcomQrtr.c`, `package/QcomQrtr.h`, `package/ShengQrtr.c`, `package/ShengQrtr.h`,
  `package/NuwaSensors*.c`, `package/NuwaSensors*.h`, `package/NuwaSensorHid.*`, `package/NuwaSensorsRing.h`,
  `package/tests/nuwa_sensors_host.c`, `scripts/check-nuwa-sensors-host.py`, `scripts/check-nuwa-sensors-22g100-abi.py`,
  `scripts/hid-event-22G100-d64ap.json`, `docs/nuwa-sensors-ssc.md`; Batch17 SSC finding/hardening finding, Batch19
  live-enable finding and Batch19 ALS/prox event/MG finding (host tests only).
* `configuration` area (owns `board.toml`, `scripts/check-board-overrides.py`): Batch19 budget finding with
  `sensors=115` and `-v` removal (985/998/982/996 B, iOS 27 980/993/983 B). `board.toml` unchanged by ALS follow-up. Phase 1.2 S1.3 later moved the base default to `sensors=371` (same 11 chars; budgets unchanged) and the check asserts 371 in base / 115 in iOS 27.
* `display` and `packaging` areas (both own `scripts/build-nuwa-legacy-display-27.py`): Batch19 findings noting the
  extra `NuwaSensorHid.o` IOHIDDevice binding scan (`newUserClient`) and the optional 22G100 `hid-event` fixture
  header + trampolines; archive layout unchanged on 24A446.
* `diagnostics` area: Batch19 finding noting 1395 sensor host checks, 22G100 ABI re-qualification and budget rechecks.

`porting-record.py check --device . --base 212e711` passes (14 areas).

### `.github/workflows/package.yml`

Already includes the 22G100 host check from Batch18 (not edited here):

```yaml
      - name: test nuwa SSC sensor host stack
        run: python3 scripts/check-nuwa-sensors-host.py --cc clang
```

### FastRPC channel sharing (`package/AdspProbe.cpp` / `package/AudioProbe.cpp`, audio-owned)

`AdspProbe.cpp` has `constexpr unsigned kClients = 4;` and `QcomGlink.c` maps a remote OPEN name to the first matching
local channel, so the sensor PD file service cannot register a second `fastrpcglink-apps-dsp` channel. Suggested shape:

```diff
--- a/package/AdspProbe.cpp
+++ b/package/AdspProbe.cpp
- constexpr unsigned kClients = 4, kQueue = 8;
+ constexpr unsigned kClients = 5, kQueue = 8;   // + shared fastrpc sensor PD (or expose AudioProbe's channel)
--- a/package/AudioProbe.cpp
+++ b/package/AudioProbe.cpp
+ // export a bind/send hook on the existing "fastrpcglink-apps-dsp" channel
+ // and route DSP invokes by (ctx & 0xff) == NSPR_PD_SENSORS (2) to NuwaSensorsRpc,
+ // returning remote replies on the same channel; PD 0/audio keeps the existing path.
```

Until this is merged (and the sensor PD SMMU streams/bank are read from the runtime ADT/DT), the FastRPC file service
is scaffolding only (`NuwaSensorsRpc.c` + `NuwaSensorsPack.c`, host-tested).

## Next device steps

1. Boot `adsp=2 offline-hid-input=1 sensors=371 sensors-log=2` (`371 = 0x173 = 0x73 | 0x100`; the pre-S1.3 baseline used `sensors=115`); inspect `hidutil list`/`ioreg -c NuwaSensorHid`
   (expect accel/gyro/mag/orientation/light/proximity devices; no fake samples), `ioreg -l -w0 | grep -E
   'PrimaryUsagePage|PrimaryUsage'` (light `0xff00/4`, prox `0xff00/8` with `Placement=1`),
   `native_qrtr_stats` (service `0x190` up), `native_sensors_stats`, `native_sensor_hid` (light/prox `[0] == 4`
   once their `IOHIDEventDriver` hooks are bound; `[1]` increments on real events; `[2]` non-zero means hook
   qualification/event failure), and `[nuwa-sensors]`/`[sensors]` lines. If `0x190` is still absent, `sensors`
   flag changes cannot produce data: capture `[adsp]`/`[qrtr]` and `native_qrtr_stats[14]/[15]`.
2. If the orientation service crashes backboardd (`CLOrientationNotifier`/AppleSPULib), boot with `sensors=99` to keep
   ALS/prox descriptors without orientation; keep the boot log.
3. If SUID lookups return none or no service appears, implement/verify the FastRPC file service (GLINK sharing,
   candidate bank 4 streams `0x1004/0x1064`, arena below 4 GiB) and build a pack from the user's stock nuwa
   `/odm/etc/sensors/config`, `/vendor/etc/sensors` and `/mnt/vendor/persist/sensors`; validate paths with
   `nspk_*`/`nspr_path_allowed`.
4. Verify the MobileGestalt gate and real events: after the light service publishes, `MGGetBoolAnswer`/Settings
   auto-brightness should stop reporting unsupported; watch `native_sensor_hid[LIGHT][0] == 4` and `[1]` advancing
   with real lux while `native_sensors_stats[11]` changes under changing light. For proximity, write
   `DetectionMode` through the HID service, observe `native_sensor_hid[PROX][0] == 4`, `[1]` on near/far changes and
   `copyEvent` replay without real samples before the first hub event. Characterize accelerometer/magnetometer axes
   (`sensors-axes`) against known orientations and validate compass scaling.
