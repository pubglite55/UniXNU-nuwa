#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Compare actual old/new SM8550 governor code on synthetic host inputs.

python -B tests/test_nuwa_adaptive_frame.py --device DEVICE --cxx g++
The checker compiles trusted device sources. Without local git history, supply
--baseline PATH to the unmodified 2d7792f package/CpuFreqProbe.cpp. No Android
program, hardware access, live sensor, frame rate or power measurement involved.
"""
import argparse
from hashlib import sha256
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import tomllib
from typing import NamedTuple

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BLOB = '52f6524adf7c97137151a91d029ca0f7500eddb5'
PREVIOUS = '9ce823321970411a40b2e3029483ff8fa6b690bc1ea8ee8aff4fc9804c5f5a52'
HEADERS = {
    'CpuFreqSnapshot.h': 'a98fe470c066825407290a8a943a0313e5ce794abe3050c2084638009ba54601',
    'ThermalPolicy.h': 'ad0bc36aa10d2fa4e3173765697b0e0b75fde2cb5f8fa6c1c38eb14d0bf5a3bd',
    'ThermalProbe.h': '6d4091f13c46101b5058a88c8bb1189529c8a4fc8d7a1a05e1b31be3e2c87104',
}


def check(ok, message):
    if not ok:
        raise ValueError(message)


def baseline(path):
    if path:
        data = path.read_bytes()
    else:
        local = ROOT / 'package/CpuFreqProbe.cpp'
        data = local.read_bytes() if local.is_file() else b''
        if sha256(data.replace(b'\r\n', b'\n')).hexdigest() != PREVIOUS:
            env = dict(os.environ, GIT_NO_LAZY_FETCH='1', GIT_NO_REPLACE_OBJECTS='1')
            for key in ('GIT_DIR', 'GIT_INDEX_FILE', 'GIT_WORK_TREE', 'GIT_COMMON_DIR'):
                env.pop(key, None)
            git = sp.run(['git', '-C', ROOT, 'cat-file', 'blob', BLOB], capture_output=True, env=env)
            check(not git.returncode, 'no local 2d7792f reference: supply --baseline PATH')
            data = git.stdout
    data = data.replace(b'\r\n', b'\n')
    check(sha256(data).hexdigest() == PREVIOUS, 'wrong pre-adaptation CPU governor')
    return data.decode('utf8')


def region(text, first, after):
    check(text.count(first) == 1, f'expected unique anchor: {first}')
    start = text.index(first)
    return text[start:text.index(after, start + len(first))]


def compact(code):
    return ''.join(re.sub(r'//[^\n]*|/\*.*?\*/', '', code, flags=re.S).split())


def inputs(device, previous):
    package = device / 'package'
    for name, digest in HEADERS.items():
        data = (package / name).read_bytes().replace(b'\r\n', b'\n')
        check(sha256(data).hexdigest() == digest, f'{name}: shared policy or ABI changed; review baseline')
    board = tomllib.loads((device / 'board.toml').read_text('utf8'))
    settings = []
    for profile in ('ios-18.6.2-22G100', 'ios-18.6.2-22G100-d93ap'):
        args = board['os_overrides'][profile]['payload'].get('kernel_args', board['payload']['kernel_args'])
        options = sorted(x for x in args if x.startswith(('cpufreq', 'edge-gold-lmh-shed=')))
        want_sleep = (profile == 'ios-18.6.2-22G100')
        check('cpufreq=4' in options and 'thermal=1' in args and
              (not want_sleep or 'platform-sleep=1' in args) and
              not any(x.startswith('cpufreq-adaptive') for x in options), f'{profile}: wrong opt-in defaults')
        settings.append(options)
    check(settings[0] == settings[1], 'D64 and D93 have different frame policy inputs')
    current = (package / 'CpuFreqProbe.cpp').read_text('utf8')
    policy = compact((package / 'NuwaAdaptiveFrame.h').read_text('utf8'))
    check('#include "NuwaAdaptiveFrame.h"' in current and not any(word in policy for word in
          ('rd32(', 'wr32(', 'IOLock', 'IOService', 'malloc(', 'PE_parse_', '__asm__')), 'expected pure policy')
    # Protect the actual decision order, not just a few expected values on a synthetic LUT.
    # buildLevels may annotate the raw peak, never replace/reorder the old
    # loop, its termination condition, or the filtering and sorting steps.
    def lut_lines(text):
        body = region(text, 'void buildLevels(', 'void setLevel(')
        return [line for code in body.splitlines() if (line := compact(code))]

    lines = iter(lut_lines(current))
    for old in lut_lines(previous):
        check(old in lines, f'legacy LUT line removed or reordered: {old}')
    for first, after in [('uint8_t levelIndex(', 'void buildLevels('), ('void setLevel(', 'void governorThread('),
                         ('const bool heavyFraming =', 'bool pLmhActive ='),
                         ('while (want + 1 < l.count && (uint64_t)l.khz[want] * 100 < (uint64_t)l.khz[nonTurboMax] * floorPct)',
                          'const uint64_t boostBusyMin ='), ('bool thermalUrgent = false;', 'if (want > cur[d]) {'),
                         ('const uint32_t wantTier =', 'if (winNs >=')]:
        check(compact(region(current, first, after)) == compact(region(previous, first, after)),
              f'legacy boost/cap/hold/tier path changed after {first}')
    weak = ['uint32_t native_legacy_swapstat[16]', 'uint32_t native_legacy_panel_off',
            'uint32_t sheng_system_sleeping', 'int32_t sheng_sleep_stats[8]',
            'int32_t native_thermal_level_state', 'uint32_t native_thermal_lmh[3][8]']
    for decl in weak:
        check(current.count(f'extern volatile {decl} __attribute__((weak_import));') == 1,
              f'expected optional input {decl}')
    gov = compact(region(current, 'void governorThread(', '\n}\n}\n'))
    check(re.findall(r'native_adreno_method_stats\[(\w+)\]\[(\w+)\]', gov) == [('5', '0'), ('19', '0')],
          'unexpected Adreno source: only method activity 5 + 19 is in scope')
    check(sorted(re.findall(r'native_legacy_swapstat\[(\w+)\]', gov)) == ['10', '8'],
          'expected latch and blank sources')
    for name in ('rd32', 'wr32', 'setLevel', 'voteL3Tier', 'sched_perfcontrol_update_recommended_cores'):
        check(compact(current).count(name + '(') == compact(previous).count(name + '('), f'changed {name} access count')
    return current, settings[0]


def project(source, work, current):
    """Keep full probe/display hooks, governorThread, LUT helpers, snapshots and thermal gates.

    Leave physical mappings, register primitives and RPMh transport out. The only
    instrumentation observes the returned decision, the actual floor and the
    requested level before the unmodified down-hold logic.
    """
    state = [region(source, 'char native_cpufreq_row[', 'extern volatile uint32_t native_adreno_method_stats'),
             region(source, 'static_assert(sizeof(native_cpufreq_rec)', 'namespace {'),
             region(source, 'constexpr uint64_t kDomainBase', 'constexpr uint64_t kWindowSize'),
             region(source, 'constexpr uint32_t kRegEnable', 'uint32_t rd32('),
             region(source, 'struct Levels;', 'void buildL3Levels()'),
             region(source, 'constexpr int kCpuDomain[]', 'void snapshotBegin(')]
    body = [region(source, 'uint32_t lutKHz(', 'bool mapWindow('),
            region(source, 'void voteDomain(', 'struct Levels;'),
            region(source, 'void buildL3Levels()', 'constexpr int kCpuDomain[]'),
            region(source, 'void snapshotBegin(', 'uint32_t mmioLe32('),
            region(source, 'uint8_t levelIndex(', '\n}\n}\n') + '\n}\n',
            source[source.index('extern "C" void sheng_cpufreq_poll('):]]
    code = '\n'.join(body)
    markers = {
        'while (want + 1 < l.count && (uint64_t)l.khz[want] * 100 < (uint64_t)l.khz[nonTurboMax] * floorPct)':
            'if (d == 2) pct = floorPct;\n                ',
        'if (want > cur[d]) {': 'request[d] = levelKHz(l, want);\n            ',
    }
    for marker, insertion in markers.items():
        check(code.count(marker) == 1, f'unexpected voting site: {marker}')
        code = code.replace(marker, insertion + marker)
    if current:
        check(code.count('nuwa_frame::step(') == 1, 'expected a single decision site')
        code = code.replace('nuwa_frame::step(', 'nuwa_frame::traced(')
    check(not re.search(r'\b(?:__asm__|reinterpret_cast|IOMemoryDescriptor|IODeviceMemory)\b', code),
          'unmodelled hardware interface in host projection')
    (work / 'state.inc').write_text('\n'.join(state), encoding='utf8')
    (work / 'governor.inc').write_text(code, encoding='utf8')


class Row(NamedTuple):
    n: int
    flags: int
    mask: int
    l3: int
    mem: int
    clears: int
    request0: int
    vote0: int
    writes0: int
    request1: int
    vote1: int
    writes1: int
    request2: int
    vote2: int
    writes2: int
    pct: int
    candidate: int
    applied: int
    samples: int


def trace(count, signal='ok', us=8000, d1=600, d2=80, methods=1, frames=1):
    return [f'{us} {d1} {d2} {methods} {frames} {signal}\n'] * count


def touch_prefix():
    return trace(1, 'hid', methods=0, frames=0) + trace(60, methods=0, frames=0)


def simulate(exe, args, events, *, touch=True):
    # Supply one observed HID event, then let the stock boost expire before rendering.
    start = touch_prefix() if touch else []
    trial = sp.run([exe, *args], input=''.join(start + events), capture_output=True, text=True, timeout=15)
    check(not trial.returncode, f'{exe.name} {args}: status={trial.returncode} {trial.stderr[-500:]}')
    rows = [Row(*map(int, line.split()[1:])) for line in trial.stdout.splitlines() if line.startswith('R ')]
    check(len(rows) == len(events) + len(start) and all(r.n == n for n, r in enumerate(rows, 1)), 'missing samples')
    if start:
        check(rows[0].flags & 1 and not rows[len(start) - 1].flags, 'touch boost did not expire')
    return rows[len(start):], [line for line in trial.stdout.splitlines() if line.startswith('[nuwa-frame]')]


def compare(exes, args, events, *, positive=False, modes=('', '0', '1', '2', '3')):
    previous, _ = simulate(exes[0], args, events)
    outputs = {}
    for value in modes:
        options = args + ([f'cpufreq-adaptive={value}'] if value else [])
        rows, logs = simulate(exes[1], options, events)
        for old, new, e in zip(previous, rows, events, strict=True):
            why = f'mode={value or "default"} tick={new.n} {e.strip()}'
            check(old[:12] == new[:12], f'{why}: non-Prime, recommendation or memory changed')
            if value != '2':
                check(old[:16] == new[:16], f'{why}: observe/off affected voting')
            if value not in ('1', '2'):
                check(not new.samples and not logs, f'{why}: invalid or absent mode enabled')
            if new.samples and new.flags & 2:
                check(new.pct == new.applied, f'{why}: decision not used as d2 frame floor')
            if not new.flags & 2:
                check(not new.pct and new.applied == old.applied, f'{why}: non-frame floor changed')
            check(new.request2 <= old.request2 and new.vote2 <= old.vote2, f'{why}: raised Prime request or vote')
        if value == '2':
            changed = any(r.vote2 < old.vote2 for r, old in zip(rows, previous))
            check(changed == positive, f'{args} first={events[0].strip()}: '
                  f'unexpected d2 differential={changed}, expected={positive}')
        outputs[value] = (rows, logs)
    return outputs


def matrix(exes, board):
    # Cadence controls synthetic event intervals, not a claim about refresh rate.
    total = 0
    for hz in (30, 60, 90, 120):
        events = []
        for n in range(1, 191):
            pulse = n * hz * 8 // 1000 - (n - 1) * hz * 8 // 1000
            events += trace(1, 'manifest' if hz == 90 else 'ok', methods=pulse, frames=pulse)
        out = compare(exes, board, events, positive=True)
        observe, apply = out['1'][0], out['2'][0]
        check(all(a.candidate == b.candidate for a, b in zip(observe, apply)), 'observer disagrees with active policy')
        check(all(r.applied == 100 for r in apply[:20]), 'short burst lost response')
        check(any(r.request2 < r.vote2 for r in apply[25:50]), 'down-hold not observed')
        check(apply[-1].pct == 50 and apply[-1].vote2 * 2 == observe[-1].vote2, 'long window did not settle')
        total += len(events)
    old, _ = simulate(exes[0], board, trace(150), touch=False)
    no_hid, _ = simulate(exes[1], [*board, 'cpufreq-adaptive=2'], trace(150), touch=False)
    check(all(a[:16] == b[:16] and b.candidate == 100 for a, b in zip(old, no_hid, strict=True)),
          'HID attachment without prior activity qualified')
    # A real activity trace starts with touch and waits for boost expiry. Keep
    # the complete prefix and the inactive pre-probe modes as separate controls.
    cold = touch_prefix() + trace(150)
    original, _ = simulate(exes[0], board, cold, touch=False)
    for mode in ('0', '1'):
        trial, _ = simulate(exes[1], [*board, f'cpufreq-adaptive={mode}'], cold, touch=False)
        check(all(a[:16] == b[:16] for a, b in zip(original, trial, strict=True)), 'changed touch boost')
    for mode in ('0', '1', '2', '3'):
        simulate(exes[1], [f'cpufreq={mode}', 'cpufreq-adaptive=2'], [], touch=False)
    # Bare adaptive is the platform's string "1": observe, never apply.
    bare, _ = simulate(exes[1], [*board, 'cpufreq-adaptive'], trace(150))
    check(bare[-1].candidate < bare[-1].applied == 100, 'bare mode applied a vote')
    bad = ('-1', '02', '2x', '0x2', '258', '4294967298', '18446744073709551618')
    compare(exes, board, trace(150), modes=bad)
    profile = {'legacy': 'cpufreq-thermal-legacy=1', 'other': 'cpufreq=5', 'noFrame': 'cpufreq-frame-ms=0',
               'noRoom': 'cpufreq-prime-frame-pct=45'}
    for patch in profile.values():
        compare(exes, [*board, patch], trace(150))
    compare(exes, [*board, 'cpufreq-cap=2250'], trace(180), positive=True)
    compare(exes, [*board, 'cpufreq-boost-max-c=105'], trace(150, 'warm'))
    compare(exes, [*board, 'cpufreq-boost-max-c=50'], trace(150, 'cool'))
    compare(exes, board, trace(185, 'track'), positive=True)
    compare(exes, board, trace(145, 'published'), positive=True)
    for events in (trace(150, frames=0), trace(150, methods=0), trace(150, d1=240),
                   trace(150, d2=500), trace(150, 'multi', d1=950, d2=900)):
        compare(exes, board, events)
    challenges = ['missing', 'stale', 'future', 'sensor', 'hot', 'ddr', 'noMem', 'pending', 'unknown',
                  'over', 'critical', 'trap', 'off', 'sleep', 'panel', 'bounce', 'epoch', 'noLevel', 'early',
                  'unmapped', 'disabled', 'unknownState', 'weakSwap', 'weakSleep', 'weakPanel', 'weakStats',
                  'weakLevel', 'weakLmh', 'noSleep', 'idleReset', 'idleJump', 'blank', 'failedHid', 'oneShot',
                  'empty', 'aged', 'skew', 'warm', 'gpuHot', 'noGPU', 'goldClip', 'clip', 'goldHot',
                  'effHot', 'effUnknown', 'goldPending', 'zeroCPU', 'zeroGPU', 'zeroMem']
    events = []
    checkpoints = []
    for kind in challenges:
        events += trace(125)
        checkpoints.append((len(events), kind))
        events += trace(2, kind)
    outputs = compare(exes, board, events, positive=True)
    rows, logs = outputs['2']
    for mode in ('1', '2'):
        expected = f'mode={mode} d2 min_candidate_pct=50 min_applied_pct={100 if mode == "1" else 50}'
        check(outputs[mode][1] and all(expected in line for line in outputs[mode][1]), 'wrong mode diagnostics')
    for n, kind in checkpoints:
        check(rows[n-1].applied == 50 and rows[n].applied == 100, f'{kind}: no immediate reset')
        check(all(r.applied == 100 for r in rows[n:n+16]), f'{kind}: reused old window')
        if kind in ('critical', 'trap'):
            check(rows[n].vote2 == rows[n].request2 and
                  rows[n].vote2 * 100 <= rows[n-1].vote2 * 2 * (50 if kind == 'critical' else 65),
                  f'{kind}: thermal cap did not take priority')
    # Count complete 10 s windows including the first touch/boost prefix.
    windows = sum(int(row.split()[0]) for row in touch_prefix() + events) // 10000000
    check(len(logs) == len(outputs['1'][1]) == windows, 'missing or frequent diagnostics')
    for event in (trace(1, 'hid'), trace(1, 'key'), trace(1, 'pointer'), trace(1, d2=390), trace(1, d1=300),
                  trace(1, us=120000), trace(1, 'goldClip', d1=790), trace(1, methods=5000), trace(1, frames=120)):
        warm = trace(135)
        records = compare(exes, board, warm + event + trace(90), positive=True, modes=('1', '2'))['2'][0]
        check(records[134].applied == 50 and records[135].applied == 100, f'no exit on {event}')
        check(all(r.applied == 100 for r in records[135:150]), f'no requalification on {event}')
    events = trace(140) + trace(20, frames=0) + trace(145) + trace(20, methods=0) + trace(135)
    active = compare(exes, board, events, positive=True)['2'][0]
    check(active[155].applied == active[320].applied == 100 and active[-1].applied == 50, 'lost-stream recovery')
    mixed = trace(140) + (trace(2, d2=170) + trace(3, d2=125)) * 5 + trace(1, d2=300) + trace(4, d2=170)
    active = compare(exes, board, mixed, positive=True)['2'][0]
    check(active[164].applied == 50 and all(r.applied == 100 for r in active[165:]), 'mixed-load hysteresis')
    # The counter wrap occurs inside a stable window rather than at first entry.
    wrap = trace(1, methods=2**32-100, frames=2**32-100) + trace(155)
    rows = compare(exes, board, wrap, positive=True)['2'][0]
    check(all(r.applied == 50 for r in rows[95:105]), 'small wrap treated as a reset')
    print(f'cadence=30/60/90/120 ({total} ticks), {len(challenges)} qualification changes, HID, limits and recovery')


def recovery(exes, board):
    """Unlike a fixed-input comparison, different prior votes affect LMh and mask arbitration.

    The same half-max state is clipped against the old high vote but not the
    lowered one. Compare off/observe exactly. For apply verify the floor and
    requalification at the request boundary, NOT identical masks or MHz.
    """
    def replay(events):
        old, _ = simulate(exes[0], board, events)
        for mode in ('0', '1', '2'):
            now, _ = simulate(exes[1], [*board, f'cpufreq-adaptive={mode}'], events)
            for a, b in zip(old, now, strict=True):
                check(b.pct <= a.pct, f'tick {a.n}: frame floor increased')
                if mode != '2':
                    check(a[:16] == b[:16], f'tick {a.n}: changed off/observe during recovery')
        return old, now

    # Merely calculating a lower floor cannot arm a recovery hold. The
    # existing 160 ms down-hold has not yet emitted a lower vote here.
    old, now = replay(trace(25) + trace(2, 'unknown', d2=850))
    top, turbo = old[24].vote2, old[25].vote2
    check(now[24].request2 < now[24].vote2 == top < turbo == now[25].vote2, 'candidate-only Turbo veto')
    steady = trace(140)
    old, now = replay(steady + trace(1, 'halfState', d2=850) + trace(2, 'unknownState', d2=850) + trace(40, d2=850))
    check(old[139].vote2 == top and now[139].vote2 * 2 == top, 'cross-history precondition not reached')
    check(old[140].mask != now[140].mask and all(r.request2 == r.vote2 == top for r in now[140:143]),
          'uncorroborated Turbo after a real downvote')
    check(now[-1].vote2 == turbo, 'failed to release after fresh feedback')

    # End heavy framing without a residual Prime floor. No demand means no
    # forced recovery vote. At 750-800 per mille busy the old proportional
    # path alone would not necessarily climb out of the low OPP.
    quiet = trace(40, d1=150, methods=0, frames=0)
    for busy in (750, 760, 800):
        def load(n, kind):
            return trace(n, kind, d2=busy, methods=0, frames=0)
        blocked = load(1400, 'sub98') + load(3, 'unknownState') + load(3, 'unknown') + load(3, 'missing')
        old, now = replay(steady + quiet + blocked + load(60, 'ok'))
        start = len(steady) + len(quiet)
        check(now[start - 1].request2 == old[start - 1].request2 < top, 'hold manufactured a demand')
        check(old[start].request2 == turbo and all(r.request2 == top for r in now[start:-60]),
              f'{busy}: absent or stale feedback released Turbo')
        check(now[-1].vote2 == turbo, f'{busy}: recovery stayed stuck after feedback')
    for kind in ('off', 'epoch', 'blank', 'bounce', 'sleep', 'panel', 'pending', 'critical', 'weakStats'):
        old, now = replay(steady + trace(4, kind, d2=850) + trace(3, 'unknownState', d2=850) + trace(50, d2=850))
        check(all(r.request2 <= top for r in now[140:148]), f'{kind}: unverified Turbo')
        check(now[-1].vote2 == turbo, f'{kind}: did not recover on stable feedback')
        if kind == 'critical':
            check(now[140].vote2 <= top // 2, 'recovery overrode thermal pressure')
    # One good read before a dropout and one after it are NOT consecutive.
    for kind in ('sleep', 'unknownState', 'unknown', 'missing', 'disabled', 'stale', 'weakLmh'):
        _, now = replay(steady + trace(2, d2=850) + trace(1, kind, d2=850) + trace(50, d2=850))
        check(all(r.request2 <= top for r in now[140:144]) and now[-1].vote2 == turbo,
              f'{kind}: interrupted confirmation was reused or recovery stalled')
    # Fresh process: no prior application history, normal Turbo still works.
    old, now = replay(trace(3, d2=850, methods=0, frames=0))
    check(old[0].vote2 == now[0].vote2 == turbo, 'unrelated startup blocked')
    print('rebound=750/760/800/850, no feedback >11s, priority caps and restart')


def feedback_limits(exes, board):
    """Probe measured state ticks, independently of the governor's cap/min filtered table."""
    for domain, peak in enumerate((108, 148, 168)):
        for raw in (0, peak, peak + 1, 255):
            signal = f'r{domain}:{raw}'
            out = compare(exes, board, trace(150, signal), positive=raw == peak, modes=('0', '1', '2'))
            expected = 50 if raw == peak else 100
            check(out['1'][0][-1].candidate == out['2'][0][-1].applied == expected,
                  f'unexpected raw LUT admission at {signal}')
    # A valid 300 MHz GPLL row rounds upward to the 16th 19.2 MHz tick;
    # zero-filled registers are not the same thing. Corrupt rows before
    # termination veto even if the user's cap would have removed them.
    for variant, signal, admit in [('gpll', 'r0:16', True), ('gpll', 'r0:17', False),
                                   ('empty', 'r0:16', False), ('dirty', 'ok', False),
                                   ('dirtyTail', 'ok', False), ('zeroXO', 'ok', False),
                                   ('midTurbo', 'r0:125', True), ('midTurbo', 'r0:126', False),
                                   ('unsorted', 'r0:110', True)]:
        compare(exes, [*board, 'cpufreq-cap=2250', f'host-lut={variant}'], trace(150, signal),
                positive=admit, modes=('0', '1', '2'))
    for trim in ('cpufreq-cap=2250', 'cpufreq-min=1920'):
        compare(exes, [*board, trim], trace(150, 'r2:168'), positive=True, modes=('0', '1', '2'))

    # Begin at a real low vote, restore the normal 100-tick vote under load,
    # then feed the first potential confirmation below the clipping threshold
    # for busy (600 per mille) so the old LMh logic cannot mask an off-by-one.
    args = [*board, 'host-lut=percent', 'cpufreq-adaptive=2']
    for signal in ('r2:97', 'r2:98', 'r2:102', 'r2:103', 'r2:109', 'r0:109', 'r1:149',
                   'r0:255', 'r1:255', 'r2:255', 'r0:0', 'r1:0', 'r2:0'):
        events = trace(140) + trace(1, d2=850) + trace(1, signal, d2=600) + trace(4, d2=850)
        now, _ = simulate(exes[1], args, events)
        top = now[140].vote2
        check(now[139].vote2 < top == now[141].vote2 < now[-1].vote2, f'{signal}: wrong recovery sequence')
        check((now[142].request2 > top) == (signal in ('r2:98', 'r2:102')),
              f'{signal}: expected exactly two consecutive valid, in-range observations')
    # A single non-turbo row cannot downvote, so it must not arm the hold.
    same = compare(exes, [*board, 'host-lut=onePrime'], trace(145) + trace(2, 'unknown', d2=850))
    check(same['2'][0][144].pct == 50 and same['2'][0][145].vote2 > same['2'][0][144].vote2,
          'a lower percentage on the same row suppressed Turbo')
    # Out-of-range feedback on the second observation must revoke the first.
    for signal in ('r2:109', 'r2:255', 'r2:103', 'r1:149', 'r0:109'):
        events = trace(140) + trace(2, d2=850) + trace(1, signal, d2=850) + trace(2, d2=850)
        now, _ = simulate(exes[1], args, events)
        top = now[140].vote2
        check(all(r.vote2 == top for r in now[140:144]) and now[-1].vote2 > top,
              f'{signal}: invalid second sample did not restart confirmation')
    print('EPSS: three raw peaks, cap/min, GPLL, invalid rows, 98..102% inclusive feedback')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', type=Path, default=ROOT)
    parser.add_argument('--baseline', type=Path)
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    old = baseline(args.baseline)
    current, board = inputs(args.device, old)
    with tempfile.TemporaryDirectory(prefix='nuwa-adaptive-') as tmp:
        work = Path(tmp).resolve()
        for std in ('c++17', 'gnu++2b'):
            exes = []
            for i, source in enumerate((old, current)):
                project(source, work, bool(i))
                exe = work / ('current.exe' if i else 'previous.exe')
                sp.run([args.cxx, '-std=' + std, '-Wall', '-Wextra', '-Werror', '-O2', f'-DCURRENT={i}',
                        '-I', work, '-I', (args.device / 'package').resolve(), HERE / 'nuwa_adaptive_frame.cpp',
                        '-o', exe], check=True, cwd=work)
                exes.append(exe)
            print(f'{std}: synthetic governor vs 2d7792f', flush=True)
            sp.run([exes[1]], check=True, timeout=10)
            matrix(exes, board)
            feedback_limits(exes, board)
            recovery(exes, board)
    print('PASS: host policy + projected votes only; no target link, hardware, FPS or power verified.')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, sp.SubprocessError) as e:
        print(f'adaptive-frame regression: {e}', file=sys.stderr)
        sys.exit(2)
