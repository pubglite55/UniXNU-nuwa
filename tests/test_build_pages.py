#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Offline contract tests: synthetic build records; no Mach-O or phone qualification."""
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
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
            self.assertEqual(cmd[3:], ['--xnu', str(self.built / 'tree/refer/xnu'), '--cc', 'clang'])
        return subprocess.CompletedProcess(cmd, int(script in self.fail))

    def verify(self, success=False):
        with patch.object(subprocess, 'run', self.fake_checker):
            result = gate.check_build(self.built, 16384, 'clang')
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

    def test_missing_one_report(self):
        del self.binary['images']['boot']
        self.verify()

    def test_source_gate_failure(self):
        self.fail.add('check-16k-memory.py')
        self.verify()

    def test_binary_conflict_is_not_relabelled(self):
        self.binary.update(ok=False, binary_cpu_page=4096)
        self.assertEqual(self.verify()['binary_cpu_page'], 4096)


class CI(unittest.TestCase):
    def test_both_workflows_require_real_evidence(self):
        for name in ('bitrise.yml', '.github/workflows/package.yml'):
            text = (DEVICE / name).read_text(encoding='utf-8')
            gate_at = text.index('scripts/check-build-pages.py --built "$built" --expect 16384 --cc clang')
            self.assertLess(text.index('D93AP: host preflight only'), text.index('D64: refuse stale output'))
            self.assertLess(text.rindex('scripts/build-cust-image.py --payload'), gate_at)
            self.assertEqual(text.count('scripts/check-build-pages.py'), 1)
            if name == 'bitrise.yml':
                self.assertLess(gate_at, text.index('envman add --key NUWA_PAGES_VERIFIED --value yes'))
                self.assertLess(text.index('${NUWA_PAGES_VERIFIED:-no}'), text.index('copy_if_exists "$BUILT/boot/boot.img"'))
                self.assertIn('[ "$publish_images" = yes ] || exit 1', text)
            else:
                self.assertIn('logs/page-evidence/*', text)
                self.assertLess(gate_at, text.index('steps.page-evidence.outcome'))


if __name__ == '__main__':
    unittest.main()
