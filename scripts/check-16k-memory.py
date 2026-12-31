#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Nuwa 22G100 startup memory checks on host-compiled, series-patched XNU fragments.

The synthetic kernel map is deliberately short to exercise metadata page boundaries.
This does not measure the runtime VA layout, physical reservations or a device boot.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import tomllib

from xnu_pages import D64, D93, MAKE, REVISION, TEMPLATE, apply_series, page_flags, require

DEVICE = Path(__file__).resolve().parents[1]
GIB = 1 << 30
FILES = {
    'make': MAKE, 'template': TEMPLATE,
    'bcm': 'pexpert/pexpert/arm64/BCM2837.h', 'reg': 'osfmk/arm64/proc_reg.h',
    'pmap': 'osfmk/arm/pmap/pmap.h', 'start': 'osfmk/arm64/start.s',
    'assym': 'osfmk/arm64/genassym.c', 'arm': 'osfmk/arm64/arm_vm_init.c',
    'vm': 'osfmk/mach/arm/vm_param.h', 'page': 'osfmk/mach/vm_param.h',
    'kmem': 'osfmk/vm/vm_kern.c', 'queue': 'bsd/sys/queue.h',
    'zone': 'osfmk/kern/zalloc.c', 'zi': 'osfmk/kern/zalloc_internal.h',
    'vm_page': 'osfmk/vm/vm_page.h',
    'compressor': 'osfmk/vm/vm_compressor_xnu.h', 'config': 'config/MASTER',
    'kmem_config': 'osfmk/vm/vm_kern_xnu.h',
}


def window(device):
    board = tomllib.loads((device / 'board.toml').read_text('utf-8'))
    text = (device / 'dts/nuwa.dts').read_text('utf-8')
    dts = re.sub(r'//[^\n]*|/\*.*?\*/', '', text, flags=re.S)
    nodes = re.findall(r'\bmemory@[\da-fA-F]+\s*\{([^{}]*)\}', dts)
    require(len(nodes) == 1 and re.search(r'device_type\s*=\s*"memory"\s*;', nodes[0]),
            'expected a single nuwa DRAM node')
    regs = re.findall(r'\breg\s*=\s*<([^>]+)>\s*;', nodes[0])
    statuses = re.findall(r'\bstatus\s*=\s*"([^"]+)"', nodes[0])
    require(len(regs) == 1 and statuses in ([], ['okay'], ['ok']), 'expected one enabled contiguous DRAM register')
    cells = [int(v, 0) for v in regs[0].split()]
    require(len(cells) == 4 and all(0 <= v < 2**32 for v in cells), 'invalid DRAM cells')
    base, size = (cells[0] << 32) | cells[1], (cells[2] << 32) | cells[3]
    require((base, base + size) == (0x8C0004000, 0xAC0004000), 'not the 8 GiB nuwa window')
    for name in (D64, D93):
        specific = board['os_overrides'][name]
        fields = ('device_tree.source', 'payload.dram_size', 'payload.adt.owned_memory_size')
        require(not any(k == x or k.startswith(x + '.') for x in specific.get('remove', []) for k in fields),
                f'{name}: memory settings removed')
        payload = board['payload'] | specific.get('payload', {})
        adt = board['payload']['adt'] | payload['adt']
        tree = board['device_tree'] | specific.get('device_tree', {})
        require(tree['source'] == 'device:dts/nuwa.dts' and
                size == int(str(payload['dram_size']), 0) == int(str(adt['owned_memory_size']), 0),
                f'{name}: DTS and ADT memory inputs differ')
        require(not any(key.startswith('owned_memory_') and key != 'owned_memory_size' for key in adt),
                f'{name}: re-evaluate additional memory ranges')
    return base, size


def fragment(text, start, stop):
    first = text.index(start)
    return text[first:text.index(stop, first + len(start))]


def body(text, name):
    return fragment(text, '\n' + name + '(', '\n}') + '\n}\n'


def define(text, key):
    return fragment(text, '#define ' + key, '\n') + '\n'


