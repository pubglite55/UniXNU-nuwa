#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host-only D93AP startup and platform-sleep dependency report.

python -B tests/test_nuwa_startup.py --xnu X --armcpu A --unixnu U --dtb T [--device D] [--cc gcc] [--require-ready]

Applies each profile's real XNU patch series in a temporary directory and
compares the resulting cpu.c, cpu_common.c, IOPMrootDomain.cpp and bsd_init.c
with the ArmCpu, board and hardware DTB inputs. The default run is a report of
the real sources, the control relationships and the current D93AP gaps and
exits 0. With --require-ready it exits 1 while the D93AP chain is incomplete,
so a later D93AP series that supplies the missing links passes without any
edit here. It never builds or runs a kernel, changes a patch series, a boot
argument or the sleep control, and it is not a boot, sleep or device test.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(ROOT / 'scripts'))
import xnu_pages as xnu
from xnu_pages import require

CPU = 'osfmk/arm64/cpu.c'
COMMON = 'osfmk/arm/cpu_common.c'
ROOTDOMAIN = 'iokit/Kernel/IOPMrootDomain.cpp'
BSD_INIT = 'bsd/kern/bsd_init.c'
XNU_FILES = {CPU, COMMON, ROOTDOMAIN, BSD_INIT}
PATCH_DIR = 'patches/xnu-11417'
PROFILES = ('D64', 'D93')
REFERENCE, TARGET = 'D64', 'D93'

# Markers that identify which patch in the device patch directory provides a
# link. They match added lines of the patch, not a file name, so a renamed or
# reordered provider is still found and a future D93AP series is judged by the
# source it produces.
PATCH_MARKERS = {
    'xnu.hook_defined': (r'^\+\s*void\s*\(\s*\*\s*arm64_platform_sleep_hook\s*\)\s*\(\s*boolean_t\s+\w+\s*\)\s*=\s*NULL\s*;',),
    'xnu.hook_calls': (r'^\+\s*arm64_platform_sleep_hook\s*\(\s*(?:TRUE|FALSE)\s*\)\s*;',),
    'xnu.sleep_gate': (r'^\+\s*if\s*\(\s*gSleepDisabledFlag\s*&&\s*arm64_platform_sleep_hook\s*!=\s*NULL\s*\)',),
    'xnu.sigp_recover': (r'^\+\s*sheng_sigp_recover\s*\(\s*cpu_data_t\s*\*',
                         r'^\+\s*volatile\s+uint32_t\s+sheng_sigp_recovered\s*;'),
    'xnu.signal_wait': (r'^\+\s*nanoseconds_to_absolutetime\s*\(\s*100\s*\*\s*NSEC_PER_MSEC',),
    'xnu.late_probe': (r'^\+\s*native_legacy_display_late_probe\s*\(\s*\)\s*;',),
}


def clean_env():
    env = os.environ.copy()
    for key in ('GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE', 'GIT_COMMON_DIR'):
        env.pop(key, None)
    env.update(GIT_NO_LAZY_FETCH='1', GIT_NO_REPLACE_OBJECTS='1')
    return env


ENV = clean_env()


