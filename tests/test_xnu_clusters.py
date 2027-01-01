#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Project the 22G100 CPU registration path into a serial host test.

python -B tests/test_xnu_clusters.py --xnu X --unixnu U --armcpu A --dtb T [--device D]
Use trusted local inputs: imports U's ADT emitter and compiles selected A/X/D source.
This exercises source-level registration and Edge initialization, not target ABI,
Darwin linking, interrupts, CPU startup, scheduling decisions or concurrency.
"""
import argparse
from itertools import product
from pathlib import Path
import re
import runpy
import subprocess as sp
import sys
import tempfile
import tomllib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from test_xnu_mpidr import affinities, MACHINE, xnu
from xnu_pages import one, require

UNITS = [MACHINE, *(f'osfmk/kern/{name}.c' for name in
                    ('processor', 'sched_clutch', 'sched_prim', 'sched_amp_common'))]
HEADERS = {f'osfmk/{name}.h' for name in ('arm/smp', 'kern/smp', 'machine/smp', 'kern/processor',
           'kern/sched', 'kern/sched_prim', 'kern/kern_types', 'kern/thread', 'arm/cpu_topology',
           'arm/machine_routines', 'machine/machine_routines')}
MASTER = 'config/MASTER.arm64.bcm2837'
MACROS = ('ARM_PGSHIFT', 'MAX_CPUS', 'MAX_CPU_CLUSTERS', 'MAX_CPU_CLUSTER_PHY_ID', 'MAX_PSETS', 'HAS_CLUSTER',
          'USE_APPLEARMSMP', 'CONFIG_SPTM', 'CONFIG_CPU_COUNTERS', 'MACH_ASSERT', 'DEVELOPMENT', '__ARM_AMP__',
          '__AMP__', 'CONFIG_CLUTCH', 'CONFIG_SCHED_CLUTCH', 'CONFIG_SCHED_EDGE')


def cpu_tree(args):
    ids = affinities(args)  # also checks ArmCpu's register copy, widths and call sites
    from unixnu import devicetree as dt
    root = dt.read_fdt(args.dtb.read_bytes())
    require(root.strings('compatible') == ['xiaomi,nuwa', 'qcom,sm8550'], 'wrong board or SoC')
    cpus, = [n for n in root.children if n.name == 'cpus']
    nodes = [n for n in cpus.children if n.enabled()]
    tools = runpy.run_path(str(xnu.DEVICE / 'scripts/extract-ios18-abi.py'))
    blob = dt.generate(args.dtb, {})
    tree, end = tools['parse_adt'](blob)
    children = tools['adt_node_by_path'](tree, ['cpus'])['children']
    require(end == len(blob), 'truncated ADT')
    rows, models = [], []
    for i, (node, child, reg) in enumerate(zip(nodes, children, ids, strict=True)):
        p = child['props']
        kind, = node.strings('unixnu,cluster-type')
        model, = node.strings('compatible')
        require(model.startswith('arm,cortex-') and p['compatible'] == model.encode('ascii') + b'\0',
                f'{node.name}: ADT core type mismatch')
        models.append(model.removeprefix('arm,cortex-').upper())
        state = p['state'].removesuffix(b'\0').decode('ascii')
        require(kind == 'EEEPPPPP'[i] and reg == i << 8 and p['reg'] == reg.to_bytes(4, 'little') and
                p['cluster-type'] == ord(kind).to_bytes(4, 'little') and p['device_type'] == b'cpu\0' and
                state == ('waiting' if i else 'running') and 'die-id' not in p, f'bad CPU handoff: {node.name}')
        rows.append(f'{{{reg}, {int.from_bytes(p["cluster-type"], "little")}, "{state}", "cpu"}},')
    # Only a device-tree declaration, not a per-CPU MIDR measurement.
    require(models == ['A510'] * 3 + ['A715'] * 2 + ['A710'] * 2 + ['X3'],
            f'unsupported nuwa DT CPU declarations {models}')
    hardware_domains(args.device)
    print(f'nuwa SM8550 FDT->ADT cpu0..7={"/".join(models)}; scheduler E/P=3/5; '
          'CPUFreq/Thermal d0/d1/d2=3/4/1 (DT and source, not live MIDR)', flush=True)
    return '\n'.join(rows)


def hardware_domains(device):
    """Compare the selected board and both domain tables, without touching any hardware."""
    dts = (device / 'dts/nuwa.dts').read_text('utf8')
    clusters = re.findall(r'&cpu(\d+)\s*\{\s*unixnu,cluster-type\s*=\s*"(\w+)";', dts)
    require(clusters == [(str(i), c) for i, c in enumerate('EEEPPPPP')], 'nuwa.dts scheduler clusters changed')
    for name in ('CpuFreqProbe', 'ThermalProbe'):
        source = (device / 'package' / f'{name}.cpp').read_text('utf8')
        source = re.sub(r'//[^\n]*|/\*.*?\*/', '', source, flags=re.S)
        arrays = {'kDomainFirstCpu': [0, 3, 7], 'kDomainCpus': [3, 4, 1]}
        if name == 'CpuFreqProbe':
            arrays['kCpuDomain'] = [0, 0, 0, 1, 1, 1, 1, 2]
        for key, expected in arrays.items():
            values = one(source, rf'\b{key}\[\d*\]\s*=\s*\{{([\d,\s]+)\}}')
            require([int(v) for v in values.split(',')] == expected, f'{name}: wrong SM8550 {key}')


def board_args(device, profile):
    board = tomllib.loads((device / 'board.toml').read_text('utf8'))
    os_cfg = board['os_overrides'][getattr(xnu, profile)]
    require(profile != 'D93' or os_cfg['board']['example'] is True, 'D93 example guard changed')
    require('ArmCpu' in os_cfg['components']['include'] and
            'component:ArmCpu' in os_cfg['kernel'].get('archives', board['kernel']['archives']),
            f'{profile}: ArmCpu not selected')
    args = os_cfg['payload'].get('kernel_args', board['payload']['kernel_args'])
    relevant = {'smp', 'armcpu-edge', 'cpus', 'cpumask', 'sched', 'smp-gic', 'sched_clutch_bucket_group_interactive_pri'}
    selected = sorted(a for a in args if a.partition('=')[0] in relevant)
    require(selected == ['armcpu-edge=1', 'smp=1'], f'{profile}: unsupported CPU boot arguments {selected}')
    return '\n'.join(f'{{"{a.split("=")[0]}", {a.split("=")[1]}}},' for a in selected)


def driver(source):
    """ArmCpu.cpp: real probe, pending queue, both registration sites and helper thread.

    Keep only the CPU-ID/pending and registration portions of start/finishSecondary;
    GIC, PSCI, timer, trace and interrupt service setup are outside this projection.
    """
    def method(name):
        return one(source, rf'^\w+ [*]?ArmCpu::{name} \([^;{{]*\)\s*\{{[\s\S]*?^\}}')

    require(not re.search(r'^\s*#\s*(?:if|else|endif)', source, re.M), 'unmodelled ArmCpu preprocessor guards')
    one(source, r'^extern "C" kern_return_t processor_start \(processor_t\);')
    boot, secondary = method('start'), method('finishSecondary')
    info = r'^  ml_processor_info_t info = \{\};[\s\S]*?^  info.cluster_type = [^;]+;'
    call = r'^  perfmon_interrupt_handler_func pmi = nullptr;[\s\S]*?^\}'
    writes = re.findall(r'\binfo\.cluster_(?:type|id)\s*=(?!=)', source)
    require(len(writes) == 4 and source.count('ml_cpu_init_completed ();') == 1,
            'ArmCpu cluster writes or notification changed')
    return '\n'.join([
        one(source, r'^static class ArmCpu \*volatile gPending\[ARMCPU_SMP_SLOTS\];'),
        one(source, r'^static volatile uint32_t gBootRegistered = \d+;'),
        one(source, r'^static cluster_type_t clusterType \([^;]+?\{[\s\S]*?^\}'), method('probe'),
        boot.split('{', 1)[0] + '{', one(boot, r'^  uint32_t physical;[\s\S]*?^  \}(?= else \{)'),
        one(boot, info), one(boot, call), method('drainPending'),
        secondary.split('{', 1)[0] + '{', one(secondary, info), one(secondary, call),
        method('startSecondary'), method('startThread')])


def master_text(work):
    """Only the pinned nonvirtual, non-SPTM board's two kinds of doconf conditions."""
    text = '\n'.join((work / f).read_text('utf8') for f in ('config/MASTER', MASTER))
    branch, lines = None, []
    for line in text.splitlines():
        if re.match(r'^#(?:if|elif)', line):
            require(branch is None and re.fullmatch(r'#if\s+(SOC_IS_VIRTUALIZED|MASTER_CONFIG_ENABLE_SPTM)', line),
                    f'unmodelled MASTER condition {line}')
            branch = False
        elif line.startswith('#else'):
            require(branch is False, 'unexpected MASTER else')
            branch = True
        elif line.startswith('#endif'):
            require(branch is not None, 'unexpected MASTER endif')
            branch = None
        elif branch is not False:
            lines.append(line)
    require(branch is None, 'unterminated MASTER condition')
    return '\n'.join(lines)


