#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Read-only host gate for UFS + Wi-Fi + sensor SMMU coexistence (SM8550 / nuwa).

Host-only and read-only. The gate never programs an SMMU, touches a controller, a
device, USB or the pinned sources: it verifies the pinned revisions, re-checks the
source facts the coexistence argument rests on, applies
patches/shengufs/nuwa-smmu-adopt-firmware-bank.patch to a temporary copy of the pinned
ShengUfs SmmuTakeover.h (d9cdb02), and runs a pure register-planning probe over
synthetic snapshots with the real caller inputs.

Run from the device tree root:
  python -B tests/test_smmu_coexistence_gate.py
  python -B tests/test_smmu_coexistence_gate.py --report path/to/report.json
  set SHENGUFS_DIR=<pinned ShengUfs checkout>   (if no sibling worktree has it)

Verdict semantics:
  * stock (d9cdb02) refuses the historical firmware handoff: an expected failure of
    the old driver, not a regression;
  * the old board patch "adopts" bank 2 / bank 1 / bank 0 / the shared top bank 69
    without any observation of the bank's SCTLR / CBAR / CBA2R triple, and it breaks
    the pinned upstream test at line 25 (the low-bank special case, left untouched);
  * therefore no safe takeover is proven and the production takeover logic stays as is.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PROBE = Path(__file__).resolve().parent / 'smmu_coexistence_probe.cpp'

# Pinned revisions (gitlink of drivers/ShengUfs at the baseline commit) and file digests.
PIN_SENGUFS = 'd9cdb02ce0f9a601224612cbbc791dc71c101801'
SHA_SMMU_TAKEOVER = '0e96bf65ea565ecb592cff3ef076ad9e83d266a607f6598d565e7dd7f241594a'
SHA_SMMU_TAKEOVER_PATCHED = 'a009875e446bf21ecb7c74667d236309244084778fa2d8073a7f0e17717c8a81'
SHA_UPSTREAM_TEST = '5e39493fb4ad1a7c50df51b5777e257e72f0aeedfa8bac8d6837768f25ec33d7'
SHA_ADOPT_PATCH = '1beeaf8cbf65bbbd1ab2a251dc30d99b50348fe0b28a6ba5c6495d2bb8d4957e'
SHA_NATIVE_UFS = '7fba7f220eae323f86a79d7a7a452db062250efcd621872f458974eedb6a18d3'
SHA_ROOT_QUEUE = 'b211e1291532e520766567d6bf1b31853c0a0edadc4e8dedc88cf5844f189fcd'
SHA_SMMU_BYPASS = '65437c260c34c17b9514085847f729babb10b93fc468b9eca23d8b6e68037b8d'

# Real caller inputs read from the pinned sources (see docs/architecture/smmu-coexistence-gate.md).
UFS_STREAM, UFS_DMA, UFS_MAIN_START, UFS_DIAG_BYTES = 0x60, 0x8cb5e9000, 1, 16384
WIFI_STREAM, WIFI_DMA, WIFI_BYTES = 0x1401, 0x9c900000, 8 << 20
SENSOR_STREAM, SENSOR_DMA, SENSOR_BYTES = 0x1004, 0xd0800000, 0x800000
AUDIO_STREAM, AUDIO_DMA, AUDIO_BYTES = 0x1001, 0xd0000000, 64 * 1024
UFS_SIZES = {'kDmaBytes': 2138112, 'kDmaBytesEightSlots': 1089536, 'kDmaBytesOneSlot': 139264}