def check_boot_code(src):
    # The assembly guard, not arm_vm_init's development-only pages-vs-bytes comparison,
    # must stop a new L2 table at the pool boundary, before the L1 entry is published.
    start = re.sub(r'/\*.*?\*/|//[^\n]*|\s+', '', src['start'], flags=re.S)
    require('DECLARE("BOOTSTRAP_TABLE_BYTES", BOOTSTRAP_TABLE_SIZE);' in src['assym'] and
            'bootstrap_pagetables[BOOTSTRAP_TABLE_SIZE]' in src['arm'], 'missing bootstrap allocation or assym')
    require('movx2,#(BOOTSTRAP_TABLE_BYTES_NUM/ARM_PGBYTES)lslx2,x2,#(ARM_PGSHIFT-TTE_SHIFT)' in start and
            'add$4,$4,PGBYTESadd$6,x25,#(BOOTSTRAP_TABLE_BYTES_NUM>>12),lsl#12cmp$4,$6'
            'b.hsLbootstrap_tables_exhaustedcreate_l1_table_entry' in start,
            'bootstrap pool clear or pre-allocation bound missing')
    require(start.count('lsrx5,x24,#(ARM_TT_L2_SHIFT)create_bootstrap_mapping') == 2 and
            'movx1,x25addx3,x1,PGBYTESmovx2,x3' in start, 'unexpected V=P/KVA bootstrap layout')


# Thin host adapters: only record populate calls, never allocate or map kernel pages.
HOST = r'''
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#undef LIST_ENTRY
#ifndef __arm64__
#define __arm64__ 1
#endif
#define XNU_KERNEL_PRIVATE 1
#define KERNEL_PRIVATE 1
#define XNU_PLATFORM_MacOSX 0
#define __startup_func
#define __assert_only
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#ifndef __MISMATCH_TAGS_PUSH
#define __MISMATCH_TAGS_PUSH
#define __MISMATCH_TAGS_POP
#endif
#ifndef __NULLABILITY_COMPLETENESS_PUSH
#define __NULLABILITY_COMPLETENESS_PUSH
#define __NULLABILITY_COMPLETENESS_POP
#endif
#ifndef MIN
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#endif
#define CHECK(e) do { if (!(e)) { fprintf(stderr, "FAIL: %s\n", #e); exit(1); } } while (0)
typedef uint64_t vm_offset_t, vm_address_t, vm_map_offset_t, vm_map_size_t, vm_size_t;
typedef uint16_t zone_id_t, zm_len_t, vm_tag_t;
typedef uint8_t kmem_range_id_t, vm_map_range_id_t;
typedef uint32_t zone_submap_idx_t;
struct mach_vm_range { vm_map_offset_t min_address, max_address; };
struct kmem_range_startup_spec {
    const char *kc_name; struct mach_vm_range *kc_range; vm_map_size_t kc_size; int kc_flags;
};
enum { KMEM_RANGE_ID_FIRST=1, KMEM_RANGE_ID_PTR_0=1, KMEM_RANGE_ID_NUM_PTR=3,
       KMEM_RANGE_ID_SPRAYQTN=4, KMEM_RANGE_ID_DATA=5, KC_NONE=0, KC_NO_ENTRY=1 };
enum { KMA_KOBJECT=1, KMA_ZERO=2, KMA_NOFAIL=4, VM_KERN_MEMORY_OSFMK=8 };
static struct kmem_range_startup_spec kmem_claims[10];
static unsigned kmem_claim_count, kmem_ptr_ranges;
static uint64_t test_largest_free, sprayqtn_range_size, data_range_size;
#define vm_map_sizes(map,total,free,largest) (*(largest) = test_largest_free)
static struct mach_vm_range kmem_ranges[6], kmem_meta_range[4], zone_map_range;
static struct kmem_page_meta *kmem_meta_hwm[6], *kmem_meta_base[4];
static uintptr_t calls[2], kmem_meta_map[4];
static unsigned count;
static uint64_t kmem_meta_size, ptr_range_size, sane_size, zone_meta_size, zone_bits_size, zone_pages_wired_max;
#define VM_FAR_ADD_PTR_UNBOUNDED(p,i) ((p) + (i))
#define vm_map_will_allocate_early_map(p) ((void)(p))
struct early_map { uintptr_t kmr_submap; };
#define kmem_suballoc(map, addr, size, ...) ((struct early_map){*(addr)})
static void kernel_memory_populate(uintptr_t addr, uint64_t size, int flags, int tag);
#define PE_parse_boot_argn(key,p,size) (*(p)=0, false)
#define os_sub_overflow __builtin_sub_overflow
/* The target is LP64, even when the compiler host is Windows LLP64. */
#define VM_PACKING_MAX_PACKABLE(n) (n##_BASE + (((UINT64_C(1) << n##_BITS) - 1) << n##_SHIFT))
'''