def master_features(work, mode):
    """Expand the selected MASTER groups as in SETUP/config/doconf (no command execution)."""
    groups = {}
    for name, items in re.findall(r'^#\s*(\w+)\s*=\s*\[(.*)\]', master_text(work), re.M):
        groups.setdefault(name, []).extend(items.split())

    def expand(name, ancestors=()):
        require(name not in ancestors, f'cyclic MASTER group {name}')
        if name not in groups:
            return {name}
        return set().union(*(expand(v, (*ancestors, name)) for v in groups[name]))

    require(mode in ('DEVELOPMENT', 'RELEASE') and mode in groups, f'unsupported MASTER group {mode}')
    return expand(mode)


def config(work, mode):
    """Project relevant booleans only; AMP and Edge must derive from the real headers."""
    active = master_features(work, mode)
    selectors = r'CONFIG_(?:CLUTCH|SCHED\w*|XNUPOST|SPTM|CPU_COUNTERS|PERVASIVE_\w+)|MACH_ASSERT|DEVELOPMENT|DEBUG'
    selected = re.findall(rf'^options\s+(?:{selectors})\b[^\n]*', master_text(work), re.M)
    options = [one(line, r'^options\s+(\w+)\s+#.*<(\w+)>\s*$') for line in selected]
    require(len({k for k, _ in options}) == len(options), 'duplicate MASTER option')
    flags = {key for key, group in options if group in active}
    require('config_clutch' in active and options.count(('CONFIG_CLUTCH', 'config_clutch')) == 1 and
            {'CONFIG_CLUTCH', 'CONFIG_SCHED_TIMESHARE_CORE', 'CONFIG_SCHED_DEFERRED_AST'} <= flags and
            not {'CONFIG_SCHED_EDGE', 'CONFIG_SCHED_CLUTCH', 'CONFIG_SCHED_SMT', 'CONFIG_SPTM'} & flags and
            flags & {'DEVELOPMENT', 'MACH_ASSERT'} == ({'DEVELOPMENT', 'MACH_ASSERT'} if mode == 'DEVELOPMENT' else set()),
            f'unexpected {mode} MASTER options {sorted(flags)}')
    # OPTIONS/ features generate a numeric header even when deselected. In
    # particular thread.h uses #ifdef CONFIG_CPU_COUNTERS, unlike cpu_data.
    files = '\n'.join((work / 'osfmk/conf' / name).read_text('utf8') for name in ('files', 'files.arm64'))
    generated = set(re.findall(r'^OPTIONS/(\w+)\s+optional\s+\1\b', files, re.M))
    zeros = {key for key, group in options if group in generated and key not in flags}
    return ['-D' + key for key in sorted(flags)] + [f'-D{key}=0' for key in sorted(zeros)]


