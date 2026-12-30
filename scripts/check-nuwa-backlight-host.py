#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host tests of the linear backlight slider curve and hook consistency.

Compiles package/tests/nuwa_backlight_host.cpp against package/NuwaBacklightMath.h
(the exact helpers included by package/AppleARMBacklight.cpp) and statically checks
that AppleARMBacklight.cpp and native-metal 0002 use the linear mapping, 2 ms slider
coalescing, short fuxi-slider authority window, and tracked Commit state.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TEST = ROOT / 'package/tests/nuwa_backlight_host.cpp'
PATCH = ROOT / 'patches/nativemetal/0002-nuwa-ios18-backboardd-quartzcore-and-backlight.patch'


def run(cmd):
    res = subprocess.run(cmd, text=True, capture_output=True)
    if res.returncode != 0:
        raise SystemExit('command failed: ' + ' '.join(cmd) + '\n' + res.stdout + res.stderr)
    return res.stdout


def find_cxx(arg):
    if arg:
        return arg
    for name in (os.environ.get('CXX'), 'g++', 'clang++'):
        if name and shutil.which(name):
            return name
    return None


def static_checks():
    backlight = (ROOT / 'package/AppleARMBacklight.cpp').read_text(encoding='utf-8')
    for marker in ('#include "NuwaBacklightMath.h"', 'kSliderRequestMs = 2', 'kSliderAuthorityMs = 150',
                   'gSliderAuthorityUntil', 'request->setTimeoutMS(goal == 0 ? 1 : kSliderRequestMs)',
                   'levelFromNits(gPanel, fixed)', 'em16DebouncedTarget(target, __atomic_load_n(&gEm16Shadow',
                   'em16ShadowAfterSend(emShadow, target)', 'after(kEm16MinDwellMs)'):
        if marker not in backlight:
            raise SystemExit(f'AppleARMBacklight.cpp: missing {marker!r}')
    for old in ('62ull * t2', '30ull * t3', 'const uint32_t t = (uint32_t)(((uint64_t)position'):
        if old in backlight:
            raise SystemExit(f'AppleARMBacklight.cpp: old nonlinear slider code still present: {old!r}')
    header = (ROOT / 'package/NuwaBacklightMath.h').read_text(encoding='utf-8')
    for marker in ('levelForSlider', 'panelMilliNits', 'panelNitsFixed', 'panelLevelForNits', 'levelFromNits',
                   'em16ShadowAfterSend', 'em16DebouncedTarget', 'em16MirrorSanitizeDbv',
                   'kEm16PulseEnterDbv = 325u', 'kEm16PulseExitDbv = 336u', 'kEm16MinDwellMs = 2000u'):
        if marker not in header:
            raise SystemExit(f'NuwaBacklightMath.h: missing {marker!r}')
    patch = PATCH.read_text(encoding='utf-8')
    for marker in ('+    return 2.0 + 498.0 * t;', '+static double nuwaLastCommit = 1.0;',
                   '+    dict[@"Commit"] = [NSNumber numberWithDouble:nuwaLastCommit];',
                   '+                nuwaLastCommit = (commit > 0.5) ? 1.0 : 0.0;'):
        if marker not in patch:
            raise SystemExit(f'{PATCH.name}: missing {marker!r}')
    for old in ('0.62 * t * t', '0.30 * t * t * t'):
        if old in patch:
            raise SystemExit(f'{PATCH.name}: old nonlinear nits curve still present: {old!r}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cxx', help='C++ compiler (defaults to $CXX, g++, clang++)')
    args = parser.parse_args()
    cxx = find_cxx(args.cxx)
    if not cxx:
        raise SystemExit('no C++ compiler found; pass --cxx')
    static_checks()
    with tempfile.TemporaryDirectory(prefix='nuwa-backlight-') as td:
        exe = Path(td) / ('nuwa_backlight_host.exe' if os.name == 'nt' else 'nuwa_backlight_host')
        run([cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
             '-I', str(ROOT / 'package'), str(TEST), '-o', str(exe)])
        out = run([str(exe)])
    lines = [line for line in out.strip().splitlines() if line.strip()]
    print(lines[-1] if lines else 'PASS: nuwa backlight host')
    print('PASS: static backlight linearity/coalescing/authority/commit checks')
    return 0


if __name__ == '__main__':
    sys.exit(main())
