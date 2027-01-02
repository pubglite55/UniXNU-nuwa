#!/usr/bin/env python3
"""Fast local pre-push gate for UniXNU-nuwa (D93AP preflight and historical reference checks).

Checks:
  1. board.toml / feeds.toml / firmware manifests / HAL plist sanity (kernel_args < 1000 B, text_fixups, ADT audio/haptics)
  2. Patch stack stat & syntax validation (unixnu-patches/*.patch, patches/xnu-11417/*.patch)
  3. Python scripts syntax (`py_compile`) + AST undefined-name & CI-pitfall scanner
  3a. CPU page verifier unit tests; both XNU modes from a pinned checkout when available
  4. Device tree compilation (`dtc` on dts/nuwa.dts, when dtc + sm8550 feed exist)
  5. Host C/C++ unit tests (thermal, haptics, battery, USB hotplug, anisetted HTTP, wifi_scan, TouchBoard, AudioI2cDiag, audio DSP/fault)
  6. Cross-archive symbol hygiene, package/ source references, and XNU printf/IOLog specifier limit (<= 32)
  7. Porting record check (`porting-record.py check`)
"""
import argparse
import ast
import builtins
import json
import os
from pathlib import Path
import plistlib
import py_compile
import re
import shutil
import subprocess
import sys
import tempfile
import time
import tomllib

DEVICE = Path(__file__).resolve().parents[1]
DEFAULT_UNIXNU = DEVICE.parent / 'UniXNU-upstream'


class CheckFailure(RuntimeError):
    pass


def step(title):
    print(f'\n==> {title}')


def run_cmd(cmd, cwd=None, capture=True):
    res = subprocess.run(cmd, cwd=cwd, text=True, capture_output=capture)
    if res.returncode != 0:
        out = ''
        if capture:
            out = (res.stdout or '') + (res.stderr or '')
        raise CheckFailure(f'Command failed ({res.returncode}): {" ".join(map(str, cmd))}\n{out[-3000:]}')
    return res.stdout if capture else ''


