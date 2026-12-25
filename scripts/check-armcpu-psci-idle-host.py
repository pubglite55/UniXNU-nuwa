#!/usr/bin/env python3
"""Host checks for nuwa ArmCpu PSCI idle integration with upstream ArmCpu@13a27d4.

UniXNU@6a8a363 pins ArmCpu@13a27d4 which upstreamed ArmCpuPsciIdle.h and PSCI CPU_SUSPEND idle
support (plus debugger rendezvous wake and external-display gating), so patches/armcpu/ no longer
carries a redundant 0001 patch. This script verifies BootWatchdogPolicy/board.toml/CpuFreqProbe/
ThermalLevel/unixnu-patches 0004 invariants and, when an upstream ArmCpu checkout is present,
validates ArmCpu.cpp + ArmCpuPsciIdle.h markers, applies any local patches cleanly, and compiles
and runs package/tests/armcpu_psci_idle_host.c under C11 and C++17.
"""
import argparse
import ast
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
import tomllib

DEVICE = Path(__file__).resolve().parents[1]
PATCH_DIR = DEVICE / 'patches/armcpu'
TEST = DEVICE / 'package/tests/armcpu_psci_idle_host.c'
BOOTPOL = DEVICE / 'package/BootWatchdogPolicy.c'
BOARD = DEVICE / 'board.toml'
XNU0004 = DEVICE / 'unixnu-patches/0004-xcode16-unknown-warning-option.patch'


def pick_compiler(explicit, names):
    if explicit:
        return explicit
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