def sources(src, pristine):
    reg, vm, page, pmap = (src[key] for key in ('reg', 'vm', 'page', 'pmap'))
    zone, zi, kmem = (src[key] for key in ('zone', 'zi', 'kmem'))
    minimum = re.search(r'^options\s+CONFIG_ZONE_MAP_MIN=(\d+)\b', src['config'], re.M)
    require(minimum, 'missing CONFIG_ZONE_MAP_MIN')
    require('KMEM_RANGE_REGISTER_STATIC(zones, &zone_map_range, ZONE_MAP_VA_SIZE)' in zone,
            'unexpected zone reservation')
    return '\n'.join((
        HOST, src['bcm'],
        fragment(reg, '#ifdef __ARM_16K_PG__\n#define ARM_PGSHIFT', '#define ARM_TT_ROOT_INDEX_MASK'),
        fragment(reg, '#define TTE_SHIFT ', '#define ARM_TTE_MAX '),
        fragment(pmap, '#if defined(ARM_LARGE_MEMORY)', 'typedef uint64_t tt_entry_t;'),
        fragment(pmap, '/* Base address for low globals. */', '/**'),
        fragment(vm, '#if defined(KERNEL_PRIVATE) && __ARM_16K_PG__\n#define PAGE_SHIFT ', '#define VM_PAGE_SIZE '),
        'int PAGE_SHIFT_CONST = ARM_PGSHIFT;',  # simulate matching 4K software shift; 16K uses the actual macro
        fragment(vm, '#define TiB(x)', '#else\n#error architecture not supported'),
        define(vm, 'VM_MIN_KERNEL_AND_KEXT_ADDRESS'), define(page, 'round_page('), define(page, 'trunc_page('),
        define(page, 'atop('), define(page, 'ptoa('),
        define(src['arm'], 'PTOV_TABLE_SIZE '), define(src['arm'], 'ARM64_PHYSMAP_SLIDE_RANGE '),
        fragment(src['queue'], '#define LIST_ENTRY(type)', '\n\n'),
        fragment(src['kmem_config'], '#if KASAN || (__arm64__ && !defined(KERNEL_INTEGRITY_KTRR)',
                 'struct kmem_range_startup_spec {'),
        fragment(kmem, '#define KMEM_META_PRIMARY', 'typedef LIST_HEAD(kmem_list_head,'),
        'static uint32_t' + body(kmem, 'kmem_get_front'),
        'static struct kmem_page_meta *' + body(kmem, 'kmem_addr_to_meta'),
        'static vm_map_size_t' + body(kmem, 'kmem_claim_to_allocation_size'),
        'static vm_map_size_t' + body(kmem, 'kmem_allocation_to_claim_size'),
        'static void' + body(kmem, 'kmem_add_ptr_claims'), 'static void' + body(kmem, 'kmem_add_extra_claims'),
        '#define kmem_init_meta_front baseline_front\n#define kmem_metadata_init baseline_init',
        'static void' + body(pristine, 'kmem_init_meta_front'), 'static void' + body(pristine, 'kmem_metadata_init'),
        '#undef kmem_init_meta_front\n#undef kmem_metadata_init',
        'static void' + body(kmem, 'kmem_init_meta_front'), 'static void' + body(kmem, 'kmem_metadata_init'),
        fragment(zone, '#if   XNU_PLATFORM_MacOSX', '__enum_closed_decl'),
        fragment(zi, 'typedef struct zone_packed_virtual_address {', '\n\n'),
        fragment(zone, 'struct zone_page_metadata {', '\nstatic_assert('),
        define(zone, 'ZONE_GUARD_SIZE '), define(zone, 'ZBA_PTR_MASK '),
        fragment(zi, '#if KASAN_CLASSIC\n#   define ZSECURITY_CONFIG_READ_ONLY',
                 '\n\n/*\n * Zsecurity config to enable adjusting'),
        'enum {' + fragment(zi, '\n\tZ_SUBMAP_IDX_VM,', '\n});') + '};',
        fragment(src['vm_page'], '#define VM_PAGE_PACKED_PTR_BITS ', '\n\n'),
        fragment(src['compressor'], '#define C_SLOT_PACKED_PTR_BITS          33', '\n\n'),
        f'#define CONFIG_ZONE_MAP_MIN {minimum[1]}',
        'static vm_map_size_t' + body(zone, 'zone_submap_left_guard_size'),
        'static vm_map_size_t' + body(zone, 'zone_submap_right_guard_size'),
        # Match kern/assert.h's single-argument form in zalloc.c. C11 requires a diagnostic string.
        '#undef static_assert',
        '#define static_assert(expr) _Static_assert((expr), #expr)',
        # The one printf uses an LP64 format string; a clipped iOS zone is a test failure on any host.
        '#define printf(...) CHECK(false)',
        fragment(zone, 'static uint16_t submap_ratios[', 'STARTUP(KMEM, STARTUP_RANK_FIRST, zone_set_map_sizes);'),
        '#undef printf',
        '#undef static_assert',
        TESTS,
    ))


