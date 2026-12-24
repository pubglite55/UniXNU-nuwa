#!/usr/bin/env python3
"""Host checks for the nuwa ArmCpu PSCI idle phase-2 consumer patch.

Extracts ArmCpuPsciIdle.h from patches/armcpu/0001-nuwa-psci-idle.patch, compiles
package/tests/armcpu_psci_idle_host.c with C11 and (when available) C++17, and
statically verifies the patch wiring and BootWatchdogPolicy/kernel_args invariants.
If --armcpu <ArmCpu.cpp> is supplied (or an ArmCpu.cpp with the pinned blob exists),
also verifies git apply --check against the pinned ArmCpu.cpp.
"""
import argparse
import ast
import os
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
PATCH = DEVICE / 'patches/armcpu/0001-nuwa-psci-idle.patch'
TEST = DEVICE / 'package/tests/armcpu_psci_idle_host.c'
BOOTPOL = DEVICE / 'package/BootWatchdogPolicy.c'
BOARD = DEVICE / 'board.toml'
XNU0004 = DEVICE / 'unixnu-patches/0004-xcode16-unknown-warning-option.patch'


def extract_added_file(patch_text, filename):
    lines = patch_text.splitlines()
    out = []
    active = False
    for line in lines:
        if line.startswith('diff --git '):
            active = line.endswith(' b/' + filename)
            continue
        if not active:
            continue
        if line.startswith('+++') or line.startswith('---') or line.startswith('@@'):
            continue
        if line.startswith('+'):
            out.append(line[1:])
        elif line.startswith(' '):
            out.append(line[1:])
    if not out:
        raise SystemExit(f'FAIL: no added file {filename} in {PATCH}')
    return '\n'.join(out) + '\n'


