#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Test nuwa clock contract plus the actual AudioProbe setupBus and BootLog row."""
import argparse
from pathlib import Path
import re
import subprocess
import sys


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--work-dir', type=Path, required=True)
    p.add_argument('--cc', default='cc')
    p.add_argument('--cxx', default='c++')
    p.add_argument('--audio-source', type=Path, help='Override AudioProbe.cpp for negative regression')
    a = p.parse_args()
    root = Path(__file__).resolve().parents[1]
    pkg = root/'package'
    a.work_dir.mkdir(parents=True, exist_ok=True)
    suffix = '.exe' if sys.platform == 'win32' else ''

    def run(name, source, standard, compiler, extra=()):
        path = a.work_dir/(name+('.c' if standard == 'c11' else '.cpp'))
        path.write_text(source, encoding='utf-8')
        exe = a.work_dir/(name+suffix)
        language = [] if standard == 'c11' else ['-x', 'c++']
        subprocess.run([compiler, '-std='+standard, '-Wall', '-Wextra', '-Werror', *language,
                        '-I'+str(pkg), str(path), *map(str, extra), '-o', str(exe)], check=True)
        subprocess.run([str(exe.resolve())], check=True)

    run('nuwa_clock_model', (pkg/'NuwaAudioI2cClockTests.c').read_text(), 'c11', a.cc)
    run('nuwa_first_read_retry', (pkg/'NuwaAudioRetryTests.cpp').read_text(), 'c++17', a.cxx)
    audio = (a.audio_source or pkg/'AudioProbe.cpp').read_text()
    assert '#include "NuwaAudioRetry.h"' in audio
    assert 'nuwa_cs35_first_read_retry' in audio and 'retryFirstId' in audio
    assert 'IOSleep(10); // let both CS35L41 parts settle after reset release' in audio
    assert 'native_audio_i2c_first[amp] = 0x80000000u | (ok ? 0x40000000u : 0) | attempts;' in audio
    assert 'const unsigned slot = amp == 0 ? 1u : 0u;' in audio
    board_text = (root/'board.toml').read_text(encoding='utf-8')
    assert '["adt"."product"."haptics"."u32"]' in board_text
    assert '"closed-loop" = 1' in board_text and '"supports-3rd-party-haptics" = 1' in board_text and '"power-control-features" = 2' in board_text
    run('nuwa_cs35l41_slots', r'''#include "ShengCs35l43.h"
#include <assert.h>
#include <stdint.h>
static uint32_t run_slot(unsigned slot) {
    Cs35Step steps[CS35_MAX_STEPS];
    const unsigned n = cs35_init_program(steps, slot);
    assert(n > 0 && n <= CS35_MAX_STEPS);
    Cs35Run r;
    cs35_run_start(&r, steps, n);
    uint32_t rx_slot_reg = 0x00000100u; /* CS35L41 reset default: RX2=1, RX1=0 */
    for (;;) {
        Cs35Action a;
        const int k = cs35_run_next(&r, &a);
        if (k == Cs35Finished) break;
        if (k == Cs35Wait) continue;
        const uint32_t reg = ((uint32_t)a.bytes[0] << 24) | ((uint32_t)a.bytes[1] << 16) |
                             ((uint32_t)a.bytes[2] << 8) | a.bytes[3];
        if (a.read_length) {
            cs35_run_result(&r, reg == 0x00004820u ? rx_slot_reg : 0u);
        } else {
            const uint32_t val = ((uint32_t)a.bytes[4] << 24) | ((uint32_t)a.bytes[5] << 16) |
                                 ((uint32_t)a.bytes[6] << 8) | a.bytes[7];
            if (reg == 0x00004820u) rx_slot_reg = val;
            cs35_run_result(&r, 0u);
        }
    }
    return rx_slot_reg;
}
int main(void) {
    /* Top speaker (0x42, left channel): slot 0 keeps ASP_RX1_SLOT=0, ASP_RX2_SLOT=1 intact. */
    assert((run_slot(0u) & 0x3fu) == 0u && ((run_slot(0u) >> 8) & 0x3fu) == 1u);
    /* Bottom speaker (0x40, cirrus,right-channel-amp): slot 1 writes ASP_RX1_SLOT=1, preserving ASP_RX2_SLOT=1. */
    assert((run_slot(1u) & 0x3fu) == 1u && ((run_slot(1u) >> 8) & 0x3fu) == 1u);
    return 0;
}
''', 'c11', a.cc, [pkg/'NuwaCs35l41.c'])
    function = re.search(r'bool setupBus\(unsigned b\) \{.*?\n}', audio, re.S).group(0)
    source = r'''#include "NuwaAudioI2cClock.h"
#include <assert.h>
#include <string.h>
struct Region {uintptr_t va;};
static uint32_t seRegs[0x1000/4], gccRegs[0x1000/4];
static bool maps = true;
static bool mapRegion(uint64_t, uint64_t, Region &r) {r.va = reinterpret_cast<uintptr_t>(seRegs); return maps;}
static uint32_t rd32(uintptr_t p, uint32_t r) {return reinterpret_cast<uint32_t *>(p)[r/4];}
static void wr32(uintptr_t p, uint32_t r, uint32_t v) {reinterpret_cast<uint32_t *>(p)[r/4] = v;}
static uint32_t ioRd(void *p, uint32_t r) {return rd32(reinterpret_cast<uintptr_t>(p), r);}
static void ioWr(void *p, uint32_t r, uint32_t v) {wr32(reinterpret_cast<uintptr_t>(p), r, v);}
struct {Region se[1], gcc1e, gcc18; GeniI2c bus[1];} gAudio;
volatile int32_t native_audio_stats[16];
volatile uint32_t native_audio_i2c_clock[16];
constexpr uint64_t kSe[] = {0x880000};
constexpr uint32_t kRcg[] = {0x1e010};
[[maybe_unused]] constexpr uint32_t kSclCounters = 0x502c16, kClkCfg = 0x21;
FUNCTION
static void reset() {
    memset(seRegs, 0, sizeof seRegs); memset(gccRegs, 0, sizeof gccRegs);
    memset(&gAudio, 0, sizeof gAudio);
    for (unsigned i = 0; i < 16; ++i) native_audio_i2c_clock[i] = 0;
    gAudio.gcc1e.va = gAudio.gcc18.va = reinterpret_cast<uintptr_t>(gccRegs);
    seRegs[GENI_FW_REVISION/4] = 3u << 8;
    seRegs[GENI_CLK_CFG/4] = 0x21;
    seRegs[GENI_SCL_COUNTERS/4] = 0x502c16;
    seRegs[GENI_DMA_MODE/4] = 1;
    seRegs[NUWA_I2C_CLK_SEL/4] = 2;
    uint32_t *rcg = gccRegs+0x10/4;
    rcg[TB_RCG_DFSR_CMD/4] = 1;
    for (unsigned i = 0; i < 8; ++i) rcg[TB_RCG_PERF_CFG(i)/4] = 0x10b;
    rcg[TB_RCG_PERF_CFG(5)/4] = 1;
}
int main() {
    reset(); assert(setupBus(0));
#ifdef NUWA_AUDIO_CS35L41
    assert(seRegs[NUWA_I2C_CLK_SEL/4] == 5 && seRegs[GENI_SCL_COUNTERS/4] == 0x503018);
    assert(native_audio_i2c_clock[0] == 0x80000000u);
    reset(); seRegs[NUWA_I2C_STATUS/4] = 1;
    assert(!setupBus(0) && native_audio_i2c_clock[0] == 0x80000002u);
    assert(seRegs[GENI_DMA_MODE/4] == 1);  // prepare never ran after clock refusal
#else
    assert(!native_audio_i2c_clock[0]);
    assert(seRegs[NUWA_I2C_CLK_SEL/4] == 2 && seRegs[GENI_SCL_COUNTERS/4] == 0x502c16);
#endif
    reset(); maps = false; assert(!setupBus(0));
}
'''.replace('FUNCTION', function)
    for standard in ('c++17', 'gnu++2b'):
        run('actual_nuwa_setup_'+standard, '#define NUWA_AUDIO_CS35L41 1\n'+source,
            standard, a.cxx, [pkg/'GeniI2c.c'])
        run('actual_legacy_setup_'+standard, source, standard, a.cxx, [pkg/'GeniI2c.c'])

    boot = (pkg/'BootLog.c').read_text()
    declarations = set(re.findall(r'^extern volatile (uint(?:32|64)_t) (native_audio(?:_i2c)?_clock)\[(\d+)\] __attribute__\(\(weak_import\)\);$', boot, re.M))
    assert declarations == {('uint32_t','native_audio_i2c_clock','16'), ('uint64_t','native_audio_clock','4')}, declarations
    bad = a.work_dir/'duplicate_clock_abi.c'
    bad.write_text('#include <stdint.h>\nextern volatile uint32_t native_audio_clock[16];\nextern volatile uint64_t native_audio_clock[4];\nint main(void){return 0;}\n', encoding='utf-8')
    negative = subprocess.run([a.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-c', str(bad), '-o', str(a.work_dir/'duplicate_clock_abi.o')], capture_output=True, text=True)
    assert negative.returncode != 0 and re.search(r'conflicting types|different type', negative.stderr, re.I), negative.stderr
    row = re.search(r'snprintf\(row, sizeof row, "\[audio-i2c-clock\].*?;', boot, re.S).group(0)
    tags = boot[boot.index('static const struct {const char *prefix; uint8_t group;} log_tags[]'):boot.index('static void log_groups_read(void)')]
    run('clock_row', r'''#include <assert.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
extern volatile uint32_t native_audio_i2c_clock[16];
extern volatile uint64_t native_audio_clock[4];
enum {LogGpu, LogDisplay, LogWifi, LogAudio, LogInput, LogPower, LogVideo, LogSys, LogGroups};
TAGS
static int checked_snprintf(char *out, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int n = vsnprintf(out, cap, fmt, ap); va_end(ap);
    assert(n >= 0 && (size_t)n < cap); return n;
}
int main(void) {
    uint32_t words[16]; memset(words, 0xff, sizeof words);
    const volatile uint32_t *c = words;
    char row[240]; ROW
    assert(log_tag_group("audio-i2c-clock]") == LogAudio);
    puts("nuwa actual setupBus (both board paths/standards), clock row length/group PASS");
}
'''.replace('TAGS', tags).replace('ROW', row.replace('snprintf', 'checked_snprintf')), 'c11', a.cc)


if __name__ == '__main__':
    main()
