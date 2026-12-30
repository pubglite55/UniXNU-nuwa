#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host tests of the nuwa SN-NCI pure core (package/NuwaNfcCore.h) and the raw-read
extensions of the GENI I2C core (package/tests/geni_i2c_host.c). Model tests only."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
parser.add_argument('--no-sanitize', action='store_true')
args = parser.parse_args()


def build_run(tmp: Path, name: str, sources: list[str]) -> str:
    exe = tmp / (name + ('.exe' if sys.platform == 'win32' else ''))
    cmd = [args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-I', str(PACKAGE)]
    if not args.no_sanitize:
        cmd.append('-fsanitize=address,undefined')
    cmd += [str(PACKAGE / source) for source in sources]
    cmd += ['-o', str(exe)]
    subprocess.run(cmd, check=True)
    return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()


with tempfile.TemporaryDirectory() as tmp:
    tmp_path = Path(tmp)
    geni = build_run(tmp_path, 'geni-i2c-host', ['tests/geni_i2c_host.c', 'GeniI2c.c'])
    nfc = build_run(tmp_path, 'nuwa-nfc-host', ['tests/nuwa_nfc_host.c'])

lines = [line for line in (geni, nfc) if line]
for line in lines:
    print(line)
ok = (len(lines) == 2 and lines[0].startswith('PASS GENI I2C:') and
      lines[1].startswith('PASS nuwa nfc:'))
sys.exit(0 if ok else 1)
