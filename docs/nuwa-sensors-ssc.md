# Xiaomi 13 Pro (nuwa, SM8550) SSC/ADSP sensors — Batch 17

Status: **host-verified scaffolding / first cut**, default off, no device or CI run. Branch `batch16-sensors-ssc` in
`work/UniXNU-nuwa-sensors` from mainline `7bb030e`. No `board.toml`, `.github/workflows/package.yml`, audio, power,
display or camera files were modified; `porting.toml` records the new input/display/packaging/diagnostics paths and
findings (commit `8099577`, updated with the review-hardening follow-up).

## What landed

| File | Purpose |
| --- | --- |
| `package/QcomQrtr.*` | Added non-announced local client ports (`qcom_qrtr_add_client`, `SHENG_QRTR_SENSOR_PORT = 2`); HELLO only announces real services; TX counters atomic for the sensor thread. Existing locator behaviour unchanged. |
| `package/ShengQrtr.h`, `package/ShengQrtr.c` | Tracks remote QMI service `0x190` (`sns_client`, `msm/adsp/sensor_pd`) from `NEW_SERVER`/`DEL_SERVER`/HELLO/BYE/link loss with a generation number; routes data on port 2 to a bound sensor client; exposes `sheng_qrtr_sensor_bind/send/status`. |
| `package/NuwaSensorsProto.*` | Portable QMI 0x190 / SSC protobuf codec: SUID lookup, sensor config/on-change/disable, responses, reports, SUID/attribute/sensor/proximity/error events, integer-only IEEE-754 conversions, axis maps. |
| `package/NuwaSensorsCore.*` | Single-threaded manager state machine: service transitions, SUID discovery, attribute negotiation/fallback, stream config/on-change/disable, sample conversion, proximity demand/replay, 250 ms orientation state machine. No samples are invented: callbacks happen only after a hub event. |
| `package/NuwaSensorsHid.*` | Portable HID policy: identities (`0xff00/3`, `0xff00/9`, `0x20/0x8a`, `0xff00/4`, `0xff00/8`), descriptors, combined keyboard-first descriptor, report packing (accel report 4 mg, gyro report 6 mrad/s, orientation report 5 + 64-bit timestamp child), stamping pairs and demand keys. |
| `package/NuwaSensorHid.cpp/.h` | `IOHIDDevice` subclass (`NuwaSensorHid`) compiled with the pinned IOHIDFamily headers + source API; one device per kind, `Built-In` before start, event-driver stamping after attach, work-loop report dispatch, orientation replay. |
| `package/NuwaSensorsProbe.cpp/.h` | Kernel glue: one `nuwa-sensors` thread owns `NuwaSnsCore`, 8x1056 B ring from the ADSP thread (oversized packets rejected and counted as ring drops; `stats[2]` counts accepted packets only), service state snapshotted under the ring lock, boot-arg policy, HID publish/unpublish and failure cleanup (unbind QRTR, free ring lock, release HID devices/work loop, reset `gStarted`). |
| `package/NuwaSensorsRing.h` | Portable 8x1056 B packet ring: rejects >1056 B (including `NSP_QMI_MAX_JUMBO` jumbo reports) as `NSRING_OVERSIZED` before enqueue, never truncates; host-tested. |
| `package/HidInputProbe.cpp` | Registers `NuwaSensorHid` with the existing `preModLoad`/`postModLoad` sequence when `sensors` is set and starts the probe after `IOHIDResource` is up; touch/buttons path is byte-for-byte unchanged when `sensors` is absent. |
| `package/NuwaSensorsPack.*` | `SSCPACK1` read-only file-pack parser, canonicalizer/aliases (`/system/vendor`→`/vendor`, `/persist`→`/mnt/vendor/persist`), binary lookup, directory iteration, corruption checks. |
| `package/NuwaSensorsRpc.*` | FastRPC wire scaffolding: 40-byte invoke, 12-byte reply, context/SC helpers, buffer metadata layout (40 B/buffer + 128 B fds + 256 B crcs), read-only path policy. No kernel RPC listener yet (see blockers). |
| `package/tests/nuwa_sensors_host.c`, `scripts/check-nuwa-sensors-host.py` | Host tests (1262 checks) + runner, wired into `scripts/pre-push-check.py`. |
| `scripts/build-nuwa-legacy-display-27.py` | Compiles the C cores into the ADSP archive, builds `NuwaSensorHid.late.o` (same `__mod_init_func` strip/globalize as `NativeHidInput`), adds `NuwaSensorsProbe.o` to `libNativeLegacyDisplay.late.a` and adds all new sources to the hash list. |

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

