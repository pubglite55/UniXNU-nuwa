# QcomQshSensors (vendored subset)

Host-testable FastRPC reverse file service and SSCPACK1 sensor-registry pack parser from
[UniXNU/QcomQshSensors](https://github.com/UniXNU/QcomQshSensors) at commit
`c6d6e7a` (`fix(sensors): make FastRPC RX callback and wakeup lock-free to avoid ADSP GLINK priority inversion (#3)`).

Vendored verbatim (git blobs byte-identical to upstream, LF):

| File | SHA-256 |
| --- | --- |
| `SensorsPack.c` | `e7294252eb443a45711402ec486ba6e805e1a2f088c1d1130df1fb42b2a7b5e1` |
| `SensorsPack.h` | `3a21973df83e4d4733baa64283c4ae33f430b456f4c5acd6096b65cf216afced` |
| `SensorsRpc.c` | `17cdfee0e6779f4fb3be3a1a2de971e5e5f40957be5c7b818a729ea7c41dc93c` |
| `SensorsRpc.h` | `185cc75c95f612979ac8786ad36b9461276e9c81bf61cc41a4b4f3752a2f5c36` |
| `SensorsText.h` | `f1ded8c9d12adb15f7368e95abfd9b3fcae94c0f1d282ba1229e139869c68ce4` |

License: BSD-2-Clause-Patent (`SPDX-License-Identifier: BSD-2-Clause-Patent`,
`Copyright (c) 2026, UniXNU contributors. All rights reserved.`); see `LICENSE`.

## Scope

- `SensorsPack.c/.h` — SSCPACK1 read-only file pack: header/table validation, sorted-name
  lookup, child iteration, DSP path canonicalisation (`/system/vendor` -> `/vendor`,
  `/persist` -> `/mnt/vendor/persist`, `..` clamped at `/`).
- `SensorsRpc.c/.h` — FastRPC reverse file service for the ADSP sensors PD
  (`adsp_default_listener`, `apps_std`, `apps_mem`, `remotectl` open) over a 40-byte invoke
  / 12-byte response protocol, independent of the kernel through the `SsrOps` table.
- `SensorsText.h` — bounded one-line text builder used by `SensorsRpc.c`.

Only these five files are vendored. The kernel glue (`FuxiSensorsRpc.cpp`, the GLINK/SMMU
transport, `QcomQshHidService.cpp`, HID/ALS policy sources) and `tests/test_qsh_sensors.c`
remain upstream and are not part of this directory.

## Host checks

`scripts/check-nuwa-sensors-host.py` compiles `SensorsPack.c` and `SensorsRpc.c` with the
portable sensor sources, defines `NUWA_SENSORS_QSH_RPC=1`, and runs the QSH pack/RPC host
tests in `package/tests/nuwa_sensors_host.c` against a mock `SsrOps` (no hardware, no vendor
data). The optional `--pack <path>` feeds a real SSCPACK1 file (61 files / 8 dirs /
194,080 bytes for the SM8550 nuwa pack) through the parser; without it the pack-file step
prints `SKIP` and the run still passes.

These checks are host-only. Per upstream, the protocol layouts have not yet met a real DSP;
the kernel transport (S1.2) and device verification are separate steps.