def prepare(args, profile, work):
    paths = xnu.SOURCES | HEADERS | set(UNITS) | {MASTER, 'config/MASTER', 'osfmk/conf/files', 'osfmk/conf/files.arm64'}
    count, applied = xnu.apply_series(args.xnu, args.device, profile, work, paths, full=profile == 'D93')
    for name in UNITS:
        conf = 'osfmk/conf/files.arm64' if name == MACHINE else 'osfmk/conf/files'
        wanted = 'optional config_clutch' if name.endswith('/sched_clutch.c') else 'standard'
        decl = one((work / conf).read_text('utf8'), rf'^{re.escape(name)}\s+([^\n]+)')
        require(' '.join(decl.split()) == wanted, f'{name}: unexpected file selection')
    xnu.prepare_includes(work)
    # Empty last-resort declarations only; use real smp, thread, processor and scheduler headers.
    for rel in HEADERS | set(UNITS):
        for dep in re.findall(r'^#\s*include\s*[<"]([\w./-]+)[>"]', (work / rel).read_text('utf8'), re.M):
            path = work / 'decls' / dep
            require(path.resolve().is_relative_to(work / 'decls'), f'bad include {dep}')
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
    require(one((work / 'osfmk/arm/smp.h').read_text('utf8'), r'^#define\s+__AMP__\s+(\S+)') == '__ARM_AMP__',
            'ARM scheduler dispatch no longer derived from the platform')
    print(f'{profile}: applied {len(applied)}/{count} patches for the selected sources', flush=True)


