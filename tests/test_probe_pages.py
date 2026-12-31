#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host-only tests for the user page probe, 4K-only diagnostic gates and 4K GPU span expansion.

Synthetic API results and backing addresses are not XNU, hardware or runtime user-page evidence.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
SMMU = ROOT / 'drivers/QcomSdx70Baseband/ipa'
CC = os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc')
CXX = os.environ.get('CXX', 'g++' if os.name == 'nt' else 'c++')
FLAGS = ['-Wall', '-Wextra', '-Werror', '-O1']
EXE = '.exe' if os.name == 'nt' else ''

# Test-only Darwin API inputs, compiled into a temporary host binary. The device source has no test mode.
MOCK = r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#define _SC_PAGESIZE 42
static int getpagesize(void) { return atoi(getenv("TEST_LIBC")); }
static long sysconf(int key) { assert(key == _SC_PAGESIZE); return atol(getenv("TEST_POSIX")); }
static int sysctlbyname(const char *name, void *value, size_t *size, void *in, size_t n) {
    assert(!strcmp(name, "hw.pagesize") && value && *size == sizeof(long long) && !in && !n);
    *(long long *)value = atoll(getenv("TEST_HW"));
    *size = (size_t)atoi(getenv("TEST_LENGTH"));
    return atoi(getenv("TEST_ERROR"));
}
'''

FIXTURE = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>
#include "ArmSmmu4K.h"
// XNU's actual VM_MAP_PAGE_SHIFT(NULL) substitutes PAGE_SHIFT; it is not evidence of a live map.
static unsigned VM_MAP_PAGE_SIZE(const unsigned *map) { return map ? *map : 4096; }
@GATES@
struct Span { size_t offset, bytes; uint64_t physical; };
struct Memory {
    Span parts[4] = {};
    size_t count = 0;
    const Span *spans() const { return parts; }
    size_t spanCount() const { return count; }
};
// Nonadjacent CPU pages, each containing one or four independently addressable 4K device granules.
static uint64_t backing(size_t offset, size_t cpu) {
    return 0x30000000ULL + (offset / cpu) * 0x10000 + offset % cpu;
}
static void check(size_t cpu, size_t begin, size_t count) {
    Memory mem;
    const int st = 0;
    for (size_t off = 0; off < count * 4096;) {
        const size_t room = cpu - (begin + off) % cpu;
        const size_t left = count * 4096 - off;
        const size_t n = left < room ? left : room;
        mem.parts[mem.count++] = {off, n, backing(begin + off, cpu)};
        off += n;
    }
    uint64_t actual[4] = {};
    @WALKS@
    ArmSmmu4KRange ranges[4] = {};
    for (size_t i = 0; i < count; ++i) {
        assert(actual[i] == backing(begin + 4096 * i, cpu));
        ranges[i] = {0x1ff000 + i * 4096, actual[i], 4096, ArmSmmu4KRead, 1, 2};
    }
    // Link the in-tree inactive table builder. A 2 MiB boundary forces the second leaf table.
    const ArmSmmu4KConfig cfg = {48, 48, 0x10000000, 4};
    ArmSmmu4KResult result = {};
    uint64_t pool[5 * 512] = {};
    assert(ArmSmmu4KBuild(&cfg, ranges, count, pool, 5, &result) == ArmSmmu4KSuccess);
    assert(result.table_pages == 5 && result.leaf_pages == count);
    for (size_t i = 0; i < count; ++i) {
        const uint64_t leaf = pool[3 * 512 + 511 + i];
        assert((leaf & 0x0000fffffffff000ULL) == actual[i] && (leaf & 3) == 3);
    }
    ranges[count-1].bytes--;
    assert(ArmSmmu4KBuild(&cfg, ranges, count, pool, 5, &result) == ArmSmmu4KBadRange);
}
int main() {
    const unsigned small = 4096, large = 16384;
    for (auto eligible : {smmu, constants}) {
        assert(eligible(small, small, small, &small));
        assert(!eligible(small, small, small, nullptr));
        assert(!eligible(large, small, small, &small));
        assert(!eligible(small, large, small, &small));
        assert(!eligible(small, small, large, &small));
        assert(!eligible(small, small, small, &large));
        assert(!eligible(large, large, large, &large));
    }
    for (size_t cpu : {small, large})
        for (size_t begin = 0; begin < large; begin += small)
            for (size_t count : {2, 4}) check(cpu, begin, count);
}
'''