TESTS = r'''
static void kernel_memory_populate(uintptr_t addr, uint64_t size, int flags, int tag) {
    CHECK(count < 2 && !(addr & PAGE_MASK) && size == (size_t)PAGE_SIZE);
    CHECK(flags == (KMA_KOBJECT | KMA_ZERO | KMA_NOFAIL) && tag == VM_KERN_MEMORY_OSFMK);
    calls[count++] = addr;
}

static void fronts(uint64_t chunks, bool original) {
    size_t stride = sizeof(struct kmem_page_meta);
    /* Invert the small-range case of kmem_add_extra_claims to straddle each real boundary. */
    kmem_ptr_ranges = KMEM_RANGE_ID_NUM_PTR;
    kmem_claim_count = 2;
    kmem_claims[0].kc_size = ZONE_MAP_VA_SIZE;
    kmem_claims[1].kc_size = zone_meta_size + zone_bits_size;
    test_largest_free = kmem_claims[0].kc_size + kmem_claims[1].kc_size +
        4 * round_page(PAGE_SIZE + chunks * (KMEM_CHUNK_SIZE_MIN + stride));
    kmem_add_extra_claims();
    CHECK(kmem_ptr_ranges == 1 && kmem_claim_count == 6);
    count = 0;
    CHECK(ptr_range_size == chunks * KMEM_CHUNK_SIZE_MIN);
    CHECK(kmem_meta_size == round_page((chunks + 2) * stride));
    void *storage = calloc(1, kmem_meta_size + PAGE_SIZE);
    CHECK(storage != NULL);
    uintptr_t first = round_page((uintptr_t)storage), last = first + (chunks + 1) * stride;
    kmem_meta_range[1].min_address = first;
    kmem_ranges[1] = (struct mach_vm_range){0, ptr_range_size};
    kmem_meta_base[1] = kmem_meta_hwm[0] = kmem_meta_hwm[1] = NULL;
    if (original) baseline_init(); else kmem_metadata_init();
    bool same_page = first == trunc_page(last);
    unsigned expected = (!original && PAGE_SIZE == 16384 && same_page) ? 1 : 2;
    CHECK(count == expected && calls[0] == first);
    if (count == 2) CHECK(calls[1] == trunc_page(last));
    CHECK(((struct kmem_page_meta *)first)->km_page_marker == KMEM_META_START);
    CHECK(((struct kmem_page_meta *)last)->km_page_marker == KMEM_META_START);
    CHECK((uintptr_t)kmem_meta_base[1] == first + stride);
    CHECK(kmem_meta_hwm[0] == kmem_meta_base[1] && (uintptr_t)kmem_meta_hwm[1] == last);
    free(storage);
}

int main(void) {
    _Static_assert(sizeof(uintptr_t) == 8 && sizeof(struct kmem_page_meta) == 24, "64-bit metadata layout");
    _Static_assert(sizeof(struct zone_page_metadata) == 16, "zone metadata layout");
    CHECK(PAGE_SIZE == EXPECT_PAGE && ARM_PGBYTES == EXPECT_PAGE);
    CHECK(KMEM_CHUNK_SIZE_MIN == (EXPECT_PAGE == 16384 ? 262144 : 131072));
    CHECK(!ZSECURITY_CONFIG(KERNEL_PTR_SPLIT));
    /* zsize unset, no optional PGZ/tagging, sane_size modelled at the board's 8 GiB cap. */
    sane_size = WINDOW_BYTES;
    zone_set_map_sizes();
    CHECK(ZONE_MAP_VA_SIZE == GiB(24) && ZONE_MAP_MAX == GiB(8));
    CHECK(ptoa(zone_pages_wired_max) == GiB(3));
    CHECK(zone_meta_size == (ZONE_MAP_VA_SIZE / PAGE_SIZE) * 16 + 2 * ZONE_GUARD_SIZE);
    CHECK(zone_bits_size == (24ULL << 20) && zone_submap_ratios_denom() == 100);
    CHECK(zone_restricted_va_max() == KERNEL_PMAP_HEAP_RANGE_START + GiB(32) - PAGE_SIZE);
    CHECK(WINDOW_BYTES < (VM_MAX_KERNEL_ADDRESS - VM_MIN_KERNEL_ADDRESS) / 2);
    uint64_t envelope = VM_MAX_KERNEL_ADDRESS + 1 - KERNEL_PMAP_HEAP_RANGE_START;
    CHECK(envelope == GiB(48));
    uint64_t phys = WINDOW_BYTES + ARM64_PHYSMAP_SLIDE_RANGE + PTOV_TABLE_SIZE * ARM_TT_TWIG_SIZE;
    CHECK(phys + ZONE_MAP_VA_SIZE + zone_meta_size + zone_bits_size < envelope);
    CHECK(zone_map_range.min_address > KERNEL_PMAP_HEAP_RANGE_START + phys);
    CHECK(ARM_TT_L1_SIZE == (UINT64_C(1) << ARM_TT_L1_SHIFT));
    CHECK(ARM_TT_L2_SIZE == (UINT64_C(1) << ARM_TT_L2_SHIFT));
    CHECK(TTE_PGENTRIES * ARM_TT_L2_SIZE == ARM_TT_L1_SIZE);
    CHECK((TTE_PGENTRIES << TTE_SHIFT) == ARM_PGBYTES);
    CHECK(BOOTSTRAP_TABLE_SIZE % ARM_PGBYTES == 0);
    size_t edge = (PAGE_SIZE - 1) / sizeof(struct kmem_page_meta) - 1;
    uint64_t cases[] = {1, edge - 1, edge, edge + 1, edge + 2, 3 * edge + 1};
    for (unsigned i = 0; i < sizeof(cases)/sizeof(*cases); i++) {
        fronts(cases[i], true);
        fronts(cases[i], false);
        CHECK(phys + test_largest_free < envelope);
    }
    printf("%llu %llu %u %u %llu %llu\n", (unsigned long long)ARM_TT_L1_SIZE,
           (unsigned long long)ARM_TT_L2_SIZE, (unsigned)(BOOTSTRAP_TABLE_SIZE / ARM_PGBYTES),
           (unsigned)edge, (unsigned long long)zone_meta_size, (unsigned long long)zone_bits_size);
    return 0;
}
'''


