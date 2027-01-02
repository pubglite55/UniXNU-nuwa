#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Offline contract tests: synthetic build records; no Mach-O or phone qualification."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import runpy
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch


DEVICE = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location('build_pages', DEVICE / 'scripts/check-build-pages.py')
gate = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(gate)


def write(path, contents):
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(contents, dict):
        contents = json.dumps(contents)
    path.write_text(contents, encoding='utf-8')
    return path


def assembly(page, stack):
    return ''.join(f'#define {key} {prefix}{number}\n#define {key}_NUM {number}\n'
                   for key, prefix, number in [('PGBYTES', '#', page), ('PGSHIFT', '', page.bit_length() - 1),
                                               ('KERNEL_STACK_SIZE', '$', stack)])


class BuildPages(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.built = Path(tmp.name)
        self.evidence = self.built / 'logs/page-evidence'
        self.checkout = 'tree/refer/xnu'
        (self.built / self.checkout / '.git').mkdir(parents=True)
        self.config = write(self.built / '.config', 'CONFIG_XNU_ARM64_16K_PAGES=y\n')
        self.request = write(self.built / 'runtime/request.json', dict(target='ios18', build='22G100', page_size=16384))
        self.prelink = write(self.built / 'logs/prelink.log',
                             'unresolved closure references: 0; stubbed functions: 0; runtime qualification: pending\n')
        xnu = self.built / 'tree/build/xnu'
        self.dev = write(xnu / 'ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT/assym.s',
                         assembly(16384, 32768))
        inputs = dict(mode='lto', target='ios', versions={'UNIXNU_XNU_VERSION': '11417.140.69'},
                      environment={'XNU_ARM64_16K_PAGES': '1', 'XNU_PRIVATE': 'not-for-the-log'})
        key = hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()[:16]
        root = xnu / 'fileset-reference'
        build = root / ('lto-' + key)
        write(build / 'inputs.json', inputs)
        self.cmd = write(build / 'lto-command.json', json.dumps([
            'make', 'KERNEL_CONFIGS=RELEASE', 'CFLAGS_EXTRA=-Wno-unused -DXNU_ARM64_16K_PAGES=1']))
        obj = build / 'lto-obj/RELEASE_ARM64_BCM2837'
        self.rel = write(obj / 'osfmk/RELEASE/assym.s', assembly(16384, 16384))
        self.linked = write(obj / 'mach.release.bcm2837.unstripped', 'comparison kernel')
        final = write(root / 'mach.release.bcm2837.unstripped.noctf', 'comparison kernel')
        self.record = write(final.with_suffix('.json'), dict(inputs=inputs, build=str(build), sha256=gate.sha256(final)))
        outputs = {}
        for name in gate.IMAGES.values():
            path = write(self.built / name, name)
            outputs[path.name] = dict(bytes=path.stat().st_size, sha256=gate.sha256(path))
        write(self.built / 'payload/cust.json', outputs.pop('cust.img'))
        self.manifest = write(self.built / 'package.manifest.json', dict(device='nuwa', os_profile=gate.PROFILE,
                              configuration='nuwa_ios18_defconfig', outputs=outputs))
        standalone = outputs['kernel.macho']['sha256']
        staged = hashlib.sha256(b'packaged kernel').hexdigest()
        write(self.built / 'payload/payload.json', dict(kernel_sha256=standalone,
              payload_kernel_sha256=staged, payload_sha256=outputs['payload.img']['sha256']))
        self.binary = dict(ok=True, errors=[], requested_cpu_page=16384, binary_cpu_page=16384,
                           images={name: dict(kernel_sha256=standalone if name == 'kernel' else staged,
                                              binary_cpu_page=16384, split_16k=True) for name in gate.IMAGES})
        for name in ('boot', 'payload'):
            self.binary['images'][name]['payload_sha256'] = outputs['payload.img']['sha256']
        self.fail = set()
        self.scripts = []

    def fake_checker(self, cmd, **kwargs):
        script = Path(cmd[2]).name
        self.scripts.append(script)
        if script == 'check-kernel-pages.py':
            for key, rel in gate.IMAGES.items():
                self.assertEqual(Path(cmd[cmd.index('--' + key) + 1]), self.built / rel)
            self.assertEqual(cmd[cmd.index('--expect') + 1], '16384')
            self.assertIn('--require-split', cmd)
            write(Path(cmd[cmd.index('--report') + 1]), self.binary)
        else:
            self.assertIn(script, ('check-xnu-pages.py', 'check-16k-memory.py'))
            self.assertEqual(cmd[3:], ['--xnu', str(self.built / self.checkout), '--cc', 'clang'])
        return subprocess.CompletedProcess(cmd, int(script in self.fail))

    def verify(self, success=False, profile=gate.PROFILE):
        with patch.object(subprocess, 'run', self.fake_checker), patch.object(gate, 'host_compiler', return_value=('clang', 'synthetic')):
            result = gate.check_build(self.built, 16384, 'clang', profile)
        self.assertEqual(result, json.loads((self.evidence / 'summary.json').read_bytes()))
        self.assertIs(result['ok'], success, result)
        self.assertIsNone(result['runtime_cpu_page'])
        self.assertNotIn('not-for-the-log', json.dumps(result))
        return result

    def test_generated_and_embedded(self):
        result = self.verify(True)
        self.assertEqual(self.scripts, ['check-kernel-pages.py', 'check-xnu-pages.py', 'check-16k-memory.py'])
        self.assertEqual(result['compiled_cpu_page'], result['binary_cpu_page'])
        self.assertEqual(result['DEVELOPMENT']['KERNEL_STACK_SIZE'], 32768)
        self.assertNotEqual(result['embedded_kernel_sha256'], result['image_sha256']['kernel'])
        self.assertEqual((self.evidence / 'RELEASE-assym.s').read_bytes(), self.rel.read_bytes())
        self.assertEqual((self.evidence / 'DEVELOPMENT-assym.s').read_bytes(), self.dev.read_bytes())
        with self.assertRaises(FileExistsError):
            gate.check_build(self.built, 16384, 'clang')

    def test_wrong_page_with_correct_stack_and_mode_log(self):
        write(self.built / 'logs/kernel-bootstrap.log', 'page size mode changed (0 -> 1)')
        write(self.dev, assembly(4096, 32768))
        write(self.rel, assembly(4096, 16384))
        self.assertEqual(self.verify()['compiled_cpu_page'], 4096)

    def test_wrong_stack(self):
        write(self.rel, assembly(16384, 32768))
        self.assertEqual(self.verify()['compiled_cpu_page'], 16384)

    def test_conflicting_num(self):
        write(self.rel, assembly(16384, 16384).replace('PGSHIFT_NUM 14', 'PGSHIFT_NUM 12'))
        self.assertIsNone(self.verify()['compiled_cpu_page'])

    def test_ambiguous_macro(self):
        write(self.dev, assembly(16384, 32768) + '#define PGSHIFT 14\n')
        self.assertIsNone(self.verify()['compiled_cpu_page'])

    def test_missing_assembly_not_replaced_by_reference_cache(self):
        self.rel.unlink()
        self.assertIsNone(self.verify()['compiled_cpu_page'])
        self.assertTrue((self.evidence / 'DEVELOPMENT-assym.s').exists())

    def test_failed_link_keeps_only_unqualified_assym(self):
        self.record.unlink()
        result = self.verify()
        self.assertIsNone(result['compiled_cpu_page'])
        self.assertIsNone(result['RELEASE'])
        self.assertFalse((self.evidence / 'RELEASE-assym.s').exists())
        self.assertEqual([p.read_bytes() for p in self.evidence.glob('unqualified-*-assym.s')], [self.rel.read_bytes()])

    def test_stale_release_image(self):
        write(self.linked, 'unrelated')
        self.verify()

    def test_reference_command_disagrees(self):
        write(self.cmd, self.cmd.read_text().replace('PAGES=1', 'PAGES=0'))
        self.verify()

    def test_wrong_reference_key(self):
        write(self.record, {**gate.document(self.record), 'build': '../different'})
        self.verify()

    def test_effective_config(self):
        write(self.config, self.config.read_text() + '# CONFIG_XNU_ARM64_16K_PAGES is not set\n')
        self.assertEqual(self.verify()['requested_cpu_page'], 4096)

    def test_runtime_request_is_not_a_measurement(self):
        write(self.request, dict(target='ios18', build='22G100', page_size=4096))
        self.assertEqual(self.verify()['runtime_request_page'], 4096)

    def test_prelink_mixed(self):
        write(self.prelink, 'unresolved closure references: 0; stubbed functions: 1;\n' + self.prelink.read_text())
        self.verify()

    def test_prelink_summary_required(self):
        write(self.prelink, 'done')
        self.verify()

    def test_d93_is_not_a_candidate(self):
        write(self.manifest, {**gate.document(self.manifest), 'os_profile': gate.PROFILE + '-d93ap'})
        self.verify()

    def d93_inputs(self):
        import tomllib
        write(self.manifest, {**gate.document(self.manifest), 'os_profile': gate.D93})
        spec = gate.SCRIPTS.parent / 'os-profiles' / gate.D93 / 'profile.toml'
        pin = tomllib.loads(spec.read_text(encoding='utf-8'))['kernel']['prelink']['kernelcache_sha256']
        inputs = {'scripts/' + path.name: gate.sha256(path) for path in gate.SCRIPTS.glob('*-22G100-d93ap.json')}
        gpu = gate.SCRIPTS / 'data/ioaccelerator-base-abi-22G100-d93ap.json'
        write(self.built / 'tree/build/adreno740-accelerator/build-report.json',
              dict(original_abi_sha256=gate.sha256(gpu)))
        return write(self.built / 'tree/build/native-legacy-display/build-report.json',
                     dict(os_profile=gate.D93, kernelcache_sha256=pin, source_sha256=inputs))

    def test_explicit_d93(self):
        self.d93_inputs()
        self.assertEqual(self.verify(True, gate.D93)['os_profile'], gate.D93)

    def test_relabelled_d64_archive(self):
        path = self.d93_inputs()
        write(path, dict(os_profile=gate.D93, kernelcache_sha256='0' * 64))
        self.assertIn('donor: wrong display archive profile or donor', self.verify(profile=gate.D93)['errors'])

    def test_d93_rejects_mixed_gpu(self):
        self.d93_inputs()
        write(self.built / 'tree/build/adreno740-accelerator/build-report.json', dict(original_abi_sha256='0' * 64))
        self.assertIn('donor: wrong GPU archive donor', self.verify(profile=gate.D93)['errors'])

    def test_d93_requires_both_usb_inputs(self):
        path = self.d93_inputs()
        report = gate.document(path)
        del report['source_sha256']['scripts/usb-xhci-22G100-d93ap.json']
        write(path, report)
        self.assertIn('donor: usb-xhci: missing or mismatched D93AP archive input',
                      self.verify(profile=gate.D93)['errors'])

    def test_explicit_d93_needs_d93_manifest(self):
        self.d93_inputs()
        write(self.manifest, {**gate.document(self.manifest), 'os_profile': gate.PROFILE})
        self.assertIn('package: wrong device, profile or defconfig', self.verify(profile=gate.D93)['errors'])

    def test_d93_no_4k_or_unknown_profile(self):
        for size, profile in ((4096, gate.D93), (16384, 'ios18')):
            with self.subTest(profile=profile), self.assertRaises(gate.InvalidEvidence):
                gate.check_build(self.built, size, 'clang', profile)
        self.assertFalse(self.evidence.exists())

    def test_cust_image_changed(self):
        write(self.built / gate.IMAGES['cust'], 'corrupt')
        self.verify()

    def test_split_evidence_missing(self):
        del self.binary['images']['kernel']['split_16k']
        self.verify()

    def test_kernel_in_wrong_package(self):
        self.binary['images']['cust']['kernel_sha256'] = 'f' * 64
        self.verify()

    def test_wrong_boot_payload(self):
        self.binary['images']['boot']['payload_sha256'] = '0' * 64
        self.verify()

    def test_binary_return_code_is_mandatory(self):
        self.fail.add('check-kernel-pages.py')
        self.verify()

    def test_binary_report_conflict(self):
        self.binary['errors'].append('inconsistent synthetic result')
        self.verify()

    def test_failed_binary_without_report(self):
        with patch.object(subprocess, 'run', return_value=subprocess.CompletedProcess([], 2)):
            result = gate.check_build(self.built, 16384, 'gcc')
        self.assertFalse(result['ok'])
        self.assertEqual(result['binary_exit'], 2)
        self.assertEqual(result['binary_report'], 'missing')
        self.assertIn('binary: FileNotFoundError logs/page-evidence/binary.json', result['errors'])

    def test_missing_one_report(self):
        del self.binary['images']['boot']
        self.verify()

    def test_source_gate_failure(self):
        self.fail.add('check-16k-memory.py')
        self.assertEqual(self.verify()['source_exits']['check-16k-memory.py'], 1)

    def test_source_checkout_fallback(self):
        (self.built / self.checkout / '.git').rmdir()
        self.checkout = 'tree/.cache/xnu-work'
        (self.built / self.checkout / '.git').mkdir(parents=True)
        self.assertEqual(self.verify(True)['xnu_checkout'], self.checkout)

    def test_wrong_head_never_retries_other_checkout(self):
        (self.built / 'tree/.cache/xnu-work/.git').mkdir(parents=True)
        self.fail.add('check-xnu-pages.py')
        self.assertEqual(self.verify()['xnu_checkout'], 'tree/refer/xnu')
        self.assertEqual(self.scripts.count('check-xnu-pages.py'), 1)

    def test_missing_checkout(self):
        (self.built / self.checkout / '.git').rmdir()
        self.assertIsNone(self.verify()['xnu_checkout'])

    def test_select_apple_host_compiler(self):
        exe = Path(sys.executable).resolve()
        with patch.object(sys, 'platform', 'darwin'), patch.object(subprocess, 'run') as run:
            run.side_effect = [subprocess.CompletedProcess([], 0, stdout=str(exe) + '\n'),
                               subprocess.CompletedProcess([], 0, stdout='Apple clang version 17.0.0 (details)')]
            self.assertEqual(gate.host_compiler('clang'), (str(exe), 'Apple clang version 17.0.0'))
            self.assertEqual(run.call_args_list[0].args[0], ['xcrun', '--sdk', 'macosx', '--find', 'clang'])
            run.side_effect = [subprocess.CompletedProcess([], 1, stdout='')]
            with self.assertRaises(gate.InvalidEvidence):
                gate.host_compiler('clang')

    def test_binary_conflict_is_not_relabelled(self):
        self.binary.update(ok=False, binary_cpu_page=4096)
        self.binary['errors'] = ['cust: missing selector']
        result = self.verify()
        self.assertEqual(result['binary_cpu_page'], 4096)
        self.assertEqual(result['binary_failed_roles'], ['cust'])
        self.assertEqual(result['binary_report'], 'failed')
        self.assertEqual(result['binary_inputs']['cust'], 'payload/cust.img')


class CI(unittest.TestCase):
    def test_both_workflows_require_real_evidence(self):
        for name in ('bitrise.yml', '.github/workflows/package.yml'):
            text = (DEVICE / name).read_text(encoding='utf-8')
            gate_at = text.index('scripts/check-build-pages.py --built')
            self.assertLess(text.index('D64AP is retired'), text.index('refuse stale output'))
            self.assertLess(text.rindex('scripts/build-cust-image.py --payload'), gate_at)
            self.assertEqual(text.count('scripts/check-build-pages.py'), 1)
            if name == 'bitrise.yml':
                self.assertLess(gate_at, text.index('copy_if_exists "$BUILT/boot/boot.img"'))
                self.assertIn('[ "$publish_images" = yes ] || exit 1', text)
            else:
                self.assertIn('logs/page-evidence/*', text)
                self.assertLess(gate_at, text.index('steps.page-evidence.outcome'))


class BitrisePages(unittest.TestCase):
    # Bitrise's Cloud graph at #36 invoked these exact titles in this order.
    # It did not adopt a newly inserted YAML step or changes to cache run_if.
    TITLES = ('Configure target profile, paths, and memory-aware concurrency',
              'Apply device driver patches and optional host tests',
              'Checkout pinned UniXNU, NativeMetal, and uefi-nuwa and apply patches',
              'Install Apple Silicon build tools and Rust 1.98.0',
              'Prepare Data seed, firmware, FairPlay/NAC/Redwood/Cellular userspace',
              'Run scripts/package.sh, build cust.img, and verify 22G100 bundle',
              'Check cache size caps and stage artifacts into BITRISE_DEPLOY_DIR')
    D94 = 'ios-27.0.1-24A446'

    @classmethod
    def setUpClass(cls):
        text = (DEVICE / 'bitrise.yml').read_text(encoding='utf-8')
        extract = runpy.run_path(str(DEVICE / 'scripts/run-bitrise-step.py'))['extract_step_script']
        cls.cloud = [extract(text, 'build_nuwa', t) for t in cls.TITLES]
        local = re.findall(r'^      - script@1:\n          title: (.+)$', text.split('  build_nuwa:')[1], re.M)
        cls.local = [extract(text, 'build_nuwa', t) for t in local]
        cls.bash = shutil.which('bash')
        if os.name == 'nt' and shutil.which('git'):
            git_bash = Path(shutil.which('git')).resolve().parents[1] / 'bin/bash.exe'
            if git_bash.is_file():
                cls.bash = str(git_bash)
        if not cls.bash:
            raise RuntimeError('Bash is required for Bitrise step replay (Git Bash on Windows)')

    def shell(self, root, code):
        # Never run a checkout, build, envman, or upload. Exercise the actual
        # shell in an isolated synthetic layout with only local test adapters.
        prefix = r'''
set -euo pipefail
export BITRISE_SOURCE_DIR="$PWD" BITRISE_DEPLOY_DIR="$PWD/deploy" NUWA_TEMP="$PWD/temp" HOME="$PWD/home"
export RUNTIME_TARGET=ios18 BUILD_USERDATA=false
mkdir -p "$NUWA_TEMP" "$HOME"
envman() { printf '%s=%s\n' "$3" "$5" >> "$BITRISE_SOURCE_DIR/cache-flags"; }
stat() { wc -c < "$2"; }
if ! command -v shasum >/dev/null; then shasum() { shift 2; sha256sum "$@"; }; fi
'''
        prefix += 'python3() { ' + shlex.quote(Path(sys.executable).as_posix()) + ' -B "$@"; }\n'
        env = {k: os.environ[k] for k in ('PATH', 'SystemRoot', 'COMSPEC', 'TMP', 'TEMP') if k in os.environ}
        return subprocess.run([self.bash, '--noprofile', '--norc', '-s'], cwd=root, env=env,
                              input=prefix + code, capture_output=True, text=True)

    def test_all_legacy_titles_match_native_graph(self):
        self.assertEqual(self.cloud, self.local)
        self.assertEqual(sum(s.count('scripts/check-build-pages.py') for s in self.cloud), 1)
        self.assertIn('scripts/check-build-pages.py', self.cloud[-1])

    def test_old_restore_steps_are_isolated(self):
        # Run only the actual cache-key computation, capturing its envman calls.
        code = self.cloud[2].split('python3 - "$XCODE_KEY"', 1)[1].split("<<'PY'\n", 1)[1].split('\nPY', 1)[0]
        with tempfile.TemporaryDirectory() as td:
            def keys(profile, run_id):
                env = dict(BITRISE_SOURCE_DIR=td, ARCH_TAG='arm64', OS_PROFILE=profile, BITRISE_BUILD_SLUG=run_id)
                with patch.dict(os.environ, env, clear=True), patch.object(sys, 'argv', ['-', 'sdk', 'ux', 'nm', 'uefi']), \
                        patch.object(subprocess, 'run') as run, patch('builtins.print'):
                    exec(compile(code, 'bitrise-key-derivation', 'exec'), {})
                return {call.args[0][3]: call.args[0][5] for call in run.call_args_list}
            first, second = keys(gate.D93, 'run-a'), keys(gate.D93, 'run-b')
            self.assertEqual(set(first), {'NUWA_FILESET_CACHE_KEY', 'NUWA_UEFI_CACHE_KEY', 'NUWA_RUNTIME_CACHE_KEY'})
            self.assertEqual(len(set(first.values()) | set(second.values())), 6)
            self.assertTrue(all(v.startswith('nuwa-ios18-cold-') for v in first.values()))
            self.assertEqual(keys(self.D94, 'a'), keys(self.D94, 'b'))
            self.assertTrue(keys(self.D94, 'a')['NUWA_FILESET_CACHE_KEY'].startswith('fileset-ref-v1-'))

    def test_prepackage_rejects_restored_outputs(self):
        stage = self.cloud[-2]
        start = stage.index('built="../UniXNU/out/nuwa/')
        fragment = stage[start:stage.index('echo "== package.sh start', start)]
        for rel in (None, 'tree/build/xnu/fileset-reference', 'tree/.cache/mesa-work', 'runtime/request.json', 'uefi'):
            with self.subTest(rel=rel), tempfile.TemporaryDirectory() as td:
                root = Path(td)
                (root / 'device').mkdir()
                built = root / 'UniXNU/out/nuwa' / gate.D93 / 'nuwa_ios18'
                seed = write(built / 'runtime/data.dbr', 'fixture')
                if rel:
                    (root / 'uefi-nuwa/Build' if rel == 'uefi' else built / rel).mkdir(parents=True)
                code = f'OS_PROFILE={gate.D93}\nDEFCONFIG_STEM=nuwa_ios18\ncd device\n' + fragment
                proc = self.shell(root, code)
                self.assertEqual(proc.returncode, int(bool(rel)), proc.stderr)
                self.assertEqual(seed.read_text(), 'fixture')

    def test_cloud_stage_status_matrix(self):
        # The subprocess doubles only the gate's output contract; BuildPages
        # above independently exercises its implementation and failures.
        fixture = '''import json, pathlib, sys
assert sys.argv[1] == '--built' and sys.argv[3:] == ['--profile','ios-18.6.2-22G100-d93ap','--expect','16384','--cc','clang']
built = pathlib.Path(sys.argv[2])
mode = pathlib.Path('mode').read_text()
with pathlib.Path('calls').open('a') as stream: stream.write('x')
evidence = built / 'logs/page-evidence'
evidence.mkdir()
summary = dict(ok=mode!='negative', errors=[], expected_cpu_page=16384, requested_cpu_page=16384,
               compiled_cpu_page=16384, binary_cpu_page=16384)
(evidence / 'summary.json').write_text(json.dumps(summary))
if mode != 'missing':
    for f in ('binary.json','DEVELOPMENT-assym.s','RELEASE-assym.s','check-xnu-pages.log','check-16k-memory.log'):
        (evidence / f).write_text('fixture')
print('synthetic page-gate output')
sys.exit(9 if mode == 'error' else 0)
'''
        cases = [('pass', '0', True), ('negative', '0', False), ('error', '0', False),
                 ('missing', '0', False), ('pass', '1', False), ('pass', '', False),
                 ('stale', '0', False), ('D94', '0', True)]
        for mode, status, publish in cases:
            with self.subTest(mode=mode, status=status), tempfile.TemporaryDirectory() as td:
                root = Path(td)
                profile, stem = (self.D94, 'nuwa_ios27') if mode == 'D94' else (gate.D93, 'nuwa_ios18')
                built = root / 'UniXNU/out/nuwa' / profile / stem
                write(root / 'device/scripts/check-build-pages.py', fixture)
                write(root / 'device/mode', mode)
                for name in (*gate.IMAGES.values(), 'payload/cust.json', 'package.manifest.json',
                             'logs/kernel.log', 'runtime/data.dbr', 'tree/build/mesa-tu-ios18/f',
                             'tree/build/xnu/fileset-reference/mach.release.bcm2837.unstripped.noctf'):
                    write(built / name, 'fixture')
                write(root / 'uefi-nuwa/Build/test', 'fixture')
                if mode == 'stale':
                    write(built / 'logs/page-evidence/summary.json', '{"ok":true}')
                prefix = f'OS_PROFILE={profile}\nDEFCONFIG_STEM={stem}\nBITRISE_BUILD_STATUS={status}\n'
                proc = self.shell(root, prefix + self.cloud[-1])
                self.assertEqual(proc.returncode == 0, publish, proc.stderr + proc.stdout)
                calls = root / 'device/calls'
                self.assertEqual(calls.read_text() if calls.exists() else '', '' if mode in ('D94', 'stale') else 'x')
                flags = dict(s.split('=') for s in (root / 'cache-flags').read_text().splitlines())
                for key in ('FILESET', 'RUNTIME', 'UEFI'):
                    self.assertEqual(flags['NUWA_SAVE_' + key + '_CACHE'], 'yes' if mode == 'D94' else 'no')
                self.assertEqual(flags['NUWA_SAVE_DATA_CACHE'], 'yes')
                deploy = root / 'deploy'
                for name in ('kernel.macho', 'boot.img', 'cust.img', 'cust.json', 'package.manifest.json'):
                    self.assertEqual((deploy / name).exists(), publish, proc.stderr + proc.stdout)
                with tarfile.open(deploy / ('logs-' + profile + '.tar.gz')) as archive:
                    self.assertIn('logs/kernel.log', archive.getnames())
                    if mode not in ('D94', 'stale'):
                        self.assertIn('logs/page-evidence/summary.json', archive.getnames())
                        self.assertIn('synthetic page-gate output', archive.extractfile('logs/page-gate.log').read().decode())


if __name__ == '__main__':
    unittest.main()