class ProbePages(unittest.TestCase):
    def test_user_page_probe(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'sys').mkdir()
            (path / 'sys/sysctl.h').write_text(MOCK, encoding='utf-8')
            (path / 'unistd.h').write_text('', encoding='utf-8')
            exe = path / ('pages' + EXE)
            subprocess.run([CC, '-std=c11', *FLAGS, '-I', path, PACKAGE / 'NuwaUserPageProbe.c', '-o', exe], check=True)
            for wanted in (4096, 16384):
                other = 4096 if wanted == 16384 else 16384
                for libc, posix, hw, length, error, observed in (
                    (wanted, wanted, wanted, 8, 0, wanted), (other, other, other, 8, 0, other),
                    (other, wanted, wanted, 8, 0, None), (wanted, other, wanted, 8, 0, None),
                    (wanted, wanted, other, 8, 0, None), (8192, 8192, 8192, 8, 0, None),
                    (-1, wanted, wanted, 8, 0, None), (wanted, -1, wanted, 8, 0, None),
                    (wanted, wanted, wanted, 8, -1, None), (wanted, wanted, wanted, 4, 0, None),
                    (wanted, wanted, 0, 8, 0, None), (wanted, wanted, (1 << 32) + wanted, 8, 0, None)):
                    env = dict(os.environ, TEST_LIBC=str(libc), TEST_POSIX=str(posix), TEST_HW=str(hw),
                               TEST_LENGTH=str(length), TEST_ERROR=str(error))
                    result = subprocess.run([exe, '--expect', str(wanted)], env=env, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0 if observed == wanted else 1, result.stderr)
                    self.assertEqual(json.loads(result.stdout), {
                        'scope': 'current_process', 'expected_user_page': wanted, 'ok': observed == wanted,
                        'getpagesize': libc if libc > 0 else None, 'sysconf': posix if posix > 0 else None,
                        'hw.pagesize': hw if hw > 0 and not error and length == 8 else None, 'runtime_user_page': observed})
            for args in ([], ['4096'], ['--expect', '16384x'], ['--expect', '8192']):
                result = subprocess.run([exe, *args], capture_output=True)
                self.assertEqual((result.returncode, result.stdout), (2, b''))

    def test_kernel_guards_and_gpu_spans(self):
        gates = []
        for name, filename in [('smmu', 'ArmSmmu4KProbe.c'), ('constants', 'ConstantUploadsProbe.c')]:
            source = (PACKAGE / filename).read_text(encoding='utf-8')
            check, = re.findall(r'if \(!kernel_map \|\| [^;]*\) goto done;', source)
            allocator = 'kmem_alloc_contig(' if name == 'smmu' else 'kernel_memory_allocate('
            self.assertLess(source.index(check), source.index(allocator))
            gates.append(f'static bool {name}(unsigned ARM_PGBYTES, unsigned PAGE_SIZE, unsigned page_size, '
                         f'const unsigned *kernel_map) {{\n{check}\nreturn true;\ndone: return false;\n}}')
        source = (PACKAGE / 'GpuPowerProbe.cpp').read_text(encoding='utf-8')
        walks = []
        for count in (2, 4):
            loop, = re.findall(rf'uint64_t phys\[{count}\] = \{{\}};\n[^;]*?for \(size_t j = 0;.*?\n.*?;\n(?=    static uint32_t words)', source)
            walks.append(f'if (count == {count}) {{\n{loop}for (size_t i=0; i<count; ++i) actual[i]=phys[i];\n}}')
        fixture = FIXTURE.replace('@GATES@', '\n'.join(gates)).replace('@WALKS@', '\n'.join(walks))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'span.cpp').write_text(fixture, encoding='utf-8')
            subprocess.run([CC, '-std=c11', *FLAGS, '-c', SMMU / 'ArmSmmu4K.c', '-o', 'smmu.o'], cwd=path, check=True)
            exe = path / ('spans' + EXE)
            for dialect in ('c++17', 'gnu++2b'):
                subprocess.run([CXX, '-std=' + dialect, *FLAGS, '-I', SMMU, 'span.cpp', 'smmu.o', '-o', exe], cwd=path, check=True)
                subprocess.run([exe], cwd=path, check=True)


if __name__ == '__main__':
    unittest.main()
