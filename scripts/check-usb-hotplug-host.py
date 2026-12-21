#!/usr/bin/env python3
"""Host tests of the pure BC1.2/APSD hot-plug state machine (package/NuwaUsbHotplugCore.h)
and the PS5169 board/DT retimer gate (package/NuwaUsbRetimerCore.h). Model tests only."""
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


def build_run(tmp: Path, name: str, source: str) -> str:
    exe = tmp / (name + ('.exe' if sys.platform == 'win32' else ''))
    cmd = [args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', '-I', str(PACKAGE)]
    if not args.no_sanitize:
        cmd.append('-fsanitize=address,undefined')
    cmd += [str(PACKAGE / 'tests' / source), '-o', str(exe)]
    subprocess.run(cmd, check=True)
    return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()


with tempfile.TemporaryDirectory() as tmp:
    tmp_path = Path(tmp)
    hotplug = build_run(tmp_path, 'usb-hotplug-host', 'usb_hotplug_host.c')
    retimer = build_run(tmp_path, 'nuwa-usb-host', 'nuwa_usb_host.c')
print(hotplug)
print(retimer)
sys.exit(0 if hotplug.startswith('PASS usb hotplug:') and retimer.startswith('PASS nuwa usb retimer:') else 1)
