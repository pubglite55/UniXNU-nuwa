#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host-only secondary CPU lookup regression; no privileged instructions or live MPIDR reads.

python -B tests/test_xnu_mpidr.py --xnu XNU --unixnu UNIXNU --dtb hardware.dtb
Use --armcpu DIR if the ArmCpu checkout is outside UNIXNU/drivers/ArmCpu.
"""
import argparse
from itertools import product
import os
from pathlib import Path
import re
import runpy
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
import xnu_pages as xnu
from xnu_pages import one, require

MACHINE = 'osfmk/arm64/machine_routines.c'


def affinities(args):
    """Read the compiled FDT, then verify its in-memory UniXNU CPU handoff byte for byte."""
    scripts = (args.unixnu / 'scripts').resolve()
    sys.path.insert(0, str(scripts))
    from unixnu import devicetree as dt
    require(Path(dt.__file__).resolve().parent == scripts / 'unixnu', 'wrong UniXNU tree')
    root = dt.read_fdt(args.dtb.read_bytes())
    require('xiaomi,nuwa' in root.strings('compatible'), 'not a nuwa hardware DTB')
    cpus, = [node for node in root.children if node.name == 'cpus']
    nodes = [n for n in cpus.children if n.enabled()]
    require(len(nodes) == 8 and all(n.strings('device_type') == ['cpu'] for n in nodes), 'expected eight CPUs')
    tools = runpy.run_path(str(xnu.DEVICE / 'scripts/extract-ios18-abi.py'))
    blob = dt.generate(args.dtb, {})  # Hardware layer only, no profile identity or production seed.
    tree, end = tools['parse_adt'](blob)
    children = tools['adt_node_by_path'](tree, ['cpus'])['children']
    require(end == len(blob) and len(children) == len(nodes), 'incomplete CPU handoff')
    ids = []
    for i, (node, child) in enumerate(zip(nodes, children)):
        (reg, size), = dt.registers(node)
        props = child['props']
        require(not size and props['reg'] == reg.to_bytes(4, 'little') and
                props['state'] == (b'waiting\0' if i else b'running\0'), f'{node.name}: bad ADT CPU')
        ids.append(reg)
    require(len(set(ids)) == len(ids) and all(reg <= 0xffff for reg in ids), 'duplicate or unrepresentable CPU reg')
    require(len(set(reg & 0xff for reg in ids)) < len(ids), 'DTB does not exercise Aff1 collisions')
    driver = (args.armcpu or args.unixnu / 'drivers/ArmCpu') / 'ArmCpu.cpp'
    source = re.sub(r'//[^\n]*|/\*.*?\*/', '', driver.read_text('utf-8'), flags=re.S)
    writes = re.findall(r'\b(?:physical|affinity|logicalId|info\.(?:phys_id|log_id))\s*[&|^+\-]*=(?!=)[^;]+;', source)
    compact = ''.join(source.split())
    # sizeof(physical) is only a full ADT cell if the destination has not narrowed.
    require(one(source, r'^\s*(\w+)\s+affinity\s*=\s*0;') == 'uint64_t' and
            one(source, r'^\s*(\w+)\s+logicalId\s*=\s*0;') == 'uint32_t' and
            'uint32_tphysical;OSData*reg=OSDynamicCast(OSData,provider->getProperty("reg"));'
            'memcpy(&physical,reg->getBytesNoCopy(),sizeof(physical));' in compact,
            'ArmCpu reg copy or affinity width changed')
    require(compact.count('ml_processor_register(&info,') == 2 and [''.join(w.split()) for w in writes] == [
                'affinity=0;', 'logicalId=0;', 'logicalId=static_cast<uint32_t>(ml_get_cpu_number(physical));',
                'affinity=physical;', 'info.phys_id=physical;', 'info.log_id=logicalId;',
                'info.phys_id=static_cast<uint32_t>(affinity);', 'info.log_id=logicalId;'],
            'ArmCpu CPU registration changed')
    return ids


def selectors(work, cc, mode, option, page, count):
    c, asm = xnu.page_flags((work / xnu.MAKE).read_text('utf-8'), (work / xnu.TEMPLATE).read_text('utf-8'), option)
    c.append('-D' + mode)
    asm.append('-D' + mode)
    xnu.genassym(work, cc, c, page, mode)
    mach = ' '.join(xnu.cpp(work, cc, c, MACHINE)[0].split())
    writes = re.findall(r'(?:cpu->phys_id|this_cpu_datap->cpu_phys_id)\s*[&|^+\-]*=(?!=)[^;]+;', mach)
    require(writes == ['cpu->phys_id = (uint32_t)ml_readprop(child, "reg", UINT64_MAX);',
                       'this_cpu_datap->cpu_phys_id = in_processor_info->phys_id;'] and
            'this_cpu_datap->cpu_number = (unsigned short)(in_processor_info->log_id);' in mach and
            'cpu->cpu_id = topology_info.num_cpus++;' in mach, 'XNU topology or registration changed')
    c_mask = one(mach, r'ml_get_cpu_number\(uint32_t phys_id\) \{ phys_id &= ([^;]+); '
                       r'for \(unsigned i = 0; i < topology_info.num_cpus; i\+\+\) \{ '
                       r'if \(topology_info.cpus\[i\].phys_id == phys_id\) \{ return i; \} \} return -1; \}')
    generated, _ = xnu.cpp(work, cc, c, xnu.GEN)
    require(re.search(r'uint32_t\s+cpu_phys_id;', generated), 'unexpected CPU_PHYS_ID load width')
    layout = one(generated, r'typedef struct cpu_data_entry\s*\{[^}]+\}\s*cpu_data_entry_t;')
    stride = one(generated, r'__asm\s*\("DEFINITION__define__"\s*"CPU_DATA_SIZE"[^\n]+;')
    for key, target in [('CPU_PHYS_ID', 'cpu_data_t, cpu_phys_id'), ('CPU_DATA_PADDR', 'struct cpu_data_entry, cpu_data_paddr'),
                        ('CPU_DATA_ENTRIES', 'struct reset_handler_data, cpu_data_entries')]:
        require(f'offsetof({target})' in one(generated, rf'"{key}"[^\n]+;'), f'wrong {key} binding')
    start, fields = xnu.cpp(work, cc, asm, xnu.START, ('MAX_CPUS', 'MAX_CPU_CLUSTERS', 'ARM_PGBYTES', 'HAS_CLUSTER'))
    require(fields.pop('HAS_CLUSTER') in ('HAS_CLUSTER', '0'), 'unexpected global HAS_CLUSTER')
    # Match the complete active search loop before modelling its first matching non-null slot.
    mask, slots, size, step = one(' '.join(start.split()),
        r'mrs x15, MPIDR_EL1 and x0, x15, #(0x[\da-fA-F]+) ldr x1, \[x19, CPU_DATA_ENTRIES\] '
        r'add x3, x1, (\d+) \* (\d+) Lcheck_cpu_data_entry: ldr x21, \[x1, CPU_DATA_PADDR\] '
        r'cbz x21, Lnext_cpu_data_entry ldr w2, \[x21, CPU_PHYS_ID\] cmp x0, x2 b.eq Lfound_cpu_data_entry '
        r'Lnext_cpu_data_entry: add x1, x1, #(\d+) cmp x1, x3 b.eq Lskip_cpu_reset_handler '
        r'b Lcheck_cpu_data_entry Lfound_cpu_data_entry:')
    values = xnu.measure(cc, dict(fields, C_MASK=c_mask), [stride], layout)
    xnu.expect(values, MAX_CPUS=count, MAX_CPU_CLUSTERS=2, ARM_PGBYTES=page, CPU_DATA_SIZE=16, C_MASK=0xffff)
    require(int(slots) == count and int(size) == int(step) == values['CPU_DATA_SIZE'], 'wrong slot span')
    return int(mask, 0), values['C_MASK']


def exercise(ids, mask, c_mask):
    def lookup(table, mpidr, bits):
        return next((i for i, value in enumerate(table) if value is not None and value == (mpidr & bits)), -1)

    matches = sparse = 0
    # Perturb only [31:24], not Aff2. ArmCpu's later init may inspect Aff2;
    # this regression covers the reset lookup, not the driver init sequence.
    for order in (ids, ids[::-1]):
        for flags in product((0, 1 << 24), (0, 1 << 25), (0, 1 << 30), (0, 1 << 31)):
            for i, reg in enumerate(order):
                mpidr = reg | sum(flags)
                matches += lookup(order, mpidr, mask) == lookup(order, mpidr, c_mask) == i
    for missing in range(len(ids)):
        table = ids.copy()
        table[missing] = None
        for i, reg in enumerate(ids):
            sparse += lookup(table, reg, mask) == (-1 if i == missing else i)
    return matches, sparse, [lookup(ids, reg, mask) for reg in ids]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('xnu', 'unixnu', 'dtb'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--armcpu', type=Path)
    parser.add_argument('--device', type=Path, default=xnu.DEVICE)
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    args = parser.parse_args()
    ids = affinities(args)
    print('FDT -> ADT reg:', [hex(n) for n in ids], '(reset model; no live MPIDR, ArmCpu init or CPU_PHYS_ID offset)')
    failures = 0
    for profile in ('D64', 'D93'):
        with tempfile.TemporaryDirectory(prefix='nuwa-mpidr-') as td:
            work = Path(td)
            xnu.apply_series(args.xnu, args.device, profile, work, xnu.SOURCES | {MACHINE}, full=profile == 'D93')
            xnu.prepare_includes(work)
            for header in ('arm/machdep_call.h', 'vm/vm_page.h', 'vm/vm_shared_region_xnu.h',
                           'sys/codesign.h', 'kern/coalition.h'):
                (work / 'decls' / header).touch()  # Additional declarations unrelated to the topology.
            for mode, (option, page) in product(('DEVELOPMENT', 'RELEASE'), ((None, 4096), (1, 16384))):
                mask, c_mask = selectors(work, args.cc, mode, option, page, len(ids))
                matches, sparse, slots = exercise(ids, mask, c_mask)
                ok = mask == c_mask and matches == 256 and sparse == 64
                failures += not ok
                print(f'{"PASS" if ok else "FAIL"} {profile} {mode} {page}: mask={mask:#x} slots={slots} '
                      f'order/flags={matches}/256 sparse={sparse}/64')
    require(not failures, f'{failures} configurations have incorrect secondary CPU selection')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ImportError, KeyError, ValueError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f'MPIDR: {exc}') from None
