# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Offline XNU 11417.140.69 source probes. Not a target build or a boot test."""

import argparse
import io
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import tomllib


DEVICE = Path(__file__).resolve().parents[1]
REVISION = '43a90889846e00bfb5cf1d255cdc0a701a1e05a4'
D64 = 'ios-18.6.2-22G100'
D93 = D64 + '-d93ap'


def require(condition, message):
    if not condition:
        raise ValueError(message)


def _series(device, profile):
    """Don't silently test a detached series if either board override changes."""
    overrides = tomllib.loads((device / 'board.toml').read_text('utf-8'))['os_overrides']
    os_root = device / 'os-profiles' / D93
    if profile == 'D93':
        os_info = tomllib.loads((os_root / 'profile.toml').read_text('utf-8'))['os']
        require(os_info['xnu_revision'] == REVISION, 'D93 XNU revision changed')
        name, ref, series, prefix = D93, 'os:patches/xnu/series', os_root / 'patches/xnu/series', 'device:patches/xnu-11417/'
    else:
        require(profile == 'D64', f'unknown profile {profile}')
        name, ref, series, prefix = D64, 'device:patches/xnu-11417/series', device / 'patches/xnu-11417/series', ''
    require(overrides[name]['kernel']['patch_series'] == [ref], f'{profile} patch selection changed')
    patches = []
    for line in series.read_text('utf-8').splitlines():
        entry = line.strip()
        if not entry or entry.startswith('#'):
            continue
        require(re.fullmatch(re.escape(prefix) + r'[a-z0-9.-]+\.patch', entry), f'invalid patch {entry}')
        patches.append(device / 'patches/xnu-11417' / entry.removeprefix(prefix))
    require(len(patches) >= (137 if profile == 'D64' else 10) and len(patches) == len(set(patches)),
            f'truncated or duplicate {profile} series')
    return patches


def apply_series(xnu, device, profile, work, selected, *, full=False):
    """Restore immutable blobs and apply all hunks touching selected paths, in series order.

    The legacy D93 gate additionally requires its entire small series to apply.
    Neither dirty checkout files nor an installed system SDK are source inputs.
    """
    work = work.resolve()
    require(not any(work.iterdir()), 'patch destination must be an empty temporary directory')
    env = os.environ.copy()
    for key in ('GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE', 'GIT_COMMON_DIR'):
        env.pop(key, None)
    env.update(GIT_NO_LAZY_FETCH='1', GIT_NO_REPLACE_OBJECTS='1')
    git = ['git', '-C', str(xnu)]
    head = subprocess.check_output([*git, 'rev-parse', 'HEAD'], text=True, env=env).strip()
    require(head == REVISION, f'expected XNU {REVISION}, got {head}')
    patches = _series(device.resolve(), profile)
    paths, new, applicable = set(selected), set(), []
    for patch in patches:
        text = patch.read_text('utf-8')
        touched = set(re.findall(r'^(?:--- a|\+\+\+ b)/(\S+)', text, re.M))
        if full or paths.intersection(touched):
            applicable.append(patch)
            new.update(re.findall(r'^--- /dev/null\n\+\+\+ b/(\S+)', text, re.M))
            if full:
                paths.update(touched)
    require(paths, 'empty source selection')
    for rel in paths:
        require(re.fullmatch(r'[\w./+-]+', rel) and (work / rel).resolve().is_relative_to(work),
                f'invalid source path {rel!r}')
    originals = sorted(paths - new)
    queries = ''.join(f'{REVISION}:{rel}\n' for rel in originals)
    blobs = io.BytesIO(subprocess.check_output([*git, 'cat-file', '--batch'], input=queries.encode(), env=env))
    for rel in originals:
        header = blobs.readline().split()
        require(len(header) == 3 and header[1] == b'blob', f'missing XNU blob {rel}')
        path = work / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open('xb') as stream:
            stream.write(blobs.read(int(header[2])))
        require(blobs.read(1) == b'\n', f'truncated XNU blob {rel}')
        if rel.endswith('.sh'):
            path.chmod(0o755)
    # A TMPDIR inside a checkout must not redirect git apply to the parent repository.
    env['GIT_CEILING_DIRECTORIES'] = str(work.parent)
    filters = [] if full else ['--include=' + rel for rel in sorted(paths)]
    if applicable:
        subprocess.run(['git', 'apply', '--whitespace=nowarn', *filters, *applicable],
                       cwd=work, env=env, check=True)
    for rel in selected:
        require((work / rel).is_file(), f'missing patched source {rel}')
    return len(patches), [p.name for p in applicable]