def find_armcpu_dir(explicit):
    if explicit is not None:
        p = explicit.resolve()
        return p.parent if p.is_file() else p
    for cand in (
        DEVICE.parent / 'UniXNU/drivers/ArmCpu',
        DEVICE.parents[1] / '.tmp/pc-ArmCpu',
    ):
        if (cand / 'ArmCpu.cpp').is_file() and (cand / 'ArmCpuPsciIdle.h').is_file():
            return cand.resolve()
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=None, help='C compiler')
    parser.add_argument('--cxx', default=None, help='C++ compiler')
    parser.add_argument('--no-sanitize', action='store_true')
    parser.add_argument('--armcpu', type=Path, default=None,
                        help='ArmCpu@13a27d4 directory (or ArmCpu.cpp path) to verify and host-test')
    args = parser.parse_args()

    checks = 0
    local_patches = sorted(PATCH_DIR.glob('*.patch')) if PATCH_DIR.is_dir() else []
    for p in local_patches:
        if b'\r\n' in p.read_bytes():
            raise SystemExit(f'FAIL: {p.relative_to(DEVICE)} contains CRLF')
        checks += 1

    boot = BOOTPOL.read_text(encoding='utf-8')
    if 'armcpu-psci-idle=1' not in boot or 'PE_builtin_boot_args' not in boot:
        raise SystemExit('FAIL: armcpu-psci-idle=1 missing from PE_builtin_boot_args')
    board = tomllib.loads(BOARD.read_text(encoding='utf-8'))
    cmdline = ' '.join(board['payload']['kernel_args'])
    if len(cmdline) >= 1000:
        raise SystemExit(f'FAIL: kernel_args too long: {len(cmdline)}')
    checks += 2

    # Weak_import symbols referenced by ArmCpu@13a27d4 must have linked strong definitions so static
    # kernel linking succeeds and Apple ld -fixup_chains emits zero DYLD_CHAINED_IMPORT entries.
    cpu = (DEVICE / 'package/CpuFreqProbe.cpp').read_text(encoding='utf-8')
    thermal = (DEVICE / 'package/ThermalLevel.cpp').read_text(encoding='utf-8')
    if 'volatile uint32_t sheng_bright_save = 1u;' not in cpu:
        raise SystemExit('FAIL: CpuFreqProbe.cpp missing strong default \'volatile uint32_t sheng_bright_save = 1u;\'')
    checks += 1
    if re.search(r'\bsheng_sched_has_active_gpu_render\s*\(', cpu):
        raise SystemExit('FAIL: CpuFreqProbe.cpp must not define sheng_sched_has_active_gpu_render; patches/xnu-11417/sheng-edge-prime-cpu.patch owns the strong symbol')
    checks += 1
    for forbidden in (
        'sheng_bright_save __attribute__((weak))',
        '__attribute__((weak)) bool sheng_sched_has_active_gpu_render',
    ):
        if forbidden in cpu:
            raise SystemExit(f'FAIL: CpuFreqProbe.cpp weak definition would emit chained import: {forbidden!r}')
        checks += 1
    edge = (DEVICE / 'patches/xnu-11417/sheng-edge-prime-cpu.patch').read_text(encoding='utf-8')
    edge_body = '\n'.join(
        line[1:] for line in edge.replace('\r\n', '\n').split('\n')
        if line.startswith('+') and not line.startswith('+++')
    )
    if 'bool\nsheng_sched_has_active_gpu_render(void)' not in edge_body:
        raise SystemExit('FAIL: sheng-edge-prime-cpu.patch missing strong bool\\nsheng_sched_has_active_gpu_render(void)')
    checks += 1
    if re.search(r'__attribute__\(\(weak\)\)[^\n]{0,120}sheng_sched_has_active_gpu_render|sheng_sched_has_active_gpu_render[^\n]{0,120}__attribute__\(\(weak\)\)', edge_body):
        raise SystemExit('FAIL: sheng-edge-prime-cpu.patch must not weak-define sheng_sched_has_active_gpu_render')
    checks += 1
    if 'volatile uint32_t sheng_system_sleeping __attribute__((weak)) = 0;' not in thermal:
        raise SystemExit('FAIL: ThermalLevel.cpp missing weak sheng_system_sleeping default')
    checks += 1
    stubs = (DEVICE / 'package/NuwaStage1Stubs.cpp').read_text(encoding='utf-8')
    if 'volatile uint32_t native_external_display_active = 0;' not in stubs:
        raise SystemExit('FAIL: NuwaStage1Stubs.cpp missing strong native_external_display_active = 0 default')
    checks += 1

    # RELEASE reference-kernel weak stub coverage (unixnu-patches/0004).
    if not XNU0004.is_file():
        raise SystemExit(f'FAIL: missing {XNU0004}')
    p4 = XNU0004.read_text(encoding='utf-8')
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
        '_native_external_display_active',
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

    armcpu_dir = find_armcpu_dir(args.armcpu)
    if armcpu_dir is not None:
        with tempfile.TemporaryDirectory(prefix='nuwa-armcpu-psci-') as td:
            t = Path(td)
            src_dir = t / 'src'
            if (armcpu_dir / '.git').exists():
                archive = subprocess.run(['git', '-C', str(armcpu_dir), 'archive', 'HEAD'],
                                         check=True, stdout=subprocess.PIPE)
                src_dir.mkdir()
                with tarfile.open(fileobj=io.BytesIO(archive.stdout)) as tf:
                    tf.extractall(src_dir)
                for p in local_patches:
                    res = subprocess.run(['git', 'apply', str(p.resolve())], cwd=src_dir,
                                         capture_output=True, text=True)
                    if res.returncode != 0:
                        raise SystemExit(f'FAIL: {p.name} does not apply cleanly:\n{res.stderr}')
                    checks += 1
            else:
                src_dir = armcpu_dir

            cpp_text = (src_dir / 'ArmCpu.cpp').read_text(encoding='utf-8')
            hdr_text = (src_dir / 'ArmCpuPsciIdle.h').read_text(encoding='utf-8')
            for needle in (
                '#include "ArmCpuPsciIdle.h"',
                'armcpu-psci-idle',
                'IOMallocData',
                'LowResetVectorBase',
                'ml_static_vtop',
                'psciConduit',
                'ml_is_quiescing',
                'sheng_system_sleeping',
                'native_legacy_panel_off',
                'native_external_display_active',
                'sheng_sched_has_active_gpu_render',
                'armcpu_psci_idle_control',
                'ArmCpu::psciIdleEnter',
                'ArmCpu::psciIdleResume',
                'ArmCpu::restoreGicAfterPowerdown',
                'kSgiPpiEnable',
                '0x60808080U',
                'ARMCPU_PSCI_STATE_POWERDOWN',
                '[cpu psci]',
                'gPsciIdleReady',
            ):
                if needle not in cpp_text:
                    raise SystemExit(f'FAIL: ArmCpu.cpp missing {needle!r}')
                checks += 1
            if 'ARMCPU_PSCI_STATE_STANDBY_PROBE' in cpp_text or 'ARMCPU_PSCI_STATE_STANDBY_PROBE' in hdr_text:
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
                if needle not in hdr_text:
                    raise SystemExit(f'FAIL: ArmCpuPsciIdle.h missing {needle!r}')
                checks += 1

            cc = pick_compiler(args.cc, ('clang', 'gcc'))
            if not cc:
                raise SystemExit('FAIL: no C compiler found')
            cxx = pick_compiler(args.cxx, ('clang++', 'g++'))
            san = [] if (args.no_sanitize or os.name == 'nt' or 'clang' not in Path(cc).name.lower()) else [
                '-fsanitize=address,undefined'
            ]
            exe_c = t / ('psci_c.exe' if os.name == 'nt' else 'psci_c')
            subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                            '-I', str(src_dir), str(TEST), '-o', str(exe_c)], check=True)
            out_c = subprocess.run([str(exe_c)], check=True, capture_output=True, text=True).stdout.strip()
            if 'armcpu_psci_idle_host:' not in out_c or 'PASS' not in out_c:
                raise SystemExit(f'FAIL: C host test output unexpected: {out_c}')
            print(f'  {out_c}')
            checks += 1
            if cxx:
                exe_cxx = t / ('psci_cxx.exe' if os.name == 'nt' else 'psci_cxx')
                subprocess.run([cxx, '-x', 'c++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                                '-I', str(src_dir), str(TEST), '-o', str(exe_cxx)], check=True)
                out_cxx = subprocess.run([str(exe_cxx)], check=True, capture_output=True, text=True).stdout.strip()
                if 'armcpu_psci_idle_host:' not in out_cxx or 'PASS' not in out_cxx:
                    raise SystemExit(f'FAIL: C++ host test output unexpected: {out_cxx}')
                print(f'  {out_cxx}')
                checks += 1
    else:
        print('  NOTE: upstream ArmCpu checkout not present; skipped ArmCpuPsciIdle.h compile harness')

    print(f'PASS: check-armcpu-psci-idle-host ({checks} checks)')


if __name__ == '__main__':
    main()
