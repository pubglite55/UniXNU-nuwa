#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host tests for package/NuwaAudioDsp.h and the dual CS35L41 fault policy (host model only)."""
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
    for name in ('NuwaAudioDsp.h', 'NuwaCs35l41.h'):
        src = (pkg / name).read_text(encoding='utf-8')
        if re.search(r'#include\s*<math\.h>|\b(?:float|double|malloc|calloc|realloc|free)\b', src):
            raise SystemExit(f'{name}: fixed-point kernel header must not use float, math.h, or heap allocation')
    if '1064341580LL' not in (pkg / 'NuwaAudioDsp.h').read_text(encoding='utf-8'):
        raise SystemExit('NuwaAudioDsp.h: missing 95 Hz HPF Q30 coefficient')

    ctx = tempfile.TemporaryDirectory() if args.work_dir is None else None
    work = args.work_dir if args.work_dir is not None else Path(ctx.name)
    work.mkdir(parents=True, exist_ok=True)
    suffix = '.exe' if sys.platform == 'win32' else ''
    flags = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']

    c_exe = work / ('audio-dsp-c11' + suffix)
    subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *flags,
                    '-I', str(pkg), str(pkg / 'tests/audio_dsp_host.c'), str(pkg / 'NuwaCs35l41.c'),
                    '-lm', '-o', str(c_exe)], check=True)
    result = subprocess.run([str(c_exe.resolve())], capture_output=True, text=True)
    sys.stderr.write(result.stderr)
    print(result.stdout.strip())
    if result.returncode or not result.stdout.startswith('PASS'):
        raise SystemExit(1)

    cpp_exe = work / ('audio-dsp-cxx17' + suffix)
    cc_obj = work / ('nuwa_cs35l41_c' + ('.o' if sys.platform != 'win32' else '.obj'))
    host_obj = work / ('audio_dsp_host_cxx' + ('.o' if sys.platform != 'win32' else '.obj'))
    subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', str(pkg),
                    '-c', str(pkg / 'NuwaCs35l41.c'), '-o', str(cc_obj)], check=True)
    subprocess.run([args.cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-I', str(pkg), '-x', 'c++', '-c', str(pkg / 'tests/audio_dsp_host.c'),
                    '-o', str(host_obj)], check=True)
    subprocess.run([args.cxx, str(host_obj), str(cc_obj), '-lm', '-o', str(cpp_exe)], check=True)
    cpp_result = subprocess.run([str(cpp_exe.resolve())], capture_output=True, text=True)
    sys.stderr.write(cpp_result.stderr)
    if cpp_result.returncode or not cpp_result.stdout.startswith('PASS'):
        print(cpp_result.stdout.strip())
        raise SystemExit(1)
    print('PASS audio-dsp C++17/C linkage check')

    # Execute the production AudioProbe.cpp readAmpStatus() with substituted I2C programs.
    audio = (pkg / 'AudioProbe.cpp').read_text(encoding='utf-8')
    marker = '#ifdef NUWA_AUDIO_CS35L41\nbool readAmpStatus() {'
    start = audio.index(marker) + len('#ifdef NUWA_AUDIO_CS35L41\n')
    end = audio.index('\n#else\nvoid readAmpStatus()', start)
    read_status = audio[audio.index('bool setupAmps() {'):audio.index(marker)] + audio[start:end]
    read_status += audio[audio.index('void powerDownAmps() {'):audio.index('bool waitUp(')]
    read_status += audio[audio.index('bool powerUpAmps() {'):audio.index('void startOutput() {')]
    harness_prefix = r'''#define NUWA_AUDIO_CS35L41 1
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "NuwaAudioPd.h"
#include "NuwaCs35l41.h"
#include "NuwaAmpRoute.h"
#include <cstring>
struct { NuwaAmpRoutePlan ampRoute; NuwaAmpFaultState ampFault[CS35_AMPS]; bool outputFault; } gAudio;
static unsigned routeArg, missingMask, failUp, upMask, downMask, initCount;
static bool PE_parse_boot_argn(const char *name, unsigned *arg, size_t len) {
    assert(!strcmp(name, "audio-route") && len == sizeof(*arg));
    if (routeArg == ~0u) return false;
    *arg = routeArg;
    return true;
}
volatile int32_t native_audio_stats[16];
volatile uint32_t native_audio_amps[CS35_AMPS][4];
static constexpr unsigned kAmpCount = 2;
static uint32_t status1[2], status3[2];
static unsigned gainWrites[2], statusReads[2], failProgram;
static uint32_t lastGain;
static void IOLog(const char *, ...) {}
static bool runProgram(unsigned amp, const Cs35Step *steps, unsigned count, Cs35Run &run, bool first = false) {
    assert(count && amp < 2);
    if (first) {
        ++initCount;
        run.reads[0] = 1; run.reads[1] = 2;
        return !(missingMask & (1u << amp));
    }
    if (steps[0].reg == CS35_ASP_ENABLES1) {
        upMask |= 1u << amp;
        return !(failUp & (1u << amp));
    }
    if (steps[0].reg == CS35_BLOCK_ENABLES) {
        downMask |= 1u << amp;
        return true;
    }
    if (steps[0].reg == CS35_AMP_GAIN) {
        if (failProgram) return false;
        assert(steps[0].op == Cs35Update && steps[0].mask == 0x3e0u);
        lastGain = steps[0].value >> 5;
        gainWrites[amp]++;
        return true;
    }
    assert(steps[0].op == Cs35Read && steps[0].reg == CS35_IRQ1_EINT_1);
    statusReads[amp]++;
    run.read_count = 2;
    run.reads[0] = status1[amp];
    run.reads[1] = status3[amp];
    return true;
}
'''
    harness_main = r'''
static void reset(void) {
    for (unsigned i = 0; i < 16; ++i) native_audio_stats[i] = 0;
    for (unsigned i = 0; i < 2; ++i) {
        status1[i] = 0; status3[i] = NUWA_CS35L41_PLL_LOCK; gainWrites[i] = 0; statusReads[i] = 0;
        nuwa_amp_fault_init(&gAudio.ampFault[i]);
    }
    gAudio.outputFault = false;
    failProgram = 0; lastGain = 0;
    routeArg = ~0u;
    missingMask = failUp = upMask = downMask = initCount = 0;
    assert(setupAmps() && native_audio_stats[6] == 3 && gAudio.ampRoute.route == 0);
}
int main(void) {
    reset();
    assert(powerUpAmps() && upMask == 3 && !downMask);
    powerDownAmps(); assert(downMask == 3);
    reset(); failUp = 2;
    assert(!powerUpAmps() && upMask == 3 && downMask == 3);
    reset(); routeArg = 1; initCount = 0;
    assert(!setupAmps() && !initCount && !native_audio_stats[6] && !powerUpAmps() && !upMask);
    routeArg = 99; missingMask = 1;
    assert(setupAmps() && gAudio.ampRoute.route == 0 && powerUpAmps() && upMask == 2);
    powerDownAmps(); assert(downMask == 2);
    reset();
    assert(readAmpStatus() && !gAudio.outputFault && native_audio_stats[7] == 3 && native_audio_stats[8] == 0);
    assert(statusReads[0] == 1 && statusReads[1] == 1 && gainWrites[0] == 0);
    status1[1] = NUWA_CS35L41_EINT1_TEMP_WARN; status3[1] = NUWA_CS35L41_PLL_LOCK;
    assert(readAmpStatus() && !gAudio.outputFault && native_audio_stats[8] == 2);
    assert(gainWrites[1] == 1 && lastGain == 16 && gAudio.ampFault[1].gainDb == 16);
    status1[0] = 0x80000000u; status1[1] = 0;
    assert(!readAmpStatus() && gAudio.outputFault && native_audio_stats[8] == 1);
    reset();
    status1[0] = NUWA_CS35L41_EINT1_TEMP_WARN;
    assert(readAmpStatus() && gAudio.ampFault[0].gainDb == 16 && gAudio.ampFault[0].steps == 1);
    status1[0] = 0;
    for (unsigned i = 0; i < 7; ++i) assert(readAmpStatus() && gAudio.ampFault[0].gainDb == 16);
    assert(readAmpStatus() && gAudio.ampFault[0].gainDb == 18 && gAudio.ampFault[0].steps == 0);
    assert(gainWrites[0] == 2 && lastGain == 18);
    reset();
    status1[0] = NUWA_CS35L41_EINT1_TEMP_WARN; failProgram = 1;
    assert(!readAmpStatus() && gAudio.outputFault);
    puts("PASS actual AudioProbe route, partial power rollback, EINT step-down/stop/recover");
    return 0;
}
'''
    harness = work / 'audio_probe_fault.cpp'
    harness.write_text(harness_prefix + read_status + harness_main, encoding='utf-8')
    for standard in ('c++17', 'gnu++2b'):
        fault_exe = work / ('audio-probe-fault-' + standard + suffix)
        subprocess.run([args.cxx, '-std=' + standard, '-O2', '-Wall', '-Wextra', '-Werror',
                        '-I', str(pkg), str(harness), str(cc_obj), '-o', str(fault_exe)], check=True)
        fault_result = subprocess.run([str(fault_exe.resolve())], capture_output=True, text=True)
        if fault_result.returncode:
            print(fault_result.stdout + fault_result.stderr, file=sys.stderr)
            raise SystemExit(1)
        print(standard + ': ' + fault_result.stdout.strip())


if __name__ == '__main__':
    main()