GEN = 'osfmk/arm64/genassym.c'
START = 'osfmk/arm64/start.s'
PMAP = 'osfmk/arm/pmap/pmap.c'
SPTM_PMAP = 'osfmk/arm64/sptm/pmap/pmap.c'
VM_HEADERS = {'osfmk/mach/vm_param.h', 'osfmk/mach/vm_types.h', 'osfmk/mach/arm/vm_types.h',
              'osfmk/mach/machine/vm_param.h', 'osfmk/mach/machine/vm_types.h'}
CPU = 'osfmk/arm64/cpu.c'
CPU_DATA = 'osfmk/arm/cpu_data_internal.h'
INIT = 'osfmk/arm/arm_init.c'
VM_INIT = 'osfmk/arm64/arm_vm_init.c'
MAKE = 'makedefs/MakeInc.def'
TEMPLATE = 'osfmk/conf/Makefile.template'
SOURCES = {GEN, START, PMAP, SPTM_PMAP, *VM_HEADERS, CPU, CPU_DATA, INIT, VM_INIT, MAKE, TEMPLATE,
           'pexpert/pexpert/arm64/BCM2837.h', 'pexpert/pexpert/arm64/board_config.h',
           'osfmk/mach/arm/vm_param.h', 'osfmk/mach/machine.h', 'osfmk/machine/asm.h',
           'osfmk/arm/arch.h', 'osfmk/arm/cpu_capabilities.h', 'osfmk/arm/pmap.h',
           'osfmk/arm/pmap/pmap.h', 'osfmk/arm/pmap/pmap_pt_geometry.h',
           'osfmk/arm64/asm.h', 'osfmk/arm64/proc_reg.h', 'osfmk/arm64/pac_asm.h',
           'osfmk/arm64/machine_machdep.h', 'osfmk/arm64/exception_asm.h'}
SWITCH = '-DXNU_ARM64_16K_PAGES=1'
ASSYM = {'PGSHIFT', 'PGBYTES', 'KERNEL_STACK_SIZE', 'EXCEPSTACK_SIZE', 'INTSTACK_SIZE',
         'BOOTSTRAP_TABLE_BYTES', 'SR_RESTORE_TCR_EL1'}
STACKS = {'RELEASE': 16384, 'DEVELOPMENT': 32768, 'DEBUG': 32768, 'KASAN': 65536}


def one(text, pattern):
    found = re.findall(pattern, text, re.M)
    require(len(found) == 1, f'expected one match for {pattern!r}, got {len(found)}')
    return found[0]


def page_flags(make, template, option):
    """Project the pinned make rules, without running make or any recipes from a fixture."""
    make = re.sub(r'\\\n[ \t]*', ' ', make)
    machine = one(make, r'^MACHINE_FLAGS_ARM64_BCM2837\s*=\s*([^\n]+)').strip()
    require(machine == '-DARM64_BOARD_CONFIG_BCM2837', 'unexpected BCM2837 flags')
    cflags = one(make, r'^CFLAGS\s*=\s*([^\n]+)')
    sflags = one(make, r'^SFLAGS\s*=\s*([^\n]+)')
    require(all('MACHINE_FLAGS_$(CURRENT_ARCH_CONFIG)_' in rule for rule in (cflags, sflags))
            and '$(CFLAGS_EXTRA)' in cflags and '$(SFLAGS_GEN)' in sflags
            and '${GENASSYM_KCC} ${CFLAGS}' in template, 'C / genassym / assembly flag wiring changed')
    # SFLAGS_GEN deliberately filters out every unrelated compiler option.
    base = '-D__ASSEMBLER__ -DASSEMBLER $(OTHER_CFLAGS)'
    forward = f'{base} $(filter {SWITCH},$(CFLAGS_EXTRA))'
    gen = ' '.join(one(make, r'^SFLAGS_GEN\s*=\s*([^\n]+)').split())
    require(gen in (base, forward), f'unsupported SFLAGS_GEN: {gen}')
    extra = [] if option is None else [f'-DXNU_ARM64_16K_PAGES={option}']
    asm = [machine, '-D__ASSEMBLER__', '-DASSEMBLER']
    if gen == forward and SWITCH in extra:
        asm.append(SWITCH)
    return [machine, *extra], asm


