#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Check nuwa's XNU CPU-counter selections, not the availability of physical counters.

python -B tests/test_xnu_counters.py --xnu XNU [--device DEVICE] [--cc gcc]
Use trusted local inputs. Only preprocess source; no target build or hardware access.
The optional non-Apple KPC fallback does not replace the separate fixed-counter path.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import tomllib

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / 'scripts')]
import xnu_pages as xnu
from xnu_pages import one, require

PATCH = 'no-apple-cpu-counters.patch'
COUNTERS = 'CONFIG_CPU_COUNTERS'
CPI = 'CONFIG_PERVASIVE_CPI'
ENERGY = 'CONFIG_PERVASIVE_ENERGY'
MACHINE = 'osfmk/arm64/machine_routines.c'
COMMON = 'osfmk/arm/machine_routines_common.c'
FIQ = 'osfmk/arm64/sleh.c'
RECOUNT = 'osfmk/kern/recount.c'
UNITS = {xnu.CPU, xnu.INIT, xnu.VM_INIT, MACHINE, FIQ, COMMON, RECOUNT}
HEADERS = {f'osfmk/{name}.h' for name in ('arm/smp', 'arm/machine_routines', 'kern/thread', 'kern/recount',
           'kern/monotonic', 'machine/monotonic', 'arm64/monotonic')}
# These are independent of the always-built kpc_common.c / recount.c.
OPTIONAL = {
    'osfmk/conf/files.arm64': ('osfmk/arm64/monotonic_arm64.c', 'osfmk/arm64/cpc_arm64_events.c', 'osfmk/arm64/kpc.c'),
    'osfmk/conf/files': ('osfmk/kern/kern_monotonic.c', 'osfmk/kern/kpc_thread.c', 'osfmk/kperf/kperf_kpc.c'),
    'bsd/conf/files': ('bsd/dev/monotonic.c', 'bsd/kern/kern_kpc.c', 'bsd/kern/kern_cpc.c'),
}


def prepare(work, args, profile, master):
    board = tomllib.loads((args.device / 'board.toml').read_text('utf8'))
    selected = board['os_overrides'][xnu.D64 if profile == 'D64' else xnu.D93]
    hw = board['board'] | selected.get('board', {})
    require((hw['name'], hw['soc'], hw['soc_source']) == ('nuwa', 'SM8550', 'sm8550'), 'expected nuwa SM8550')
    extra = UNITS | HEADERS | set(OPTIONAL) | {'config/MASTER', master}
    _, applied = xnu.apply_series(args.xnu, args.device, profile, work, xnu.SOURCES | extra, full=profile == 'D93')
    xnu.prepare_includes(work)
    # Use the actual board, SMP, counter and layout headers. Unrelated SDK declarations are searched last.
    for name in UNITS | HEADERS:
        for dep in re.findall(r'^#\s*include\s*[<"]([\w./-]+)[>"]', (work / name).read_text('utf8'), re.M):
            path = work / 'decls' / dep
            require(path.resolve().is_relative_to(work / 'decls'), f'bad include {dep}')
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
    for name in UNITS:
        (work / Path(name).name).write_text('#include <mach/arm/vm_param.h>\n#include <arm/pmap/pmap_pt_geometry.h>\n'
                                          f'#include <arm/smp.h>\n#include "{name}"\n', 'utf8')
    return applied.count(PATCH) == 1


