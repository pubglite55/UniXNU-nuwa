#!/usr/bin/env python3
"""Host tests of the pure BC1.2/APSD hot-plug state machine (package/NuwaUsbHotplugCore.h). Model tests only."""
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
    exe = Path(tmp) / 'usb-hotplug-host'
    cmd = [args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-I', str(PACKAGE)]
    if not args.no_sanitize:
        cmd.append('-fsanitize=address,undefined')
    cmd += [str(PACKAGE / 'tests/usb_hotplug_host.c'), '-o', str(exe)]
    subprocess.run(cmd, check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()
print(out)
sys.exit(0 if out.startswith('PASS usb hotplug:') else 1)