def pick_compiler(explicit, names):
    if explicit:
        return explicit
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=None, help='C compiler')
    parser.add_argument('--cxx', default=None, help='C++ compiler')
    parser.add_argument('--no-sanitize', action='store_true')
    parser.add_argument('--armcpu', type=Path, default=None, help='pinned ArmCpu.cpp to git apply --check')
    args = parser.parse_args()

    checks = 0
    if not PATCH.is_file():
        raise SystemExit(f'FAIL: missing {PATCH}')
    patch_text = PATCH.read_text(encoding='utf-8')
    added_header = extract_added_file(patch_text, 'ArmCpuPsciIdle.h')

    for needle in (
        '+++ b/ArmCpu.cpp',
        '+++ b/ArmCpuPsciIdle.h',
        '#include "ArmCpuPsciIdle.h"',
        'armcpu-psci-idle',
        'IOMallocData',
        'LowResetVectorBase',
        'ml_static_vtop',
        'psciConduit',
        'ml_is_quiescing',
        'sheng_system_sleeping',
        'native_legacy_panel_off',
        'sheng_sched_has_active_gpu_render',
        'armcpu_psci_idle_control',
        'ArmCpu::psciIdleEnter',
        'ArmCpu::psciIdleResume',
        'ArmCpu::restoreGicAfterPowerdown',
        'kSgiPpiEnable',
        '0x60808080U',
        'ARMCPU_PSCI_STATE_POWERDOWN',
        '[cpu psci]',
        '--index;',
        'if (gStats || gPsciIdleInstalled)',
        '(gStats || gPsciIdleInstalled) && __atomic_exchange_n',
        'gPsciIdleReady',
    ):
        if needle not in patch_text:
            raise SystemExit(f'FAIL: patch missing {needle!r}')
        checks += 1
    if 'ARMCPU_PSCI_STATE_STANDBY_PROBE' in patch_text:
        raise SystemExit('FAIL: invalid standby probe must not be present')
    checks += 1
    for needle in (
        'ARMCPU_PSCI_FN_CPU_SUSPEND',
        'ARMCPU_PSCI_STATE_POWERDOWN',
        'ARMCPU_PSCI_MODE_OFF',
        'ARMCPU_PSCI_MODE_PANEL_OFF',
        'ARMCPU_PSCI_MODE_ADAPTIVE',
        'armcpu_psci_should_enter',
        'armcpu_psci_record_exit',
        'armcpu_psci_note_inline',
        'armcpu_psci_note_resume',
        '__attribute__((aligned(128)))',
    ):
        if needle not in added_header:
            raise SystemExit(f'FAIL: ArmCpuPsciIdle.h missing {needle!r}')
        checks += 1

    boot = BOOTPOL.read_text(encoding='utf-8')
    if 'armcpu-psci-idle=1' not in boot or 'PE_builtin_boot_args' not in boot:
        raise SystemExit('FAIL: armcpu-psci-idle=1 missing from PE_builtin_boot_args')
    board = tomllib.loads(BOARD.read_text(encoding='utf-8'))
    cmdline = ' '.join(board['payload']['kernel_args'])
    if len(cmdline) >= 1000:
        raise SystemExit(f'FAIL: kernel_args too long: {len(cmdline)}')
    checks += 2

    # Weak_import symbols referenced by the ArmCpu patch must have linked definitions in
    # CpuFreqProbe.cpp (sheng_bright_save, sheng_sched_has_active_gpu_render) or ThermalLevel.cpp
    # (sheng_system_sleeping); otherwise the static kernel link fails on undefined weak imports.
    # CpuFreqProbe definitions must be strong (non-weak) so Apple ld -fixup_chains does not emit
    # a chained import rejected by XnuPrelink/kc_image.py.
    cpu = (DEVICE / 'package/CpuFreqProbe.cpp').read_text(encoding='utf-8')
    thermal = (DEVICE / 'package/ThermalLevel.cpp').read_text(encoding='utf-8')
    for needle in (
        'volatile uint32_t sheng_bright_save = 1u;',
        'bool sheng_sched_has_active_gpu_render(void) { return false; }',
    ):
        if needle not in cpu:
            raise SystemExit(f'FAIL: CpuFreqProbe.cpp missing strong default {needle!r}')
        checks += 1
    for forbidden in (
        'sheng_bright_save __attribute__((weak))',
        '__attribute__((weak)) bool sheng_sched_has_active_gpu_render',
    ):
        if forbidden in cpu:
            raise SystemExit(f'FAIL: CpuFreqProbe.cpp weak definition would emit chained import: {forbidden!r}')
        checks += 1
    if 'volatile uint32_t sheng_system_sleeping __attribute__((weak)) = 0;' not in thermal:
        raise SystemExit('FAIL: ThermalLevel.cpp missing weak sheng_system_sleeping default')
    checks += 1
    for sym in ('sheng_system_sleeping', 'native_legacy_panel_off', 'sheng_sched_has_active_gpu_render'):
        if sym not in patch_text:
            raise SystemExit(f'FAIL: ArmCpu patch no longer references {sym!r}')
        checks += 1

    # RELEASE reference-kernel weak stub coverage (unixnu-patches/0004): the phase-1 XNU hooks
    # and nuwa_psci_early_gate are compiled out under RELEASE, so ArmCpu/GpuPowerProbe weak imports
    # must be covered by the build-fileset-release-reference.py stub_names regex.
    if not XNU0004.is_file():
        raise SystemExit(f'FAIL: missing {XNU0004}')
    p4 = XNU0004.read_text(encoding='utf-8')
    # Upstream 6a8a363 formats the stub_names call across three lines; older bases kept it on
    # one line. Accept either: prefer an added `stub_names = ...` line, else the added regex
    # literal line that carries the token list.
    m = re.search(r'^\+\s*stub_names\s*=\s*.*$', p4, re.M)
    if m:
        stub_line = m.group(0)
    else:
        cand = [ln for ln in p4.splitlines()
                if ln.startswith('+') and 'arm64_platform_idle_[a-z0-9_]+' in ln]
        if not cand:
            raise SystemExit('FAIL: 0004 patch missing added stub_names regex line')
        stub_line = cand[-1]
    for token in ('arm64_platform_idle_[a-z0-9_]+', 'nuwa_psci_early_gate',
                  'native_[a-z0-9_]+', 'sheng_[a-z0-9_]+', 'boot_log_[a-z0-9_]+',
                  'boot_cache_input_capture'):
        if token not in stub_line:
            raise SystemExit(f'FAIL: 0004 stub_names regex missing {token!r}')
        checks += 1
    if 're.findall(' in stub_line:
        rm = re.search(r"re\.findall\((r'[^']+'),\s*build_log,\s*re\.M\)", stub_line)
        if not rm:
            raise SystemExit('FAIL: cannot extract re.findall regex from 0004 stub_names line')
        pattern = ast.literal_eval(rm.group(1))
    else:
        lit = re.search(r"r'[^']+'", stub_line)
        if not lit:
            raise SystemExit('FAIL: cannot extract re.findall regex from 0004 stub_names line')
        pattern = ast.literal_eval(lit.group(0))
    symbols = [
        '_arm64_platform_idle_enter_hook',
        '_arm64_platform_idle_resume_hook',
        '_nuwa_psci_early_gate',
        '_sheng_sched_has_active_gpu_render',
        '_native_legacy_panel_off',
        '_sheng_system_sleeping',
        '_boot_log_rounds',
    ]
    build_log = '\n'.join(f'  "{s}"' for s in symbols)
    found = sorted(set(re.findall(pattern, build_log, re.M)))
    if found != sorted(symbols):
        raise SystemExit(f'FAIL: 0004 stub regex mismatch: {found!r} != {sorted(symbols)!r}')
    checks += 1
    stub_src = ''.join(
        f'long {name[1:]};\n' if name == '_boot_log_rounds' else f'void {name[1:]}(void) {{}}\n'
        for name in found
    )
    for expect in ('long boot_log_rounds;\n',
                   'void arm64_platform_idle_enter_hook(void) {}\n',
                   'void arm64_platform_idle_resume_hook(void) {}\n',
                   'void nuwa_psci_early_gate(void) {}\n'):
        if expect not in stub_src:
            raise SystemExit(f'FAIL: 0004 generated stub missing {expect!r}')
        checks += 1
    if 'long arm64_platform_idle' in stub_src or 'long nuwa_psci_early_gate' in stub_src:
        raise SystemExit('FAIL: 0004 data-symbol classification changed unexpectedly')
    checks += 1

    # Optional pinned-source apply check.
    armcpu_src = args.armcpu
    if armcpu_src is None:
        for cand in (DEVICE.parent / '.tmp/ArmCpu-inspect', DEVICE.parent.parent / '.tmp/ArmCpu-inspect'):
            if (cand / 'pin-ArmCpu.cpp').is_file():
                armcpu_src = cand / 'pin-ArmCpu.cpp'
                break
    if armcpu_src and armcpu_src.is_file():
        with tempfile.TemporaryDirectory(prefix='armcpu-apply-') as td:
            t = Path(td)
            raw = armcpu_src.read_bytes()
            if raw[:2] in (b'\xff\xfe', b'\xfe\xff'):
                text = raw.decode('utf-16')
            else:
                text = raw.decode('utf-8')
            (t / 'ArmCpu.cpp').write_text(text.replace('\r\n', '\n'), encoding='utf-8', newline='\n')
            subprocess.run(['git', '-C', str(t), 'init', '-q'], check=True, capture_output=True)
            res = subprocess.run(
                ['git', '-C', str(t), 'apply', '--check', str(PATCH)],
                capture_output=True, text=True)
            if res.returncode != 0:
                raise SystemExit(f'FAIL: ArmCpu patch does not apply cleanly:\n{res.stderr}')
            checks += 1

    cc = pick_compiler(args.cc, ('clang', 'gcc'))
    if not cc:
        raise SystemExit('FAIL: no C compiler found')
    cxx = pick_compiler(args.cxx, ('clang++', 'g++'))
    san = [] if (args.no_sanitize or os.name == 'nt' or 'clang' not in Path(cc).name.lower()) else [
        '-fsanitize=address,undefined'
    ]
    with tempfile.TemporaryDirectory(prefix='nuwa-armcpu-psci-') as td:
        t = Path(td)
        inc = t / 'inc'
        inc.mkdir()
        (inc / 'ArmCpuPsciIdle.h').write_text(added_header, encoding='utf-8', newline='\n')
        exe_c = t / ('psci_c.exe' if os.name == 'nt' else 'psci_c')
        subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                        '-I', str(inc), str(TEST), '-o', str(exe_c)], check=True)
        out_c = subprocess.run([str(exe_c)], check=True, capture_output=True, text=True).stdout.strip()
        if 'armcpu_psci_idle_host:' not in out_c or 'PASS' not in out_c:
            raise SystemExit(f'FAIL: C host test output unexpected: {out_c}')
        print(f'  {out_c}')
        checks += 1
        if cxx:
            exe_cxx = t / ('psci_cxx.exe' if os.name == 'nt' else 'psci_cxx')
            subprocess.run([cxx, '-x', 'c++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                            '-I', str(inc), str(TEST), '-o', str(exe_cxx)], check=True)
            out_cxx = subprocess.run([str(exe_cxx)], check=True, capture_output=True, text=True).stdout.strip()
            if 'armcpu_psci_idle_host:' not in out_cxx or 'PASS' not in out_cxx:
                raise SystemExit(f'FAIL: C++ host test output unexpected: {out_cxx}')
            print(f'  {out_cxx}')
            checks += 1

    print(f'PASS: check-armcpu-psci-idle-host ({checks} checks)')


if __name__ == '__main__':
    main()