def function(text, name):
    return one(text, rf'^\w[^\n]*\n{name}\([^;{{]*\)\s*\{{[\s\S]*?^\}}')


def enum(text, name):
    return one(text, rf'^typedef enum \{{[^{{}}]+\}} {name};')


def topology(m):
    # machine_routines.c up to, but never executing, the privileged TPIDR writes.
    parse = function(m, 'ml_parse_cpu_topology')
    cut = parse.index('__builtin_arm_wsr64("TPIDR_EL0"')
    before = ['ml_readprop', 'ml_read_reg_range', 'ml_is_boot_cpu', 'ml_cluster_power_override', 'ml_read_chip_revision']
    after = ['ml_get_topology_info', 'ml_get_cluster_count', 'ml_get_boot_cpu_number', 'ml_get_boot_cluster_type',
             'ml_get_cpu_number', 'ml_get_cluster_number', 'ml_get_max_cpu_number', 'ml_get_first_cpu_id', 'ml_get_die_id']
    return [*(function(m, f) for f in before), parse[:cut] + '(void)cluster_max_cpu_phys_id;\n}',
            *(function(m, f) for f in after)]


def scheduler(c, s, edge):
    # SCHED() has already expanded in the real translation units. Retain the
    # selected dispatch members and the actual C11 Edge matrix initializers.
    name = 'sched_edge_dispatch' if edge else 'sched_clutch_dispatch'
    table = one(c, rf'^const struct sched_dispatch_table {name} = \{{[\s\S]*?^\}};')
    fields = ['init', 'pset_init', 'rt_init', 'processor_init', 'multiple_psets_enabled', 'cpu_init_completed']
    init = function(s, 'sched_init')
    root = one(init, rf'\({name}\.init\)\(\);[\s\S]*?\({name}\.processor_init\)\(PERCPU_GET_MASTER\(processor\)\);')
    done = function(s, 'sched_cpu_init_completed')
    wait = 'check_all_cpus_are_done_starting(PROCESSOR_FIRST_BOOT);'
    require(done.count(wait) == 1 and done.count(f'({name}.cpu_init_completed)();') == 1,
            'unexpected completion callback or wait boundary')
    functions = ['sched_clutch_processor_init']
    result = [one(c, r'^static uint8_t sched_clutch_bucket_group_interactive_pri = .+;$')]
    if edge:
        functions += ['sched_edge_config_set', 'sched_edge_init', 'sched_edge_pset_init',
                      'sched_edge_cpu_init_completed', 'sched_edge_clutch_bucket_group_preferred_cluster']
        result += [one(c, r'^static int sched_edge_max_clusters = .+;$'),
                   one(c, r'^static bitmap_t sched_edge_available_pset_bitmask\[.+;$')]
        group = function(c, 'sched_clutch_bucket_group_init')
        store = one(group, r'^\s*os_atomic_store\(&clutch_bucket_group->scbg_preferred_cluster,[^;]+;')
        if 'sched_edge_default_preferred_cluster(' in store:
            functions.append('sched_edge_default_preferred_cluster')
        preference = ('static void preference(sched_clutch_bucket_group_t clutch_bucket_group, sched_bucket_t bucket) {\n'
                      '(void)bucket;\n' + store + '\n}')
    else:
        functions += ['sched_clutch_init', 'sched_clutch_pset_init']
        preference = ''
    return [*result, *(function(c, f) for f in functions), preference, table.splitlines()[0],
            *(one(table, rf'^\s*\.{f}\s*=\s*[^,]+,') for f in fields), '};',
            'static void root_scheduler(void) {', root, '}', done[:done.index(wait) + len(wait)], '}']


