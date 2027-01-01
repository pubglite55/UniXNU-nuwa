#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Link and exercise the 22G100 CPU-idle provider and two actual consumer fragments.

python -B tests/test_xnu_idle.py --xnu XNU --cc gcc --cxx g++ [--device DEVICE]
Host only: not a Darwin kernel link, scheduler, power or concurrency test.
"""
import argparse
import ast
import os
from pathlib import Path
import re
import runpy
import subprocess as sp
import sys
import tempfile
import tomllib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import xnu_pages as xnu
from xnu_pages import one, require

SYMBOL = 'sheng_cpu_idle_mach'
PROVIDER = 'osfmk/kern/processor.c'
COMMON = 'osfmk/arm/cpu_common.c'
RECOUNT = 'osfmk/kern/recount.c'
MACHINE = 'osfmk/arm64/machine_routines.c'
MASTER = 'config/MASTER.arm64.bcm2837'
SOURCES = {PROVIDER, COMMON, RECOUNT, MACHINE, 'osfmk/kern/processor.h', 'osfmk/kern/recount.h'}
CONSUMERS = ('CpuFreqProbe', 'ThermalProbe')


def check_consumers(device, profile):
    board = tomllib.loads((device / 'board.toml').read_text('utf8'))
    os_name = xnu.D64 if profile == 'D64' else xnu.D93
    selected = board['os_overrides'][os_name]['kernel']
    build = 'build-nuwa-legacy-display-27.py'
    archives = selected.get('archives', board['kernel']['archives'])
    config = board['package']['defconfig'][os_name]
    require(board['board']['kit'] == 'sheng' and build in archives and config == 'nuwa_ios18_defconfig'
            and selected.get('defconfig', board['kernel']['defconfig']) == config, 'idle consumers not selected')
    # The pinned baseline builder only force-loads the display archive with this flag.
    # Check the declared final fragment, not a hypothetical CI override or a built archive.
    text = (device / 'configs' / config).read_text('utf8')
    for option in ('XNU_BUILD_ARCHIVES', 'XNU_NATIVE_LEGACY_DISPLAY'):
        require(re.findall(rf'^(?:#\s*)?CONFIG_{option}(?:=| )(.+)$', text, re.M) == ['y'], f'check CONFIG_{option}')
    recipe = ast.parse((device / 'scripts' / build).read_text('utf8'))
    calls = [ast.unparse(stmt.value) for stmt in recipe.body if isinstance(stmt, ast.Expr)]
    archive, = [call for call in calls if call.startswith("run(['xcrun', 'ar', 'rcs', archive,")]
    require("archive = OUT / 'libNativeLegacyDisplay.late.a'" in ast.unparse(recipe), 'wrong display archive')
    for name in CONSUMERS:
        require(any(call.startswith(f"compile_cpp(KITS / '{name}.cpp', OUT / '{name}.o',") for call in calls)
                and archive.count(f"OUT / '{name}.o'") == 1, f'{name}: missing compile or archive input')


def prepare(args, profile, work):
    check_consumers(args.device, profile)
    paths = xnu.SOURCES | SOURCES | {MASTER, 'osfmk/conf/files', 'osfmk/conf/files.arm64'}
    count, applied = xnu.apply_series(args.xnu, args.device, profile, work, paths, full=profile == 'D93')
    for path in (PROVIDER, COMMON, RECOUNT, MACHINE):
        config = 'osfmk/conf/files' if '/kern/' in path else 'osfmk/conf/files.arm64'
        require(re.search(rf'^{re.escape(path)}\s+standard\b', (work / config).read_text('utf8'), re.M),
                f'{path} not selected')
    master = (work / MASTER).read_text('utf8')
    require('mach_assert' in one(master, r'^#\s*KERNEL_DEV\s*=([^\n]+)') and
            'mach_assert' not in one(master, r'^#\s*KERNEL_RELEASE\s*=([^\n]+)'), 'changed assertion configuration')
    xnu.prepare_includes(work)
    sources = [(work / name).read_text('utf8') for name in SOURCES]
    for name in CONSUMERS:
        sources.append((args.device / 'package' / f'{name}.cpp').read_text('utf8'))
    # As in xnu_pages, type-only dependencies are empty and searched last.
    for name in set(re.findall(r'^#\s*include\s*[<"]([\w./-]+)[>"]', '\n'.join(sources), re.M)):
        path = work / 'decls' / name
        require(path.resolve().is_relative_to(work / 'decls'), f'bad include {name}')
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
    print(f'{profile}: {len(applied)}/{count} patches touched; CPU indices 0-7 only (null slots allowed)')


def function(text, name):
    return one(text, rf'^\w[^\n]*\n{re.escape(name)}\([^;{{]*\)\s*\{{[\s\S]*?^\}}')


# Replace the hardware clock, per-CPU addressing and unrelated active-accounting
# side effects, not the idle accumulator, state transitions, lookup or provider.
PREAMBLE = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#ifdef NDEBUG
#error Host checks require assertions
#endif
#define __assert_only
#define os_atomic_load_wide(p, order) atomic_load_explicit(p, memory_order_##order)
#define os_atomic_store_wide(p, v, order) atomic_store_explicit(p, v, memory_order_##order)
static uint64_t now;
uint64_t mach_absolute_time(void) { return now; }
struct recount_track { unsigned visits; };
struct recount_usage { unsigned visits; };
typedef unsigned recount_level_t;
#define recount_sum(plan, active, usage) ((usage)->visits = ++(active)->visits)
#define _fix_time_precision(usage) ((void)(usage))
'''
MODEL = r'''
typedef struct processor { struct recount_processor pr_recount; } *processor_t;
#define PROCESSOR_NULL ((processor_t)NULL)
typedef struct cpu_data { struct processor processor; } cpu_data_t;
#define PERCPU_GET_RELATIVE(name, other, ptr) (&(ptr)->name)
static struct { int max_cpu_id; } topology_info = {7};
static cpu_data_t slots[8];
static cpu_data_entry_t CpuDataEntries[8];
'''
DRIVER = r'''
void governor(unsigned *domain, uint32_t *shares);
bool thermal(unsigned *domain);
int main(void) {
    unsigned freq[3], temp[3]; uint32_t per_cpu[8];
    now = UINT64_C(1) << 48;
    for (int i = 0; i < 8; i++) {
        assert(sheng_cpu_idle_mach(i) == 0);  // valid but not yet registered
        CpuDataEntries[i].cpu_data_vaddr = &slots[i];
        const uint64_t saved = (UINT64_C(1) << 36) + 97u * i;
        slots[i].processor.pr_recount.rpr_idle_time_mach = saved;
        assert(sheng_cpu_idle_mach(i) == saved);
    }
    assert(!thermal(temp));
    assert(!thermal(temp));  // same timestamp, no measured interval
    governor(NULL, NULL);
    for (int test = 0; test < 8; test++) {
        struct recount_snap stamp = {.rsn_time_mach = now};
        uint64_t saved[8];
        for (int i = 0; i < 8; i++) {
            saved[i] = sheng_cpu_idle_mach(i);
            recount_processor_idle(&slots[i].processor.pr_recount, &stamp);
        }
        const unsigned partial = 23 + 100 * test;
        stamp.rsn_time_mach += partial;
        now = stamp.rsn_time_mach;
        recount_processor_run(&slots[test].processor.pr_recount, &stamp);
        now += 997 - partial;
        for (int i = 0; i < 8; i++) {
            const uint64_t expected = saved[i] + (i == test ? partial : 997);
            assert(sheng_cpu_idle_mach(i) == expected); // settled and ongoing idle
            assert(sheng_cpu_idle_mach(i) == expected); // reads must not accrue twice
        }
        governor(freq, per_cpu);
        assert(thermal(temp));
        for (int d = 0; d < 3; d++) {
            const int selected = d == (test < 3 ? 0 : test < 7 ? 1 : 2);
            assert(freq[d] == (selected ? (997 - partial) * 1000 / 997 : 0));
            assert(temp[d] == (selected ? 1000 - partial * 1000 / 997 : 0));
        }
        stamp.rsn_time_mach = now;
        for (int i = 0; i < 8; i++) {
            assert(per_cpu[i] == (i == test ? (997 - partial) * 1000 / 997 : 0));
            if (i != test) recount_processor_run(&slots[i].processor.pr_recount, &stamp);
        }
        now += 71;
        governor(freq, per_cpu);
        assert(thermal(temp));
        for (int d = 0; d < 3; d++) assert(freq[d] == 1000 && temp[d] == 1000);
    }
    return 0;
}
'''


def provider(work, cc, flags, shift):
    sources = []
    for file in (PROVIDER, COMMON, RECOUNT, MACHINE):
        source, macros = xnu.cpp(work, cc, [*flags, '-include', 'arm64/proc_reg.h'], file, ('ARM_PGSHIFT', 'MAX_CPUS'))
        require(macros == {'ARM_PGSHIFT': str(shift), 'MAX_CPUS': '8'}, f'{file}: BCM2837 geometry mismatch')
        sources.append(source.replace('\r', ''))
    proc, common, recount, mach = sources
    # cpu_datap has only a signed upper-bound assert; it is not a general
    # checked API. Never call the kernel fragment outside its actual contract.
    lookup = function(common, 'cpu_datap')
    require('assert(cpu <= ml_get_max_cpu_number());' in lookup and
            'return CpuDataEntries[cpu].cpu_data_vaddr;' in lookup, 'unknown cpu_datap bounds')
    if SYMBOL not in proc:
        return None
    require(one(proc, r'extern processor_t cpu_to_processor\(int cpu\);') and
            one(proc, r'void recount_processor_usage\(struct recount_processor \*pr,\s*'
                      r'struct recount_usage \*usage, uint64_t \*idle_time_mach\);') and
            'struct recount_processor pr_recount;' in proc and len(re.findall(rf'\b{SYMBOL}\(', proc)) == 2,
            'missing or duplicate provider/dependencies')
    # Keep the declaration with the implementation so a weak/static qualifier
    # cannot disappear when compiling just the host fragment.
    helper = one(proc, rf'^\}}\s*(uint64_t {SYMBOL}\(int cpu\);\s*uint64_t\s+{SYMBOL}\(int cpu\)\s*\{{[\s\S]*?^\}})')
    require(re.findall(r'cpu_to_processor\(([^)]*)\)', helper) == ['cpu'] and
            'recount_processor_usage(&p->pr_recount, &usage, &idle);' in helper,
            'unexpected provider storage, call or CPU index')
    definitions = [one(recount, rf'^struct {name} \{{[^}}]+\}};') for name in ('recount_snap', 'recount_processor')]
    definitions.append(one(common, r'^typedef struct cpu_data_entry \{[^}]+\} cpu_data_entry_t;'))
    return '\n'.join([PREAMBLE, *definitions, MODEL, function(mach, 'ml_get_max_cpu_number'), lookup,
                      function(common, 'cpu_to_processor'), function(recount, '_state_time'),
                      function(recount, 'recount_processor_idle'), function(recount, 'recount_processor_run'),
                      function(recount, 'recount_processor_usage'), helper, DRIVER])


def consumer(work, args, flags, shift, std, name):
    code = (args.device / 'package' / f'{name}.cpp').read_text('utf8')
    unit = ('#ifndef __has_feature\n#define __has_feature(x) 0\n#endif\n#include <arm64/proc_reg.h>\n'
            + code + '\nIDLE_PAGE_SHIFT ARM_PGSHIFT\n')
    src = sp.check_output([args.cxx, '-std=' + std, '-E', '-P', '-x', 'c++', '-nostdinc', '-nostdinc++',
                           '-I.', '-Iosfmk', '-Ipexpert', '-Idecls', '-U__x86_64__', '-D__arm64__', '-D__arm64e__',
                           '-DKERNEL_PRIVATE', '-DXNU_KERNEL_PRIVATE', *flags, '-'], cwd=work,
                          input=unit.encode()).decode('utf8').replace('\r', '')
    require(one(src, r'^IDLE_PAGE_SHIFT (\d+)') == str(shift), f'{name}: page mismatch')
    block = one(src, r'^extern "C"\s*\{([\s\S]*?)^\}')
    calls = re.findall(rf'\b{SYMBOL}\(([^;]+?)\)(?=;|,)', src)
    require(calls == ['int cpu'] + ['(int)c'] * (1 if name == 'ThermalProbe' else 2),
            f'{name}: unexpected idle call sites or CPU index')
    require(re.search(r'(?:^|[;}])\s*uint64_t sheng_cpu_idle_mach\(int cpu\);', block),
            f'{name}: expected a strong extern C declaration')
    declaration = one(block, rf'^[ \t]*(uint64_t {SYMBOL}\(int cpu\);)\s*$')
    head = '#include <stdint.h>\nextern "C" ' + declaration + '\nextern "C" uint64_t mach_absolute_time(void);\n'
    if name == 'ThermalProbe':
        bounds = one(src, r'^constexpr unsigned kDomainFirstCpu\[3\].+;')
        sample = one(src, r'^bool busyShares\([^\n]+\n[\s\S]*?^\}')
        require('for (unsigned d = 0; d < 3; ++d)' in sample and
                'for (unsigned c = kDomainFirstCpu[d]; c < kDomainFirstCpu[d] + kDomainCpus[d]; ++c)' in sample and
                'sheng_cpu_idle_mach((int)c)' in sample, 'unexpected thermal index')
        return '\n'.join([head, bounds, one(src, r'^constexpr unsigned kCpus = \d+;'),
                          'static_assert(kCpus == 8 && kDomainFirstCpu[0] == 0 && kDomainCpus[0] == 3 && '
                          'kDomainFirstCpu[1] == 3 && kDomainCpus[1] == 4 && kDomainFirstCpu[2] == 7 && '
                          'kDomainCpus[2] == 1, "thermal index outside 0..7");',
                          one(src, r'^uint64_t gLastAbs, gLastIdle\[kCpus\];'), sample,
                          'extern "C" bool thermal(unsigned *busy) { return busyShares(busy); }'])
    domains = one(src, r'^constexpr int kCpuDomain\[\] = [^;]+;\s*constexpr unsigned kCpus = [^;]+;')
    init = one(src, r'for \(unsigned c = 0; c < kCpus; \+\+c\) lastIdle\[c\] = sheng_cpu_idle_mach\(\(int\)c\);')
    sample = one(src, r'uint64_t busy\[3\] = \{\};[\s\S]*?\n\s*\}')
    require('for (unsigned c = 0; c < kCpus; ++c)' in sample and 'sheng_cpu_idle_mach((int)c)' in sample,
            'unexpected governor index')
    return head + domains + '''
static_assert(kCpus == 8 && kCpuDomain[0] == 0 && kCpuDomain[1] == 0 && kCpuDomain[2] == 0 &&
              kCpuDomain[3] == 1 && kCpuDomain[4] == 1 && kCpuDomain[5] == 1 && kCpuDomain[6] == 1 &&
              kCpuDomain[7] == 2, "unexpected governor domains");
extern "C" void governor(unsigned *domains, uint32_t *shares) {
    static uint64_t lastIdle[kCpus], lastT;
    if (!lastT) { lastT = mach_absolute_time();
''' + init + '\nreturn; }\n' + one(src, r'const uint64_t t = mach_absolute_time\(\), dt = t - lastT;\s*lastT = t;') + sample + '''
    for (unsigned i = 0; i < kCpus; ++i) shares[i] = cpuBusy[i];
    for (int d = 0; d < 3; ++d) domains[d] = (unsigned)busy[d];
}
'''


def link(work, args, flags, shift, std, source):
    def compile_object(name, text, language, symbol):
        compiler = args.cc if language == 'c' else args.cxx
        obj = work / (name + '.o')
        sp.run([compiler, *args.sdk, '-std=' + ('gnu11' if language == 'c' else std), '-Wall', '-Wextra', '-Werror',
                '-O2', '-x', language, '-c', '-', '-o', obj], input=text.encode(), env=args.env, check=True)
        names = sp.check_output([args.nm, '-g', obj], text=True)
        require(re.findall(rf'\b([A-Za-z])\s+_?{SYMBOL}$', names, re.M) == [symbol], f'{name}: expected {symbol} {SYMBOL}')
        return obj

    objects = [compile_object(name, consumer(work, args, flags, shift, std, name), 'c++', 'U') for name in CONSUMERS]
    exe = work / ('idle.exe' if os.name == 'nt' else 'idle')
    cmd = [args.cxx, *args.sdk, *objects, '-o', exe]
    # Prove both consumers need the C symbol without supplying a weak fallback.
    control = '#include <stdint.h>\nuint64_t ticks; extern "C" uint64_t mach_absolute_time() { return ticks++; }\nint main() {}'
    negative = sp.run([*cmd, '-std=' + std, '-x', 'c++', '-'], input=control.encode(),
                      capture_output=True, env=args.env)
    require(negative.returncode and SYMBOL.encode() in negative.stderr, 'missing-provider link control failed')
    if source:
        kernel = compile_object('kernel', source, 'c', 'T')
        sp.run([*cmd, kernel], env=args.env, check=True)
        sp.run([exe], env=args.env, cwd=work, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--xnu', type=Path, required=True)
    parser.add_argument('--device', type=Path, default=xnu.DEVICE)
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'g++' if os.name == 'nt' else 'c++'))
    parser.add_argument('--nm', default='nm')
    args = parser.parse_args()
    host = runpy.run_path(str(xnu.DEVICE / 'scripts/check-16k-memory.py'))['host_compiler']
    (_, *args.sdk), args.env = host(args.cc)
    if args.env is not None:
        args.env.pop('CPLUS_INCLUDE_PATH', None)
    failed = []
    for profile in ('D64', 'D93'):
        with tempfile.TemporaryDirectory(prefix='nuwa-idle-') as tmp:
            work = Path(tmp).resolve()
            prepare(args, profile, work)
            for mode in ('DEVELOPMENT', 'RELEASE'):
                for option, shift in ((None, 12), (1, 14)):
                    label = f'{profile} {mode} {1 << shift} B'
                    flags, _ = xnu.page_flags((work / xnu.MAKE).read_text('utf8'), (work / xnu.TEMPLATE).read_text('utf8'), option)
                    flags += ['-D' + mode, f'-DMACH_ASSERT={int(mode == "DEVELOPMENT")}']
                    source = provider(work, args.cc, flags, shift)
                    for std in ('c++17', 'gnu++2b'):
                        link(work, args, flags, shift, std, source)
                    if source:
                        print(f'PASS {label}: two strong consumers, C provider, busy/idle/in-progress/empty; both standards')
                    else:
                        print(f'FAIL {label}: missing {SYMBOL}; both consumers unresolved')
                        failed.append(label)
    require(not failed, f'{SYMBOL} absent: {failed}')
    print('Host fragments only; not a target link. Invalid signed CPU indices are outside the API contract.')


if __name__ == '__main__':
    try:
        main()
    except (ValueError, KeyError, OSError, sp.CalledProcessError) as exc:
        raise SystemExit(f'idle: {exc}') from None