## Boot arguments

The sensor path is **off by default** (`sensors` absent or 0: no allocation, no HID registration, no thread, no traffic).

| Argument | Meaning |
| --- | --- |
| `offline-hid-input=1` | Existing gate that loads `IOHIDFamily`, `IOHIDEventDriver` and waits for `IOHIDResource`; required for the sensor HID path. `offline-hid-home=1` is no longer required for sensors alone (touch/buttons still need it). |
| `adsp=2` | Existing ADSP/GLINK boot; without it the IPCRTR link never comes up. |
| `sensors=N` | Low 2 bits: 1 = publish HID + QRTR service tracking only; 2 = + SUID lookup and attributes; 3 = + streams, sample conversion and orientation. Flags: `0x10` orientation service, `0x20` ambient light, `0x40` proximity, `0x80` sensor-only descriptor (debug; default is keyboard-collection first). |
| `sensors-hz=N` | Fixed motion rate (default 25, clamped 1..500; `sensors-hz=0` is clamped to 1 Hz, not demand-driven). `NuwaSnsCore` supports demand (`nsh_demand`/`nuwa_sns_core_demand`) but no `IOHIDEventDriver` property hook is wired yet. |
| `sensors-axes=SPEC` | Placement map, e.g. `a-y+x+z,g+x+y+z,m+x+y+z`; identity default. |
| `sensors-als=TYPE` | ALS hub type (default `ambient_light`; a type the hub lacks simply yields no samples). |
| `sensors-prox=TYPE` | Proximity hub type (default `proximity`). |
| `sensors-als-scale=N` | ALS scale in permille (default 1000). |
| `sensors-prox-on=1` | Stream proximity at 5 Hz even without a detection demand (default: on-change on demand). |
| `sensors-log=0/1/2` | Trace verbosity (default 1, rationed; failures always print). |

Suggested bring-up: `sensors=3` first (accel/gyro streams, no orientation/ALS/prox); then `sensors=0x13` for orientation
only after reading the trap below, and `0x33` / `0x53` for ALS/prox after event delivery is qualified.

### Diagnostics

* `native_sensors_stats[16]`: `[0]` stage (1 HID published, 2 thread running, 3 service up, negative error), `[1]`
  service transitions, `[2]` packets accepted into the ring, `[3]` core reports, `[4]` samples, `[5]` published HID mask,
  `[6]` ring drops (full or oversized >1056; never truncated), `[7]` core failures, `[8]` malformed, `[9]` requests sent,
  `[10]` responses, `[11]` last lux, `[12]` prox near, `[13]` prox raw ADC, `[14]` orientation state, `[15]` refused.
  Packets above 1056 bytes (e.g. QMI jumbo reports up to `NSP_QMI_MAX_JUMBO=10240`) are rejected before enqueue and
  counted in `[6]`; `nuwa_sns_core_receive` never sees a truncated packet. The IPCRTR GLINK channel offers 1024-byte
  intents, so jumbo support would require larger channel intents and ring slots (device-only).
* `native_sensors_text[96]`: last `[sensors] ...` line; the first 48 lines are also printed as `[nuwa-sensors] ...`.
* `native_sensor_hid[5][5]` (accel, gyro, orient, light, prox): `[0]` 1 started / 2 refused / 3 driver stamped,
  `[1]` reports accepted, `[2]` refused, `[3]` dropped (no event driver), `[4]` last IOReturn.
* `native_qrtr_stats[14]`: bit 0 sensor service up, bits 1..14 generation, bits 15..17 transition count;
  `native_qrtr_stats[15]`: data packets from a non-current sensor source dropped as stale. `BootLog.c` still prints only
  0..13 (untouched).

## HID publication shape

* Descriptor is keyboard collection first (73-byte report-1/2 keyboard collection, never sent), then the kind collection, so the generic
  keyboard personality takes the service and `IOHIDEventDriver` parses the sensor elements. `sensors` bit `0x80`
  selects the sensor-only descriptor for comparison.