def git_head(path):
    r = subprocess.run(['git', '-C', str(path), 'rev-parse', 'HEAD'], env=ENV,
                       capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else None


def need_file(path, label):
    require(path.is_file() and path.stat().st_size > 0, f'{label}: missing or empty: {path}')


def strip_comments(text):
    """Blank C/C++ comments but keep every newline, so line numbers stay real."""
    out = []
    i, n = 0, len(text)
    state = None
    while i < n:
        c = text[i]
        if state is None:
            if c == '/' and i + 1 < n and text[i + 1] == '/':
                state = 'line'
                out.append('  ')
                i += 2
                continue
            if c == '/' and i + 1 < n and text[i + 1] == '*':
                state = 'block'
                out.append('  ')
                i += 2
                continue
            if c == '"':
                j = i + 1
                while j < n:
                    if text[j] == '\\':
                        j += 2
                        continue
                    if text[j] == '"':
                        j += 1
                        break
                    j += 1
                out.append(text[i:j])
                i = j
                continue
            out.append(c)
            i += 1
        elif state == 'line':
            if c == '\n':
                state = None
                out.append('\n')
            else:
                out.append(' ')
            i += 1
        else:
            if c == '*' and i + 1 < n and text[i + 1] == '/':
                state = None
                out.append('  ')
                i += 2
                continue
            out.append('\n' if c == '\n' else ' ')
            i += 1
    return ''.join(out)


def blank_disabled(text):
    """Blank code in explicit `#if 0` branches, keeping newlines and line numbers.

    Only a literal 0 is evaluated. Any other condition (defined(...), __arm64__,
    a macro) leaves both branches in place, so a real arm64 guard still counts.
    Nested conditionals and the #elif/#else branch of a `#if 0` are handled.
    """
    out = []
    stack = []  # {'parent': bool, 'disabled': bool}
    zero = re.compile(r'\s*\(?\s*0\s*\)?\s*')
    for line in text.splitlines(keepends=True):
        body = line.rstrip('\r\n')
        newline = line[len(body):]
        m = re.match(r'\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)$', body)
        if m:
            kind, rest = m.group(1), m.group(2)
            parent = stack[-1]['disabled'] if stack else False
            if kind in ('if', 'ifdef', 'ifndef'):
                stack.append({'parent': parent,
                              'disabled': parent or (kind == 'if' and zero.fullmatch(rest) is not None)})
            elif kind == 'elif':
                require(stack, 'unmatched #elif in source text')
                stack[-1]['disabled'] = stack[-1]['parent'] or zero.fullmatch(rest) is not None
            elif kind == 'else':
                require(stack, 'unmatched #else in source text')
                stack[-1]['disabled'] = stack[-1]['parent']
            else:
                require(stack, 'unmatched #endif in source text')
                stack.pop()
            out.append(line)  # a directive line matches no code pattern
            continue
        if stack and stack[-1]['disabled'] and body.strip():
            out.append(' ' * len(body) + newline)
        else:
            out.append(line)
    require(not stack, 'unterminated #if in source text')
    return ''.join(out)


def code_only(text):
    """Comments and explicit `#if 0` branches are not live source."""
    return blank_disabled(strip_comments(text))


def line_no(text, pos):
    return text.count('\n', 0, pos) + 1


def block_end(code, brace_pos):
    depth = 0
    for i in range(brace_pos, len(code)):
        if code[i] == '{':
            depth += 1
        elif code[i] == '}':
            depth -= 1
            if depth == 0:
                return i + 1
    raise ValueError('unterminated block')


def function_span(code, name):
    m = re.search(rf'\b{re.escape(name)}\s*\([^;{{}}]*\)\s*\{{', code)
    require(m, f'function {name} not found')
    start = m.end() - 1
    return start, block_end(code, start)


def check(key, label, ok, detail):
    return {'key': key, 'label': label, 'ok': bool(ok), 'detail': detail}


def xnu_checks(texts):
    """Six links read from the profile's real patched XNU sources."""
    out = []
    cpu = code_only(texts[CPU])
    common = code_only(texts[COMMON])
    rd = code_only(texts[ROOTDOMAIN])
    bsd = code_only(texts[BSD_INIT])

    m = re.search(r'void\s*\(\s*\*\s*arm64_platform_sleep_hook\s*\)\s*\(\s*boolean_t\s+\w+\s*\)\s*=\s*NULL\s*;', cpu)
    out.append(check('xnu.hook_defined', 'XNU cpu.c defines arm64_platform_sleep_hook', m,
                     f'{CPU}:{line_no(cpu, m.start())}' if m else 'no definition in the applied cpu.c'))

    try:
        a, b = function_span(cpu, 'ml_arm_sleep')
        body = cpu[a:b]
        boot = re.search(r'arm64_platform_sleep_hook\s*\(\s*TRUE\s*\)\s*;', body)
        second = re.search(r'arm64_platform_sleep_hook\s*\(\s*FALSE\s*\)\s*;', body)
        guard = re.search(r'if\s*\(\s*arm64_platform_sleep_hook\s*!=\s*NULL\s*\)', body)
        resume = boot and 'arm_init_cpu' in body[boot.end():boot.end() + 300]
        detail = (f'{CPU}:{line_no(cpu, a + boot.start())} boot-core TRUE call then arm_init_cpu; '
                  f':{line_no(cpu, a + second.start())} secondary FALSE call') if boot and second and guard and resume else \
                 'ml_arm_sleep has no hook(TRUE)+arm_init_cpu or hook(FALSE) call behind hook != NULL'
        out.append(check('xnu.hook_calls', 'XNU ml_arm_sleep calls the hook for the boot core (then arm_init_cpu) and secondary cores',
                         bool(boot and second and guard and resume), detail))
    except ValueError as exc:
        out.append(check('xnu.hook_calls', 'XNU ml_arm_sleep calls the hook for the boot core (then arm_init_cpu) and secondary cores',
                         False, str(exc)))

    gate = re.search(r'if\s*\(\s*gSleepDisabledFlag\s*&&\s*arm64_platform_sleep_hook\s*!=\s*NULL\s*\)\s*\{', rd)
    if gate:
        end = block_end(rd, gate.end() - 1)
        block = rd[gate.start():end]
        ok = bool(re.search(r'PE_parse_boot_argn\s*\(\s*"platform-sleep"', block) and
                  re.search(r'platformSleep\s*==\s*1', block) and
                  re.search(r'gSleepDisabledFlag\s*=\s*0\s*;', block))
        detail = f'{ROOTDOMAIN}:{line_no(rd, gate.start())} lifts gSleepDisabledFlag only with platform-sleep=1' if ok else \
                 f'{ROOTDOMAIN}:{line_no(rd, gate.start())} block does not gate on platform-sleep=1'
    else:
        ok, detail = False, 'no gSleepDisabledFlag && arm64_platform_sleep_hook != NULL block'
    out.append(check('xnu.sleep_gate', 'XNU IOPMrootDomain lifts gSleepDisabledFlag only with platform-sleep=1 and hook != NULL',
                     ok, detail))

    try:
        sigp = re.search(r'\bbool\s+sheng_sigp_recover\s*\(\s*cpu_data_t\s*\*\s*\w+\s*\)\s*\{', common)
        counter = re.search(r'\bvolatile\s+uint32_t\s+sheng_sigp_recovered\s*;', common)
        a, b = function_span(common, 'cpu_signal_internal')
        calls = re.findall(r'\bsheng_sigp_recover\s*\(', common[a:b])
        ok = bool(sigp and counter and calls)
        detail = (f'{COMMON}:{line_no(common, sigp.start())} sheng_sigp_recover, '
                  f':{line_no(common, counter.start())} sheng_sigp_recovered, {len(calls)} call(s) in cpu_signal_internal') if ok else \
                 'sheng_sigp_recover or sheng_sigp_recovered missing from the applied cpu_common.c'
    except ValueError as exc:
        ok, detail = False, f'sheng_sigp_recover missing: {exc}'
    out.append(check('xnu.sigp_recover', 'XNU cpu_common.c defines sheng_sigp_recover and uses it in cpu_signal_internal',
                     ok, detail))

    try:
        a, b = function_span(common, 'ml_wait_for_cpu_signal_to_enable')
        body = common[a:b]
        hook = re.search(r'if\s*\(\s*arm64_platform_sleep_hook\s*!=\s*NULL\s*\)', body)
        ms = re.search(r'100\s*\*\s*NSEC_PER_MSEC', body)
        recover = re.search(r'\bsheng_sigp_recover\s*\(', body)
        ok = bool(hook and ms and recover)
        detail = (f'{COMMON}:{line_no(common, a + hook.start())} hook != NULL branch, 100 ms deadline, '
                  f':{line_no(common, a + recover.start())} sheng_sigp_recover') if ok else \
                 'ml_wait_for_cpu_signal_to_enable has no bounded hook branch calling sheng_sigp_recover'
    except ValueError as exc:
        ok, detail = False, str(exc)
    out.append(check('xnu.signal_wait', 'XNU ml_wait_for_cpu_signal_to_enable waits 100 ms then calls sheng_sigp_recover',
                     ok, detail))

    try:
        a, b = function_span(bsd, 'bsd_autoconf')
        body = bsd[a:b]
        call = re.search(r'\bnative_legacy_display_late_probe\s*\(\s*\)\s*;', body)
        guard = re.search(r'#if\s*\(\s*DEVELOPMENT\s*\|\|\s*DEBUG\s*\)\s*&&\s*defined\s*\(\s*XNU_NATIVE_LEGACY_DISPLAY\s*\)'
                          r'\s*&&\s*XNU_NATIVE_LEGACY_DISPLAY', body)
        ok = bool(call and guard)
        detail = (f'{BSD_INIT}:{line_no(bsd, a + call.start())} native_legacy_display_late_probe() under '
                  f'XNU_NATIVE_LEGACY_DISPLAY') if ok else \
                 'bsd_autoconf does not call native_legacy_display_late_probe under XNU_NATIVE_LEGACY_DISPLAY'
    except ValueError as exc:
        ok, detail = False, str(exc)
    out.append(check('xnu.late_probe', 'XNU bsd_autoconf calls native_legacy_display_late_probe under XNU_NATIVE_LEGACY_DISPLAY',
                     ok, detail))
    return out


def armcpu_checks(armcpu):
    """ArmCpu 13a27d4: the hook install gate and the board requirement."""
    path = armcpu / 'ArmCpu.cpp'
    text = path.read_text('utf-8', errors='replace')
    code = code_only(text)
    out = []

    weak = re.search(r'extern\s+"C"\s+void\s*\(\s*\*\s*arm64_platform_sleep_hook\s*\)\s*\(\s*boolean_t\s+\w+\s*\)'
                     r'\s*__attribute__\s*\(\s*\(\s*weak_import\s*\)\s*\)\s*;', code)
    gate = re.search(r'if\s*\(\s*sleep\s*==\s*1\s*&&\s*&arm64_platform_sleep_hook\s*&&\s*!skipGic\s*&&\s*'
                     r'psciConduit\s*\(\s*&gSleepHvc\s*\)\s*\)\s*\{', code)
    ok = False
    detail = 'no platform-sleep hook install gate in ArmCpu.cpp'
    if weak and gate:
        end = block_end(code, gate.end() - 1)
        block = code[gate.start():end]
        set_flag = re.search(r'gSleepEnabled\s*=\s*true\s*;', block)
        install = re.search(r'arm64_platform_sleep_hook\s*=\s*&armcpuPlatformSleep\s*;', block)
        ok = bool(set_flag and install)
        detail = (f'ArmCpu.cpp:{line_no(code, weak.start())} weak_import hook, '
                  f':{line_no(code, gate.start())} platform-sleep=1 && &hook && !skipGic && psciConduit -> '
                  f'gSleepEnabled=true and arm64_platform_sleep_hook=&armcpuPlatformSleep') if ok else \
                 f'ArmCpu.cpp:{line_no(code, gate.start())} gate does not set gSleepEnabled/hook'
    out.append(check('armcpu.hook_install',
                     'ArmCpu installs arm64_platform_sleep_hook only with platform-sleep=1, hook symbol, GIC and PSCI conduit',
                     ok, detail))

    try:
        a, b = function_span(code, 'armcpu_sleep_register')
        reg = code[a:b]
        refuses = re.search(r'if\s*\(\s*!gSleepEnabled\s*\)\s*\{\s*return\s+KERN_NOT_SUPPORTED\s*;', reg)
        stores = re.search(r'__atomic_store_n\s*\(\s*&gSleepBoard\s*,\s*board', reg)
        null = re.search(r'static\s+const\s+struct\s+armcpu_sleep_board\s*\*\s*volatile\s+gSleepBoard\s*=\s*nullptr\s*;', code)
        w, z = function_span(code, 'sleepBootWait')
        wait = code[w:z]
        board_null = re.search(r'board\s*!=\s*nullptr\s*\?\s*board->wake_spis\s*:\s*nullptr', wait)
        unarmed = re.search(r'if\s*\(\s*!armcpu_sleep_armed\s*\(\s*keep\s*\)\s*&&\s*wakeAt\s*==\s*ARMCPU_SLEEP_NEVER\s*\)\s*\{'
                            r'[^}]*st\.unarmed\s*=\s*st\.unarmed\s*\+\s*1\s*;[^}]*return\s*;', wait)
        ok = bool(refuses and stores and null and board_null and unarmed)
        detail = (f'ArmCpu.cpp:{line_no(code, a + refuses.start())} armcpu_sleep_register refuses without gSleepEnabled, '
                  f':{line_no(code, null.start())} gSleepBoard = nullptr, '
                  f':{line_no(code, w + unarmed.start())} no board -> keep all zero -> st.unarmed++ and return at once') if ok else \
                 'ArmCpu register/board-less wait logic not found'
    except ValueError as exc:
        ok, detail = False, str(exc)
    out.append(check('armcpu.board_required',
                     'ArmCpu sleepBootWait returns unarmed with no registered board (gSleepBoard == nullptr)', ok, detail))
    return out


def device_checks(device, profile):
    """Board side: the wake board, the late probe and the build/boot gates."""
    out = []
    board = tomllib.loads((device / 'board.toml').read_text('utf-8'))
    os_name = getattr(xnu, profile)
    override = board['os_overrides'][os_name]
    removed = set(override.get('remove', []))

    sleep = (device / 'package/ShengSleep.cpp').read_text('utf-8', errors='replace')
    sleep_code = code_only(sleep)
    probe = re.search(r'extern\s+"C"\s+void\s+sheng_sleep_probe\s*\(\s*void\s*\)\s*\{', sleep_code)
    gate = re.search(r'PE_parse_boot_argn\s*\(\s*"platform-sleep"\s*,\s*&enabled\s*,\s*sizeof\s+enabled\s*\)\s*\|\|'
                     r'\s*enabled\s*!=\s*1', sleep_code)
    reg = re.search(r'rc\s*=\s*armcpu_sleep_register\s*\(\s*board\s*\)\s*;', sleep_code)
    both = re.search(r'const\s+armcpu_sleep_board\s+gBoard\s*=\s*\{[^}]*kWakeSpis\b', sleep_code)
    power_only = re.search(r'const\s+armcpu_sleep_board\s+gBoardNoLid\s*=\s*\{[^}]*kWakeSpisPowerOnly\b', sleep_code)
    ok = bool(probe and gate and reg and both and power_only)
    detail = (f'package/ShengSleep.cpp:{line_no(sleep_code, probe.start())} sheng_sleep_probe gated by platform-sleep=1, '
              f':{line_no(sleep_code, reg.start())} armcpu_sleep_register(board), gBoard and gBoardNoLid') if ok else \
             'ShengSleep.cpp lacks the probe gate, armcpu_sleep_register call or both wake boards'
    out.append(check('board.sleep_probe',
                     'ShengSleep sheng_sleep_probe registers a wake board via armcpu_sleep_register after platform-sleep=1',
                     ok, detail))

    late_path = device / 'package/LegacyDisplayProbe.cpp'
    late = code_only(late_path.read_text('utf-8', errors='replace'))
    try:
        a, b = function_span(late, 'native_legacy_display_late_probe')
        body = late[a:b]
        names = ['sheng_backlight_probe', 'sheng_keyboard_probe', 'sheng_sleep_probe', 'native_hid_input_probe']
        found = {n: re.search(rf'\b{n}\s*\(', body) for n in names}
        ok = all(found.values())
        detail = (f'package/LegacyDisplayProbe.cpp:{line_no(late, a)} late probe calls '
                  + ', '.join(f'{n} :{line_no(late, a + found[n].start())}' for n in names if found[n])) if ok else \
                 'late probe does not call ' + ', '.join(n for n in names if not found[n])
    except ValueError as exc:
        ok, detail = False, str(exc)
    out.append(check('board.late_probe',
                     'native_legacy_display_late_probe starts sheng_sleep_probe, sheng_keyboard_probe, '
                     'sheng_backlight_probe and native_hid_input_probe', ok, detail))

    defconfig = board['package']['defconfig'][os_name]
    config_text = (device / 'configs' / defconfig).read_text('utf-8', errors='replace')
    archives = override['kernel'].get('archives', board['kernel']['archives'])
    components = override['components']['include']
    build = (device / 'scripts/build-nuwa-legacy-display-27.py').read_text('utf-8', errors='replace')
    options_ok = all(re.findall(rf'^(?:#\s*)?CONFIG_{o}(?:=| )(.+)$', config_text, re.M) == ['y']
                     for o in ('XNU_BUILD_ARCHIVES', 'XNU_NATIVE_LEGACY_DISPLAY'))
    archive_ok = any(entry == 'build-nuwa-legacy-display-27.py' or entry.startswith('build-nuwa-legacy-display-27.py ')
                     for entry in archives)
    probes = ('ShengSleep.cpp', 'LegacyDisplayProbe.cpp', 'ButtonProbe.cpp', 'BacklightProbe.cpp',
              'HidInputProbe.cpp', 'NativeHidInput.cpp')
    built = {name: (name in build) for name in probes}
    keyboard_built = 'KeyboardProbe.cpp' in build
    ok = bool(options_ok and archive_ok and 'ArmCpu' in components and all(built.values()))
    detail = (f'configs/{defconfig}: CONFIG_XNU_BUILD_ARCHIVES=y CONFIG_XNU_NATIVE_LEGACY_DISPLAY=y; '
              f'archives include build-nuwa-legacy-display-27.py; components include ArmCpu; '
              f'built: {", ".join(n for n in probes if built[n])}'
              + ('' if keyboard_built else '; KeyboardProbe.cpp not compiled (nuwa has no keyboard cover)')) if ok else \
             f'config/archive/build selection incomplete: options={options_ok} archive={archive_ok} ' \
             f'components={"ArmCpu" in components} built={built}'
    out.append(check('config.legacy_display',
                     'defconfig enables CONFIG_XNU_NATIVE_LEGACY_DISPLAY and the archive builds the late probe and sleep probes',
                     ok, detail))

    args = override.get('payload', {}).get('kernel_args', board['payload']['kernel_args'])
    argset = {a.partition('=')[0]: a.partition('=')[2] for a in args}
    adt_sleep = board['adt']['defaults']['u32'].get('sleep-disabled')
    builtin = (device / 'package/BootWatchdogPolicy.c').read_text('utf-8', errors='replace')
    builtin_args = ' '.join(re.findall(r'PE_builtin_boot_args\[\]\s*=\s*"([^"]*)"', builtin))
    hid = 'offline-hid-input=1' in builtin_args
    sleep_boot_ok = (argset.get('platform-sleep') == '1') if os_name == 'ios-18.6.2-22G100' else (argset.get('platform-sleep') in (None, '0', '1'))
    ok = (sleep_boot_ok and argset.get('buttons') == '1' and argset.get('backlight') == '2' and
          adt_sleep == 1 and 'adt.defaults.u32.sleep-disabled' not in removed and hid)
    detail = (f'{os_name} kernel_args: platform-sleep=1, buttons=1, backlight=2; ADT defaults sleep-disabled=1; '
              f'PE_builtin_boot_args: offline-hid-input=1') if ok else \
             f'board gate incomplete: kernel_args={ {k: argset.get(k) for k in ("platform-sleep", "buttons", "backlight")} } ' \
             f'adt sleep-disabled={adt_sleep} removed={"adt.defaults.u32.sleep-disabled" in removed} hid_builtin={hid}'
    out.append(check('board.boot_args',
                     'board kernel args set platform-sleep=1, buttons=1, backlight=2; ADT sleep-disabled=1; builtin offline-hid-input=1',
                     ok, detail))

    # At least one wake source must be armed by the board this build selects.
    button = code_only((device / 'package/ButtonProbe.cpp').read_text('utf-8', errors='replace'))
    keyb = code_only((device / 'package/KeyboardProbe.cpp').read_text('utf-8', errors='replace'))
    lid_armed = re.search(r'lidArmed\s*\(\s*\)\s*\{[^}]*native_keyboard_stats\s*\[\s*0\s*\]\s*>=\s*5', sleep_code)
    power_armed = re.search(r'powerArmed\s*\(\s*\)\s*\{[^}]*native_buttons_stats\s*\[\s*0\s*\]\s*==\s*3[^}]*'
                            r'sheng_buttons_sleep_check', sleep_code)
    buttons_armed = re.search(r'native_buttons_stats\s*\[\s*0\s*\]\s*=\s*3\s*;', button)
    buttons_check = re.search(r'sheng_buttons_sleep_check\s*\(\s*void\s*\)\s*\{[^}]*native_buttons_stats\s*\[\s*0\s*\]\s*!=\s*3', button)
    key_stage = re.search(r'stage\s*\(\s*5\s*\)\s*;', keyb)
    lid_why = []
    if not keyboard_built:
        lid_why.append('KeyboardProbe.cpp not compiled')
    if argset.get('keyboard') != '1':
        lid_why.append('no keyboard=1')
    if not key_stage:
        lid_why.append('no keyboard stage 5')
    if not lid_armed:
        lid_why.append('no lidArmed()')
    lid_possible = not lid_why
    power_ok = bool(buttons_armed and buttons_check and power_armed and argset.get('buttons') == '1')
    chosen = 'gBoard' if lid_possible else 'gBoardNoLid'
    ok = bool(power_ok and (both if chosen == 'gBoard' else power_only))
    detail = (f'power wake: ButtonProbe.cpp:{line_no(button, buttons_armed.start())} stats[0]=3, '
              f':{line_no(button, buttons_check.start())} sheng_buttons_sleep_check; '
              f'lid wake: {"available" if lid_possible else "not available (" + ", ".join(lid_why) + ")"}; '
              f'selected board {chosen}')
    out.append(check('board.wake_source',
                     'the board this build selects has a built wake source (power key, plus lid only when the lid probe is built)',
                     ok, detail))
    return out


def blanker_controls():
    """Direct controls for code_only(): explicit #if 0 branches and pseudo-directives in comments."""
    cases = [
        ('nested #if 0 and #else', '#if 0\nA\n#if 1\nB\n#endif\nC\n#else\nD\n#endif\nE\n', 'DE'),
        ('#if 0/#elif', '#if 0\nA\n#elif FOO\nB\n#endif\nC\n', 'BC'),
        ('#if 0/#elif 0', '#if 0\nA\n#elif 0\nB\n#endif\nC\n', 'C'),
        ('enabled condition kept', '#if defined(__arm64__)\nA\n#endif\nB\n', 'AB'),
        ('#if 0 in a block comment', '/* #if 0 */\nA\n', 'A'),
        ('#if 0 in a line comment', '// #if 0\nA\n', 'A'),
    ]
    for label, source, expected in cases:
        kept = ''.join(ch for ch in code_only(source) if ch in 'ABCDE')
        require(kept == expected, f'code_only {label}: expected {expected!r}, kept {kept!r}')
    try:
        code_only('#if 0\nA\n')
    except ValueError:
        pass
    else:
        raise ValueError('code_only accepted an unterminated #if 0')
    return ('blanker: nested #if 0/#else, #elif and #elif 0, enabled #if kept, comment pseudo-directives ignored, '
            'unterminated #if rejected')


def if0_controls(xnu_texts, checks_ref, device):
    """Explicit #if 0 branches must not count as live source (two controls on the reference)."""
    ref = {c['key']: c['ok'] for c in checks_ref}
    notes = []
    if ref.get('xnu.hook_defined'):
        cpu = xnu_texts[CPU]
        m = re.search(r'^void\s*\(\s*\*\s*arm64_platform_sleep_hook\s*\)\s*\(\s*boolean_t\s+\w+\s*\)\s*=\s*NULL\s*;[ \t]*$',
                      cpu, re.M)
        require(m, 'reference cpu.c hook definition not found for the #if 0 control')
        wrapped = cpu[:m.start()] + '#if 0\n' + m.group(0) + '\n#endif\n' + cpu[m.end():]
        items = {c['key']: c['ok'] for c in xnu_checks({**xnu_texts, CPU: wrapped})}
        require(not items['xnu.hook_defined'], '#if 0 hook definition is still counted as present')
        require(items['xnu.hook_calls'], '#if 0 around the definition hid the ml_arm_sleep calls')
        notes.append('#if 0 hook definition -> xnu.hook_defined MISS')
    if ref.get('board.sleep_probe'):
        sleep = (device / 'package/ShengSleep.cpp').read_text('utf-8', errors='replace')
        call = re.compile(r'^[^\n]*\brc\s*=\s*armcpu_sleep_register\s*\(\s*board\s*\)\s*;[^\n]*$', re.M)
        m = call.search(sleep)
        require(m, 'reference ShengSleep.cpp register call not found for the #if 0 control')
        wrapped = sleep[:m.start()] + '#if 0\n' + m.group(0) + '\n#endif\n' + sleep[m.end():]
        pattern = r'\brc\s*=\s*armcpu_sleep_register\s*\(\s*board\s*\)\s*;'
        require(re.search(pattern, code_only(sleep)), 'reference ShengSleep.cpp register call not matched')
        require(not re.search(pattern, code_only(wrapped)), '#if 0 register call is still counted as present')
        notes.append('#if 0 ShengSleep register call -> board.sleep_probe MISS')
    return notes


def append_control(args, work, providers, ref_lines, tmp):
    """Appending the raw provider patches to the D93AP series must not apply."""
    names = sorted(providers, key=lambda name: ref_lines.get(name, 0))
    probe = tmp / 'append-probe'
    for rel in XNU_FILES:
        dst = probe / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes((work / rel).read_bytes())
    env = dict(ENV, GIT_CEILING_DIRECTORIES=str(probe.parent))
    patches = [str(args.device / PATCH_DIR / name) for name in names]
    r = subprocess.run(['git', 'apply', '--check', '--whitespace=nowarn',
                        *['--include=' + rel for rel in sorted(XNU_FILES)], *patches],
                       cwd=probe, env=env, capture_output=True, text=True)
    msg = (r.stderr or r.stdout).strip()
    require(r.returncode != 0, 'raw provider patches appended cleanly to the ' + TARGET + 'AP tree')
    require('bsd_init.c:796' in msg or 'cpu_common.c:395' in msg,
            'appended raw provider patches failed for an unexpected reason: ' + msg[:200])
    return (f'appending {", ".join(names)} raw to the {TARGET}AP tree is rejected: {msg.splitlines()[0]}')


def dtb_check(dt, root):
    require(root.strings('compatible') == ['xiaomi,nuwa', 'qcom,sm8550'], 'not a nuwa hardware DTB')
    cpus, = [n for n in root.children if n.name == 'cpus']
    nodes = [n for n in cpus.children if n.enabled()]
    ok_cpus = (len(nodes) == 8 and all(n.strings('device_type') == ['cpu'] for n in nodes))
    regs = [dt.registers(n)[0][0] for n in nodes]
    kinds = [n.strings('unixnu,cluster-type') for n in nodes]
    ok_cpus = ok_cpus and regs == [i << 8 for i in range(8)] and kinds == [[c] for c in 'EEEPPPPP']
    psci, = [n for n in root.children if n.name == 'psci']
    method = psci.strings('method')
    ok_psci = psci.strings('compatible') == ['arm,psci-1.0'] and method in (['smc'], ['hvc'])
    soc, = [n for n in root.children if n.name == 'soc']
    gic = [n for n in soc.children if 'arm,gic-v3' in n.strings('compatible')]
    ok_gic = len(gic) == 1 and bool(dt.registers(gic[0]))
    ok = ok_cpus and ok_psci and ok_gic
    detail = (f'xiaomi,nuwa/qcom,sm8550, 8 CPUs 3E/5P reg 0x000..0x700, /psci arm,psci-1.0 method {method[0]}, GICv3 node')
    return check('dtb.board', 'hardware DTB: xiaomi,nuwa/qcom,sm8550, 8 CPUs 3E/5P, PSCI 1.0 smc/hvc, GICv3', ok, detail)


def series_info(device, profile):
    patches = xnu._series(device, profile)
    path = (device / PATCH_DIR / 'series') if profile == 'D64' else \
           (device / 'os-profiles' / xnu.D93 / 'patches/xnu/series')
    where = {}
    for n, line in enumerate(path.read_text('utf-8').splitlines(), 1):
        entry = line.strip()
        if entry and not entry.startswith('#'):
            where[entry.split('/')[-1]] = n
    return path, patches, [where.get(p.name) for p in patches]


def patch_providers(device):
    hits = {key: [] for key in PATCH_MARKERS}
    for patch in sorted((device / PATCH_DIR).glob('*.patch')):
        text = patch.read_text('utf-8', errors='replace')
        for key, patterns in PATCH_MARKERS.items():
            if all(re.search(pattern, text, re.M) for pattern in patterns):
                hits[key].append(patch.name)
    return hits


def patch_files(patch):
    text = patch.read_text('utf-8', errors='replace')
    return sorted(set(re.findall(r'^\+\+\+ b/(\S+)', text, re.M)))


def probe_patch(work, patch, rels):
    env = dict(ENV, GIT_CEILING_DIRECTORIES=str(work.parent))
    out = []
    for rel in rels:
        if not (work / rel).is_file():
            out.append((rel, 'missing', 'not present in the applied tree'))
            continue
        r = subprocess.run(['git', 'apply', '--check', '--whitespace=nowarn', '--include=' + rel, str(patch)],
                           cwd=work, env=env, capture_output=True, text=True)
        msg = (r.stderr or r.stdout).strip().splitlines()
        out.append((rel, 'ok' if r.returncode == 0 else 'fail', msg[0] if msg else ''))
    return out


def provider_whatif(work, sleep_patch, provider_patch, rels):
    """Apply only the provider's hunk for the failing files, then re-check the sleep patch."""
    result = []
    with tempfile.TemporaryDirectory(prefix='nuwa-startup-probe-') as td:
        probe = Path(td).resolve()
        for rel in rels:
            dst = probe / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes((work / rel).read_bytes())
        env = dict(ENV, GIT_CEILING_DIRECTORIES=str(probe.parent))
        for rel in rels:
            r1 = subprocess.run(['git', 'apply', '--whitespace=nowarn', '--include=' + rel, str(provider_patch)],
                                cwd=probe, env=env, capture_output=True, text=True)
            if r1.returncode != 0:
                msg = (r1.stderr or r1.stdout).strip().splitlines()
                result.append((rel, 'provider-fail', msg[0] if msg else ''))
                continue
            r2 = subprocess.run(['git', 'apply', '--check', '--whitespace=nowarn', '--include=' + rel, str(sleep_patch)],
                                cwd=probe, env=env, capture_output=True, text=True)
            msg = (r2.stderr or r2.stdout).strip().splitlines()
            result.append((rel, 'ok' if r2.returncode == 0 else 'still-fail', msg[0] if msg else ''))
    return result


HARNESS = r'''
#include <stdio.h>
#include <stdint.h>
#include "ArmCpuSleep.h"
#include "ShengSleep.h"

int main(void)
{
    uint32_t saved[ARMCPU_SLEEP_SPI_WORDS] = {0}, keep[ARMCPU_SLEEP_SPI_WORDS];
    const uint32_t lid = SHENG_SLEEP_LID_INTID, power = SHENG_SLEEP_POWER_INTID;
    saved[lid / 32] |= 1u << (lid % 32);
    saved[power / 32] |= 1u << (power % 32);
    armcpu_sleep_keep(saved, NULL, 0, keep);
    printf("intids lid=%u power=%u\n", lid, power);
    printf("no_board armed=%d\n", armcpu_sleep_armed(keep));
    const uint32_t both[] = {lid, power};
    armcpu_sleep_keep(saved, both, 2, keep);
    printf("lid_power armed=%d lid=%u power=%u\n", armcpu_sleep_armed(keep),
           (keep[lid / 32] >> (lid % 32)) & 1u, (keep[power / 32] >> (power % 32)) & 1u);
    const uint32_t pwr[] = {power};
    armcpu_sleep_keep(saved, pwr, 1, keep);
    printf("power_only armed=%d lid=%u power=%u\n", armcpu_sleep_armed(keep),
           (keep[lid / 32] >> (lid % 32)) & 1u, (keep[power / 32] >> (power % 32)) & 1u);
    printf("decide source=%d timer=%d none=%d\n",
           armcpu_sleep_decide(power, 1, ARMCPU_SLEEP_NO_TIMER),
           armcpu_sleep_decide(30, 0, 30),
           armcpu_sleep_decide(30, 0, ARMCPU_SLEEP_NO_TIMER));
    struct armcpu_sleep_storm storm = {0, 0, 0};
    int stormed = 0;
    for (uint32_t i = 0; i < ARMCPU_SLEEP_STORM_LIMIT; ++i) stormed = armcpu_sleep_storm(&storm, 240, i, 1000);
    printf("storm storm=%d deep_no_reset=%u deep_tick_blocked=%u\n", stormed,
           armcpu_sleep_deep_state(0x41000044u, 0u, 0, 0),
           armcpu_sleep_deep_state(0x41000044u, 0x1000u, 1, 0));
    return 0;
}
'''


def run_harness(cc, armcpu, device):
    work = Path(tempfile.mkdtemp(prefix='nuwa-startup-harness-'))
    try:
        src = work / 'startup_sleep_host.c'
        exe = work / ('startup_sleep_host' + ('.exe' if os.name == 'nt' else ''))
        src.write_text(HARNESS, encoding='ascii')
        cmd = [cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(armcpu), '-I', str(device / 'package'),
               str(src), '-o', str(exe)]
        r = subprocess.run(cmd, cwd=work, capture_output=True, text=True)
        require(r.returncode == 0, f'ArmCpuSleep host harness compile failed: {r.stderr.strip()}')
        r = subprocess.run([str(exe)], cwd=work, capture_output=True, text=True, timeout=30)
        require(r.returncode == 0, f'ArmCpuSleep host harness failed: {r.stderr.strip()}')
        lines = [l.strip() for l in r.stdout.splitlines() if l.strip()]
        values = {}
        for line in lines:
            head, _, rest = line.partition(' ')
            values[head] = dict(kv.split('=', 1) for kv in rest.split()) if rest else {}
        expected = {
            'no_board': {'armed': '0'},
            'lid_power': {'armed': '1', 'lid': '1', 'power': '1'},
            'power_only': {'armed': '1', 'lid': '0', 'power': '1'},
            'decide': {'source': '1', 'timer': '2', 'none': '0'},
            'storm': {'storm': '1', 'deep_no_reset': '0', 'deep_tick_blocked': '0'},
        }
        for key, want in expected.items():
            require(values.get(key) == want, f'host harness {key}: expected {want}, got {values.get(key)}')
        return lines
    finally:
        shutil.rmtree(work, ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                     allow_abbrev=False)
    for name in ('xnu', 'armcpu', 'unixnu', 'dtb'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--device', type=Path, default=xnu.DEVICE, help='nuwa board sources (default: this checkout)')
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    parser.add_argument('--require-ready', action='store_true',
                        help='exit 1 unless the D93AP startup/sleep chain is complete in these sources')
    args = parser.parse_args()
    for name in ('xnu', 'armcpu', 'unixnu', 'dtb', 'device'):
        setattr(args, name, getattr(args, name).expanduser().resolve())
    require((args.xnu / '.git').exists(), f'--xnu: not a git checkout: {args.xnu}')
    need_file(args.armcpu / 'ArmCpu.cpp', '--armcpu')
    need_file(args.armcpu / 'ArmCpuSleep.h', '--armcpu')
    need_file(args.unixnu / 'scripts/unixnu/devicetree.py', '--unixnu')
    need_file(args.device / 'board.toml', '--device')
    need_file(args.dtb, '--dtb')
    cc = shutil.which(args.cc)
    require(cc, f'--cc: executable not found: {args.cc}')

    scripts = (args.unixnu / 'scripts').resolve()
    sys.path.insert(0, str(scripts))
    from unixnu import devicetree as dt
    require(Path(dt.__file__).resolve().parent == scripts / 'unixnu', 'wrong UniXNU tree')
    root = dt.read_fdt(args.dtb.read_bytes())

    print('D93AP startup and platform-sleep dependency report '
          '(host sources only; not a target build, boot, sleep or device test)')
    print('inputs:')
    for label, path in (('xnu', args.xnu), ('armcpu', args.armcpu), ('unixnu', args.unixnu), ('device', args.device)):
        rev = git_head(path)
        print(f'  {label:<8} {path}' + (f' @ {rev}' if rev else ''))
    print(f'  {"dtb":<8} {args.dtb} ({args.dtb.stat().st_size} bytes)')

    series = {}
    for profile in PROFILES:
        path, patches, lines = series_info(args.device, profile)
        series[profile] = (path, patches, lines)
    print(f'  {"series":<8} ' + '; '.join(f'{p}AP {len(series[p][1])} patches ({series[p][0]})' for p in PROFILES))

    checks = {}
    works = {}
    texts_by_profile = {}
    applied_counts = {}
    tmp = Path(tempfile.mkdtemp(prefix='nuwa-startup-'))
    try:
        for profile in PROFILES:
            work = tmp / f'xnu-{profile}'
            work.mkdir()
            # Only the four checked translation units are materialised, so a
            # future series that also carries unrelated files (for example
            # libkern/c++) is still judged by the sources these checks read.
            count, applied = xnu.apply_series(args.xnu, args.device, profile, work, XNU_FILES, full=False)
            require(count == len(series[profile][1]), f'{profile}: series count changed while applying')
            applied_counts[profile] = (len(applied), count)
            works[profile] = work
            texts = {rel: (work / rel).read_text('utf-8', errors='replace') for rel in XNU_FILES}
            texts_by_profile[profile] = texts
            checks[profile] = xnu_checks(texts)
        common_checks = [*armcpu_checks(args.armcpu), dtb_check(dt, root)]
        for profile in PROFILES:
            checks[profile] += common_checks + device_checks(args.device, profile)
        harness = run_harness(cc, args.armcpu, args.device)
        self_notes = [blanker_controls(),
                      *if0_controls(texts_by_profile[REFERENCE], checks[REFERENCE], args.device)]

        providers = patch_providers(args.device)
        target_series = {p.name for p in series[TARGET][1]}
        target_lines = dict(zip([p.name for p in series[TARGET][1]], series[TARGET][2]))
        ref_lines = dict(zip([p.name for p in series[REFERENCE][1]], series[REFERENCE][2]))
        missing = [c for c in checks[TARGET] if not c['ok']]
        missing_providers = sorted({name for c in missing for name in providers.get(c['key'], [])
                                    if name not in target_series})
        append_note = append_control(args, works[TARGET], missing_providers, ref_lines, tmp) \
            if missing_providers else None

        print(f'\n{TARGET}AP dependency checks ({len(checks[TARGET]) - len(missing)}/{len(checks[TARGET])} present; '
              + ', '.join(f'{p}AP applied {applied_counts[p][0]}/{applied_counts[p][1]} series patches to the checked files'
                          for p in PROFILES) + '):')
        for c in checks[TARGET]:
            print(f'  [{" ok " if c["ok"] else "MISS"}] {c["label"]}')
            print(f'         {c["detail"]}')

        print('\ncontrol relationships (applied sources):')
        status = {c['key']: c['ok'] for c in checks[TARGET]}

        def tag(*keys):
            return '/'.join('present' if status.get(k) else 'MISSING' for k in keys)

        print(f'  bsd_autoconf -> native_legacy_display_late_probe [{tag("xnu.late_probe")}] -> '
              f'sheng_sleep_probe [{tag("board.sleep_probe")}] -> armcpu_sleep_register -> gSleepBoard '
              f'[{tag("armcpu.board_required")}] -> sleepBootWait -> wake board [{tag("board.wake_source")}]')
        print(f'  ml_arm_sleep -> arm64_platform_sleep_hook [{tag("xnu.hook_defined", "xnu.hook_calls")}] -> '
              f'armcpuPlatformSleep / sleepCoreOff; gSleepDisabledFlag lifted only with platform-sleep=1 && hook != NULL '
              f'[{tag("xnu.sleep_gate")}]')
        print(f'  ml_wait_for_cpu_signal_to_enable -> 100 ms -> sheng_sigp_recover '
              f'[{tag("xnu.signal_wait", "xnu.sigp_recover")}]')
        print(f'  hook install: platform-sleep=1 && &arm64_platform_sleep_hook && !skipGic && psciConduit '
              f'[{tag("armcpu.hook_install")}]; DTB PSCI + GICv3 [{tag("dtb.board")}]')
        print('  pointer-only: ArmCpu sets gSleepEnabled and installs arm64_platform_sleep_hook; with no board '
              'registered gSleepBoard stays nullptr, keep is all zero and sleepBootWait returns at once (unarmed).')
        print(f'  ArmCpuSleep host harness (ArmCpuSleep.h + ShengSleep.h, {args.cc}): ' + '; '.join(harness))
        print('  self-checks: ' + '; '.join(self_notes))

        if missing:
            print(f'\ngaps ({TARGET}AP):')
            print(f'  note: each patch is probed file by file with git apply --check --include=<file> on the applied '
                  f'{TARGET}AP tree; a matching file does not mean the raw patch can be appended to the {TARGET}AP series.')
            if append_note:
                print(f'  append control: {append_note}')
            by_patch = {}
            for c in missing:
                found = [name for name in providers.get(c['key'], []) if name not in target_series]
                if not found:
                    print(f'  - {c["key"]}: no provider patch outside the {TARGET}AP series in {PATCH_DIR}')
                    continue
                for name in found:
                    by_patch.setdefault(name, []).append(c['key'])
            for name, keys in sorted(by_patch.items(), key=lambda kv: ref_lines.get(kv[0]) or 0):
                patch = args.device / PATCH_DIR / name
                where = f'{REFERENCE} series line {ref_lines[name]}' if name in ref_lines else \
                        (f'{TARGET} series line {target_lines[name]}' if name in target_lines else 'not in either series')
                print(f'  - {name} ({where}) is not in the {TARGET}AP series; it provides {", ".join(keys)}')
                all_files = patch_files(patch)
                files = sorted(set(all_files) & XNU_FILES)
                listed = ', '.join(all_files) if len(all_files) <= 8 else f'{len(all_files)} files'
                print(f'    touches: {listed} (checked here: {", ".join(files) or "none"})')
                if 'xnu.hook_defined' in keys:
                    also = [k for k in PATCH_MARKERS if k in keys and k != 'xnu.hook_defined']
                    print(f'    not a standalone callback: the same patch also provides {", ".join(also)} '
                          '(rootDomain sleep gate and signal recovery are coupled to the hook)')
                if not files:
                    print(f'    no checked XNU file is touched, so it cannot supply {", ".join(keys)}')
                    continue
                probe = probe_patch(works[TARGET], patch, files)
                print('    per-file apply probe on the applied ' + TARGET + 'AP tree: ' + '; '.join(
                    f'{rel}: {state}' + (f' ({msg})' if msg else '') for rel, state, msg in probe))
                failed = [rel for rel, state, _ in probe if state == 'fail']
                if not failed:
                    continue
                candidates = sorted({cand for key in PATCH_MARKERS for cand in providers.get(key, [])
                                     if cand != name and cand not in target_series
                                     and set(patch_files(args.device / PATCH_DIR / cand)) & set(failed)})
                for cand in candidates:
                    whatif = provider_whatif(works[TARGET], patch, args.device / PATCH_DIR / cand, failed)
                    line = f'{REFERENCE} series line {ref_lines[cand]}' if cand in ref_lines else 'not in the reference series'
                    print(f'    with {cand} ({line}) for {", ".join(failed)} only: ' + '; '.join(
                        f'{rel}: {state}' + (f' ({msg})' if msg else '') for rel, state, msg in whatif))

        print(f'\nreference {REFERENCE}AP: '
              f'{"READY" if all(c["ok"] for c in checks[REFERENCE]) else "NOT READY"} '
              f'({sum(c["ok"] for c in checks[REFERENCE])}/{len(checks[REFERENCE])} links)')
        for c in checks[REFERENCE]:
            if not c['ok']:
                print(f'  reference missing: {c["key"]}: {c["detail"]}')
        ready = not missing and all(c['ok'] for c in checks[REFERENCE])
        print(f'target {TARGET}AP: {"READY" if ready else "NOT READY"} '
              f'({len(checks[TARGET]) - len(missing)}/{len(checks[TARGET])} links; {len(missing)} missing)')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if args.require_ready and not ready:
        print(f'--require-ready: {TARGET}AP startup/sleep dependency chain is not ready', file=sys.stderr)
        return 1
    if args.require_ready:
        print(f'--require-ready: {TARGET}AP startup/sleep dependency chain is ready')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, ImportError, subprocess.SubprocessError) as exc:
        print(f'startup dependency check: {exc}', file=sys.stderr)
        sys.exit(2)