# Decision rows of the probe matrix: (result, bank, slot, adopt, move, reuse, writes).
# (scenario, order, caller, stream, bytes)
EXPECTED_KEY_ROWS = {
    'stock': {
        ('clean', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('clean', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('clean', 'diag', 'ufs-diag', 96, 16384): ('ok', 69, 127, 0, 0, 0, 5),
        ('clean', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('clean', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('clean', 'main', 'ufs-main', 96, 2138112): ('ok', 68, 127, 0, 0, 0, 5),
        ('clean', 'main', 'wifi', 5121, 8388608): ('ok', 67, 126, 0, 0, 0, 5),
        ('duplicate', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('duplicate', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('duplicate', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('duplicate', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('duplicate', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('duplicate', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('duplicate', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-bank-out-of-range', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-bank-out-of-range', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-bank-out-of-range', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-bank-out-of-range', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-bank-out-of-range', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-bank-out-of-range', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-bank-out-of-range', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-handoff', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-handoff', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff-both', 'diag', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-both', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-both', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-both', 'main', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-both', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-both', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-both', 'main', 'wifi', 5121, 8388608): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-first', 'diag', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-first', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('firmware-handoff-shared-first', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-first', 'main', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-first', 'main', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('firmware-handoff-shared-first', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-first', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff-shared-last', 'diag', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-last', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-shared-last', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-last', 'main', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-last', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-shared-last', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-last', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff-shared-type1', 'diag', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-type1', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('firmware-handoff-shared-type1', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-type1', 'main', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-type1', 'main', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('firmware-handoff-shared-type1', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-type1', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff-triple', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-handoff-triple', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-triple', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-triple', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-handoff-triple', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-triple', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-triple', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('low-bank', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('low-bank', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('low-bank', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('low-bank', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('low-bank', 'main', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('low-bank', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('low-bank', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('masked', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('masked', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('masked', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('masked', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('masked', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('masked', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('masked', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('own-type1', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type1', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type1', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type1', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type1', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type1', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type1', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('own-type2', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type2', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type2', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type2', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type2', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type2', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type2', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('own-type3', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type3', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type3', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type3', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type3', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type3', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type3', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('s2cr-zero', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('s2cr-zero', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('s2cr-zero', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('s2cr-zero', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('s2cr-zero', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('s2cr-zero', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('s2cr-zero', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('top-ours-bypass', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-ours-bypass', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-ours-bypass', 'diag', 'ufs-diag', 96, 16384): ('ok', 69, 5, 0, 0, 1, 0),
        ('top-ours-bypass', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-ours-bypass', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-ours-bypass', 'main', 'ufs-main', 96, 2138112): ('ok', 68, 5, 0, 1, 0, 4),
        ('top-ours-bypass', 'main', 'wifi', 5121, 8388608): ('ok', 67, 127, 0, 0, 0, 5),
        ('top-ours-stage1', 'diag', 'audio', 4097, 65536): ('ok', 68, 0, 0, 0, 0, 5),
        ('top-ours-stage1', 'diag', 'sensor', 4100, 8388608): ('reserved context bank is not a bypass bank', 0, 0, 0, 0, 0, 0),
        ('top-ours-stage1', 'diag', 'ufs-diag', 96, 16384): ('reserved context bank not bypass', 0, 0, 0, 0, 0, 0),
        ('top-ours-stage1', 'main', 'audio', 4097, 65536): ('ok', 68, 0, 0, 0, 0, 2),
        ('top-ours-stage1', 'main', 'sensor', 4100, 8388608): ('reserved context bank is not a bypass bank', 0, 0, 0, 0, 0, 0),
        ('top-ours-stage1', 'main', 'ufs-main', 96, 2138112): ('ok', 68, 5, 0, 1, 0, 4),
        ('top-ours-stage1', 'main', 'wifi', 5121, 8388608): ('ok', 67, 127, 0, 0, 0, 5),
        ('top-shared-clean', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-shared-clean', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-shared-clean', 'diag', 'ufs-diag', 96, 16384): ('reserved context bank already used', 0, 0, 0, 0, 0, 0),
        ('top-shared-clean', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-shared-clean', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-shared-clean', 'main', 'ufs-main', 96, 2138112): ('ok', 68, 5, 0, 1, 0, 4),
        ('top-shared-clean', 'main', 'wifi', 5121, 8388608): ('ok', 67, 127, 0, 0, 0, 5),
    },
    'patched': {
        ('clean', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('clean', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('clean', 'diag', 'ufs-diag', 96, 16384): ('ok', 69, 127, 0, 0, 0, 5),
        ('clean', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('clean', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('clean', 'main', 'ufs-main', 96, 2138112): ('ok', 68, 127, 0, 0, 0, 5),
        ('clean', 'main', 'wifi', 5121, 8388608): ('ok', 67, 126, 0, 0, 0, 5),
        ('duplicate', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('duplicate', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('duplicate', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('duplicate', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('duplicate', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('duplicate', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('duplicate', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-bank-out-of-range', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-bank-out-of-range', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-bank-out-of-range', 'diag', 'ufs-diag', 96, 16384): ('firmware stream bank out of range', 0, 0, 0, 0, 0, 0),
        ('firmware-bank-out-of-range', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-bank-out-of-range', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-bank-out-of-range', 'main', 'ufs-main', 96, 2138112): ('firmware stream bank out of range', 0, 0, 0, 0, 0, 0),
        ('firmware-bank-out-of-range', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-handoff', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff', 'diag', 'ufs-diag', 96, 16384): ('ok', 2, 2, 1, 0, 1, 5),
        ('firmware-handoff', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-handoff', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff', 'main', 'ufs-main', 96, 2138112): ('ok', 2, 2, 1, 0, 1, 5),
        ('firmware-handoff', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff-both', 'diag', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-both', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-both', 'diag', 'ufs-diag', 96, 16384): ('ok', 2, 2, 1, 0, 1, 5),
        ('firmware-handoff-both', 'main', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-both', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-both', 'main', 'ufs-main', 96, 2138112): ('ok', 2, 2, 1, 0, 1, 5),
        ('firmware-handoff-both', 'main', 'wifi', 5121, 8388608): ('ok', 3, 3, 1, 0, 1, 5),
        ('firmware-handoff-shared-first', 'diag', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-first', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('firmware-handoff-shared-first', 'diag', 'ufs-diag', 96, 16384): ('adopted context bank shared with another stream', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-first', 'main', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-first', 'main', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('firmware-handoff-shared-first', 'main', 'ufs-main', 96, 2138112): ('adopted context bank shared with another stream', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-first', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff-shared-last', 'diag', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-last', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-shared-last', 'diag', 'ufs-diag', 96, 16384): ('reserved context bank already used', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-last', 'main', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-last', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-shared-last', 'main', 'ufs-main', 96, 2138112): ('reserved context bank already used', 0, 0, 0, 0, 0, 0),
        ('firmware-handoff-shared-last', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff-shared-type1', 'diag', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-type1', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('firmware-handoff-shared-type1', 'diag', 'ufs-diag', 96, 16384): ('ok', 2, 2, 1, 0, 1, 5),
        ('firmware-handoff-shared-type1', 'main', 'audio', 4097, 65536): ('ok', 69, 5, 0, 0, 0, 2),
        ('firmware-handoff-shared-type1', 'main', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('firmware-handoff-shared-type1', 'main', 'ufs-main', 96, 2138112): ('ok', 2, 2, 1, 0, 1, 5),
        ('firmware-handoff-shared-type1', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('firmware-handoff-triple', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-handoff-triple', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-triple', 'diag', 'ufs-diag', 96, 16384): ('ok', 2, 2, 1, 0, 1, 4),
        ('firmware-handoff-triple', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('firmware-handoff-triple', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('firmware-handoff-triple', 'main', 'ufs-main', 96, 2138112): ('ok', 2, 2, 1, 0, 1, 4),
        ('firmware-handoff-triple', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('low-bank', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('low-bank', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('low-bank', 'diag', 'ufs-diag', 96, 16384): ('ok', 1, 0, 1, 0, 1, 4),
        ('low-bank', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('low-bank', 'main', 'sensor', 4100, 8388608): ('ok', 69, 1, 0, 0, 0, 5),
        ('low-bank', 'main', 'ufs-main', 96, 2138112): ('ok', 1, 0, 1, 0, 1, 4),
        ('low-bank', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('masked', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('masked', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('masked', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('masked', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('masked', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('masked', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('masked', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('own-type1', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type1', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type1', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type1', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type1', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type1', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type1', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('own-type2', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type2', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type2', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type2', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type2', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type2', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type2', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('own-type3', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type3', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type3', 'diag', 'ufs-diag', 96, 16384): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type3', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('own-type3', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('own-type3', 'main', 'ufs-main', 96, 2138112): ('conflicting UFS stream mapping', 0, 0, 0, 0, 0, 0),
        ('own-type3', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('s2cr-zero', 'diag', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('s2cr-zero', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('s2cr-zero', 'diag', 'ufs-diag', 96, 16384): ('ok', 0, 2, 1, 0, 1, 5),
        ('s2cr-zero', 'main', 'audio', 4097, 65536): ('ok', 69, 4, 0, 0, 0, 2),
        ('s2cr-zero', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 5),
        ('s2cr-zero', 'main', 'ufs-main', 96, 2138112): ('ok', 0, 2, 1, 0, 1, 5),
        ('s2cr-zero', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('top-ours-bypass', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-ours-bypass', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-ours-bypass', 'diag', 'ufs-diag', 96, 16384): ('ok', 69, 5, 0, 0, 1, 0),
        ('top-ours-bypass', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-ours-bypass', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-ours-bypass', 'main', 'ufs-main', 96, 2138112): ('ok', 69, 5, 1, 0, 1, 4),
        ('top-ours-bypass', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('top-ours-stage1', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-ours-stage1', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-ours-stage1', 'diag', 'ufs-diag', 96, 16384): ('ok', 69, 5, 1, 0, 1, 4),
        ('top-ours-stage1', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-ours-stage1', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-ours-stage1', 'main', 'ufs-main', 96, 2138112): ('ok', 69, 5, 1, 0, 1, 4),
        ('top-ours-stage1', 'main', 'wifi', 5121, 8388608): ('ok', 68, 127, 0, 0, 0, 5),
        ('top-shared-clean', 'diag', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-shared-clean', 'diag', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-shared-clean', 'diag', 'ufs-diag', 96, 16384): ('reserved context bank already used', 0, 0, 0, 0, 0, 0),
        ('top-shared-clean', 'main', 'audio', 4097, 65536): ('ok', 69, 3, 0, 0, 0, 2),
        ('top-shared-clean', 'main', 'sensor', 4100, 8388608): ('ok', 69, 0, 0, 0, 0, 2),
        ('top-shared-clean', 'main', 'ufs-main', 96, 2138112): ('ok', 68, 5, 0, 1, 0, 4),
        ('top-shared-clean', 'main', 'wifi', 5121, 8388608): ('ok', 67, 127, 0, 0, 0, 5),
    },
}

# Per (build, scenario) digest of every probe row, so drift in any row fails the gate.
# Reproduce the rows with: python -B tests/test_smmu_coexistence_gate.py --report out.json
EXPECTED_DIGESTS = {
    ('stock', 'clean'): (17, 'fa6f93247d3cc146bbe932efff01b97a764d8fdf9faf929090b3b0da7713f9d0'),
    ('stock', 'duplicate'): (17, '0da9268bf257461d075c4dd40b5db86a95a161ac72bff9b5cea962dce2bfac78'),
    ('stock', 'firmware-bank-out-of-range'): (17, '452325918b7acde00fc577771ae82e37b82ee2510d5306f0c991dc29dd4baa44'),
    ('stock', 'firmware-handoff'): (17, 'e37a2968aab04a1b34c982d36608c33bf3259be65fc3a333c89f9cc062d1a43b'),
    ('stock', 'firmware-handoff-both'): (17, 'eefc5df9eca80068065c0ea95a3121ae1df7bf14e50a291baf62b65121790781'),
    ('stock', 'firmware-handoff-shared-first'): (17, '658a3112c83567a02257d3a884f7b2e0e3eaa8f9642d14e640f5ecece0955c7d'),
    ('stock', 'firmware-handoff-shared-last'): (17, 'c7a974e006d1e27b319a704d9a7de09a33497ab1e933166632b97f97687f7e9b'),
    ('stock', 'firmware-handoff-shared-type1'): (17, 'ae203a8040127508ae8f738b51c9872f9ad507ae4c3188a83b7bfb097cc56d22'),
    ('stock', 'firmware-handoff-triple'): (17, 'ecfe726d13e7a3698c87fbb3dffea9e21300f33efe6a583c316d87cded0d02f5'),
    ('stock', 'low-bank'): (17, '12e42324d7fe1b845494e9a462a571419c3d42a65e54a15df43e20067b757cd1'),
    ('stock', 'masked'): (17, '4c27cceadc3bdc6c8629e307cd73306c6af53d04cfddce53366ce4507af1c8c3'),
    ('stock', 'own-type1'): (17, '5651904389d7373e1777f211e70fd5b277009c00f7b4c0dfcf2a78fc865ab324'),
    ('stock', 'own-type2'): (17, '28ca90f6b978a678185ff2541b2bc6c01d874400244d91f094c8ccf2dd0d8cb5'),
    ('stock', 'own-type3'): (17, '03db015dbf14a1711182633cc65e06f8706cabbc09d428e20b5f4fb09bbef029'),
    ('stock', 's2cr-zero'): (17, '5ed4e5ca2e65cafaa4f61e5694c364efbea22ab8289d797c4553de2356b45af1'),
    ('stock', 'top-ours-bypass'): (17, '23e78b4acca2e82d01ab9f92934fe9db1d483e3ccf766b417fd142b9c751ac79'),
    ('stock', 'top-ours-stage1'): (17, '0f5259e29ac5fea3d7e90955eb9a41de3490f2145c2617da51520ac74b381486'),
    ('stock', 'top-shared-clean'): (17, 'f1385b3d62ef6103cf3f33f4b57e7c61270609ca062ec5eff7b210028ae63227'),
    ('patched', 'clean'): (17, 'fa6f93247d3cc146bbe932efff01b97a764d8fdf9faf929090b3b0da7713f9d0'),
    ('patched', 'duplicate'): (17, '0da9268bf257461d075c4dd40b5db86a95a161ac72bff9b5cea962dce2bfac78'),
    ('patched', 'firmware-bank-out-of-range'): (17, 'a8dbb39e9398a38ee80970bdd564f635c10cc2e737e7b77f8dbcf074787dd35d'),
    ('patched', 'firmware-handoff'): (17, '142af484d812fd68cbf9edcd724e0333ea1a56fac5bd6eebf2e53b07af2e97cb'),
    ('patched', 'firmware-handoff-both'): (17, '2d192693fc1921d8b4fd680bd33c4bf75d2fe46bf4739dfe8e9fb1713e0145d0'),
    ('patched', 'firmware-handoff-shared-first'): (17, 'cf8209c3827ad3855d7919a77f17ec4357bd33f86e444019e17d26afd280a4f0'),
    ('patched', 'firmware-handoff-shared-last'): (17, '5c41318dda6f63abbb15de3bfa04d31bf6565906aca233384c9b3a1867836b0b'),
    ('patched', 'firmware-handoff-shared-type1'): (17, 'd84781b281449b70bed57d35273844ab0800d1ff059d026340b6dd74a34db1bb'),
    ('patched', 'firmware-handoff-triple'): (17, '2abab6473b53a28124148a4ef00e8fc66313dc7fb6fda5607990606641ac0ff8'),
    ('patched', 'low-bank'): (17, '1a0fe799a34b8cf34b251fd1f05dad09e99fcd2a1d6af8780dd746a817957f21'),
    ('patched', 'masked'): (17, '4c27cceadc3bdc6c8629e307cd73306c6af53d04cfddce53366ce4507af1c8c3'),
    ('patched', 'own-type1'): (17, '5651904389d7373e1777f211e70fd5b277009c00f7b4c0dfcf2a78fc865ab324'),
    ('patched', 'own-type2'): (17, '28ca90f6b978a678185ff2541b2bc6c01d874400244d91f094c8ccf2dd0d8cb5'),
    ('patched', 'own-type3'): (17, '03db015dbf14a1711182633cc65e06f8706cabbc09d428e20b5f4fb09bbef029'),
    ('patched', 's2cr-zero'): (17, 'a44cd20c829267dc1b96c12b729938cb990fb2a7a88a901ccd63ba81b984ef69'),
    ('patched', 'top-ours-bypass'): (17, 'c30002371b1cf021e4a04bc6f7ae1ef85ad763888373eb5f5c7b6964136d7d8e'),
    ('patched', 'top-ours-stage1'): (17, '9ada6e7534a77734bfd4d8ce5e036f4979adc957bf7de315f481bf00c14cac9b'),
    ('patched', 'top-shared-clean'): (17, 'f1385b3d62ef6103cf3f33f4b57e7c61270609ca062ec5eff7b210028ae63227'),
}

# Register writes of the planner on the chosen bank, recorded verbatim by the probe.
EXPECTED_TRACES = {
    ('stock', 'firmware-handoff', 1): {'error': 'conflicting UFS stream mapping'},
    ('stock', 'firmware-handoff', 0): {'error': 'conflicting UFS stream mapping'},
    ('stock', 'firmware-handoff-triple', 1): {'error': 'conflicting UFS stream mapping'},
    ('stock', 'firmware-bank-out-of-range', 1): {'error': 'conflicting UFS stream mapping'},
    ('stock', 'low-bank', 0): {'error': 'conflicting UFS stream mapping'},
    ('stock', 'top-ours-stage1', 1): {
        'bank': 68, 'slot': 5, 'pre_cbar': 0, 'pre_cba2r': 0, 'pre_sctlr': 0,
        'writes': [(0xc4000, 0), (0x1910, 1), (0x1110, 0x10000), (0xc14, 0x44)]},
    ('patched', 'firmware-handoff', 1): {
        'bank': 2, 'slot': 2, 'pre_cbar': 0, 'pre_cba2r': 0, 'pre_sctlr': 0,
        'writes': [(0x82000, 0), (0x1808, 1), (0x1008, 0x10000), (0xc08, 2), (0x808, 0x80000060)]},
    ('patched', 'firmware-handoff', 0): {
        'bank': 2, 'slot': 2, 'pre_cbar': 0, 'pre_cba2r': 0, 'pre_sctlr': 0,
        'writes': [(0x82000, 0), (0x1808, 1), (0x1008, 0x10000), (0xc08, 2), (0x808, 0x80000060)]},
    # Counterfactual triple (CBAR/CBA2R set, SCTLR.M=1): the plan is unchanged and the first
    # write zeroes SCTLR of the adopted bank, clearing stage 1 it never read.
    ('patched', 'firmware-handoff-triple', 1): {
        'bank': 2, 'slot': 2, 'pre_cbar': 0x10000, 'pre_cba2r': 1, 'pre_sctlr': 0x61,
        'writes': [(0x82000, 0), (0x1008, 0x10000), (0xc08, 2), (0x808, 0x80000060)]},
    ('patched', 'firmware-bank-out-of-range', 1): {'error': 'firmware stream bank out of range'},
    ('patched', 's2cr-zero', 1): {
        'bank': 0, 'slot': 2, 'pre_cbar': 0, 'pre_cba2r': 0, 'pre_sctlr': 0,
        'writes': [(0x80000, 0), (0x1800, 1), (0x1000, 0x10000), (0xc08, 0), (0x808, 0x80000060)]},
    ('patched', 'low-bank', 0): {
        'bank': 1, 'slot': 0, 'pre_cbar': 0x10000, 'pre_cba2r': 1, 'pre_sctlr': 0,
        'writes': [(0x81000, 0), (0x1004, 0x10000), (0xc00, 1), (0x800, 0x80000060)]},
    ('patched', 'top-ours-stage1', 1): {
        'bank': 69, 'slot': 5, 'pre_cbar': 0x10000, 'pre_cba2r': 1, 'pre_sctlr': 0x61,
        'writes': [(0xc5000, 0), (0x1114, 0x10000), (0xc14, 0x45), (0x814, 0x80000060)]},
}


# S2CR decode cross-check, kept separate from the scenario matrix.
# ARM SMMUv2 (ARM IHI 0062D.c) S2CR: TYPE = bits [17:16] (0b00 Translation, 0b01 Bypass,
# 0b10 Fault, 0b11 Reserved), CBNDX = bits [7:0]. The pinned SmmuTakeover.h reads the same
# split: `bool translates = ((s2cr >> 16) & 3) == 0;` and `(s2cr & 255)`. A zero register is
# TYPE=Translation with CBNDX 0, not Bypass; TYPE=1 is architectural Bypass (the pinned
# package/SmmuBypass.h records that a TYPE=BYPASS S2CR reads back as FAULT on this firmware).
ARM_S2CR_TYPE = {0: 'Translation', 1: 'Bypass', 2: 'Fault', 3: 'Reserved'}
EXPECTED_DECODE = {
    'zero': (0x0, 0, 0),
    'handoff': (0x2, 0, 2),
    'type1-bypass': (0x10002, 1, 2),
    'type2-fault': (0x20002, 2, 2),
    'type3-reserved': (0x30002, 3, 2),
}
# Behaviour of our own stream (SMR=0x80000060) for each decode: TYPE=0 is accepted as a
# translating mapping (stock refuses it as conflicting, the old patch adopts it); TYPE=1/2/3
# are refused by both builds.
EXPECTED_DECODE_BEHAVIOUR = {
    'handoff': {'stock': 'conflicting UFS stream mapping', 'patched': 'ok'},
    'own-type1': {'stock': 'conflicting UFS stream mapping', 'patched': 'conflicting UFS stream mapping'},
    'own-type2': {'stock': 'conflicting UFS stream mapping', 'patched': 'conflicting UFS stream mapping'},
    'own-type3': {'stock': 'conflicting UFS stream mapping', 'patched': 'conflicting UFS stream mapping'},
}


class GateError(RuntimeError):
    pass


def check(ok, message):
    if not ok:
        raise GateError(message)


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(args, cwd=None):
    return subprocess.run([str(a) for a in args], cwd=cwd, capture_output=True, text=True)


def find_compiler():
    for name in (os.environ.get('CXX'), 'g++', 'clang++', 'c++'):
        if name:
            path = shutil.which(name)
            if path:
                return path
    raise GateError('no C++ compiler found (set CXX)')


def check_gitlink():
    r = run(['git', 'ls-tree', 'HEAD', 'drivers/ShengUfs'], ROOT)
    check(r.returncode == 0, f'git ls-tree failed: {r.stdout}{r.stderr}')
    line = r.stdout.strip()
    check(line.startswith(f'160000 commit {PIN_SENGUFS}'),
          f'drivers/ShengUfs gitlink changed ({line!r}); re-review the SMMU handoff before updating')


def find_pinned_shengufs():
    candidates = []
    env = os.environ.get('SHENGUFS_DIR')
    if env:
        candidates.append(Path(env))
    candidates.append(ROOT / 'drivers/ShengUfs')
    candidates.extend(sorted(ROOT.parent.glob('*/drivers/ShengUfs')))
    seen, notes = [], []
    for path in candidates:
        if path in seen:
            continue
        seen.append(path)
        needed = {
            'SmmuTakeover.h': SHA_SMMU_TAKEOVER,
            'tests/SmmuTakeover.cpp': SHA_UPSTREAM_TEST,
            'NativeUfs.cpp': SHA_NATIVE_UFS,
            'RootQueue.h': SHA_ROOT_QUEUE,
        }
        ok = all((path / name).is_file() for name in needed)
        if ok:
            for name, digest in needed.items():
                if sha256(path / name) != digest:
                    ok = False
                    notes.append(f'{path}: {name} digest differs from the pinned d9cdb02 content')
                    break
        else:
            notes.append(f'{path}: not a ShengUfs checkout')
        if ok:
            r = run(['git', '-C', path, 'rev-parse', 'HEAD'])
            if r.returncode == 0 and r.stdout.strip() != PIN_SENGUFS:
                notes.append(f'{path}: HEAD {r.stdout.strip()} != {PIN_SENGUFS}')
                continue
            return path
    raise GateError('no pinned ShengUfs d9cdb02 checkout found; set SHENGUFS_DIR.\n  ' + '\n  '.join(notes))


def body(text, signature, end_marker, label):
    check(text.count(signature) == 1, f'{label}: expected exactly one anchor {signature!r}')
    start = text.index(signature)
    end = text.index(end_marker, start)
    return start, text[start:end]


def line_of(text, index):
    return text[:index].count('\n') + 1


def check_sources(sheng):
    facts = {}
    native = (sheng / 'NativeUfs.cpp').read_text('utf-8')
    queue = (sheng / 'RootQueue.h').read_text('utf-8')
    bypass = (ROOT / 'package/SmmuBypass.h').read_text('utf-8')
    sensors = (ROOT / 'package/NuwaSensorsFastRpc.cpp').read_text('utf-8')
    sensors_rpc = (ROOT / 'drivers/QcomQshSensors/SensorsRpc.h').read_text('utf-8')
    audio = (ROOT / 'package/AudioProbe.cpp').read_text('utf-8')
    patch = (ROOT / 'patches/shengufs/nuwa-smmu-adopt-firmware-bank.patch').read_text('utf-8')

    # Main path (hostBringUp): queue stop, UFS stream 0x60 with startFromTop=1, then Wi-Fi 0x1401.
    start, bringup = body(native, 'static bool hostBringUp (const char **why)',
                          'namespace {\nstatic uint32_t be32w', 'NativeUfs.cpp hostBringUp')
    stop = 'if (!hostStopQueue (why)) return false;'
    ufs_main = 'smmuBypassStream (0x60, gHost.smmuMap, report, gHost.phys, gHost.dmaBytes, 1);'
    wifi = 'smmuBypassStream (0x1401, extraMap, extraReport, 0x9c900000ULL, 8ULL << 20, 1);'
    reserve = 'Reserve top context bank (banks - 1) exclusively for SmmuBypass.h shared bypass streams'
    for anchor in (stop, ufs_main, wifi, reserve):
        check(bringup.count(anchor) == 1, f'hostBringUp: expected anchor {anchor!r} once')
    check(bringup.index(stop) < bringup.index(ufs_main) < bringup.index(wifi),
          'hostBringUp: expected hostStopQueue -> UFS -> Wi-Fi order')
    facts['main_path'] = {
        'file': 'drivers/ShengUfs/NativeUfs.cpp',
        'queue_stop_line': line_of(native, start + bringup.index(stop)),
        'ufs_line': line_of(native, start + bringup.index(ufs_main)),
        'wifi_line': line_of(native, start + bringup.index(wifi)),
        'ufs_stream': UFS_STREAM, 'ufs_start': UFS_MAIN_START,
        'wifi_stream': WIFI_STREAM, 'wifi_dma': WIFI_DMA, 'wifi_bytes': WIFI_BYTES,
        'top_bank_reserved_for_bypass': True,
    }

    # Diagnostic path (adoptAndRead): UFS stream 0x60 with the default startFromTop=0.
    start, adopt = body(native, 'void NativeUfs::adoptAndRead (unsigned level)',
                        '// Read-only dump of the request list the firmware left', 'NativeUfs.cpp adoptAndRead')
    diag = 'smmuBypassStream (0x60, smmuMap, smmuReport, phys, 16384);'
    check(adopt.count(diag) == 1, 'adoptAndRead: expected the 5-argument smmuBypassStream call once')
    check(not re.search(r'smmuBypassStream \(0x60, smmuMap, smmuReport, phys, 16384,\s*\d', adopt),
          'adoptAndRead: unexpected explicit startFromTop on the diagnostic call')
    facts['diagnostic_path'] = {
        'file': 'drivers/ShengUfs/NativeUfs.cpp',
        'ufs_line': line_of(native, start + adopt.index(diag)),
        'ufs_stream': UFS_STREAM, 'ufs_start': 0, 'ufs_bytes': UFS_DIAG_BYTES,
        'wifi_stream': None,
    }

    # hostStopQueue: proves the UFS controller's request list stopped, nothing about Wi-Fi/sensors.
    _, stop_body = body(queue, 'static bool hostStopQueue (const char **why)',
                        "// The request list's physical address", 'RootQueue.h hostStopQueue')
    for reg in ('0x30', '0x34', '0x58', '0x78', '0x20', '0x24', '0x60'):
        check(reg in stop_body, f'hostStopQueue: expected UFSHCI register {reg}')
    stop_code = re.sub(r'//[^\n]*|/\*.*?\*/', '', stop_body, flags=re.S).lower()
    for token in ('smmu', 'wifi', 'extra', 'sensor', '0x1401', '0x9c900000'):
        check(token not in stop_code,
              f'hostStopQueue: unexpected {token!r}; the gate expects the stop to cover only the UFS controller')
    facts['queue_stop'] = {
        'file': 'drivers/ShengUfs/RootQueue.h',
        'proves': 'UFS controller request list stopped (UTRLRSR=0) only; no Wi-Fi or sensor stream is touched',
    }

    # package/SmmuBypass.h: the shared bypass bank is the top bank (banks - 1).
    check('p.bank = banks - 1;' in bypass, 'SmmuBypass.h: expected the top bank banks-1 for shared bypass streams')
    check('smmu_plan_bypass(' in bypass and 'smmu_plan_bypass_scan(' in bypass, 'SmmuBypass.h: planners missing')
    facts['bypass_planner'] = {'file': 'package/SmmuBypass.h', 'shared_bank': 'banks - 1 (69 with IDR1=0x60000046)'}

    # Real coexistence callers: sensors (FastRPC) and audio probe.
    for anchor in ('constexpr uint16_t kStreams[] = {0x1004u, 0x1084u, 0x1064u};',
                   'constexpr uint64_t kArenaPa = 0xd0800000ULL;',
                   'smmu_plan_bypass(&io, kStreams[i], gArenaPa, SSR_ARENA_BYTES)'):
        check(anchor in sensors, f'NuwaSensorsFastRpc.cpp: expected {anchor!r}')
    check('#define SSR_ARENA_BYTES 0x800000u' in sensors_rpc, 'SensorsRpc.h: SSR_ARENA_BYTES changed')
    for anchor in ('constexpr uint16_t kStreams[] = {0x1001, 0x1081, 0x1061};',
                   'kBufferBytes = 64 * 1024',
                   'smmu_plan_bypass_scan(&io, kStreams[i], gAudio.bufferPa, kBufferBytes, &diag)'):
        check(anchor in audio, f'AudioProbe.cpp: expected {anchor!r}')
    facts['callers'] = {
        'sensor': {'file': 'package/NuwaSensorsFastRpc.cpp', 'streams': [0x1004, 0x1084, 0x1064],
                   'dma': SENSOR_DMA, 'bytes': SENSOR_BYTES, 'planner': 'smmu_plan_bypass'},
        'audio': {'file': 'package/AudioProbe.cpp', 'streams': [0x1001, 0x1081, 0x1061],
                  'bytes': AUDIO_BYTES, 'planner': 'smmu_plan_bypass_scan'},
    }

    # The only handoff evidence in the tree: slot 2 / SMR 0x80000060 / S2CR 2, no register triple.
    check('SMR=0x80000060' in patch and 'S2CR=2' in patch and 'slot 2' in patch,
          'adopt patch: historical handoff evidence (slot 2 / SMR=0x80000060 / S2CR=2) missing')
    check(re.search(r'(SCTLR|CBAR|CBA2R)\s*=\s*0x', patch) is None,
          'adopt patch now records a SCTLR/CBAR/CBA2R value: re-review the handoff evidence')
    check('the caller reprograms SCTLR/CBAR to the same pass-through form a fresh bank gets' in patch,
          'adopt patch: expected the stated assumption about reprogramming SCTLR/CBAR')
    check('if (matches > 1 || mask || (!ourBank && !canMove && !translates)) {' in patch,
          'adopt patch: expected the broadened acceptance condition')
    check('if (!ourBank && !canMove) {' in patch, 'adopt patch: expected the adopt branch')
    facts['handoff_evidence'] = {
        'slot': 2, 'smr': '0x80000060', 's2cr': 2,
        'register_triple_observed': False,
        'note': 'the patch records slot/SMR/S2CR only; SCTLR/CBAR/CBA2R of the adopted bank at takeover were never observed',
    }
    return facts


def prepare(sheng, temp):
    stock, patched = temp / 'stock', temp / 'patched'
    for tree in (stock, patched):
        (tree / 'tests').mkdir(parents=True)
        shutil.copy2(sheng / 'SmmuTakeover.h', tree / 'SmmuTakeover.h')
        shutil.copy2(sheng / 'tests/SmmuTakeover.cpp', tree / 'tests/SmmuTakeover.cpp')
    shutil.copy2(sheng / 'RootTransportLayout.h', temp / 'RootTransportLayout.h')
    patch = (ROOT / 'patches/shengufs/nuwa-smmu-adopt-firmware-bank.patch').resolve()
    r = run(['git', 'apply', '--unsafe-paths', f'--directory={patched}', patch], cwd=temp)
    check(r.returncode == 0, f'git apply failed: {r.stdout}{r.stderr}')
    check(sha256(patched / 'SmmuTakeover.h') == SHA_SMMU_TAKEOVER_PATCHED,
          'patched SmmuTakeover.h digest differs from the recorded old board patch result')
    return stock, patched


def compile_and_run(cxx, source, output, includes, extra=()):
    cmd = [cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
           *[f'-I{i}' for i in includes], *extra, source, '-o', output]
    r = run(cmd)
    check(r.returncode == 0, f'compile failed: {" ".join(map(str, cmd))}\n{r.stdout}{r.stderr}')
    return run([output])


def parse_probe(stdout):
    plans, traces, decode = {}, {}, {}
    for line in stdout.splitlines():
        fields = line.split(',')
        if fields[0] == 'plan':
            _, scenario, order, caller, stream, start, size, addr, result, bank, slot = fields[:11]
            flags = dict(x.split('=') for x in fields[11:])
            plans[(scenario, order, caller, int(stream), int(size))] = (
                result, int(bank), int(slot), int(flags['adopt']), int(flags['move']),
                int(flags['reuse']), int(flags['writes']))
        elif fields[0] == 'trace':
            scenario, start = fields[1], int(fields[2].split('=')[1])
            if fields[3].startswith('plan-error='):
                traces[(scenario, start)] = {'error': fields[3].split('=', 1)[1]}
            else:
                entry = {}
                for item in fields[3:]:
                    key, value = item.split('=')
                    name = key.replace('-', '_')
                    entry[name] = int(value, 16 if name.startswith('pre_') else 10)
                entry['writes'] = []
                traces[(scenario, start)] = entry
        elif fields[0] == 'decode':
            name, s2cr, kind, cbndx = fields[1], int(fields[2], 16), fields[3], fields[4]
            decode[name] = (s2cr, int(kind.split('=')[1]), int(cbndx.split('=')[1]))
        elif fields[0] == 'write':
            scenario, start = fields[1], int(fields[2].split('=')[1])
            entry = traces[(scenario, start)]
            entry['writes'].append((int(fields[4].split('=')[1], 16), int(fields[5].split('=')[1], 16)))
        else:
            raise GateError(f'unexpected probe line: {line!r}')
    return plans, traces, decode


def scenario_digest(plans, scenario):
    rows = []
    for key in sorted((k for k in plans if k[0] == scenario),
                      key=lambda k: (k[1], k[2], k[3], k[4])):
        v = plans[key]
        rows.append(f'{key[0]},{key[1]},{key[2]},{key[3]},{key[4]},{v[0]},{v[1]},{v[2]},{v[3]},{v[4]},{v[5]},{v[6]}')
    return len(rows), hashlib.sha256('\n'.join(rows).encode()).hexdigest()


def check_decode(sheng, plans, plans_p, decode, decode_p):
    """S2CR decode cross-check, kept apart from the scenario matrix."""
    stock_header = (sheng / 'SmmuTakeover.h').read_text('utf-8')
    check('bool translates = ((s2cr >> 16) & 3) == 0;' in stock_header,
          'pinned SmmuTakeover.h: the translates predicate changed')
    check('(s2cr & 255)' in stock_header, 'pinned SmmuTakeover.h: the CBNDX field changed')
    check(ARM_S2CR_TYPE == {0: 'Translation', 1: 'Bypass', 2: 'Fault', 3: 'Reserved'},
          'ARM SMMUv2 S2CR TYPE decode table changed')
    check(EXPECTED_DECODE['zero'] == (0, 0, 0),
          'S2CR=0 must decode as TYPE=Translation, CBNDX 0, not Bypass')
    bypass = (ROOT / 'package/SmmuBypass.h').read_text('utf-8')
    flat = re.sub(r'\s+', ' ', bypass.replace('//', ' '))
    check('S2CR TYPE=TRANSLATE' in flat and 'TYPE=BYPASS S2CR reads back as FAULT on this firmware' in flat,
          'package/SmmuBypass.h: the S2CR TYPE note changed')
    for name, want in EXPECTED_DECODE.items():
        for build, table in (('stock', decode), ('patched', decode_p)):
            check(table.get(name) == want, f'{build}: decode {name} = {table.get(name)}, expected {want}')
    for name, want in EXPECTED_DECODE_BEHAVIOUR.items():
        scenario = 'firmware-handoff' if name == 'handoff' else name
        for build, rows in (('stock', plans), ('patched', plans_p)):
            key = (scenario, 'main', 'ufs-main', UFS_STREAM, UFS_SIZES['kDmaBytes'])
            check(key in rows, f'{build}: missing decode scenario row {key}')
            check(rows[key][0] == want[build],
                  f'{build}: {scenario} ufs result {rows[key][0]!r}, expected {want[build]!r}')
    return {
        'arm_smmu_v2_s2cr': 'TYPE bits [17:16] (0b00 Translation, 0b01 Bypass, 0b10 Fault, 0b11 Reserved); CBNDX bits [7:0]',
        'pinned_header_reads': 'translates = ((s2cr >> 16) & 3) == 0; bank = s2cr & 255',
        'firmware_note': 'package/SmmuBypass.h: a TYPE=BYPASS S2CR reads back as FAULT on this firmware',
        'zero_is_bypass': False,
        'decode': {k: {'s2cr': hex(v[0]), 'type': ARM_S2CR_TYPE[v[1]], 'cbndx': v[2]} for k, v in EXPECTED_DECODE.items()},
        'behaviour': EXPECTED_DECODE_BEHAVIOUR,
    }


def main():
    parser = argparse.ArgumentParser(description='Read-only UFS/Wi-Fi/sensor SMMU coexistence gate')
    parser.add_argument('--report', help='write the JSON summary to this path (optional)')
    args = parser.parse_args()
    try:
        cxx = find_compiler()
        check(PROBE.is_file(), f'missing probe source {PROBE}')
        check_gitlink()
        patch = ROOT / 'patches/shengufs/nuwa-smmu-adopt-firmware-bank.patch'
        check(sha256(patch) == SHA_ADOPT_PATCH,
              'patches/shengufs/nuwa-smmu-adopt-firmware-bank.patch changed; re-review before trusting the gate')
        check(sha256(ROOT / 'package/SmmuBypass.h') == SHA_SMMU_BYPASS,
              'package/SmmuBypass.h changed; re-review the coexistence contract')
        sheng = find_pinned_shengufs()
        facts = check_sources(sheng)
        with tempfile.TemporaryDirectory(prefix='nuwa-smmu-gate-') as td:
            temp = Path(td)
            stock, patched = prepare(sheng, temp)
            includes = [temp, ROOT / 'package']
            probe_stock = compile_and_run(cxx, PROBE, temp / ('probe-stock' + ('.exe' if os.name == 'nt' else '')),
                                          [stock, *includes])
            probe_patched = compile_and_run(cxx, PROBE, temp / ('probe-patched' + ('.exe' if os.name == 'nt' else '')),
                                            [patched, *includes], ['-DGATE_PATCHED=1'])
            check(probe_stock.returncode == 0, f'probe (stock) failed: {probe_stock.stdout}{probe_stock.stderr}')
            check(probe_patched.returncode == 0, f'probe (patched) failed: {probe_patched.stdout}{probe_patched.stderr}')
            up_stock = compile_and_run(cxx, stock / 'tests/SmmuTakeover.cpp',
                                       temp / ('up-stock' + ('.exe' if os.name == 'nt' else '')), [])
            up_patched = compile_and_run(cxx, patched / 'tests/SmmuTakeover.cpp',
                                         temp / ('up-patched' + ('.exe' if os.name == 'nt' else '')), [])

        plans, traces, decode = parse_probe(probe_stock.stdout)
        plans_p, traces_p, decode_p = parse_probe(probe_patched.stdout)

        # 1) The pinned upstream test is unmodified: passes on d9cdb02, fails at line 25 with the old patch.
        check(up_stock.returncode == 0 and up_stock.stdout.startswith('PASS:'),
              f'pinned upstream test fails on d9cdb02: {up_stock.stdout}{up_stock.stderr}')
        check(up_patched.returncode != 0, 'pinned upstream test unexpectedly passes with the old board patch')
        up_out_p = up_patched.stdout + up_patched.stderr
        check('SmmuTakeover.cpp, line 25' in up_out_p and 'plan().error' in up_out_p,
              f'pinned upstream test no longer fails at the low-bank case line 25: {up_out_p[:400]}')

        # 2) Matrix: decision rows and per-scenario digests for both builds.
        for build, rows in (('stock', plans), ('patched', plans_p)):
            for key, expected in EXPECTED_KEY_ROWS[build].items():
                check(key in rows, f'{build}: missing probe row {key}')
                check(rows[key] == expected, f'{build}: row {key} = {rows[key]}, expected {expected}')
        scenarios = sorted({k[0] for k in plans})
        check(scenarios == sorted({k[1] for k in EXPECTED_DIGESTS if k[0] == 'stock'}),
              'probe scenario list changed')
        for build, rows in (('stock', plans), ('patched', plans_p)):
            for scenario in scenarios:
                got = scenario_digest(rows, scenario)
                want = EXPECTED_DIGESTS[(build, scenario)]
                check(got == want, f'{build}/{scenario}: {got[0]} rows digest {got[1]} != {want[1]}')

        # 2b) S2CR decode cross-check, separate from the scenario matrix.
        decode_summary = check_decode(sheng, plans, plans_p, decode, decode_p)

        # 3) Traces: exact register writes on the chosen bank.
        for (build, scenario, start), expected in EXPECTED_TRACES.items():
            trace_map = traces_p if build == 'patched' else traces
            got = trace_map.get((scenario, start))
            check(got is not None, f'{build}: missing trace {scenario} start={start}')
            check(got == expected, f'{build}: trace {scenario} start={start} = {got}, expected {expected}')

        # 4) The plan is invariant to the bank-2 triple (the old patch never validates it).
        triple_a = EXPECTED_KEY_ROWS['patched'][('firmware-handoff', 'main', 'ufs-main', UFS_STREAM, UFS_SIZES['kDmaBytes'])]
        triple_b = EXPECTED_KEY_ROWS['patched'][('firmware-handoff-triple', 'main', 'ufs-main', UFS_STREAM, UFS_SIZES['kDmaBytes'])]
        check(triple_a[:6] == triple_b[:6] and triple_a[6] != triple_b[6],
              'adopt plan is expected to ignore the bank triple (same bank/slot, different write count)')

        summary = {
            'scope': 'host-only, read-only planner inputs; not MMIO, not a controller, not device evidence',
            'pins': {
                'shengufs_gitlink': PIN_SENGUFS,
                'smmu_takeover_sha256': SHA_SMMU_TAKEOVER,
                'smmu_takeover_patched_sha256': SHA_SMMU_TAKEOVER_PATCHED,
                'upstream_test_sha256': SHA_UPSTREAM_TEST,
                'adopt_patch_sha256': SHA_ADOPT_PATCH,
                'native_ufs_sha256': SHA_NATIVE_UFS,
                'root_queue_sha256': SHA_ROOT_QUEUE,
                'smmu_bypass_sha256': SHA_SMMU_BYPASS,
            },
            'source_facts': facts,
            'upstream_test': {
                'stock': 'PASS',
                'patched': 'FAIL at SmmuTakeover.cpp line 25 (low-bank special case, not modified)',
            },
            'probe_rows': {'stock': len(plans), 'patched': len(plans_p)},
            'decode_cross_check': decode_summary,
            'classification': {
                'old_expected_failure': 'stock d9cdb02 refuses the historical firmware handoff '
                                        '(slot 2 / SMR=0x80000060 / S2CR=2) on both call paths',
                'unproven_takeover': 'the old board patch adopts bank 2, bank 1, bank 0 and the shared '
                                     'top bank 69 without any observed SCTLR/CBAR/CBA2R triple',
                'blocked': 'no safe takeover proven; production takeover logic and the low-bank case unchanged',
            },
            'traces': {f'{b}:{s}:start={st}': v for (b, s, st), v in EXPECTED_TRACES.items()},
        }
        if args.report:
            Path(args.report).write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
        print('GATE: PASS (host-only; no safe takeover proven, old patch remains blocked)')
        print(json.dumps({'scenarios': scenarios, 'probe_rows': summary['probe_rows'],
                          'handoff_register_triple_observed': facts['handoff_evidence']['register_triple_observed'],
                          'upstream_test': summary['upstream_test']}, indent=2))
        return 0
    except GateError as exc:
        print(f'GATE: FAIL: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
