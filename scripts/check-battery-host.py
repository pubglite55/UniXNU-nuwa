#!/usr/bin/env python3
"""Host tests of the battery manager codec, refresh cycle and power source mapping (package/tests/battmgr_host.c). Model tests only."""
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

with tempfile.TemporaryDirectory() as tmp:
    for suite in ('battmgr_host', 'charge_thermal_host'):
        exe = Path(tmp) / (suite + ('.exe' if sys.platform == 'win32' else ''))
        cmd = [args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g']
        if not args.no_sanitize:
            cmd.append('-fsanitize=address,undefined')
        cmd += [str(PACKAGE / 'tests' / (suite + '.c')), str(PACKAGE / 'ShengBattmgr.c'), '-o', str(exe)]
        subprocess.run(cmd, check=True)
        out = subprocess.run([str(exe)], check=True, stdout=subprocess.PIPE, text=True).stdout.strip()
        print(out, flush=True)
        if not out.startswith('PASS'):
            sys.exit(1)