def capacity(base, size, l1, block, pages):
    # One root per view. Count L2 pages for a full window including partial endpoint blocks.
    # A slide can put the first block in the last slot of an L2 page, independently in each view.
    require(block > 0 and l1 >= block and size % block == 0 and l1 % block == 0, 'unexpected L2 alignment')
    physical = (base + size - 1) // l1 - base // l1 + 1
    worst = 1 + (l1 - block + size - 1) // l1
    needed = 2 + 2 * worst
    require(pages >= needed and physical <= worst, 'bootstrap table pool too short for 8 GiB with slide')
    return physical, needed


def host_compiler(cc):
    """The memory probe compiles *and links* against the host C library, not the iOS SDK."""
    if sys.platform != 'darwin':
        return [cc], None
    # xcrun --find clang resolves a tool path, but does not set its SDK for a later process.
    env = os.environ.copy()
    for key in ('SDKROOT', 'CPATH', 'C_INCLUDE_PATH', 'LIBRARY_PATH', 'IPHONEOS_DEPLOYMENT_TARGET',
                'TVOS_DEPLOYMENT_TARGET', 'WATCHOS_DEPLOYMENT_TARGET', 'XROS_DEPLOYMENT_TARGET'):
        env.pop(key, None)
    root = subprocess.check_output(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], env=env, text=True).strip()
    sdk = Path(root)
    require(sdk.is_absolute() and re.fullmatch(r'MacOSX(?:[0-9]+(?:\.[0-9]+)*)?\.sdk', sdk.name) and sdk.is_dir(),
            'xcrun did not select an installed macOS SDK for the host memory probe')
    # limits/stdint/stdbool may come from Clang's resource headers rather than the SDK.
    for header in ('assert.h', 'stdio.h', 'stdlib.h'):
        require((sdk / 'usr/include' / header).is_file(), f'{sdk.name}: missing host header {header}')
    print(f'Host memory probe SDK: {sdk.name}', flush=True)
    return [cc, '-isysroot', str(sdk)], env