def prepare_includes(work):
    """Use real page/board headers. Unneeded SDK and kernel type declarations are empty.

    These fallbacks are searched last and supply no definitions. The full start.s
    and C translation units are preprocessed, not compiled as a Darwin kernel.
    """
    fallback = work / 'decls'
    includes = {'mach_assert.h', 'machine/types.h', 'stdint.h', 'mach/machine/vm_types.h',
                'mach/boolean.h', 'sys/cdefs.h', 'sys/commpage.h'}
    for source in (GEN, PMAP, SPTM_PMAP, *VM_HEADERS, CPU, CPU_DATA, INIT, VM_INIT,
                   'osfmk/arm/pmap/pmap.h', 'osfmk/arm/pmap/pmap_pt_geometry.h'):
        includes.update(re.findall(r'^#include <([\w./-]+)>', (work / source).read_text('utf-8'), re.M))
    for name in includes:
        path = fallback / name
        require(path.resolve().is_relative_to(fallback), f'invalid include {name}')
        if not (work / 'osfmk' / name).exists() and not (work / 'pexpert' / name).exists():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()


def cpp(work, cc, flags, source, macros=(), *, missing=None):
    language = 'assembler-with-cpp' if source == START else 'c'
    code = '#ifndef __has_feature\n#define __has_feature(x) 0\n#endif\n'
    if source in (PMAP, INIT, VM_INIT):
        # The SDK type-only umbrella headers normally transitively include these.
        code += '#include <mach/arm/vm_param.h>\n#include <arm/pmap/pmap_pt_geometry.h>\n'
    code += f'#include "{source}"\n#ifndef BCM2837\n#error missing BCM2837 selection\n#endif\n'
    code += ''.join(f'NUWA_{key} {key}\n' for key in macros)
    args = [cc, '-E', '-P', '-x', language, '-nostdinc', '-I.', '-Iosfmk', '-Ipexpert', '-Idecls',
            '-U__x86_64__', '-U__i386__', '-D__arm64__', '-D__arm64e__', '-D__aarch64__', '-D__LP64__',
            '-DKERNEL', '-DPRIVATE', '-DKERNEL_PRIVATE', '-DXNU_KERNEL_PRIVATE', '-DMACH_KERNEL_PRIVATE',
            *flags, '-']
    if missing:
        # Negative control: remove exactly one derived numeric definition. The
        # board guard itself, not an unrelated include failure, must reject it.
        bad = work / 'missing'
        bad.mkdir(exist_ok=True)
        (bad / 'assym.s').write_text(f'#include "../assym.s"\n#undef {missing}\n', encoding='ascii')
        args.insert(args.index('-I.'), '-Imissing')
        run = subprocess.run(args, input=code.encode(), cwd=work, capture_output=True)
        require(run.returncode != 0 and b'BCM2837 page geometry differs' in run.stderr,
                f'start.s did not enforce {missing}')
        return
    out = subprocess.check_output(args, input=code.encode(), cwd=work).decode('utf-8')
    return out, {key: one(out, rf'^NUWA_{key} (.+)$').strip() for key in macros}


