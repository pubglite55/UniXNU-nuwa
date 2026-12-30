#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host tests for the Batch18 audio scaffolds (mic route, amp route, host-only headset core)."""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--work-dir', type=Path)
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--cxx', default='c++')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    pkg = root / 'package'
    headers = ('NuwaMicRoute.h', 'NuwaWcd938xMic.h', 'NuwaAmpRoute.h', 'NuwaHeadsetCore.h')
    for name in headers:
        src = (pkg / name).read_text(encoding='utf-8')
        if re.search(r'#include\s*<math\.h>|\b(?:float|double|malloc|calloc|realloc|free)\b', src):
            raise SystemExit(f'{name}: audio scaffold header must not use floating point, math.h, or heap allocation')
    mic_h = (pkg / 'NuwaMicRoute.h').read_text(encoding='utf-8')
    amp_h = (pkg / 'NuwaAmpRoute.h').read_text(encoding='utf-8')
    headset_h = (pkg / 'NuwaHeadsetCore.h').read_text(encoding='utf-8')
    audio = (pkg / 'AudioProbe.cpp').read_text(encoding='utf-8')
    if '#define NUWA_MIC_MODE_DEFAULT 0u' not in mic_h:
        raise SystemExit('NuwaMicRoute.h: default mic mode must stay 0')
    if '#define NUWA_AMP_ROUTE_DEFAULT NUWA_AMP_ROUTE_STEREO' not in amp_h:
        raise SystemExit('NuwaAmpRoute.h: default amp route must stay stereo')
    if not re.search(r'^\s*\*\s*Safety default: opts = 0\.', headset_h, re.M):
        raise SystemExit('NuwaHeadsetCore.h: default disabled contract marker missing')
    if not re.search(r'^#define NUWA_HEADSET_OPT_ALL 0x0fu$', headset_h, re.M):
        raise SystemExit('NuwaHeadsetCore.h: capability mask missing')
    if not re.search(r'nuwa_headset_init\(NuwaHeadsetStateMachine \*sm, uint32_t opts\)', headset_h):
        raise SystemExit('NuwaHeadsetCore.h: init signature changed')
    if 'NuwaHeadsetCore.h' in audio or 'nuwa_headset_' in audio:
        raise SystemExit('AudioProbe.cpp must not include or call the host-only NuwaHeadsetCore scaffold by default')
    for marker in ('#include "NuwaMicRoute.h"', '#include "NuwaWcd938xMic.h"', '#include "NuwaAmpRoute.h"',
                   'PE_parse_boot_argn("audio-mic"', 'nuwa_mic_mode_sanitize', 'ar_config_mic_device(b, sizeof b, kPort, ++gAudio.token, &f, channelMask)'):
        if marker not in audio:
            raise SystemExit(f'AudioProbe.cpp: missing Batch18 mic route marker: {marker}')
    for marker in ('swrUpdate(dev, 0x3022, 0x3f, 0x23)', 'swrUpdate(dev, 0x300e, 0x1f, 16)',
                   'wr32(tx, 0x100, (rd32(tx, 0x100) & ~0xfu) | 1);'):
        if marker not in audio:
            raise SystemExit(f'AudioProbe.cpp: default AMIC1 production path marker changed: {marker}')

    ctx = tempfile.TemporaryDirectory() if args.work_dir is None else None
    work = args.work_dir if args.work_dir is not None else Path(ctx.name)
    work.mkdir(parents=True, exist_ok=True)
    suffix = '.exe' if sys.platform == 'win32' else ''
    san = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']
    obj_suffix = '.obj' if sys.platform == 'win32' else '.o'

    def compile_c(stem):
        obj = work / (stem + '_c' + obj_suffix)
        subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                        '-I', str(pkg), '-c', str(pkg / (stem + '.c')), '-o', str(obj)], check=True)
        return obj

    gpr_obj = compile_c('ShengGpr')
    reach_obj = compile_c('ShengAudioReach')
    cs35_obj = compile_c('NuwaCs35l41')

    cases = [
        ('mic-route', 'nuwa_mic_route_host.c', [gpr_obj, reach_obj]),
        ('amp-route', 'nuwa_amp_route_host.c', [cs35_obj]),
        ('headset', 'nuwa_headset_host.c', []),
    ]
    for label, test_name, objs in cases:
        # C11 build and run.
        c_exe = work / (f'nuwa-{label}-c11{suffix}')
        subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                        '-I', str(pkg), str(pkg / 'tests' / test_name), *[str(o) for o in objs],
                        '-o', str(c_exe)], check=True)
        res = subprocess.run([str(c_exe.resolve())], capture_output=True, text=True)
        sys.stderr.write(res.stderr)
        if res.returncode or not res.stdout.startswith('PASS'):
            print(res.stdout + res.stderr, file=sys.stderr)
            raise SystemExit(1)
        print('C11 ' + res.stdout.strip().splitlines()[0])

        # C++17 compile of the C test source plus C-linkage build of linked C objects.
        test_obj = work / (f'nuwa_{label}_cpp{obj_suffix}')
        cpp_exe = work / (f'nuwa-{label}-cxx17{suffix}')
        subprocess.run([args.cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                        '-I', str(pkg), '-x', 'c++', '-c', str(pkg / 'tests' / test_name),
                        '-o', str(test_obj)], check=True)
        subprocess.run([args.cxx, *san, str(test_obj), *[str(o) for o in objs], '-o', str(cpp_exe)], check=True)
        res = subprocess.run([str(cpp_exe.resolve())], capture_output=True, text=True)
        sys.stderr.write(res.stderr)
        if res.returncode or not res.stdout.startswith('PASS'):
            print(res.stdout + res.stderr, file=sys.stderr)
            raise SystemExit(1)
        print(f'C++17/C linkage {label}: PASS')


if __name__ == '__main__':
    main()