* Accelerometer: `0x20/0x73`, report 4, X/Y/Z `0x453..0x455` int16 mg, unit exponent -3. After the event driver attaches
  the driver and its `IOHIDInterface` parent are stamped `Built-In=true`, `PrimaryUsagePage=0xff00`,
  `PrimaryUsage=0x03`, `DeviceUsagePairs=[{0xff00,3},{0x20,0x73}]`.
* Gyroscope: `0x20/0x7a`, report 6, `0x457..0x459` int16 mrad/s, exponent -3; stamped `0xff00/9` with pairs
  `{0xff00,9},{0x20,0x7a}`.
* Device orientation: `0x20/0x8a`, report 5, seven 1-bit flags page `0xff0c` usages `0x64..0x6a` (bit `1 << state`,
  states 1..6 in `UIDeviceOrientation` order) plus an AppleVendor Message physical collection `0xff00/0x23` with one
  64-bit `0xff15/2` timestamp element carrying `mach_absolute_time()` (10-byte report). Stamped `Built-In=true`,
  `PrimaryUsagePage=0x20`, `PrimaryUsage=0x8a`; a state decided before the driver attaches is replayed when it appears.
* Ambient light / proximity: PaganiSensors policy descriptors (`0xff00/0x04`, `0xff00/0x08` with the Sensor-page
  report-interval/latency feature elements); proximity carries `Placement=1` and near mask `0x40`. Samples are converted
  (lux, near/raw) and tracked in stats, but **no input report is fabricated**: see the event-delivery blocker below.
* Sample units: accelerometer m/s² → 16.16 g with iOS sign (rest face up = `-1 g` on Z), gyro rad/s → 16.16, light lux
  rounded integer, proximity near=1/far=0 + raw ADC, axis maps applied after conversion.

## Host verification

```
python scripts/check-nuwa-sensors-host.py --cc gcc --no-sanitize
PASS nuwa sensors host: 1262 checks (protocol, float, axes, hid, pack, rpc, orientation, core, qrtr, ring)

python scripts/pre-push-check.py --base 7bb030e --unixnu "C:\Users\L1872\Desktop\nuwa ios\.tmp\UniXNU-13774047"
ALL PRE-PUSH CHECKS PASSED ... (kernel_args=976/1000 B; step 7 nuwa: 13 structured areas checked)

python ../../.tmp/UniXNU-main/scripts/porting-record.py check --device . --base 7bb030e
nuwa: 13 structured areas checked
```

The host test runs a simulated hub (SUID/attribute/event exchanges, stream demand, timeouts, refusals, restarts,
malformed frames, reports without a SUID, per-kind lookup backoff), a simulated DSP on its own QRTR packet builder,
ring boundary/oversize/wrap tests, synthetic `SSCPACK1` packs (including zero/invalid header bounds) and the FastRPC
metadata layout/saturation. Host tests do not prove that the nuwa ADSP sensor PD answers.

`porting-record.py check` passes for `--base 7bb030e` and `--base d1c2a75` (13 areas) with the `porting.toml` entries
recorded in commit `8099577` and the hardening follow-up.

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
   `AudioProbe.cpp` and `QcomGlink.c` matches remote OPEN by name to the first local channel, so a second registration
   would conflict; `AdspProbe.cpp` `kClients=4` is full. Sharing that channel and adding a client slot require edits in
   audio-owned files (suggested diff below). The sensor PD compute context bank and SMMU streams are not identified by
   local DT: mainline `kalama.dtsi` only has `qcom,fastrpc-adsp-sensors-pdr` and compute CBs `cb10..cb14` with streams
   `0x1003/0x1063..0x1007/0x1067`. Pagani's provisional `bank=4` is not verified for nuwa; the arena must be physical
   memory below 4 GiB outside XNU's window and the chosen streams must be in pass-through.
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
5. **Orientation trap.** On iOS 17.7 (21H461, J120) PaganiSensors found that publishing `0x20/0x8a` makes CoreMotion's
   `CLOrientationNotifier` open `AppleSPULib` on the service grandparent and null-dereference unless the device has
   `IOCFPlugInTypes` + an `'ashd'` `IOUserClient` (selectors 4/5/6) + `NativeSandboxGrantAll`. T970 (iPadOS 17) worked
   with keyboard-first + the `0xff15/2` timestamp child without that user client. iOS 18.6.2/22G100 behaviour is
   unverified; we did not add an unqualified `IOUserClient`, so orientation is **off by default** (`0x10`). Do not enable
   in a daily boot before boot-log verification.