def measure(cc, expressions, declarations=(), types=''):
    """Let the C compiler fold constants with C integer semantics; never run a generated binary."""
    statements = list(declarations)
    for key, expr in expressions.items():
        numeric = re.sub(r'\b(?:ppnum_t|vm_offset_t|vm_address_t)\b', '', expr.replace('sizeof(tt_entry_t)', '8'))
        require(re.fullmatch(r'[0-9a-fA-FxXuUlL\s|&()+<>*/~^-]+', numeric),
                f'{key}: not an expanded constant: {expr!r}')
        statements.append(f'__asm("DEFINITION__define__{key}: .ascii \\"%0\\"" : : "i" ((u_long)({expr})));')
    code = ('typedef unsigned long long u_long, tt_entry_t, uint64_t;\n#define offsetof __builtin_offsetof\n'
            + types + '\nvoid probe(void) {\n' + '\n'.join(statements) + '\n}\n')
    # Preserve inline asm just as the target genassym recipe does. Apple's cc is clang.
    extra = ['-fno-integrated-as'] if 'clang' in Path(cc).name or (sys.platform == 'darwin' and cc == 'cc') else []
    out = subprocess.check_output([cc, *extra, '-std=c11', '-Werror', '-S', '-x', 'c', '-o', '-', '-'],
                                  input=code.encode()).decode('utf-8')
    values = re.findall(r'DEFINITION__define__(\w+):\s*\.ascii\s+"[#$]?(-?\d+)"', out)
    result = {key: int(value) % (1 << 64) for key, value in values}
    require(len(result) == len(statements) == len(values), 'missing or duplicate host compiler constants')
    return result


def expect(values, **expected):
    for key, target in expected.items():
        actual = values.get(key)
        require(actual == target, f'{key}={actual}, expected {target}')


def verify_assym(values, page, mode):
    shift = page.bit_length() - 1
    expect(values, PGSHIFT=shift, PGBYTES=page, ARM_PGSHIFT=shift, ARM_PGBYTES=page,
           KERNEL_STACK_SIZE=STACKS[mode], EXCEPSTACK_SIZE=16384, INTSTACK_SIZE=16384,
           BOOTSTRAP_TABLE_BYTES=values['BOOTSTRAP_TABLE_SIZE'], SR_RESTORE_TCR_EL1=0)


def genassym(work, cc, flags, page, mode):
    """Compile the real preprocessed DECLARE statements for the page/stack subset only."""
    out, expr = cpp(work, cc, flags, GEN, ('ARM_PGSHIFT', 'ARM_PGBYTES', 'TCR_EL1_BOOT',
                                         'VM_USER_STRIP_MASK', 'VM_KERNEL_STRIP_MASK', 'BOOTSTRAP_TABLE_SIZE'))
    decl = [one(out, rf'^\s*(__asm\s*\("DEFINITION__define__"\s*"{key}"[^\n]+;)')
            for key in sorted(ASSYM) if f'"{key}"' in out]
    restore = one(out, r'typedef struct sysreg_restore\s*\{[^}]+\}\s*sysreg_restore_t;')
    values = measure(cc, expr, decl, restore)
    verify_assym(values, page, mode)
    # Match the target's immediate and *_NUM forms consumed by start.s. This is
    # a temporary host projection, not the assym.s from a reference/target build.
    (work / 'assym.s').write_text(''.join(f'#define {k} #{values[k]}\n#define {k}_NUM {values[k]}\n'
                                          for k in sorted(ASSYM)), encoding='ascii')
    return values


