#!/usr/bin/env python3
"""Host checks for nuwa Batch 16 GPU power policy wiring and tables.

Compiles and runs the software-register/unit tests for GpuPowerBoard, GpuDcvsPolicy,
GpuLlcc and GpuIfpc, then statically verifies the GpuPowerProbe.cpp nuwa wiring,
PE_builtin_boot_args bounds/needles, and the kernel_args budget in board.toml.
Nothing here touches hardware.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
PACKAGE = DEVICE / 'package'
PROBE = PACKAGE / 'GpuPowerProbe.cpp'
BOOTPOL = PACKAGE / 'BootWatchdogPolicy.c'
BOARD = DEVICE / 'board.toml'


def pick_compiler(explicit, names):
    if explicit:
        return explicit
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    return None


def run_checked(argv, cwd=None):
    proc = subprocess.run(argv, cwd=cwd, capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write('FAIL: command: ' + ' '.join(map(str, argv)) + '\n')
        if proc.stdout:
            sys.stderr.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(proc.stderr)
        raise SystemExit(proc.returncode or 1)
    return proc.stdout.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=None, help='C compiler')
    parser.add_argument('--cxx', default=None, help='C++ compiler')
    parser.add_argument('--no-sanitize', action='store_true')
    args = parser.parse_args()

    cc = pick_compiler(args.cc, ['clang', 'gcc', 'cc'])
    cxx = pick_compiler(args.cxx, ['clang++', 'g++', 'c++'])
    if not cc:
        raise SystemExit('FAIL: no C compiler found (pass --cc)')
    if not cxx:
        raise SystemExit('FAIL: no C++ compiler found (pass --cxx)')

    san = [] if (args.no_sanitize or os.name == 'nt') else ['-fsanitize=address,undefined']
    ext = '.exe' if os.name == 'nt' else ''

    checks = 0
    for rel in (
        'GpuPowerProbe.cpp',
        'BootWatchdogPolicy.c',
        'GpuDcvsPolicy.h',
        'GpuLlcc.h',
        'GpuIfpc.h',
        'GpuPowerBoard.h',
        'NuwaGlesDiscovery.h',
        'GpuPowerBoardTests.c',
        'tests/gpu_dcvs_policy_host.cpp',
        'tests/gpu_llcc_host.cpp',
        'tests/gpu_ifpc_host.cpp',
        'tests/nuwa_gles_discovery_host.cpp',
        'tests/armcpu_psci_idle_host.c',
    ):
        if not (PACKAGE / rel).is_file():
            raise SystemExit(f'FAIL: missing package/{rel}')
        checks += 1

    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)

        # C11 software register peer test for GpuPowerBoard.
        exe = tmp_path / ('gpb' + ext)
        run_checked([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', *san,
                     '-I', str(PACKAGE), str(PACKAGE / 'GpuPowerBoardTests.c'),
                     '-o', str(exe)])
        out = run_checked([str(exe)])
        print('gpu_power_board_host:', out or 'PASS')
        checks += 1

        # C++17 policy/LLCC/IFPC/GLES discovery unit tests.
        for name, src in (
            ('gpu_dcvs_policy_host', 'tests/gpu_dcvs_policy_host.cpp'),
            ('gpu_llcc_host', 'tests/gpu_llcc_host.cpp'),
            ('gpu_ifpc_host', 'tests/gpu_ifpc_host.cpp'),
            ('nuwa_gles_discovery_host', 'tests/nuwa_gles_discovery_host.cpp'),
        ):
            exe = tmp_path / (name + ext)
            run_checked([cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                         '-I', str(PACKAGE), str(PACKAGE / src), '-o', str(exe)])
            out = run_checked([str(exe)])
            print(name + ':', out or 'PASS')
            checks += 1

        # Static wiring checks on GpuPowerProbe.cpp.
        probe = PROBE.read_text(encoding='utf-8')
        needles = [
            '#include "GpuDcvsPolicy.h"',
            '#include "GpuLlcc.h"',
            '#include "GpuIfpc.h"',
            '#include "NuwaGlesDiscovery.h"',
            'nuwaPublishGlesRenderer(accelerator)',
            'GP_RO_CONST',
            'sheng_gpu_dcvs_make_config(',
            '"gpu-dcvs-min"',
            '"gpu-dcvs-active-min"',
            '"gpu-dcvs-idle-ms"',
            '"gpu-dcvs-max-c"',
            '"gpu-dcvs-hyst-c"',
            '"gpu-dcvs-display-wake"',
            '"gpu-dcvs-display-top"',
            '"gpu-dcvs-cpuss-cap"',
            '"gpu-dcvs-thermal"',
            '"gpu-dcvs-power-mode"',
            'sheng_gpu_dcvs_effective_config_ex(',
            'sheng_gpu_dcvs_set_display_wake_mode(',
            'sheng_gpu_dcvs_set_cpuss_thermal_cap(',
            'gDcvsDisplayWake = cfg.display_wake;',
            'sheng_gpu_dcvs_poll_ms(',
            'sheng_gpu_dcvs_decide(',
            'sheng_gpu_dcvs_apply_bright_save(',
            'sheng_gpu_sleep_quiesce()',
            'gpuVote(1u)',
            'sheng_gpu_busy_pm',
            'native_legacy_panel_off',
            'sheng_thermal_pressure_level',
            'sheng_sched_has_active_gpu_render',
            'native_keyboard_hid_stats',
            '"gpu-dcvs-hid-boost"',
            'nuwa_psci_early_gate',
            'native_legacy_swapstat',
            'kArgGpuLlcc',
            'native_gpu_llcc',
            'gpuConfigureLlcc(restarting)',
            'gpuHwInit(true)',
            'native_gpu_ifpc',
            'sheng_gpu_ifpc_build_pwrup',
            'sheng_gpu_ifpc_fenced_write_safe',
            'sheng_gpu_ifpc_oob_acquire_locked',
            'sheng_gpu_ifpc_oob_release_locked',
            'sheng_gpu_ifpc_irq_poll_fence',
            'sheng_gpu_ifpc_should_pause_ex',
            'sheng_gpu_ifpc_runtime_enabled(',
            'bool ifpcRuntimeEnabled()',
            'gVoteInputs.enable_ifpc = ifpcRuntimeEnabled()',
            'if (ifpcRuntimeEnabled())',
            'dcvsMmioRptr && !ifpcRuntimeEnabled()',
            'gIfpcLoadKeepalive',
            'ringPendingNoMmio',
            'native_adreno_method_stats[5][0]',
            'native_adreno_method_stats[19][0]',
            'void nuwa_gpu_display_power(',
            'void nuwa_gpu_dcvs_wake(',
            'sheng_gpu_power_probe(',
            'gGpuHfiLock',
            'IOLockAlloc',
            'IOLockLock',
            'IOLockUnlock',
            'gGpuHfiReady',
            'gGpuDisplayPowered',
            'gDcvsDisplayWake',
            'gGpuDcvsWakeSeq',
            'gGpuDcvsWantInputWake',
            'sheng_gpu_note_display_wait',
            'native_gpu_dcvs[15]',
            'native_gpu_dcvs_log[256][2]',
            'native_gpu_dcvs_reasons[9]',
            'native_gpu_dcvs_windows[8]',
            'native_gpu_dcvs_extra[5]',
            '"gpu-dcvs-boost-ms"',
            '"gpu-preempt"',
        ]
        for needle in needles:
            if needle not in probe:
                raise SystemExit(f'FAIL: GpuPowerProbe.cpp missing {needle!r}')
            checks += 1

        # Unified IFPC gate must be used at every GMU/HAL site; no stale wanted-only paths.
        if 'gIfpcWanted && gPreemptWanted' in probe:
            raise SystemExit('FAIL: stale wanted-only IFPC condition remains')
        if 'if (gIfpcWanted)' in probe or '!gIfpcWanted' in probe:
            raise SystemExit('FAIL: stale gIfpcWanted runtime gate remains')
        if probe.count('ifpcRuntimeEnabled()') < 5:
            raise SystemExit('FAIL: ifpcRuntimeEnabled() not used across all IFPC sites')
        checks += 3

        # Unused eligible local/assignment removed.
        if re.search(r'\beligible\b', probe):
            raise SystemExit('FAIL: unused eligible local/assignment remains in GpuPowerProbe.cpp')
        checks += 1

        # OpenGL ES renderer properties must be published before registerService().
        publish_metal = probe[probe.index('void publishMetal() {'):probe.index('void metalRows() {')]
        if publish_metal.index('nuwaPublishGlesRenderer(accelerator)') >= publish_metal.index('accelerator->registerService()'):
            raise SystemExit('FAIL: nuwaPublishGlesRenderer must run before accelerator->registerService()')
        checks += 1

        # Hard IRQ must not touch GX, even on timeout. Check that the worker
        # gates read/W1C on both the OOB reference and live fence/clock state.
        def function_body(signature):
            start = probe.index(signature)
            return probe[start:probe.index('\n}', start)]

        irq = function_body('void gpuIrq(void *) {')
        worker = function_body('static void gpuIrqWorker(')
        if re.search(r'gpuRd|gpuWr|[Rr]ing(Read|Write)|A740_|[Oo]ob|IOLock|gColdDevice', irq):
            raise SystemExit('FAIL: GX access or sleepable work in hard IRQ')
        if not re.search(r'thread_call_allocate_with_options\(gpuIrqWorker, nullptr,\s*'
                         r'THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE\)', probe):
            raise SystemExit('FAIL: missing serialized high priority IRQ worker')
        checks += 2
        for body, ordered in (
            (irq, ['armcpu_spi_mask(332u, true)', 'thread_call_enter(gGpuIrqCall)']),
            (worker, ['ifpcOobAcquire(nullptr)', '!held || sheng_gpu_ifpc_gx_live_ready',
                      'A740_RBBM_INT_0_STATUS', 'A740_RBBM_INT_CLEAR_CMD',
                      'if (held) ifpcOobRelease(nullptr)', 'native_gpu_ifpc[8]',
                      'thread_wakeup(event_t(&gIrqCount))', 'armcpu_spi_mask(332u, false)',
                      'return;', 'ifpcOobRelease(nullptr)', 'armcpu_spi_mask(332u, false)',
                      'native_adreno_gpu_interrupt(status)']),
        ):
            pos = 0
            for needle in ordered:
                pos = body.find(needle, pos)
                if pos < 0:
                    raise SystemExit(f'FAIL: GPU IRQ ordering missing {needle!r}')
                pos += len(needle)
                checks += 1

        # heartbeat() must park while the system sleeps before touching GMU/GPU MMIO.
        try:
            hb = probe.index('void heartbeat() {')
            body = probe.index('uint32_t info = 0;', hb)
        except ValueError as exc:
            raise SystemExit(f'FAIL: cannot locate heartbeat() gate site: {exc}')
        sleep_gate = 'if (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE)) {IOSleep(200); continue;}'
        gate_pos = probe.find(sleep_gate, hb, body)
        if gate_pos < 0:
            raise SystemExit('FAIL: heartbeat() sleep gate missing before MMIO read')
        if 'for (unsigned t = 0;; t += 2) {' not in probe[hb:body]:
            raise SystemExit('FAIL: heartbeat() gate not inside polling loop')
        checks += 1

        # Nuwa entry points preserved for existing callers/scripts.
        for needle in (
            'void nuwa_gpu_display_power(bool on) {',
            'void nuwa_gpu_dcvs_wake(void) {',
            'void sheng_gpu_power_probe(void) {',
        ):
            if needle not in probe:
                raise SystemExit(f'FAIL: GpuPowerProbe.cpp missing entry {needle!r}')
            checks += 1

        # Static kernel link requires definitions for weak_import symbols referenced by GpuPowerProbe
        # and the ArmCpu PSCI idle patch (CpuFreqProbe.cpp / ThermalLevel.cpp defaults).
        # Strong (non-weak) definitions are required: Apple ld -fixup_chains emits a chained import
        # for weak function definitions, and XnuPrelink/kc_image.py rejects chained fixup imports.
        cpu = (PACKAGE / 'CpuFreqProbe.cpp').read_text(encoding='utf-8')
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
        thermal = (PACKAGE / 'ThermalLevel.cpp').read_text(encoding='utf-8')
        if 'volatile uint32_t sheng_system_sleeping __attribute__((weak)) = 0;' not in thermal:
            raise SystemExit('FAIL: ThermalLevel.cpp missing weak sheng_system_sleeping default')
        checks += 1
        # Every weak_import sheng_* symbol referenced by GpuPowerProbe.cpp must have a definition
        # in CpuFreqProbe/ThermalLevel or the XNU sheng-edge-prime-cpu patch (strong, not a stub).
        weak_refs = set(re.findall(r'extern\s+"C"\s+[^;\n]*\b(sheng_[a-z0-9_]+)\b[^;\n]*weak_import', probe))
        weak_refs |= set(re.findall(r'\b(sheng_sched_has_active_gpu_render)\b', probe))
        definitions = cpu + '\n' + thermal + '\n' + edge_body
        for sym in sorted(weak_refs):
            if sym not in definitions:
                raise SystemExit(f'FAIL: GpuPowerProbe weak_import {sym} has no linked definition')
            checks += 1

        # PE_builtin_boot_args bounds and required nuwa/GPU floor defaults.
        bootpol = BOOTPOL.read_text(encoding='utf-8')
        m = re.search(r'char\s+PE_builtin_boot_args\[\]\s*=(.*?);', bootpol, re.DOTALL)
        if not m:
            raise SystemExit('FAIL: PE_builtin_boot_args not found in BootWatchdogPolicy.c')
        init = m.group(1)
        csrc = tmp_path / 'builtin_args_check.c'
        csrc.write_text(
            '#include <stdio.h>\n'
            '#include <string.h>\n'
            '#define XNU_TARGET_OS_OSX 1\n'
            'static char PE_builtin_boot_args[] =' + init + ';\n'
            'int main(void) {\n'
            '    const char *need[] = {"owner-staged-apps=1", "log-video=1", "log-display=1",\n'
            '        "armcpu-psci-idle=1", "gpu-dcvs-min=1", "gpu-dcvs-active-min=2",\n'
            '        "gpu-dcvs-display-wake=2", "offline-mobile-graphics-load=1",\n'
            '        "offline-legacy-register=1", "offline-legacy-gop=1", "offline-legacy-unit-scale=3",\n'
            '        "offline-legacy-pm=1", "offline-legacy-validate=1", "offline-legacy-transfer=1",\n'
            '        "offline-legacy-cpu-present=1", "offline-legacy-phase=4", "offline-key-events=1",\n'
            '        "offline-hid-input=1", "offline-hid-home=1"};\n'
            '    for (unsigned i = 0; i < sizeof(need) / sizeof(need[0]); ++i) {\n'
            '        if (!strstr(PE_builtin_boot_args, need[i])) {\n'
            '            fprintf(stderr, "missing %s\\n", need[i]);\n'
            '            return 1;\n'
            '        }\n'
            '    }\n'
            '    if (sizeof(PE_builtin_boot_args) >= 1024) {\n'
            '        fprintf(stderr, "PE_builtin_boot_args too big: %zu\\n", sizeof(PE_builtin_boot_args));\n'
            '        return 2;\n'
            '    }\n'
            '    printf("%zu\\n", sizeof(PE_builtin_boot_args));\n'
            '    return 0;\n'
            '}\n',
            encoding='ascii',
        )
        exe = tmp_path / ('builtin_args_check' + ext)
        run_checked([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', str(csrc), '-o', str(exe)])
        size_out = run_checked([str(exe)])
        print('PE_builtin_boot_args bytes:', size_out)
        checks += 1

        # board.toml kernel_args budget (default payload plus any OS overrides).
        board = tomllib.loads(BOARD.read_text(encoding='utf-8'))
        ka = board.get('payload', {}).get('kernel_args', [])
        ka_len = len(' '.join(ka).encode('utf-8'))
        if ka_len >= 1000:
            raise SystemExit(f'FAIL: board.toml payload.kernel_args is {ka_len} bytes (>= 1000)')
        print('board.toml payload.kernel_args bytes:', ka_len)
        checks += 1
        for key, ov in board.get('os_overrides', {}).items():
            if not isinstance(ov, dict):
                continue
            p = ov.get('payload')
            if not isinstance(p, dict) or 'kernel_args' not in p:
                continue
            n = len(' '.join(p['kernel_args']).encode('utf-8'))
            if n >= 1000:
                raise SystemExit(f'FAIL: board.toml os_overrides.{key} kernel_args is {n} bytes (>= 1000)')
            checks += 1

    print(f'PASS: check-gpu-power-host ({checks} checks)')


if __name__ == '__main__':
    main()