def selection(work, mode, clusters):
    """Expand real MASTER options and the simple standard/optional file rules for these units only."""
    active = clusters.master_features(work, mode)
    master = clusters.master_text(work)
    require({'kperf', 'config_pmap_ppl'} <= active, 'missing kperf or ARM startup selection')
    for name in (COUNTERS, CPI, ENERGY, 'KPERF', 'CONFIG_PMAP_PPL'):
        line = one(master, rf'^options\s+{name}\b[^\n]*')
        require(one(line, r'^options\s+\w+\s+#.*<(\w+)>\s*$') == name.lower(), f'changed {name} option')
    pseudo = one(master, r'^pseudo-device\s+monotonic\b[^\n]*')
    group = one(pseudo, r'^pseudo-device\s+monotonic\s+1\s+init\s+mt_dev_init\s+#\s*<(\w+)>\s*$')
    require(group == COUNTERS.lower(), 'unexpected monotonic selector')
    files = {f: (work / f).read_text('utf8') for f in OPTIONAL}
    for f in ('osfmk/conf/files', 'bsd/conf/files'):
        require(one(files[f], r'^OPTIONS/config_cpu_counters\s+([^\n]+)').split() == ['optional', group],
                'missing numeric counter feature header')
    enabled = set()
    for f, names in OPTIONAL.items():
        for name in names:
            terms = one(files[f], rf'^{re.escape(name)}\s+([^\n]+)').split()
            expected = ['kperf', group] if name == 'osfmk/kperf/kperf_kpc.c' else [group]
            require(terms == ['optional', *expected], f'changed counter dependencies for {name}')
            if all(dep in active for dep in terms[1:]):
                enabled.add(name)
    for name in UNITS | {'osfmk/kern/kpc_common.c'}:
        f = 'osfmk/conf/files' if name.startswith('osfmk/kern/') else 'osfmk/conf/files.arm64'
        terms = one(files[f], rf'^{re.escape(name)}\s+([^\n]+)').split()
        require(terms == (['optional', 'config_pmap_ppl'] if name in (xnu.INIT, xnu.VM_INIT) else ['standard']),
                f'unexpected {name} selection')
    opts = [name.lower() in active for name in (COUNTERS, CPI, ENERGY)]
    common_flags = ['-D' + key for key in ('KPERF', 'CONFIG_PMAP_PPL') if key.lower() in active]
    return opts, group in active, enabled, [*clusters.config(work, mode), *common_flags]