def pmap_expressions(pmap, native16, wide4):
    """Follow active pointers to their level tables; both unused tables also exist in XNU."""
    expr = {'ROOT_UNIT': one(pmap, r'\barm_pt_root_size\s*=\s*([^;]+);')}
    allocations = one(pmap, r'^pmap_root_alloc_size\([^)]*\)\s*\{([^}]+)\}')
    formula = one(allocations, r'\breturn\s+([^;]+);')
    require('root_level = pt_attr_root_level(pt_attr);' in allocations and
            'pt_attr_ln_index_mask(pt_attr, root_level)' in formula and
            'pt_attr_ln_shift(pt_attr, root_level)' in formula, 'unexpected dynamic root sizing')
    assignments = re.findall(r'\bkernel_pmap->pmap_pt_attr\s*=\s*([^;]+);', pmap)
    if native16:
        user = re.findall(r'\bp->pmap_pt_attr\s*=\s*([^;]+);', pmap)
        require(assignments and set(assignments) == {'kernel_pt_attr'} and
                user == ['native_pt_attr'] and '(pmap)->pmap_pt_attr' in allocations,
                f'wrong parameterized pmap selectors: kernel={assignments}, user={user}')
    else:
        target = '? native_pt_attr : native_user_pt_attr' if wide4 else '(native_pt_attr)'
        require(not assignments and target in allocations, 'unexpected 4K pmap selection')
    for which, selector, root in [('USER', 'native_user_pt_attr' if wide4 else 'native_pt_attr', int(not wide4)),
                                  ('KERN', 'kernel_pt_attr' if native16 else 'native_pt_attr', 1)]:
        attr = one(pmap, rf'\b{selector}\s*=\s*&(\w+);')
        body = one(pmap, rf'\b{attr}\s*=\s*\{{([^}}]+)\}};')
        table = one(body, r'\.pta_level_info\s*=\s*(\w+),')
        levels = one(pmap, rf'\b{table}\[\]\s*=\s*\{{([\s\S]*?)\}};')
        row = one(levels, rf'\[(?:0x)?{root}\]\s*=\s*\{{([^}}]+)\}}')
        for key in ('page_size', 'page_shift', 'root_level', 'commpage_level', 'max_level', 'pagezero_size', 'tcr_value'):
            if key != 'tcr_value' or native16:
                expr[f'{which}_{key}'] = one(body, rf'\.pta_{key}\s*=\s*([^,]+),')
        alloc = formula
        for key in ('index_mask', 'shift'):
            value = one(row, rf'\.{key}\s*=\s*([^,]+),')
            expr[f'{which}_{key}'] = value
            alloc = alloc.replace(f'pt_attr_ln_{key}(pt_attr, root_level)', f'({value})')
        expr[f'{which}_root_bytes'] = alloc
    return expr