6. **ALS/proximity event delivery.** PaganiSensors reports that the original `IOHIDEventDriver` has no ambient-light
   parser and its proximity handler only knows masks 0/1, so it builds events with the original `IOHIDEvent`
   constructors and injects them through qualified driver-table slots (`setProperties` slot 44, `copyEvent` slot 201).
   Our `NuwaSensorHid` is report-driven only; ALS/prox devices currently publish the policy descriptors and keep
   converted values in stats (and the core/sample path is tested), but no `IOHIDEvent` is dispatched. Qualifying the
   22G100 constructor symbols/table slots (or a report-based driver path) is device-only work; keep `0x20`/`0x40` off
   until then.
7. **MobileGestalt accel/gyro nodes.** Pagani creates IODeviceTree `accel`/`gyro` nodes only when streams run; our probe
   does not create DT nodes and `board.toml`/DT are untouched.

## Suggested diffs for forbidden/shared files

### `board.toml` (+ `scripts/check-board-overrides.py`)

Appending `sensors=3` costs 10 bytes and keeps every command line below 1000 B:

| Entry | Current | With ` sensors=3` |
| --- | ---: | ---: |
| default | 976 | 986 |
| default + `confirm_args` | 989 | 999 |
| `xnu-usb-debug` | 973 | 983 |
| `xnu-ids` | 987 | 997 |

```diff
--- a/board.toml
+++ b/board.toml
@@ kernel_args
- "offline-hid-home=1", "..."
+ "offline-hid-home=1", "sensors=3", "..."
--- a/scripts/check-board-overrides.py
+++ b/scripts/check-board-overrides.py
- require(len(base_cmdline) == 976, ...)
+ require(len(base_cmdline) == 986, ...)
- require(sizes['xnu-usb-debug'] == 973, ...)
+ require(sizes['xnu-usb-debug'] == 983, ...)
- require(sizes['xnu-ids'] == 987, ...)
+ require(sizes['xnu-ids'] == 997, ...)
```

(Keep it out of default until device verification; `sensors=3` alone is the first bring-up step.)

### `porting.toml` (landed in `8099577`, updated with hardening)

`porting.toml` now records:
* `input` area `paths` += `package/QcomQrtr.c`, `package/QcomQrtr.h`, `package/ShengQrtr.c`, `package/ShengQrtr.h`,
  `package/NuwaSensors*.c`, `package/NuwaSensors*.h`, `package/NuwaSensorHid.*`, `package/NuwaSensorsRing.h`,
  `package/tests/nuwa_sensors_host.c`, `scripts/check-nuwa-sensors-host.py`, `docs/nuwa-sensors-ssc.md`; Batch17 SSC
  finding and hardening finding (host tests only).
* `display` and `packaging` areas (both own `scripts/build-nuwa-legacy-display-27.py`): findings noting the new sensor
  objects/late-object/ring header/source hashes added to the archive build.
* `diagnostics` area (owns `scripts/pre-push-check.py`): finding noting the new `check-nuwa-sensors-host.py` step.

`porting-record.py check --device . --base 7bb030e` and `--base d1c2a75` pass (13 areas).

### `.github/workflows/package.yml`

Add next to the other 22G100 host checks (not edited per assignment):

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

1. Boot `adsp=2 offline-hid-input=1 sensors=3 sensors-log=2`; inspect `native_qrtr_stats` (service `0x190` up),
   `native_sensors_stats`, `native_sensor_hid` and `[nuwa-sensors]`/`[sensors]` lines; confirm SUID events arrive.
2. If SUID lookups return none, capture the DSP's FastRPC file opens (needs the shared channel) and build a pack from
   the user's stock nuwa `/odm/etc/sensors/config`, `/vendor/etc/sensors` and `/mnt/vendor/persist/sensors`; validate
   paths with `nspk_*`/`nspr_path_allowed`.
3. Characterize accelerometer axes (`sensors-axes`) against known orientations; enable `0xFF00/3` + `0xFF00/9` HID.
4. Only after boot-log checks, test `sensors=0x13` orientation with screen/rotation observers (watch for
   `CLOrientationNotifier`/AppleSPULib failure); then qualify ALS/prox event dispatch.