def project(work, cc, profile, shift, mode):
    def text(rel):
        return (work / rel).read_text('utf8')

    def emit(file, parts):
        (work / file).write_text('\n'.join(parts) + '\n', encoding='utf8')

    flags, _ = xnu.page_flags(text(xnu.MAKE), text(xnu.TEMPLATE), 1 if shift == 14 else None)
    flags.extend(config(work, mode))
    units = [xnu.cpp(work, cc, flags, rel, MACROS) for rel in UNITS]
    m, p, c, s, a = [out.replace('\r', '') for out, _ in units]
    macros = units[0][1]
    require(all(t == macros for _, t in units), 'inconsistent machine/processor/scheduler configuration')

    def on(key):
        return macros[key] == '1'

    edge = on('CONFIG_SCHED_EDGE')
    board_amp = re.findall(r'^#define\s+__ARM_AMP__\s+(\S+)', text('pexpert/pexpert/arm64/BCM2837.h'), re.M)
    require(board_amp == (['1'] if edge else []), 'unexpected BCM2837 AMP selection')
    require(macros['ARM_PGSHIFT'] == str(shift) and macros['MAX_CPUS'] == '8' and
            macros['MAX_CPU_CLUSTERS'] == macros['MAX_PSETS'] == '2' and
            macros['MAX_CPU_CLUSTER_PHY_ID'].replace(' ', '') in ('(2-1)', '1') and
            all(macros[k] in (k, '0') for k in ('HAS_CLUSTER', 'USE_APPLEARMSMP', 'CONFIG_SPTM')) and
            on('DEVELOPMENT') == on('MACH_ASSERT') == (mode == 'DEVELOPMENT') and
            on('CONFIG_CLUTCH') and on('CONFIG_SCHED_CLUTCH') and on('__ARM_AMP__') == on('__AMP__') == edge,
            f'unexpected projected configuration: {macros}')
    emit('shared.inc', [
        f'#define HOST_EDGE {int(edge)}', f'#define HOST_D93 {int(profile == "D93")}',
        enum(m, 'cluster_type_t'), one(m, r'^typedef struct ml_topology_cpu \{[\s\S]*?^\} ml_topology_info_t;'),
        one(m, r'^struct ml_processor_info \{[\s\S]*?^typedef struct ml_processor_info ml_processor_info_t;')])
    # Real processor_set/node, state, bucket and edge types. Only fields consumed
    # by ml_processor_register are required from the large per-CPU data object.
    register = function(m, 'ml_processor_register')
    require(macros['CONFIG_CPU_COUNTERS'] in ('0', '1') and
            ('kpc_register_cpu(this_cpu_datap);' in register) == on('CONFIG_CPU_COUNTERS'),
            'CPU counter selection disagrees with ml_processor_register')
    data = one(m, r'^typedef struct cpu_data \{[\s\S]*?^\} cpu_data_t;')
    fields = sorted(set(re.findall(r'this_cpu_datap->(\w+)', register)))
    enums = ['processor_state_t', 'pset_cluster_type_t', 'sched_bucket_t', 'processor_reason_t']
    emit('storage.inc', [*(enum(p, n) for n in enums),
                         one(p, r'^typedef union sched_clutch_edge \{[\s\S]*?^\} sched_clutch_edge;'),
                         one(p, r'^typedef union \{\s*struct \{[^{}]+\};[^{}]*\} pset_execution_time_t;'),
                         one(p, r'^__options_decl\(cluster_shared_rsrc_type_t,[\s\S]*?^\}\);'),
                         *(one(p, rf'^struct {n} \{{[\s\S]*?^\}};') for n in ['processor_set', 'pset_node', 'processor']),
                         'typedef struct {', *(one(data, rf'^ [^;\n]+\b{n};$') for n in fields), '} cpu_data_t;',
                         one(p, r'^struct processor_set pset0;[\s\S]*?(?=^LCK_SPIN_DECLARE\(pset_node_lock,)'),
                         one(p, r'^processor_set_t pset_array\[2\] = .+;$')])
    ipi = ['sched_amp_spill_deferred_ipi', 'sched_amp_pcores_preempt_immediate_ipi'] if edge else []
    emit('ipi.c', [one(a, rf'^int {name} = .+;$') for name in ipi])
    processor = ['processor_pset', 'pset_find', 'cluster_type_to_pset_cluster_type', 'cluster_type_to_pset_node',
                 'pset_init', 'pset_create', 'processor_init', 'processor_bootstrap']
    emit('kernel.inc', [*(one(c, rf'^extern int {name};$') for name in ipi), *topology(m), *scheduler(c, s, edge),
                        *(function(p, f) for f in processor), register, function(m, 'ml_cpu_init_completed')])
    return 'Edge' if edge else 'Clutch'