def boot_expressions(asm, pmap, init, vm, cpu, native16, wide4):
    # LowResetVectorBase always has a 4K alignment for the reset protocol. The
    # bootstrap table allocation and the actual stride in start.s track ARM_PGBYTES.
    expr = {'SYSREG_TCR': one(cpu, r'\.tcr_el1\s*=\s*([^,]+),'),
            'POOL_ALIGN': one(vm, r'bootstrap_pagetables\[[^\]]+\]\s+__attribute__\(\(aligned\((.+)\)\)\);'),
            'L2_STRIDE': one(asm, r'add\s+\$4,\s*\$4,\s*#(.+)'),
            'TTBR1_BUILD': one(asm, r'mov\s+x1,\s*x25\s+add\s+x3,\s*x1,\s*#(.+)\s+mov\s+x2,\s*x3'),
            'TTBR1_OFFSET': one(asm, r'add\s+x0,\s*x25,\s*#(.+)'),
            'RESTORE_OFFSET': one(asm, r'adrp\s+x0,\s*_?sysreg_restore@page\s+'
                                       r'add\s+x0,\s*x0,\s*_?sysreg_restore@pageoff\s+'
                                       r'ldr\s+x1,\s*\[x0,\s*#([^\]]+)\]\s+MSR_TCR_EL1_X1'),
            'POOL': one(vm, r'\bbootstrap_pagetables\[([^\]]+)\]\s*__attribute__'),
            'KVA_LAST': one(vm, r'\btte1\s*=\s*cpu_tte\s*\+\s*([^;]+);').replace('va', '~0ULL')}
    shifts = re.findall(r'\bPAGE_SHIFT_CONST\s*=\s*([^;]+);', init)
    require(shifts and len(set(shifts)) == 1, f'arm_init: conflicting PAGE_SHIFT_CONST writes {shifts}')
    expr['INIT_SHIFT'] = shifts[0]
    macro = one(asm, r'\.macro\s+create_l1_table_entry\s+([\s\S]*?)\.endmacro')
    expr['KERN_MASK'] = one(macro, r'and\s+\$3,\s*\$0,\s*#(.+)')
    expr['L1_SHIFT'] = one(macro, r'lsr\s+\$3,\s*\$3,\s*#(.+)')
    if native16:
        expr['ID_MASK'] = one(macro, r'and\s+\$4,\s*\$0,\s*#(.+)')
        expr['SELECTOR'] = one(macro, r'tst\s+\$0,\s*#(.+)\s+csel\s+\$3,\s*\$4,\s*\$3,\s*eq')
    else:
        require('csel' not in macro, 'unexpected separate 4K boot masks')
        expr['ID_MASK'] = expr['KERN_MASK']
    # The initial clear and overflow check must cover exactly the reserved pool.
    limit = one(asm, r'add\s+\$6,\s*x25,\s*#(.+),\s*lsl\s*#12\s+cmp\s+\$4,\s*\$6\s+b.hs\s+Lbootstrap_tables_exhausted')
    pages, shift = one(asm, r'mov\s+x2,\s*#(.+)\s+lsl\s+x2,\s*x2,\s*#(.+)\s+Linvalidate_bootstrap:')
    require('#' not in limit + pages + shift, 'embedded immediate: use BOOTSTRAP_TABLE_BYTES_NUM')
    expr['LIMIT'] = f'({limit}) << 12'
    expr['CLEARED'] = f'(({pages}) << ({shift})) * 8'
    require(('pmap_apply_user_tcr();' in vm) == wide4, 'wrong post-bootstrap user switch')
    if wide4:
        # D64 4K widens TTBR0 only after boot. D93 4K never inherited that switch.
        entry = one(asm, r'MOV64\s+x1,\s*(.+)\s+MSR_TCR_EL1_X1')
        switch = one(pmap, r'^pmap_user_tcr\([^)]*\)\s*\{\s*return ([^;]+);')
        expr['KVA_TCR'] = entry
        expr['USER_TCR'] = switch.replace('tcr', f'({entry})')
    return expr


def verify_geometry(profile, page, values, wide4=None):
    native16 = page == 16384
    if wide4 is None:
        wide4 = profile == 'D64' and not native16
    tcr = values['TCR_EL1_BOOT']
    tg = (tcr >> 14 & 3, tcr >> 30 & 3)
    bits = (64 - (tcr & 63), 64 - (tcr >> 16 & 63))
    require(tg == ((2, 1) if native16 else (0, 2)), f'wrong TG0/TG1: {tg}')
    require(bits == ((47, 39) if native16 else (38, 38)), f'wrong TTBR0/1 boot widths: {bits}')
    user_bits = 47 if wide4 else bits[0]
    shift, l1, l2 = (14, 36, 25) if native16 else (12, 30, 21)
    user_shift = 39 if wide4 else l1
    kern_mask = (1 << bits[1]) - (1 << l1)
    # In D64's four-level 4K geometry the L0 table allocates a full 512
    # entries, not the 256 entries addressable at T0SZ_USER=17.
    user_mask = (1 << (48 if wide4 else user_bits)) - (1 << user_shift)
    expect(values, INIT_SHIFT=shift, POOL_ALIGN=page, L2_STRIDE=page, TTBR1_BUILD=page, TTBR1_OFFSET=page,
           SYSREG_TCR=tcr, RESTORE_OFFSET=values['SR_RESTORE_TCR_EL1'],
           ASM_ARM_PGSHIFT=shift, ASM_ARM_PGBYTES=page, ASM_TCR_EL1_BOOT=tcr,
           ASM_ARM_TT_L2_SHIFT=l2, ASM_TTE_PGENTRIES=page // 8, ASM_TTE_SHIFT=3,
           L1_SHIFT=l1, ID_MASK=(1 << bits[0]) - (1 << l1), KERN_MASK=kern_mask,
           KVA_LAST=kern_mask >> l1, VM_USER_STRIP_MASK=(1 << user_bits) - 1,
           VM_KERNEL_STRIP_MASK=(1 << 64) - (1 << bits[1]), ROOT_UNIT=page if native16 else 2048,
           KERN_page_size=page, KERN_page_shift=shift, KERN_root_level=1, KERN_shift=l1,
           KERN_index_mask=kern_mask, USER_page_size=page, USER_page_shift=shift,
           USER_root_level=int(not wide4), USER_shift=user_shift, USER_index_mask=user_mask)
    for side, slots in [('KERN', (kern_mask >> l1) + 1), ('USER', (user_mask >> user_shift) + 1)]:
        expect(values, **{side + '_commpage_level': 2 if native16 else 1,
                          side + '_max_level': 3, side + '_pagezero_size': page, side + '_root_bytes': slots * 8})
    if native16:
        expect(values, SELECTOR=1 << 55, KERN_tcr_value=tcr, USER_tcr_value=tcr)
    if wide4:
        user_tcr = (tcr & ~63) | 17
        expect(values, KVA_TCR=user_tcr | (1 << 7), USER_TCR=user_tcr)
    pool = values['BOOTSTRAP_TABLE_BYTES']
    expect(values, POOL=pool, LIMIT=pool, CLEARED=pool)
    # Two roots, plus an L2 per L1 span for V=P and KVA, each potentially
    # starting at its last L2 block. Count both endpoints of the 8 GiB window.
    worst = 2 + 2 * (1 + (((1 << l1) - (1 << l2) + (8 << 30) - 1) >> l1))
    require(pool % page == 0 and pool // page >= worst,
            f'bootstrap pool {pool} B cannot fit {worst} pages for 8 GiB')
    return (f'TCR={tcr:#x} TG0/1={tg[0]}/{tg[1]} TTBR0/1={bits[0]}/{bits[1]} userVA={user_bits} '
            f'user/kernel root slots={values["USER_root_bytes"] // 8}/{values["KERN_root_bytes"] // 8} '
            f'bootstrap={pool//page} pages (need {worst})')


