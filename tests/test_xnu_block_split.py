#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host regression for an inactive XNU boot table: whole block -> partial read-only range.

python -B tests/test_xnu_block_split.py --xnu XNU [--device DEVICE] [--cc gcc]
The old helper is an independent negative control, using the same board headers.
Synthetic legal overlaps do not show that a given fileset, slide or device hits this path.
"""
import argparse
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

SCRIPTS = Path(__file__).resolve().parents[1] / 'scripts'
sys.path.insert(0, str(SCRIPTS))
import xnu_pages as xnu
from xnu_pages import one, require

memory = runpy.run_path(str(SCRIPTS / 'check-16k-memory.py'))
PATCH = 'native-4k-block-split.patch'
MACROS = ('ARM_PGBYTES', 'ARM_PGSHIFT', 'ARM_TT_L2_SIZE', 'TTE_PGENTRIES', 'PAGE_MASK',
          'ARM64_GRANULE_ALLOW_BLOCK', 'ARM64_GRANULE_ALLOW_HINT', 'ARM_PTE_HINT_ENTRIES')

# Only the table allocator, physical lookup and host declarations are adapters. Use
# synthetic high addresses, not host pointer bits, for every simulated physical page.
ADAPTER = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef NDEBUG
#error boot table assertions required
#endif
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef bzero
#define bzero(p,n) memset((p), 0, (n))
#endif
/* A live or deferred update is outside this test's contract. */
#define flush_mmu_tlb() abort()
#define os_atomic_store(p,v,order) abort()
typedef uint64_t tt_entry_t, pt_entry_t, pmap_paddr_t, vm_offset_t, vm_map_address_t, addr64_t;
enum { P = ARM_PGBYTES, N = TTE_PGENTRIES, B = ARM_TT_L2_SIZE,
       H = ARM_PTE_HINT_ENTRIES, BLOCK = ARM64_GRANULE_ALLOW_BLOCK, HINT = ARM64_GRANULE_ALLOW_HINT };
_Static_assert(sizeof(uintptr_t) == 8 && P == EXPECT_PAGE && PAGE_MASK == P - 1, "wrong host or page");
_Static_assert(N == P / 8 && B == P * N && H == (P == 4096 ? 16 : 128), "wrong geometry");
_Static_assert(TABLE_ATTR == (1ULL << 61), "expected no EL0 access at L1");
static const bool kva_active = false, use_contiguous_hint = true;
static const uint64_t gVirtBase = 0xfffffff000000000ULL, gPhysBase = 0x900000000ULL;
static const uint64_t real_avail_end = 0x910000000ULL, tables = 0x90f000000ULL;
static struct { uint64_t left, entries[N], right; } pool[12];
static unsigned used;
static tt_entry_t *cpu_tte;
static vm_offset_t alloc_ptpage(bool map_static) {
    assert(map_static && used < sizeof(pool)/sizeof(pool[0]));
    return (uintptr_t)pool[used++].entries;
}
static uint64_t kvtophys(uint64_t v) {
    for (unsigned i = 0; i < used; ++i)
        if (v == (uintptr_t)pool[i].entries) return tables + i * P;
    abort();
}
static uint64_t phystokv(uint64_t pa) {
    assert(pa >= tables && (pa - tables) % P == 0 && (pa - tables) / P < used);
    return (uintptr_t)pool[(pa - tables) / P].entries;
}
'''

TESTS = r'''
/* Normalize an L2 block to the corresponding effective page for comparison.
 * The oracle below is independent of the production copy loop: PA plus exact
 * AP, UXN, PXN, shareability, cache, AF, descriptor type and legal hints. */
static uint64_t leaf(uint64_t va) {
    uint64_t d = *arm_kva_to_tte(va);
    if (!d) return 0;
    assert(d & 1);
    if (!(d & 2)) return (d | 2) + (va % B);
    assert((d & ~0x0000fffffffff000ULL) == 3);
    return ((uint64_t *)phystokv(d - 3))[(va % B) / P];
}
static void reset(void) {
    used = 0;
    memset(pool, 0xa5, sizeof(pool));
    cpu_tte = (tt_entry_t *)alloc_ptpage(true);
    bzero(cpu_tte, P);
    init_ptpages(cpu_tte, gVirtBase, gVirtBase + 4 * B, true, TABLE_ATTR);
    assert(used == 2);
}
static uint64_t va_at(int i) { return gVirtBase + (uint64_t)(N + i) * P; }
enum source { EMPTY, SPARSE, PAGES, RW_BLOCK, RO_BLOCK, RX_BLOCK, OTHER_PA };
/* Bits 54/53: UXN/PXN, 10: AF, 9:8: outer shareable, 7:6: AP (EL0 denied), 1:0: L3 page. */
static const uint64_t rw = 0x0060000000000603ULL, ro = 0x0060000000000683ULL, rx = 0x0040000000000683ULL;
/* Old write-through, inner-shareable, nG data at a different PA than the requested subrange. */
static const uint64_t other = 0x0060000000000f0bULL;
static unsigned cases, at_risk, lost;
static void exercise(enum source source, int first, int end, unsigned flags) {
    reset();
    /* Two distinct sentinels immediately outside the pair of test blocks. */
    arm_vm_page_granular_RNX(va_at(-1), P, 0);
    arm_vm_page_granular_RWNX(va_at(2*N), P, 0);
    switch (source) {
    case EMPTY: break;
    case SPARSE:
        arm_vm_page_granular_RNX(va_at(1), P, 0);
        arm_vm_page_granular_RWNX(va_at(2*N-2), P, 0);
        break;
    case PAGES: arm_vm_page_granular_RWNX(va_at(0), 2*B, 0); break;
    case RW_BLOCK: arm_vm_page_granular_RWNX(va_at(0), 2*B, BLOCK); break;
    case RO_BLOCK: arm_vm_page_granular_RNX(va_at(0), 2*B, BLOCK); break;
    case RX_BLOCK: arm_vm_page_granular_ROX(va_at(0), 2*B, BLOCK, 1); break;
    case OTHER_PA:
        assert(gPhysBase + 6*B <= tables);
        *arm_kva_to_tte(va_at(0)) = (gPhysBase + 4*B) | (other & ~2ULL);
        /* Bit-pattern control only, not a live contiguous group: never inherit an L2 hint at L3. */
        *arm_kva_to_tte(va_at(N)) = (gPhysBase + 5*B) | (other & ~2ULL) | (1ULL << 52);
        break;
    }
    uint64_t old[2];
    for (int j = 0; j < 2; ++j) {
        old[j] = *arm_kva_to_tte(va_at(j*N));
        assert((old[j] & 3) == (source == EMPTY ? 0 : source >= RW_BLOCK ? 1 : 3));
    }
    arm_vm_page_granular_RNX(va_at(first), (end-first)*P, flags);
    for (int i = -N; i < 3*N; ++i) {
        uint64_t pa = gPhysBase + (uint64_t)(N + i) * P;
        uint64_t seen = leaf(va_at(i)), want = 0;
        if (i < 0 || i >= 2*N) {
            if (i == -1) want = pa | ro;
            if (i == 2*N) want = pa | rw;
        } else {
            int j = i / N, lo = j*N, hi = lo + N;
            bool overlap = first < end && first < hi && end > lo;
            bool full = first <= lo && end >= hi && (flags & BLOCK);
            uint64_t parent = *arm_kva_to_tte(va_at(i));
            if (!overlap || (!full && (source == SPARSE || source == PAGES))) assert(parent == old[j]);
            if (overlap) assert((parent & 3) == (full ? 1 : 3));
            if (i >= first && i < end) {
                want = pa | ro;
                int group = i / H * H;
                if (!full && (flags & HINT) && first <= group && group + H <= end) want |= 1ULL << 52;
            } else if (source >= PAGES) {
                if (source == OTHER_PA) {
                    want = (gPhysBase + 4*B + (uint64_t)i * P) | other;
                } else {
                    want = pa | (source == RO_BLOCK ? ro : source == RX_BLOCK ? rx : rw);
                }
                if (overlap && source >= RW_BLOCK) {
                    ++at_risk;
                    if (!seen) { ++lost; continue; } /* Count only the known upstream hole. */
                }
            } else if (source == SPARSE) {
                if (i == 1) want = pa | ro;
                if (i == 2*N-2) want = pa | rw;
            }
        }
        assert(seen == want);
    }
    for (unsigned j = 0; j < used; ++j)
        assert(pool[j].left == 0xa5a5a5a5a5a5a5a5ULL && pool[j].right == pool[j].left);
    ++cases;
}
int main(void) {
    for (int s = EMPTY; s <= RX_BLOCK; ++s) {
        exercise(s, 0, 0, BLOCK);
        exercise(s, 0, 1, BLOCK);
        exercise(s, N/2, N/2+1, BLOCK);
        exercise(s, N-1, N, BLOCK);
        exercise(s, 3, 2*H+1, BLOCK|HINT);
        exercise(s, N-1, N+1, BLOCK);
        exercise(s, N-H-3, N+2*H+1, BLOCK|HINT);
        exercise(s, 0, N, BLOCK);
        exercise(s, 0, N, 0);
    }
    exercise(OTHER_PA, N-1, N+1, BLOCK);
    printf("%u %u %u\n", cases, at_risk, lost);
    return 0;
}
'''


def probe_source(text, macros, shift, vm):
    """Extract the original preprocessed functions; do not rewrite the loop or assertions."""
    attributes = one(text, r'init_ptpages\(cpu_tte, gVirtBase, dynamic_memory_begin, TRUE, (.+)\);')
    constants = dict(macros, PAGE_SHIFT_CONST=shift, TABLE_ATTR=attributes)
    definitions = [f'#define {k} {v}' for k, v in constants.items()]
    definitions.append(one(vm, r'^#define round_page\(x\) .+$'))
    functions = ('round_up_pte_hint_address', 'arm_kva_to_tte', 'update_or_defer_tte',
                 'arm_vm_page_granular_helper', 'arm_vm_page_granular_prot', 'arm_vm_page_granular_RNX',
                 'arm_vm_page_granular_ROX', 'arm_vm_page_granular_RWNX', 'init_ptpages')
    returns = r'^(?:static (?:inline )?)?(?:void|vm_offset_t|tt_entry_t\s*\*)\s*\n'
    bodies = [one(text, returns + rf'{fn}\([^;]*?\n\{{[\s\S]*?^\}}') for fn in functions]
    require('assert(!kva_active);' in bodies[3], 'live-block assertion not found')
    return '\n'.join([*definitions, ADAPTER, *bodies, TESTS])


def compile_probe(work, compiler, env, source, page, label):
    exe = work / (label + ('.exe' if os.name == 'nt' else ''))
    cmd = [*compiler, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2',
           f'-DEXPECT_PAGE={page}', '-x', 'c', '-', '-o', exe]
    subprocess.run(cmd, input=source.encode(), cwd=work, env=env, check=True)
    cases, exposed, lost = map(int, subprocess.check_output([exe], cwd=work, text=True).split())
    require(cases == 55 and exposed > 0, 'no partial-block coverage')
    return cases, exposed, lost


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--xnu', required=True, type=Path)
    parser.add_argument('--device', type=Path, default=xnu.DEVICE)
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    args = parser.parse_args()
    compiler, host_env = memory['host_compiler'](args.cc)
    env = dict(os.environ, GIT_NO_REPLACE_OBJECTS='1', GIT_NO_LAZY_FETCH='1')
    for key in ('GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE', 'GIT_COMMON_DIR'):
        env.pop(key, None)
    stock = subprocess.check_output(['git', '-C', args.xnu, 'show', f'{xnu.REVISION}:{xnu.VM_INIT}'], env=env)
    failures = 0
    for profile in ('D64', 'D93'):
        with tempfile.TemporaryDirectory(prefix='nuwa-block-') as tmp:
            work = Path(tmp).resolve()
            _, applied = xnu.apply_series(args.xnu, args.device, profile, work, xnu.SOURCES, full=profile == 'D93')
            xnu.prepare_includes(work)
            # Same umbrella headers as xnu.cpp(VM_INIT). Never modify the checkout or active series.
            headers = b'#include <mach/arm/vm_param.h>\n#include <arm/pmap/pmap_pt_geometry.h>\n'
            (work / 'stock.c').write_bytes(headers + stock)
            sources = (xnu.MAKE, xnu.TEMPLATE, 'osfmk/mach/vm_param.h')
            make, template, vm = ((work / name).read_text('utf-8') for name in sources)
            for mode in ('DEVELOPMENT', 'RELEASE'):
                for option, page in ((None, 4096), (1, 16384)):
                    flags = [*xnu.page_flags(make, template, option)[0], '-D' + mode]
                    init, _ = xnu.cpp(work, args.cc, flags, xnu.INIT)
                    shifts = set(re.findall(r'PAGE_SHIFT_CONST\s*=\s*([^;]+);', init))
                    require(shifts == {str(page.bit_length()-1)}, 'unexpected startup PAGE_SHIFT_CONST')
                    text, macros = xnu.cpp(work, args.cc, flags, xnu.VM_INIT, MACROS)
                    control, base = xnu.cpp(work, args.cc, flags, 'stock.c', MACROS)
                    require(base == macros, 'stock control geometry differs')
                    shift = shifts.pop()
                    label = f'{mode}-{page}'
                    reference = probe_source(control, base, shift, vm)
                    selected = probe_source(text, macros, shift, vm)
                    old = compile_probe(work, compiler, host_env, reference, page, 'stock-' + label)
                    new = compile_probe(work, compiler, host_env, selected, page, label)
                    require(old[:2] == new[:2] and old[1] == old[2], 'negative control did not reproduce the old hole')
                    ok = applied.count(PATCH) == 1 and new[2] == 0
                    failures += not ok
                    print(f'{"PASS" if ok else "FAIL"} {profile} {label}: {new[0]} cases, neighboring pages lost '
                          f'stock={old[2]}, selected={new[2]}', flush=True)
    require(not failures, f'{failures} configurations lack verified block preservation')
    print('Host inactive tables only; no live mappings, fileset trigger or device behavior verified.')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f'L2 block: {exc}') from None
