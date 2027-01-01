#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Differential host check of the nuwa non-turbo frequency lookup, not a speed benchmark.

Run on trusted device sources. A checkout without the bd6aa29 CPU blob needs
--baseline PATH to that version of package/CpuFreqProbe.cpp.
"""
import argparse
from hashlib import sha256
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile

import test_nuwa_adaptive_frame as frame

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BLOB = '94a2b48e5866f0557b470f2d0babf5820b0a00b5'
DIGEST = 'e453ddc23261d131c7de3683344b6c0e5c043bc235b0322a84c50ba94f956a22'


def baseline(path):
    if path:
        data = path.read_bytes()
    else:
        env = dict(os.environ, GIT_NO_LAZY_FETCH='1', GIT_NO_REPLACE_OBJECTS='1')
        for key in ('GIT_DIR', 'GIT_INDEX_FILE', 'GIT_WORK_TREE', 'GIT_COMMON_DIR'):
            env.pop(key, None)
        git = sp.run(['git', '-C', ROOT, 'cat-file', 'blob', BLOB], capture_output=True, env=env)
        frame.check(not git.returncode, 'no local bd6aa29 reference: supply --baseline PATH')
        data = git.stdout
    data = data.replace(b'\r\n', b'\n')
    frame.check(sha256(data).hexdigest() == DIGEST, 'wrong bd6aa29 CPU governor')
    return data.decode('utf8')


def lookup(old, new):
    start, end = 'if (busy[d] < 850) {', 'if (d == 0 && !gThermalLegacy && heavyFraming'
    before = frame.region(old, start, end)
    loop = before[before.index('want = 0;'):]
    expected = before.replace(loop, 'want = demandLevel(l, need);')
    frame.check(frame.compact(frame.region(new, start, end)) == frame.compact(expected),
                'proportional threshold, arithmetic or lookup call changed')
    frame.check(frame.region(old, 'void buildLevels(', 'void setLevel(') ==
                frame.region(new, 'void buildLevels(', 'void setLevel('), 'LUT construction changed')
    helper = frame.region(new, 'unsigned demandLevel(', 'Levels gLevels[3];')
    return 'unsigned linear(const Levels &l, uint64_t need) { unsigned want;\n' + loop + 'return want; }\n' + helper


def replay(work, flags, sources, board):
    # Both sides contain the same adaptive policy, including the apply path.
    exes = []
    for i, source in enumerate(sources):
        frame.project(source, work, True)
        exe = work / f'governor{i}.exe'
        sp.run([*flags, '-DCURRENT=1', HERE / 'nuwa_adaptive_frame.cpp', '-o', exe], check=True, cwd=work)
        exes.append(exe)
    ticks = frame.touch_prefix() + frame.trace(150) + frame.trace(4, 'halfState', d2=850)
    for busy in range(1001):
        ticks += frame.trace(1, 'track', d1=busy, d2=1000 - busy)
    # Explicit 499/500 and 849/850 boundaries for every domain, including d0.
    for busy in (499, 500, 849, 850):
        ticks += frame.trace(1, 'track', d1=busy, d2=100)
        ticks += frame.trace(1, 'track', d1=100, d2=busy)
        ticks += frame.trace(1, f'd0:{busy}', d1=100, d2=100)
    for signal in ('hot', 'pending', 'critical', 'stale', 'off', 'sleep', 'epoch', 'hid'):
        ticks += frame.trace(2, signal) + frame.trace(90)
    for variant in ([], ['host-lut=unsorted'], ['cpufreq-cap=2250'], ['host-lut=onePrime'], ['host-lut=midTurbo']):
        for mode in range(3):
            args = [*board, *variant, f'cpufreq-adaptive={mode}']
            before, _ = frame.simulate(exes[0], args, ticks, touch=False)
            after, _ = frame.simulate(exes[1], args, ticks, touch=False)
            frame.check(after == before, f'governor mismatch: {variant} mode {mode}')
            if variant == []:
                frame.check(any(r.request2 > 3072000 for r in after), 'default table never voted Turbo')
            if variant == ['host-lut=onePrime']:
                frame.check(any(r.request2 > 1920000 for r in after), 'onePrime table never voted Turbo')
    print(f'governor: 5 table scenarios x 3 modes x {len(ticks)} identical samples, busy 499/500/849/850')


def d0_framing_floor(work, flags, old, current, board):
    """Reach the d0 framing while loop with a row inside [1017600, 1075200)."""
    ticks = frame.trace(16, 'd0:600', d1=100, d2=100, methods=1, frames=1)

    def build(source, name):
        frame.project(source, work, True)
        exe = work / name
        sp.run([*flags, '-DCURRENT=1', HERE / 'nuwa_adaptive_frame.cpp', '-o', exe], check=True, cwd=work)
        return frame.simulate(exe, [*board, 'host-lut=d0near'], ticks, touch=False)[0]

    baseline_rows = build(old, 'd0-old.exe')
    current_rows = build(current, 'd0-current.exe')
    frame.check(current_rows == baseline_rows, 'd0 framing floor changed governor output')
    frame.check(baseline_rows[1].request0 == 1036800,
                f'd0 framing branch not reached: request0={baseline_rows[1].request0}')
    frame.check(any(r.vote0 == 1036800 for r in baseline_rows), 'd0 framing floor was never voted')
    thresholds = re.findall(r'l\.khz\[want\] < (\d+)u', current)
    frame.check(len(thresholds) == 1, 'expected one numeric d0 framing threshold')
    literal = f'l.khz[want] < {thresholds[0]}u'
    equivalent = build(current.replace(literal, 'l.khz[want] < 1017000u'), 'd0-equiv.exe')
    frame.check(equivalent == baseline_rows, 'equivalent d0 threshold mutation was rejected')
    changed = build(current.replace(literal, 'l.khz[want] < 1075200u'), 'd0-real.exe')
    frame.check(changed != baseline_rows, 'real d0 threshold mutation survived')
    print('d0 floor: row 1036800 reached, equivalent 1017000 accepted, 1075200 rejected')


MUTANTS = [
    ('upper_bound', 'if (l.khz[mid] < need) lo = mid + 1;', 'if (l.khz[mid] <= need) lo = mid + 1;'),
    ('first_equal_skipped', 'if (l.count <= 1 || l.khz[0] >= need) return 0;',
     'if (l.count <= 1 || l.khz[0] > need) return 0;'),
    ('ceiling_short', 'unsigned lo = 1, hi = l.count - 1;',
     'unsigned lo = 1, hi = l.count > 2 ? l.count - 2 : 1;'),
    ('always_first', '    return lo;', '    return 0;'),
    ('hi_off_by_one', 'else hi = mid;', 'else hi = mid - 1;'),
    ('turbo_leak', '    return lo;', '    return need > l.khz[l.count - 1] ? l.count : lo;'),
    ('single_row_returns_one', 'if (l.count <= 1 || l.khz[0] >= need) return 0;',
     'if (l.count <= 1 || l.khz[0] >= need) return l.count ? 1 : 0;'),
]


def mutations(work, cxx, device, helper, old, current):
    """Each semantically wrong lookup variant must fail the differential test."""
    flags = [cxx, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O0',
             '-I', str(work), '-I', str((device / 'package').resolve())]
    exe = work / 'mutant.exe'
    for name, before, after in MUTANTS:
        frame.check(helper.count(before) == 1, f'mutation anchor missing: {name}')
        (work / 'lookup.inc').write_text(helper.replace(before, after), encoding='utf8')
        sp.run([*flags, str(HERE / 'nuwa_cpufreq_lookup.cpp'), '-o', str(exe)], check=True, cwd=work)
        trial = sp.run([str(exe)], capture_output=True, text=True, timeout=10, cwd=work)
        frame.check(trial.returncode != 0, f'mutant survived: {name}')
    (work / 'lookup.inc').write_text(helper, encoding='utf8')
    marker = 'want = demandLevel(l, need);'
    frame.check(current.count(marker) == 1, 'expected one lookup call')
    try:
        lookup(old, current.replace(marker, 'want = demandLevel(l, need + 1);'))
    except ValueError:
        pass
    else:
        frame.check(False, 'source projection accepted a changed lookup argument')
    print(f'mutations: {len(MUTANTS)} semantic mutants rejected, call-site mutation rejected')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', type=Path, default=ROOT)
    parser.add_argument('--baseline', type=Path)
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    old = baseline(args.baseline)
    current, board = frame.inputs(args.device, old)
    helper = lookup(old, current)
    with tempfile.TemporaryDirectory(prefix='nuwa-lookup-') as tmp:
        work = Path(tmp).resolve()
        (work / 'lookup.inc').write_text(helper, encoding='utf8')
        for std in ('c++17', 'gnu++2b'):
            for opt in ('-O0', '-O2'):
                print(f'{std} {opt}: synthetic lookup vs bd6aa29', flush=True)
                flags = [args.cxx, '-std=' + std, '-Wall', '-Wextra', '-Werror', opt,
                         '-I', work, '-I', (args.device / 'package').resolve()]
                exe = work / 'lookup.exe'
                sp.run([*flags, HERE / 'nuwa_cpufreq_lookup.cpp', '-o', exe], check=True, cwd=work)
                sp.run([exe], check=True, timeout=10)
                replay(work, flags, (old, current), board)
                d0_framing_floor(work, flags, old, current, board)
        mutations(work, args.cxx, args.device, helper, old, current)
    print('PASS: host projections only; key inspections are not CPU time, energy or device measurements.')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, sp.SubprocessError) as exc:
        print(f'cpufreq-lookup: {exc}', file=sys.stderr)
        sys.exit(2)