def sync_cases(page):
    # The DTS window is independently checked against both profiles by check-16k-memory.
    # Include low controls, the two internal 32-bit carries and same-low-word aliases.
    first, end, wrap = 0x8c0004000, 0xac0004000, 1 << 32
    return [first, end - page, first + wrap, end - page - wrap,
            *(base + delta for base in (wrap, 9 * wrap, 10 * wrap) for delta in (-page, 0, page))]


def sync_expressions(expr, page, pmap, sptm):
    """Fold the actual flush_dcache arguments, never a model of ptoa or a real cache operation.

    The SPTM translation unit is a companion arithmetic check, not evidence
    that nuwa boots that configuration. For 4K, bind the variable shift to
    the selected arm_init assignment; for 16K the header expands it directly.
    """
    types = []
    for tag, text in [('ARM', pmap), ('SPTM', sptm)]:
        aliases = [one(text, rf'^typedef\s+(\w+)\s+{name}\s+__kernel_ptr_semantics;')
                   for name in ('vm_offset_t', 'vm_address_t', 'ppnum_t')]
        require(aliases == ['uintptr_t', 'vm_offset_t', 'uint32_t'], f'{tag} ppnum/VM types changed: {aliases}')
        types = [f'typedef {alias} {name};' for alias, name in zip(aliases, ('vm_offset_t', 'vm_address_t', 'ppnum_t'))]
        address, length = one(text, r'^pmap_sync_page_attributes_phys\(\s*ppnum_t\s+pp\)\s*\{\s*'
                                   r'flush_dcache\(([^,]+),\s*([^,]+),\s*TRUE\);\s*\}')
        expr[tag + '_SYNC_LEN'] = length.replace('PAGE_SHIFT_CONST', expr['INIT_SHIFT'])
        address = address.replace('PAGE_SHIFT_CONST', expr['INIT_SHIFT'])
        for pa in sync_cases(page):
            expr[f'{tag}_PA_{pa:x}'] = re.sub(r'\bpp\b', f'((ppnum_t){pa // page}U)', address)
    return ('typedef __UINTPTR_TYPE__ uintptr_t; typedef __UINT32_TYPE__ uint32_t;\n' + '\n'.join(types) +
            '\n_Static_assert(sizeof(ppnum_t) == 4 && sizeof(vm_address_t) == 8, "wrong host widths");')