def check_configs():
    step('1. Configs, boot-args budget & firmware manifests')
    board = tomllib.loads((DEVICE / 'board.toml').read_text(encoding='utf-8'))
    tomllib.loads((DEVICE / 'feeds.toml').read_text(encoding='utf-8'))

    size_mib = board['payload'].get('size_mib', 0)
    if not isinstance(size_mib, int) or size_mib < 64 or size_mib > 185:
        raise CheckFailure(
            f'board.toml [payload].size_mib={size_mib} must be in 64..185 '
            '(boot_a/boot_b is 192 MiB and UEFI+header add ~3 MiB)'
        )

    kernel_args = board['payload']['kernel_args']
    cmdline = ' '.join(kernel_args)
    if len(cmdline) >= 1000:
        raise CheckFailure(f'board.toml kernel_args too long: {len(cmdline)} bytes (limit < 1000)')

    for extra in board['payload'].get('extra_entries', []):
        add_list = list(extra.get('add_args', extra.get('args', [])))
        drop = set(extra.get('drop_args', [])) | {a.split('=', 1)[0] for a in add_list}
        kept = [a for a in kernel_args if a not in drop and a.split('=', 1)[0] not in drop]
        merged = ' '.join(kept + add_list)
        if len(merged) >= 1000:
            raise CheckFailure(f'board.toml extra_entry {extra.get("id")} args too long: {len(merged)} B (limit < 1000)')

    first_lba = board.get('userdata', {}).get('first_lba', 0)
    if first_lba <= 0:
        raise CheckFailure(f'board.toml [userdata].first_lba invalid: {first_lba}')
    userdata = board.get('userdata', {})
    if (userdata.get('first_lba'), userdata.get('last_lba'), userdata.get('lba_bytes')) != (31946752, 61850618, 4096):
        raise CheckFailure('board.toml [userdata] must describe the 114.074 GiB unixnu partition 31946752..61850618 (4096 B LBAs)')
    runtime = board.get('payload', {}).get('runtime', {})
    if runtime.get('data_gib') != 100:
        raise CheckFailure(f'board.toml [payload.runtime].data_gib must be 100, got {runtime.get("data_gib")}')
    ios27_runtime = board.get('os_overrides', {}).get('ios-27.0.1-24A446', {}).get('payload', {}).get('runtime', {})
    if ios27_runtime.get('data_gib', 100) != 100:
        raise CheckFailure('ios-27.0.1-24A446 data_gib must also be 100')

    fixup_re = re.compile(r'^[A-Za-z0-9._-]+,[0-9a-fA-F]+,(?:[0-9a-fA-F]{8}|[0-9a-fA-F]{16}),(?:[0-9a-fA-F]{8}|[0-9a-fA-F]{16})$')
    ios18_fixups = board.get('os_overrides', {}).get('ios-18.6.2-22G100', {}).get('payload', {}).get('text_fixups', [])
    d93_fixups = board.get('os_overrides', {}).get('ios-18.6.2-22G100-d93ap', {}).get('payload', {}).get('text_fixups', [])
    for fx in list(board['payload'].get('text_fixups', [])) + list(ios18_fixups) + list(d93_fixups):
        if not fixup_re.fullmatch(fx):
            raise CheckFailure(f'Malformed text_fixup in board.toml: {fx!r}')
        if len(fx.split(',')[2]) != len(fx.split(',')[3]):
            raise CheckFailure(f'Mismatched text_fixup original/replacement lengths in board.toml: {fx!r}')

    for item in board['kernel'].get('archives', []):
        if item.startswith('device:'):
            rel = item.split(':', 1)[1].split()[0]
            if not (DEVICE / rel).is_file():
                raise CheckFailure(f'Missing device archive script in board.toml: {rel}')

    for mf in sorted((DEVICE / 'firmware').glob('*/manifest.json')):
        data = json.loads(mf.read_text(encoding='utf-8'))
        if not data.get('files'):
            raise CheckFailure(f'Empty firmware manifest: {mf}')
        for name, entry in data['files'].items():
            if not re.fullmatch(r'[0-9a-f]{64}', entry.get('sha256', '')) or entry.get('bytes', 0) <= 0:
                raise CheckFailure(f'Invalid manifest entry {name} in {mf}')

    adt_prod = board.get('adt', {}).get('product', {})
    if adt_prod.get('audio', {}).get('u32', {}).get('acoustic-id') != 8004:
        raise CheckFailure('board.toml must set [adt.product.audio.u32] acoustic-id = 8004 for nuwa D64AP audio')
    if adt_prod.get('haptics', {}).get('u32', {}).get('closed-loop') != 1:
        raise CheckFailure('board.toml must set [adt.product.haptics.u32] closed-loop = 1 for CoreHaptics/Actuator support')

    hal_plist_path = DEVICE / 'hal/Info.plist'
    hal_src_path = DEVICE / 'hal/ShengAudioPlugIn.c'
    if not hal_plist_path.is_file() or not hal_src_path.is_file():
        raise CheckFailure('Missing hal/Info.plist or hal/ShengAudioPlugIn.c')
    hal_plist = plistlib.loads(hal_plist_path.read_bytes())
    hal_src = hal_src_path.read_text(encoding='utf-8')
    factories = hal_plist.get('CFPlugInFactories', {})
    if len(factories) != 1:
        raise CheckFailure('hal/Info.plist must declare exactly one CFPlugInFactories entry')
    fac_uuid, fac_sym = next(iter(factories.items()))
    if hal_plist.get('CFPlugInTypes', {}).get('443ABAB8-E7B3-491A-B985-BEB9187030DB') != [fac_uuid]:
        raise CheckFailure('hal/Info.plist CFPlugInTypes does not reference CFPlugInFactories UUID')
    if f'void *{fac_sym}(' not in hal_src:
        raise CheckFailure(f'hal/ShengAudioPlugIn.c missing factory function {fac_sym}')
    if '#include <CoreAudio/AudioServerPlugIn.h>' not in hal_src:
        raise CheckFailure('hal/ShengAudioPlugIn.c must include official <CoreAudio/AudioServerPlugIn.h>')
    if 'kAudioDeviceTransportTypeBuiltIn' not in hal_src or '"Speaker"' not in hal_src or '"DigitalMic"' not in hal_src or '"Actuator"' not in hal_src:
        raise CheckFailure('hal/ShengAudioPlugIn.c must expose BuiltIn Speaker, DigitalMic, and Actuator devices')
    for bad_sel in ('kAudioDevicePropertyDataSource', 'kAudioDevicePropertyDataSources', 'kAudioDevicePropertyDataSourceNameForIDCFString'):
        if re.search(rf'\b{bad_sel}\b', hal_src):
            raise CheckFailure(f'hal/ShengAudioPlugIn.c uses {bad_sel} which is undeclared under iOS SDK; use local kSheng* FourCC enum')
    audio_svc_src = (DEVICE / 'package/ShengAudioService.cpp').read_text(encoding='utf-8')
    if 'AHSFirmwareReadyNotifier' not in audio_svc_src:
        raise CheckFailure('package/ShengAudioService.cpp must publish AHSFirmwareReadyNotifier for AudioToolbox HapticServerManager')

    print(f'  OK: D64AP reference kernel_args={len(cmdline)}/1000 B, {len(ios18_fixups)} reference text_fixups, manifests & HAL plist valid')