def exercise(exe, env):
    failures = []
    for first in range(3, 8):
        r = sp.run([exe, str(first)], cwd=exe.parent, env=env, capture_output=True, text=True, timeout=12)
        if r.returncode or r.stdout.strip() != f'first-P={first} mask=07/f8 callbacks=1':
            failures.append(f'P{first}: {r.stderr.strip() or r.returncode}')
    if not failures:
        controls = {'duplicate': 'sched_cpu_init_completed called twice!',
                    'bad-type': 'Unexpected cluster type 3', 'bad-node': 'Unexpected cluster type 3'}
        for case, error in controls.items():
            r = sp.run([exe, '3', case], cwd=exe.parent, env=env, capture_output=True, text=True, timeout=12)
            if r.returncode != 3 or f'registered=0xff: {error}' not in r.stderr:
                failures.append(f'{case} was not rejected by XNU')
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('xnu', 'unixnu', 'armcpu', 'dtb'):
        parser.add_argument('--' + arg, type=Path, required=True)
    parser.add_argument('--device', type=Path, default=xnu.DEVICE)
    parser.add_argument('--cc', default='gcc')
    parser.add_argument('--cxx', default='g++')
    args = parser.parse_args()
    rows = cpu_tree(args)
    arm = (args.armcpu / 'ArmCpu.cpp').read_text('utf8')
    cc, env = runpy.run_path(str(xnu.DEVICE / 'scripts/check-16k-memory.py'))['host_compiler'](args.cc)
    harness = HERE / 'xnu_cluster_harness.cpp'
    bad = []
    for profile in ('D64', 'D93'):
        with tempfile.TemporaryDirectory(prefix='nuwa-clusters-') as tmp:
            work = Path(tmp).resolve()
            prepare(args, profile, work)
            for file, data in {'adt.inc': rows, 'args.inc': board_args(args.device, profile),
                               'driver.inc': driver(arm), 'slots.inc': one(arm, r'^#define ARMCPU_SMP_SLOTS \d+$')}.items():
                (work / file).write_text(data + '\n', encoding='utf8')
            common = ['-Wall', '-Wextra', '-Werror', '-I', str(work)]
            for shift, mode in product((12, 14), ('DEVELOPMENT', 'RELEASE')):
                policy = project(work, args.cc, profile, shift, mode)
                sp.run([*cc, *common, '-std=gnu11', '-x', 'c', '-c', harness, '-o', 'kernel.o'],
                       cwd=work, env=env, check=True)
                sp.run([*cc, *common, '-std=gnu11', '-c', 'ipi.c', '-o', 'ipi.o'], cwd=work, env=env, check=True)
                for std in ('c++17', 'gnu++2b'):
                    label = f'{profile} {1 << shift} {mode} {policy} {std}'
                    exe = work / 'clusters.exe'
                    sp.run([args.cxx, *cc[1:], *common, '-std=' + std, harness, 'kernel.o', 'ipi.o', '-o', exe],
                           cwd=work, env=env, check=True)
                    failures = exercise(exe, env)
                    if failures:
                        bad.append(label)
                    passed = '3E/5P first-P=3..7 callback=1 duplicate + unknown type/node rejected'
                    print(label, '; '.join(failures) if failures else passed, flush=True)
    require(not bad, f'{len(bad)} failing configurations: {", ".join(bad)}')
    print('Host registration + Edge defaults only; no target build, CPU bring-up or runtime scheduling tested.')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, ImportError, sp.SubprocessError) as e:
        print(f'cluster regression: {e}', file=sys.stderr)
        sys.exit(2)