def verify_sync(values, page):
    for tag in ('ARM', 'SPTM'):
        require(values[tag + '_SYNC_LEN'] == page, f'{tag} wrong page sync length')
        for pa in sync_cases(page):
            got = values[f'{tag}_PA_{pa:x}']
            require(got == pa, f'{tag} pmap_sync_page_attributes_phys: {pa:#x} became {got:#x}')


def probe(work, cc, profile, page, option, mode):
    cflags, sflags = page_flags((work / MAKE).read_text('utf-8'), (work / TEMPLATE).read_text('utf-8'), option)
    flavor = ['-DDEVELOPMENT', '-DKASAN'] if mode == 'KASAN' else ['-D' + mode]
    cflags.extend(flavor)
    values = genassym(work, cc, cflags, page, mode)
    asm, flags = cpp(work, cc, sflags + flavor, START,
                     ('ARM_PGSHIFT', 'ARM_PGBYTES', 'TCR_EL1_BOOT', 'ARM_TT_L2_SHIFT', 'TTE_PGENTRIES', 'TTE_SHIFT'))
    pmap, init, vm, cpu = (cpp(work, cc, cflags, name)[0] for name in (PMAP, INIT, VM_INIT, CPU))
    native16 = page == 16384
    wide4 = (not native16) and ('pmap_apply_user_tcr();' in vm)
    expr = {'ASM_' + k: v for k, v in flags.items()}
    expr.update(pmap_expressions(pmap, native16, wide4))
    expr.update(boot_expressions(asm, pmap, init, vm, cpu, native16, wide4))
    types = sync_expressions(expr, page, pmap, cpp(work, cc, cflags, SPTM_PMAP)[0])
    values.update(measure(cc, expr, types=types))
    summary = verify_geometry(profile, page, values, wide4=wide4)
    verify_sync(values, page)
    summary += f' sync-PA={len(sync_cases(page))}x2'
    for missing in ('PGSHIFT_NUM', 'PGBYTES_NUM'):
        cpp(work, cc, sflags + flavor, START, missing=missing)
    return f'PGSHIFT={values["PGSHIFT"]} PGBYTES={values["PGBYTES"]} stack={values["KERNEL_STACK_SIZE"]} {summary}'


def main(profiles=('D64', 'D93')):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--xnu', type=Path, required=True, help=f'local XNU git checkout at {REVISION}')
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    parser.add_argument('--device', type=Path, default=DEVICE, help='read patch series from this nuwa checkout')
    args = parser.parse_args()
    print('Host-only CPP and genassym subset; not a target kernel build, binary check or runtime measurement.')
    for profile in profiles:
        label = profile
        try:
            with tempfile.TemporaryDirectory(prefix='nuwa-xnu-pages-') as td:
                work = Path(td).resolve()
                if profile == 'D93':
                    with tempfile.TemporaryDirectory(prefix='nuwa-xnu-full-') as ftd:
                        fcount, fapplied = apply_series(args.xnu, args.device, profile, Path(ftd), SOURCES, full=True)
                        print(f'{profile} XNU {REVISION}: {len(fapplied)}/{fcount} patches (full series apply verified)')
                count, applied = apply_series(args.xnu, args.device, profile, work, SOURCES, full=False)
                print(f'{profile} XNU {REVISION}: {len(applied)}/{count} patches (selected file hunks only)')
                prepare_includes(work)
                for option, page in ((1, 16384), (None, 4096), (0, 4096)):
                    for mode in (STACKS if option != 0 else ('DEVELOPMENT',)):
                        label = f'{profile} {mode} switch={"unset" if option is None else option} requested={page}'
                        result = probe(work, args.cc, profile, page, option, mode)
                        print(f'PASS {label}: {result}')
        except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
            parser.error(f'{label}: {exc}')