def check_patches():
    step('2. Patch stack stat validation (unixnu-patches + patches/xnu-11417)')
    patches = []
    patches.extend(sorted((DEVICE / 'unixnu-patches').glob('*.patch')))
    for sub in ('xnuprelink', 'nativemetal', 'adrenometal', 'gopframebuffer', 'adreno740', 'ramblock', 'armcpu'):
        patches.extend(sorted((DEVICE / 'patches' / sub).glob('*.patch')))
    series = DEVICE / 'patches/xnu-11417/series'
    if series.is_file():
        for raw in series.read_text(encoding='utf-8').splitlines():
            name = raw.split('#', 1)[0].strip()
            if not name:
                continue
            p = DEVICE / 'patches/xnu-11417' / name
            if not p.is_file():
                raise CheckFailure(f'Missing patch listed in patches/xnu-11417/series: {name}')
            patches.append(p)
    for idx, p in enumerate(patches, 1):
        res = subprocess.run(['git', 'apply', '--stat', str(p)], cwd=DEVICE, text=True, capture_output=True)
        if res.returncode != 0:
            raise CheckFailure(f'Patch {idx:02d} failed git apply --stat: {p.relative_to(DEVICE)}\n{res.stdout}{res.stderr}')
    res = subprocess.run(['git', '-C', str(DEVICE), 'diff', '--check'], text=True, capture_output=True)
    if res.returncode != 0:
        raise CheckFailure(f'git diff --check failed:\n{res.stdout}{res.stderr}')
    shengufs = DEVICE / 'drivers/ShengUfs'
    shengufs_patches = sorted((DEVICE / 'patches/shengufs').glob('*.patch'))
    if (shengufs / 'RootLayout.h').is_file():
        for p in shengufs_patches:
            res = subprocess.run(['git', '-C', str(shengufs), 'apply', '--check', str(p.resolve())],
                                 text=True, capture_output=True)
            if res.returncode != 0:
                raise CheckFailure(f'ShengUfs patch failed git apply --check: {p.name}\n{res.stdout}{res.stderr}')
    suffix = f' (+ {len(shengufs_patches)} ShengUfs patches apply cleanly)' if (shengufs / 'RootLayout.h').is_file() else ''
    print(f'  OK: all {len(patches)} patches passed git apply --stat and git diff --check{suffix}')