def run(args):
    base, size = window(args.device)
    compiler, host_env = host_compiler(args.cc)
    print(f'nuwa DTS/ADT window [{base:#x}, {base + size:#x}), {size // GIB} GiB')
    env = dict(os.environ, GIT_NO_REPLACE_OBJECTS='1', GIT_NO_LAZY_FETCH='1')
    for key in ('GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE', 'GIT_COMMON_DIR'):
        env.pop(key, None)
    original = subprocess.check_output(['git', '-C', args.xnu, 'show', f'{REVISION}:{FILES["kmem"]}'], env=env)
    for profile in ('D64', 'D93'):
        with tempfile.TemporaryDirectory(prefix='nuwa-kmem-') as tmp:
            work = Path(tmp).resolve()
            total, applied = apply_series(args.xnu, args.device, profile, work, set(FILES.values()))
            require(applied.count('nuwa-16k-kmem-fronts.patch') == 1, f'{profile}: missing kmem startup patch')
            src = {key: (work / path).read_text('utf-8') for key, path in FILES.items()}
            check_boot_code(src)
            source = sources(src, original.decode('utf-8'))
            for page in (4096, 16384):
                flags, _ = page_flags(src['make'], src['template'], int(page == 16384))
                command = [*compiler, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2', '-x', 'c', '-',
                           *flags, f'-DWINDOW_BYTES={size}ULL', f'-DEXPECT_PAGE={page}']
                exe = work / f'probe-{page}{".exe" if os.name == "nt" else ""}'
                subprocess.run([*command, '-o', exe], cwd=work, env=host_env, input=source.encode(), check=True)
                result = subprocess.check_output([exe], cwd=work, text=True)
                l1, block, pages, edge, meta, bits = map(int, result.split())
                require((l1, block) == ((GIB, 2 << 20) if page == 4096 else (64 * GIB, 32 << 20)),
                        f'{profile}: unexpected {page} B translation geometry')
                physical, needed = capacity(base, size, l1, block, pages)
                try:
                    capacity(base, size, l1, block, needed - 1)
                except ValueError:
                    pass
                else:
                    raise ValueError('short bootstrap pool accepted')
                print(f'{profile} ({len(applied)}/{total} patches touched) {page} B: physical L2 tables={physical}; '
                      f'worst dual mapping={needed}/{pages} pages; zone VA=24 GiB meta={meta} bits={bits} B; '
                      f'kmem same/next page={edge}/{edge + 1} chunks, '
                      f'{"duplicate 2->1" if page == 16384 else "4K path unchanged"}')
    print('PASS: host startup bounds only; actual slide, remaining VA claims and runtime pages not measured')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--xnu', type=Path, required=True, help='local XNU checkout pinned at 43a9088')
    parser.add_argument('--device', type=Path, default=DEVICE)
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    try:
        run(parser.parse_args())
    except (ValueError, OSError, KeyError, subprocess.CalledProcessError) as error:
        parser.error(str(error))