def observe(work, cc, flags, page, opts, function):
    """Check active function bodies and declarations, not comments or absent branch names."""
    cpu, cpi, energy = opts
    make, template = ((work / f).read_text('utf8') for f in (xnu.MAKE, xnu.TEMPLATE))
    cflags, _ = xnu.page_flags(make, template, 1 if page == 16384 else None)
    keys = (COUNTERS, CPI, ENERGY, 'ARM_PGSHIFT', 'APPLE_ARM64_ARCH_FAMILY', 'CORE_NCTRS', 'CPMU_PMC_COUNT',
            'HAS_CPU_DPE_COUNTER', 'RECOUNT_ENERGY')
    units = {}
    for name in sorted(UNITS):
        text, macros = xnu.cpp(work, cc, [*cflags, *flags], Path(name).name, keys)
        require(macros['ARM_PGSHIFT'] == str(page.bit_length() - 1) and macros['CORE_NCTRS'] == '8'
                and macros['APPLE_ARM64_ARCH_FAMILY'] == 'APPLE_ARM64_ARCH_FAMILY', 'wrong board or page')
        # Only CPU_COUNTERS is in OPTIONS/. When absent this macro exists with value 0.
        require([macros[k] for k in (COUNTERS, CPI, ENERGY)] ==
                [str(int(cpu)), '1' if cpi else CPI, '1' if energy else ENERGY], f'{name}: MASTER/CPP disagreement')
        if name == RECOUNT:
            require(macros['HAS_CPU_DPE_COUNTER'] in ('HAS_CPU_DPE_COUNTER', '0') and macros['RECOUNT_ENERGY'] == '0',
                    'unexpected digital power estimator for nuwa')
        if not cpu:
            require(macros['CPMU_PMC_COUNT'] == '10', 'missing compatibility storage constant (not hardware count)')
        units[name] = text

    def call(unit, fn, callee, expected):
        body = function(units[unit], fn)
        count = len(re.findall(rf'\b{callee}\s*\(', body))
        require(count == int(expected), f'{fn}: unexpected {callee} call count {count}')

    for fn in ('arm_init', 'arm_init_cpu'):
        call(xnu.INIT, fn, 'cpu_init', True)
    for fn, kpc, mt in (('cpu_init', 'kpc_idle_exit', 'mt_cpu_up'), ('cpu_idle', 'kpc_idle', 'mt_cpu_idle'),
                        ('cpu_idle_exit', 'kpc_idle_exit', 'mt_cpu_run'), ('cpu_sleep', 'kpc_idle', 'mt_cpu_down')):
        call(xnu.CPU, fn, kpc, cpu)
        call(xnu.CPU, fn, mt, cpu)
    call(xnu.VM_INIT, 'arm_vm_init', 'mt_early_init', cpu)
    call(MACHINE, 'ml_processor_register', 'kpc_register_cpu', cpu)
    call(FIQ, 'sleh_fiq', 'mt_pmi_pending', cpu)
    call(FIQ, 'sleh_fiq', 'mt_fiq', cpu)
    call(RECOUNT, 'recount_snapshot_speculative', 'mt_cur_cpu_cycles_instrs_speculative', cpi)
    call(COMMON, 'machine_switch_perfcontrol_state_update', 'recount_add_energy', energy)
    # PERFCONTROL supplies estimates; a retained switch call is not a hardware energy measurement.
    call(COMMON, 'machine_switch_perfcontrol_context', 'recount_add_energy', True)
    # Without a DPE even the old ENERGY=1 configuration kept a no-op accounting body.
    accounting = function(units[RECOUNT], 'recount_add_energy').split('{', 1)[1].rsplit('}', 1)[0]
    require(not re.sub(r'^\s*#pragma\s+unused\([^)]*\)', '', accounting, flags=re.M).strip(),
            'unexpected energy accounting on a board without DPE')

    # thread.h uses #ifdef; cpu_data_internal.h and recount.h use #if. Neither 8 nor 10
    # above is a silicon PMU measurement. Field selection is not an offset/ABI guarantee.
    fields = (('uint64_t', 'thread_id', True), (r'uint64_t\s*\*', 'kpc_buf', True),
              ('uint64_t', 'pmi_cnt_wake', cpu), (r'struct\s+mt_cpu', 'cpu_monotonic', cpu),
              ('uint64_t', 'rm_time_mach', True), ('uint64_t', 'rsn_time_mach', True),
              ('uint64_t', 'rm_instructions', cpi), ('uint64_t', 'rm_cycles', cpi),
              ('uint64_t', 'rsn_cycles', cpi), ('uint64_t', 'rsn_insns', cpi), ('uint64_t', 'ru_energy_nj', energy))
    for typ, field, expected in fields:
        declarations = re.findall(rf'^\s*{typ}\s*\b{field}\s*;', units[xnu.CPU], re.M)
        require(len(declarations) == int(expected), f'unexpected {field} field selection')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--xnu', type=Path, required=True)
    parser.add_argument('--device', type=Path, default=xnu.DEVICE)
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    args = parser.parse_args()
    require((HERE / 'test_xnu_clusters.py').is_file(), 'missing local cluster configuration helper')
    import test_xnu_clusters as clusters
    failures = 0
    for profile in ('D64', 'D93'):
        with tempfile.TemporaryDirectory(prefix='nuwa-counters-') as temp:
            work = Path(temp).resolve()
            selected = prepare(work, args, profile, clusters.MASTER)
            for mode in ('DEVELOPMENT', 'RELEASE'):
                opts, pseudo, sources, flags = selection(work, mode, clusters)
                for page in (4096, 16384):
                    observe(work, args.cc, flags, page, opts, clusters.function)
                    ok = selected and not (any(opts) or pseudo or sources)
                    failures += not ok
                    print(f'{"PASS" if ok else "FAIL"} {profile} {mode} {page}: '
                          f'CPU_COUNTERS/CPI/ENERGY={"/".join(str(int(v)) for v in opts)} '
                          f'monotonic={int(pseudo)}, optional counter units={len(sources)}, '
                          f'counter patch={int(selected)}', flush=True)
    require(not failures, f'{failures} configurations lack the nuwa counter selection')
    print('Host configuration and preprocessed consumers only; no PMU, energy, ABI or device execution measured.')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, ImportError, KeyError, subprocess.CalledProcessError) as exc:
        print(f'nuwa counters: {exc}', file=sys.stderr)
        raise SystemExit(2) from None