class ScopeAnalyzer(ast.NodeVisitor):
    BUILTINS = set(dir(builtins)) | {'__file__', '__name__', '__doc__', '__package__', '__spec__'}

    def __init__(self, path):
        self.path = path
        self.scopes = [set(self.BUILTINS)]
        self.errors = []

    def define(self, name):
        self.scopes[-1].add(name)

    def define_target(self, node):
        if isinstance(node, ast.Name):
            self.define(node.id)
        elif isinstance(node, (ast.Tuple, ast.List)):
            for elt in node.elts:
                self.define_target(elt)
        elif isinstance(node, ast.Starred):
            self.define_target(node.value)

    def _collect_locals(self, body):
        names = set()

        def walk_block(stmts):
            for s in stmts:
                if isinstance(s, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                    names.add(s.name)
                elif isinstance(s, ast.Import):
                    for a in s.names:
                        names.add(a.asname or a.name.split('.')[0])
                elif isinstance(s, ast.ImportFrom):
                    for a in s.names:
                        if a.name != '*':
                            names.add(a.asname or a.name)
                elif isinstance(s, ast.Assign):
                    for t in s.targets:
                        self._gather_target(t, names)
                elif isinstance(s, ast.AnnAssign) and isinstance(s.target, ast.Name):
                    names.add(s.target.id)
                elif isinstance(s, (ast.For, ast.AsyncFor)):
                    self._gather_target(s.target, names)
                    walk_block(s.body)
                    walk_block(s.orelse)
                elif isinstance(s, (ast.With, ast.AsyncWith)):
                    for item in s.items:
                        if item.optional_vars is not None:
                            self._gather_target(item.optional_vars, names)
                    walk_block(s.body)
                elif isinstance(s, ast.If):
                    walk_block(s.body)
                    walk_block(s.orelse)
                elif isinstance(s, ast.While):
                    walk_block(s.body)
                    walk_block(s.orelse)
                elif isinstance(s, ast.Try):
                    walk_block(s.body)
                    for h in s.handlers:
                        if h.name:
                            names.add(h.name)
                        walk_block(h.body)
                    walk_block(s.orelse)
                    walk_block(s.finalbody)
                elif isinstance(s, (ast.Global, ast.Nonlocal)):
                    names.update(s.names)

        walk_block(body)
        return names

    def _gather_target(self, node, names):
        if isinstance(node, ast.Name):
            names.add(node.id)
        elif isinstance(node, (ast.Tuple, ast.List)):
            for e in node.elts:
                self._gather_target(e, names)
        elif isinstance(node, ast.Starred):
            self._gather_target(node.value, names)

    def visit_Module(self, node):
        self.scopes[-1].update(self._collect_locals(node.body))
        for stmt in node.body:
            self.visit(stmt)

    def visit_FunctionDef(self, node):
        for d in node.decorator_list:
            self.visit(d)
        for default in node.args.defaults + [d for d in node.args.kw_defaults if d is not None]:
            self.visit(default)
        params = {a.arg for a in node.args.posonlyargs + node.args.args + node.args.kwonlyargs}
        if node.args.vararg:
            params.add(node.args.vararg.arg)
        if node.args.kwarg:
            params.add(node.args.kwarg.arg)
        self.scopes.append(params | self._collect_locals(node.body))
        for stmt in node.body:
            self.visit(stmt)
        self.scopes.pop()

    visit_AsyncFunctionDef = visit_FunctionDef

    def visit_ClassDef(self, node):
        for d in node.decorator_list:
            self.visit(d)
        for b in node.bases:
            self.visit(b)
        self.scopes.append(self._collect_locals(node.body))
        for stmt in node.body:
            self.visit(stmt)
        self.scopes.pop()

    def visit_Lambda(self, node):
        params = {a.arg for a in node.args.posonlyargs + node.args.args + node.args.kwonlyargs}
        if node.args.vararg:
            params.add(node.args.vararg.arg)
        if node.args.kwarg:
            params.add(node.args.kwarg.arg)
        self.scopes.append(params)
        self.visit(node.body)
        self.scopes.pop()

    def _visit_comp(self, generators, exprs):
        self.scopes.append(set())
        for gen in generators:
            self.visit(gen.iter)
            self.define_target(gen.target)
            for cond in gen.ifs:
                self.visit(cond)
        for e in exprs:
            self.visit(e)
        self.scopes.pop()

    def visit_ListComp(self, node):
        self._visit_comp(node.generators, [node.elt])

    def visit_SetComp(self, node):
        self._visit_comp(node.generators, [node.elt])

    def visit_GeneratorExp(self, node):
        self._visit_comp(node.generators, [node.elt])

    def visit_DictComp(self, node):
        self._visit_comp(node.generators, [node.key, node.value])

    def visit_NamedExpr(self, node):
        self.visit(node.value)
        self.define(node.target.id)

    def visit_ImportFrom(self, node):
        if any(a.name == '*' for a in node.names):
            self.scopes[-1].add('*')

    def visit_Call(self, node):
        if isinstance(node.func, ast.Name) and node.func.id == 'exec':
            self.scopes[-1].add('*')
        self.generic_visit(node)

    def visit_Name(self, node):
        if isinstance(node.ctx, ast.Load):
            if any('*' in sc or node.id in sc for sc in self.scopes):
                return
            self.errors.append(f'{self.path}:{node.lineno}: undefined name {node.id!r}')


def check_python_scripts():
    step('3. Python scripts compile + AST undefined-name & CI-pitfall audit')
    scripts = sorted((DEVICE / 'scripts').glob('*.py'))
    errors = []
    for path in scripts:
        py_compile.compile(str(path), doraise=True)
        src = path.read_text(encoding='utf-8')
        tree = ast.parse(src, filename=str(path))
        analyzer = ScopeAnalyzer(path.relative_to(DEVICE))
        analyzer.visit(tree)
        errors.extend(analyzer.errors)
        if re.search(r"def run\([^)]*\btext\s*=\s*False\b[^)]*\):", src):
            if 'capture_output' not in src:
                errors.append(f'{path.relative_to(DEVICE)}: run(..., text=...) helper missing capture_output')
        if path.name == 'build-sheng-audio-hal.py' and "'-g'" in src:
            errors.append(f'{path.relative_to(DEVICE)}: forbidden -g flag in codesigned HAL bundle build')
    if errors:
        raise CheckFailure('\n'.join(errors))
    for name in ('build-cust-image.py', 'build-unixnu-root-image.py'):
        res = subprocess.run([sys.executable, str(DEVICE / 'scripts' / name), '--self-test'],
                             text=True, capture_output=True)
        if res.returncode != 0:
            raise CheckFailure(f'{name} --self-test failed:\n{res.stdout}{res.stderr}')
    bt_files = (
        DEVICE / 'scripts/check-bluetooth-22G100-sites.py',
        DEVICE / 'scripts/test-bluetooth-22G100-sites.py',
        DEVICE / 'scripts/data/bluetooth-22G100-sites.json',
    )
    missing_bt = [str(p.relative_to(DEVICE)).replace('\\', '/') for p in bt_files if not p.is_file()]
    if missing_bt:
        raise CheckFailure('bluetooth-22G100 scripts not registered: ' + ', '.join(missing_bt))
    bt_manifest = json.loads(bt_files[2].read_text(encoding='utf-8'))
    if not bt_manifest.get('identity') or not bt_manifest.get('site_blocks'):
        raise CheckFailure('scripts/data/bluetooth-22G100-sites.json missing identity or site_blocks')
    image = os.environ.get('BLUETOOTH_22G100_IMAGE', '').strip()
    if image and Path(image).is_file():
        run_cmd([sys.executable, str(bt_files[0]), image])
        run_cmd([sys.executable, str(bt_files[1]), image])
        print('  OK: bluetooth-22G100 site scripts validated against BLUETOOTH_22G100_IMAGE')
    else:
        print('  OK: bluetooth-22G100 site scripts registered (manifest parity; binary validation needs BLUETOOTH_22G100_IMAGE)')
    print(f'  OK: {len(scripts)} Python scripts compiled, passed AST audit and new-image self-tests')


def check_dts(unixnu):
    step('4. Device tree compilation (dts/nuwa.dts)')
    dtc = shutil.which('dtc')
    if not dtc:
        print('  WARN: dtc not installed; skipping DTB compile check')
        return
    soc_dts = None
    for cand in (
        DEVICE.parent / 'UniXNU-sm8550-common/dts',
        *sorted((unixnu / 'out/feeds').glob('UniXNU-sm8550-common-*/dts')),
    ):
        if cand.is_dir():
            soc_dts = cand
            break
    if not soc_dts:
        print('  WARN: UniXNU-sm8550-common/dts not found; skipping DTB compile check')
        return
    with tempfile.TemporaryDirectory(prefix='nuwa-dtc-') as td:
        dtb = Path(td) / 'nuwa.dtb'
        run_cmd([dtc, '-I', 'dts', '-O', 'dtb', '-i', str(soc_dts), str(DEVICE / 'dts/nuwa.dts'), '-o', str(dtb)])
        print(f'  OK: dts/nuwa.dts compiled cleanly ({dtb.stat().st_size} bytes)')


def find_c_compiler():
    for name in ('clang', 'gcc'):
        path = shutil.which(name)
        if path:
            return name, path
    return None, None


def find_cxx_compiler():
    for name in ('clang++', 'g++'):
        path = shutil.which(name)
        if path:
            return name, path
    return None, None


def check_pages(unixnu, xnu):
    step('3a. Page gates: unit tests and pinned XNU source (not built or runtime evidence)')
    for suite in ('test_kernel_pages.py', 'test_xnu_pages.py', 'test_build_pages.py'):
        run_cmd([sys.executable, '-B', str(DEVICE / 'tests' / suite)])
        print(f'  PASS: {suite}')
    if xnu is None:
        candidates = (DEVICE.parent.parent / '.tmp/xnu-11417-src',
                      unixnu / 'out/nuwa/ios-18.6.2-22G100/nuwa_ios18/tree/refer/xnu')
        xnu = next((p for p in candidates if (p / '.git').exists()), None)
        if xnu is None:
            print('  NOT RUN: no local XNU checkout. Pass --xnu <43a9088 checkout> for source/geometry tests.')
            return False
    if not (xnu / '.git').exists():
        raise CheckFailure('--xnu must name a local XNU git checkout at 43a9088')
    _, cc = find_c_compiler()
    if not cc:
        raise CheckFailure('pinned XNU page checks need clang or gcc')
    for script in ('check-xnu-pages.py', 'check-16k-memory.py'):
        run_cmd([sys.executable, '-B', str(DEVICE / 'scripts' / script),
                 '--xnu', str(xnu.resolve()), '--cc', cc], capture=False)
    return True


def check_host_tests():
    step('5. Host C unit tests')
    cc_name, cc = find_c_compiler()
    if not cc:
        print('  WARN: neither clang nor gcc found in PATH; skipping host C unit tests')
        return
    san = ['-fsanitize=address,undefined'] if (cc_name == 'clang' and os.name != 'nt') else []
    suffix = '.exe' if os.name == 'nt' else ''
    with tempfile.TemporaryDirectory(prefix='nuwa-host-tests-') as td:
        out = Path(td)
        tests = [
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/thermal_policy_host.c'), '-o', str(out / ('t_tpol' + suffix))],
             out / ('t_tpol' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/thermallevel_host.c'), '-o', str(out / ('t_tlvl' + suffix))],
             out / ('t_tlvl' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/thermal_host.c'), '-o', str(out / ('t_thm' + suffix))],
             out / ('t_thm' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_haptics_host.c'), '-o', str(out / ('t_hap' + suffix))],
             out / ('t_hap' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_flash_host.c'), '-o', str(out / ('t_flash' + suffix))],
             out / ('t_flash' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_rtc_offset_host.c'), '-o', str(out / ('t_rtc' + suffix))],
             out / ('t_rtc' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/sheng_sleep_host.c'), '-o', str(out / ('t_sleep' + suffix))],
             out / ('t_sleep' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/boot_power_host.c'), '-o', str(out / ('t_power' + suffix))],
             out / ('t_power' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/qrtr_host.c'), str(DEVICE / 'package/QcomQrtr.c'), '-o', str(out / ('t_qrtr' + suffix))],
             out / ('t_qrtr' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/qcom_adsp_host.c'),
              str(DEVICE / 'package/QcomMdt.c'), str(DEVICE / 'package/QcomSmem.c'), str(DEVICE / 'package/QcomSmp2p.c'),
              str(DEVICE / 'package/QcomGlink.c'), str(DEVICE / 'package/QcomQmp.c'), str(DEVICE / 'package/QcomRpmh.c'),
              '-o', str(out / ('t_adsp' + suffix))],
             out / ('t_adsp' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'camera'), str(DEVICE / 'package/tests/nuwa_camera_fill_host.c'), '-o', str(out / ('t_camfill' + suffix))],
             out / ('t_camfill' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'camera'), str(DEVICE / 'package/tests/nuwa_camera_dict_merge_host.c'), '-o', str(out / ('t_cammerge' + suffix))],
             out / ('t_cammerge' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'camera'), str(DEVICE / 'package/tests/nuwa_camera_formats_host.c'), '-o', str(out / ('t_camfmt' + suffix))],
             out / ('t_camfmt' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'camera'), str(DEVICE / 'package/tests/nuwa_camera_pattern_host.c'), '-o', str(out / ('t_campat' + suffix))],
             out / ('t_campat' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_vcp_cfg_host.c'), '-o', str(out / ('t_vcpcfg' + suffix))],
             out / ('t_vcpcfg' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/anisetted_http_host.c'), '-o', str(out / ('t_ani' + suffix))],
             out / ('t_ani' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_root_shell_host.c'), '-o', str(out / ('t_rsh' + suffix))],
             out / ('t_rsh' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_ftm5_host.c'), '-o', str(out / ('t_ftm5' + suffix))],
             out / ('t_ftm5' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_mm_rails_host.c'), '-o', str(out / ('t_mmrails' + suffix))],
             out / ('t_mmrails' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_tap_to_wake_host.c'), '-o', str(out / ('t_ttw' + suffix))],
             out / ('t_ttw' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/nuwa_appsync_host.c'), '-o', str(out / ('t_appsync' + suffix))],
             out / ('t_appsync' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/wifi_scan_host.c'), '-o', str(out / ('t_wscan' + suffix))],
             out / ('t_wscan' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/tests/wifi_protocol_host.c'), '-o', str(out / ('t_wproto' + suffix))],
             out / ('t_wproto' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'),
              str(DEVICE / 'package/tests/nuwa_sensor_sleep_host.c'),
              str(DEVICE / 'package/NuwaSensorsCore.c'),
              str(DEVICE / 'package/NuwaSensorsProto.c'),
              str(DEVICE / 'package/NuwaSensorsCompass.c'),
              '-o', str(out / ('t_snssleep' + suffix))],
             out / ('t_snssleep' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/TouchBoardTests.c'), '-o', str(out / ('t_tb' + suffix))],
             out / ('t_tb' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
              '-I', str(DEVICE / 'package'), str(DEVICE / 'package/AudioI2cDiagTests.c'), str(DEVICE / 'package/GeniI2c.c'), '-o', str(out / ('t_i2c' + suffix))],
             out / ('t_i2c' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'package'), '-I', str(DEVICE / 'drivers/QcomGeniSpi'),
              str(DEVICE / 'package/tests/nuwa_ir_host.c'), str(DEVICE / 'drivers/QcomGeniSpi/GeniSpi.c'),
              '-o', str(out / ('t_ir' + suffix))],
             out / ('t_ir' + suffix)),
            ([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
              '-I', str(DEVICE / 'drivers/QcomGeniSpi'),
              str(DEVICE / 'drivers/QcomGeniSpi/Test/geni-spi.c'), str(DEVICE / 'drivers/QcomGeniSpi/GeniSpi.c'),
              '-o', str(out / ('t_gspi' + suffix))],
             out / ('t_gspi' + suffix)),
        ]
        soc = DEVICE.parent / 'UniXNU-sm8550-common/kits/Sm8550Platform'
        if (soc / 'Sm8550VideoCc.c').is_file() and (soc / 'Sm8550AppsSmmu.c').is_file():
            tests.append(([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                           '-I', str(soc), str(soc / 'Sm8550VideoCc.c'), str(soc / 'Sm8550AppsSmmu.c'),
                           str(DEVICE / 'package/tests/video_platform.c'), '-o', str(out / ('t_vplat' + suffix))],
                          out / ('t_vplat' + suffix)))
        for cmd, exe in tests:
            run_cmd(cmd)
            msg = run_cmd([str(exe)]).strip().splitlines()[-1]
            print(f'  {msg}')
        cxx_name, cxx = find_cxx_compiler()
        if not cxx:
            print('  WARN: neither clang++ nor g++ found in PATH; skipping C++ host tests')
        else:
            panel_exe = out / ('t_panel_vblank' + suffix)
            run_cmd([cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                     '-I', str(DEVICE / 'package'),
                     str(DEVICE / 'package/tests/nuwa_panel_vblank_host.cpp'), '-o', str(panel_exe)])
            msg = run_cmd([str(panel_exe)]).strip().splitlines()[-1]
            print(f'  {msg}')
            bl_exe = out / ('t_backlight' + suffix)
            run_cmd([cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                     '-I', str(DEVICE / 'package'),
                     str(DEVICE / 'package/tests/nuwa_backlight_host.cpp'), '-o', str(bl_exe)])
            msg = run_cmd([str(bl_exe)]).strip().splitlines()[-1]
            print(f'  {msg}')
            vt_policy_exe = out / ('t_vt_host_policy' + suffix)
            run_cmd([cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', *san,
                     '-I', str(DEVICE / 'drivers/QcomIris/kernel'),
                     str(DEVICE / 'drivers/QcomIris/tests/vt_host_policy_host.cpp'), '-o', str(vt_policy_exe)])
            msg = run_cmd([str(vt_policy_exe), str(DEVICE / 'drivers/QcomIris/kernel/VtHost.cpp')]).strip().splitlines()[-1]
            print(f'  {msg}')
            ycbcr = run_cmd([sys.executable, str(DEVICE / 'scripts/check-ycbcr-matrix.py'), '--cxx', cxx]).strip().splitlines()[-1]
            print(f'  {ycbcr}')
            audio_dsp = run_cmd([sys.executable, str(DEVICE / 'scripts/check-audio-dsp-host.py'),
                                 '--cc', cc, '--cxx', cxx])
            for line in audio_dsp.strip().splitlines():
                print(f'  {line}')
            audio_gaps = run_cmd([sys.executable, str(DEVICE / 'scripts/check-nuwa-audio-gaps-host.py'),
                                  '--cc', cc, '--cxx', cxx])
            for line in audio_gaps.strip().splitlines():
                print(f'  {line}')
            qcam = run_cmd([sys.executable, str(DEVICE / 'scripts/check-qcomcamera.py'),
                            '--cc', cc, '--cxx', cxx, '--no-sanitize']).strip().splitlines()[-1]
            print(f'  {qcam}')
    batt_cmd = [sys.executable, str(DEVICE / 'scripts/check-battery-host.py'), '--cc', cc]
    if not san:
        batt_cmd.append('--no-sanitize')
    batt = run_cmd(batt_cmd).strip().splitlines()[-1]
    print(f'  {batt}')
    hotplug_cmd = [sys.executable, str(DEVICE / 'scripts/check-usb-hotplug-host.py'), '--cc', cc]
    if not san:
        hotplug_cmd.append('--no-sanitize')
    hotplug = run_cmd(hotplug_cmd).strip().splitlines()[-1]
    print(f'  {hotplug}')
    sensors_cmd = [sys.executable, str(DEVICE / 'scripts/check-nuwa-sensors-host.py'), '--cc', cc]
    if not san:
        sensors_cmd.append('--no-sanitize')
    sensors = run_cmd(sensors_cmd).strip().splitlines()[-1]
    print(f'  {sensors}')
    nfc_cmd = [sys.executable, str(DEVICE / 'scripts/check-nuwa-nfc-host.py'), '--cc', cc]
    if not san:
        nfc_cmd.append('--no-sanitize')
    for line in run_cmd(nfc_cmd).strip().splitlines():
        print(f'  {line}')
    san = run_cmd([sys.executable, str(DEVICE / 'scripts/sanitize-camera-d64.py'), '--self-test']).strip().splitlines()[-1]
    print(f'  {san}')
    appsync = run_cmd([sys.executable, str(DEVICE / 'scripts/check-appsync-host.py')]).strip().splitlines()[-1]
    print(f'  {appsync}')
    psci = run_cmd([sys.executable, str(DEVICE / 'scripts/check-nuwa-psci-idle-host.py'), '--cc', cc]).strip().splitlines()[-1]
    print(f'  {psci}')
    armcpu_idle_cmd = [sys.executable, str(DEVICE / 'scripts/check-armcpu-psci-idle-host.py'), '--cc', cc]
    gpu_power_cmd = [sys.executable, str(DEVICE / 'scripts/check-gpu-power-host.py'), '--cc', cc]
    if cxx:
        armcpu_idle_cmd += ['--cxx', cxx]
        gpu_power_cmd += ['--cxx', cxx]
    if not san:
        armcpu_idle_cmd.append('--no-sanitize')
        gpu_power_cmd.append('--no-sanitize')
    armcpu_idle = run_cmd(armcpu_idle_cmd).strip().splitlines()[-1]
    print(f'  {armcpu_idle}')
    gpu_power = run_cmd(gpu_power_cmd).strip().splitlines()[-1]
    print(f'  {gpu_power}')
    if cxx:
        wifi_power_cmd = [sys.executable, str(DEVICE / 'scripts/check-wifi-power-host.py'), '--cxx', cxx]
        wifi_module = Path(os.environ.get('ATH12K_WIFI_DIR', DEVICE / 'drivers/Ath12kWifi'))
        if (wifi_module / 'include/nw_abi.h').is_file():
            wifi_power_cmd += ['--module', str(wifi_module)]
            print(f'  {run_cmd(wifi_power_cmd).strip().splitlines()[-1]}')
        else:
            print('  WARN: drivers/Ath12kWifi not checked out; skipping Wi-Fi power host test')
    for script in ('check-boot-log-host.py', 'check-boot-log-prev-host.py'):
        run_cmd([sys.executable, '-B', str(DEVICE / 'scripts' / script)], capture=False)
    checkdirs = run_cmd([sys.executable, str(DEVICE / 'scripts/check-union-root-checkdirs-host.py')]).strip().splitlines()[-1]
    print(f'  {checkdirs}')
    for suite in ('test_d93_profile.py', 'test_check_d93_root.py', 'test_d93_abi.py', 'test_check_d93_interfaces.py'):
        run_cmd([sys.executable, '-B', str(DEVICE / 'scripts' / suite)])
    print('  PASS: D93AP profile, raw window, ABI and interface unit tests')
    board_overrides = run_cmd([sys.executable, str(DEVICE / 'scripts/check-board-overrides.py')]).strip().splitlines()[-1]
    print(f'  {board_overrides}')
    nm_mig = run_cmd([sys.executable, str(DEVICE / 'scripts/check-nativemetal-migration.py')]).strip().splitlines()[-1]
    print(f'  {nm_mig}')
    backport = run_cmd([sys.executable, str(DEVICE / 'scripts/check-gop-adreno-backport.py')]).strip().splitlines()[-1]
    print(f'  {backport}')
    devvp_put = run_cmd([sys.executable, str(DEVICE / 'scripts/check-offline-owner-devvp-put.py')]).strip().splitlines()[-1]
    print(f'  {devvp_put}')
    no_san = (os.name == 'nt' or cc_name != 'clang')
    wd_cmd = [sys.executable, str(DEVICE / 'scripts/check-boot-watchdog-policy.py'), '--cc', cc]
    if no_san:
        wd_cmd.append('--no-sanitize')
    print(f'  {run_cmd(wd_cmd).strip().splitlines()[-1]}')
    hakios_perf_cmd = [sys.executable, str(DEVICE / 'scripts/check-nuwa-hakios-perf-host.py'), '--cc', cc]
    if no_san:
        hakios_perf_cmd.append('--no-sanitize')
    print(f'  {run_cmd(hakios_perf_cmd).strip().splitlines()[-1]}')
    bb_cmd = [sys.executable, str(DEVICE / 'scripts/check-nuwa-baseband-host.py'), '--cc', cc]
    if cxx:
        bb_cmd += ['--cxx', cxx]
    print(f'  {run_cmd(bb_cmd).strip().splitlines()[-1]}')
    if cxx:
        voice_cmd = [sys.executable, str(DEVICE / 'tests/test_nuwa_voice_call.py'), '--cc', cc, '--cxx', cxx]
        print(f'  {run_cmd(voice_cmd).strip().splitlines()[-1]}')
    redwood_nacd = run_cmd([sys.executable, str(DEVICE / 'scripts/check-nuwa-redwood-nacd-host.py')]).strip().splitlines()[-1]
    print(f'  {redwood_nacd}')
    fairplay_kernel = run_cmd([sys.executable, str(DEVICE / 'scripts/check-nuwa-fairplay-kernel-host.py')]).strip().splitlines()[-1]
    print(f'  {fairplay_kernel}')
    redwood_fp = run_cmd([sys.executable, str(DEVICE / 'scripts/check-nuwa-redwood-fp-host.py')]).strip().splitlines()[-1]
    print(f'  {redwood_fp}')
    fairplay_hooks = run_cmd([sys.executable, str(DEVICE / 'scripts/check-nuwa-fairplay-hooks-host.py')]).strip().splitlines()[-1]
    print(f'  {fairplay_hooks}')
    minimac = run_cmd([sys.executable, str(DEVICE / 'scripts/check-nuwa-minimac-host.py')]).strip().splitlines()[-1]
    print(f'  {minimac}')
    redwood_fp_plan = run_cmd([sys.executable, str(DEVICE / 'scripts/build-redwood-fp.py'), '--check-only']).strip().splitlines()[-1]
    print(f'  {redwood_fp_plan}')


def check_symbol_hygiene():
    step('6. Cross-archive symbol & source reference hygiene')
    missing = []
    for script in sorted((DEVICE / 'scripts').glob('build-nuwa-*.py')):
        text = script.read_text(encoding='utf-8')
        for m in re.finditer(r"pkg\s*/\s*'([^']+)'", text):
            if not (DEVICE / 'package' / m.group(1)).is_file():
                missing.append(f'{script.name}: missing package/{m.group(1)}')
    if missing:
        raise CheckFailure('\n'.join(missing))

    spec_re = re.compile(r'%(?!%)[#0\- +]*\d*(?:\.\d+)?(?:ll|l|h|hh|z)?[duxXcsfp]')
    call_re = re.compile(r'\b(?:printf|IOLog)\s*\(\s*"((?:[^"\\]|\\.)*)"')
    too_many = []
    for ext in ('*.c', '*.cpp', '*.h'):
        for src_path in sorted((DEVICE / 'package').glob(ext)):
            for lineno, line in enumerate(src_path.read_text(encoding='utf-8', errors='ignore').splitlines(), 1):
                for m in call_re.finditer(line):
                    n = len(spec_re.findall(m.group(1)))
                    if n > 32:
                        too_many.append(f'{src_path.relative_to(DEVICE)}:{lineno}: printf/IOLog has {n} format specifiers (> 32 XNU os_log limit)')
    if too_many:
        raise CheckFailure('\n'.join(too_many))
    print('  OK: all package/ sources exist and kernel printf/IOLog arg counts <= 32')


def check_porting_record(unixnu, base):
    step(f'7. Porting record check (base={base})')
    script = unixnu / 'scripts/porting-record.py'
    if not script.is_file():
        print(f'  WARN: {script} not found; skipping porting-record check')
        return
    out = run_cmd([sys.executable, str(script), 'check', '--device', str(DEVICE), '--base', base]).strip()
    print(f'  {out}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, default=DEFAULT_UNIXNU)
    parser.add_argument('--xnu', type=Path, help='require source page checks against this local 43a9088 checkout')
    parser.add_argument('--base', default='HEAD~1', help='Git base ref for porting-record.py check')
    parser.add_argument('--skip-porting-record', action='store_true')
    args = parser.parse_args()

    t0 = time.monotonic()
    unixnu = args.unixnu.expanduser().resolve()
    try:
        check_configs()
        check_patches()
        check_python_scripts()
        source_checked = check_pages(unixnu, args.xnu)
        check_dts(unixnu)
        check_host_tests()
        check_symbol_hygiene()
        if not args.skip_porting_record:
            check_porting_record(unixnu, args.base)
    except CheckFailure as exc:
        print(f'\nFAIL: {exc}', file=sys.stderr)
        raise SystemExit(1)

    coverage = 'XNU source checked' if source_checked else 'XNU source NOT checked'
    print(f'\nLOCAL CHECKS COMPLETED in {time.monotonic() - t0:.2f}s ({coverage}; no image or runtime qualification)')


if __name__ == '__main__':
    main()
