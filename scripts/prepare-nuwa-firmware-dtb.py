#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Stage uefi-nuwa's stock ABL FDT blob for the unixnu bootimg step."""
import os
from pathlib import Path
import shutil
import struct
import sys

SCRIPT_ROOT = Path(__file__).resolve().parents[1]
WORK_ROOT = Path.cwd()
UEFI = Path(os.environ.get('UNIXNU_UEFI') or (WORK_ROOT.parent / 'uefi-nuwa')).resolve()
SRC = UEFI / 'Platforms/Xiaomi/nuwaPkg/FdtBlob/sm8550-xiaomi-nuwa.dtb'
if not SRC.is_file():
    raise SystemExit(f'Missing nuwa firmware DTB: {SRC}')

data = SRC.read_bytes()
if len(data) < 40 or struct.unpack_from('>I', data, 0)[0] != 0xd00dfeed:
    raise SystemExit(f'Invalid FDT magic in {SRC}')
totalsize = struct.unpack_from('>I', data, 4)[0]
if totalsize > len(data):
    raise SystemExit(f'Truncated FDT in {SRC}: header={totalsize}, file={len(data)}')

OUT = (WORK_ROOT if (WORK_ROOT / 'scripts').is_dir() else SCRIPT_ROOT) / 'build/nuwa/nuwa.dtb'
OUT.parent.mkdir(parents=True, exist_ok=True)
shutil.copy2(SRC, OUT)
print(f'Prepared firmware DTB: {OUT} ({len(data)} bytes from {SRC})')
