# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host checks for GitHub Actions download layout and nuwa flash plans.

The tiny inputs stop at the artifact resolver. They are not bootable images,
do not change real image verification constants and never produce a receipt.
"""

import copy
import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import tomllib
import unittest

SCRIPTS = Path(__file__).resolve().parents[1] / 'scripts'
sys.path.insert(0, str(SCRIPTS))
import nuwa_flash_inputs as inputs

spec = importlib.util.spec_from_file_location('prepare_usb_flash', SCRIPTS / 'prepare-usb-flash.py')
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data if isinstance(data, bytes) else json.dumps(data).encode())
    return path


def directory(base, name):
    return base / f'{name}-{inputs.PROFILE}'


def seed(base, data=b'test data', uuid='test-volume'):
    folder = directory(base, 'installation-seed') / 'seed'
    digest = inputs.sha256_file(put(folder / 'data.dbr', data))
    record = {'data_volume_uuid': uuid, 'inputs': {
        'data_ramdisk': {'sha256': digest}, 'gpu_addon': {'sha256': 'a' * 64},
        'trust_cache': {'sha256': 'b' * 64}}}
    put(folder / 'inputs.json', record)
    return record


def roots(base):
    put(directory(base, 'images') / 'root/unixnu-root-v2.json', {})
    put(directory(base, 'unixnu-pieces-a') / 'pieces.json', {})
    for i in range(1, 33):
        folder = directory(base, 'unixnu-pieces-a' if i <= 16 else 'unixnu-pieces-b')
        put(folder / 'sparse' / f'piece-{i:02d}.simg', bytes([i]))


class Downloads(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rev = subprocess.check_output(['git', '-C', str(inputs.REPO), 'rev-parse', 'HEAD'], text=True).strip()
        cls.board = tomllib.loads(inputs.source(cls.rev, 'board.toml'))
        cls.series = [p.strip().split('/')[-1] for p in inputs.source(cls.rev, 'patches/xnu-11417/series').splitlines()
                      if p.strip() and not p.lstrip().startswith('#')]

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve() / 'actions run'
        self.old = self.base.parent / 'original'
        self.run = dict(workflowName='package', headBranch='a-track-ios18', event='workflow_dispatch',
                        headSha=self.rev, databaseId=12345, status='completed', conclusion='success')
        put(self.base / 'run.json', self.run)
        self.img = directory(self.base, 'images') / 'out/nuwa'
        self.logs = directory(self.base, 'logs') / 'build'
        put(self.logs / 'prelink.log', b'unresolved closure references: 0; stubbed functions: 0\n')
        for name in ('archive-17-build-nuwa-usb-debug.log', 'archive-19-build-nuwa-legacy-display-27.log'):
            put(self.logs / name, b'test log')
        records = seed(self.base)
        line = ' '.join(self.board['payload']['kernel_args'])
        self.man = dict(device='nuwa', os_profile=inputs.PROFILE, configuration='nuwa_ios18_defconfig',
                        revisions={**inputs.PINS, 'package:device': self.rev}, patches=self.series,
                        kernel_command_line=line, kernel_command_line_bytes=len(line.encode()), outputs={},
                        runtime=dict(data_volume_uuid=records['data_volume_uuid'],
                                     inputs={k: v['sha256'] for k, v in records['inputs'].items()}))
        for name in ('boot.img', 'kernel.macho', 'cust.img'):
            path = put(self.img / name, name.encode())
            desc = dict(bytes=path.stat().st_size, sha256=inputs.sha256_file(path))
            if name == 'cust.img':
                put(self.img / 'cust.json', dict(desc, image=name, sector_bytes=4096))
            else:
                self.man['outputs'][name] = desc
        put(self.img / 'package.manifest.json', self.man)

    def resolve(self, previous=None, baseband=False):
        return inputs.resolve_actions(self.base, self.rev, '12345', 'update' if previous else 'new',
                                      previous, baseband)

    def test_complete_split_download(self):
        roots(self.base)
        board, boot, cust, report, index, pieces, _, digest = self.resolve()
        self.assertEqual(board['arch']['page_size'], 4096)
        self.assertEqual((boot, cust), (self.img / 'boot.img', self.img / 'cust.img'))
        self.assertEqual(inputs.sha256_file(cust), digest)
        self.assertEqual(report.name, 'unixnu-root-v2.json')
        self.assertEqual(index.name, 'pieces.json')
        self.assertEqual(list(pieces), [f'piece-{n:02d}.simg' for n in range(1, 33)])
        self.assertTrue(all(p.is_absolute() and p.read_bytes() == bytes([i])
                            for i, p in enumerate(pieces.values(), 1)))

    def test_run_identity(self):
        inputs.check_run(self.run, self.rev, '12345')
        for key, value in [('workflowName', 'manual'), ('event', 'push'), ('databaseId', 9),
                           ('status', 'queued'), ('conclusion', 'failure'), ('headBranch', 'other'),
                           ('headSha', '0' * 40)]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                inputs.check_run({**self.run, key: value}, self.rev, '12345')

    def test_nonzero_missing_or_duplicate_prelink(self):
        line = 'unresolved closure references: 0; stubbed functions: 0'
        for text in ('', line + '\n' + line, line[:-1] + '1', line.replace('0;', '7;')):
            with self.subTest(text=text), self.assertRaises(ValueError):
                inputs.check_prelink(text)

    def test_missing_or_ambiguous_file(self):
        roots(self.base)
        dup = put(self.img / 'extra/boot.img', b'x')
        with self.assertRaises(ValueError):
            self.resolve()
        dup.unlink()
        (self.logs / 'prelink.log').unlink()
        with self.assertRaises(ValueError):
            self.resolve()

    def test_wrong_profile_patch_order_and_digest(self):
        roots(self.base)
        for change in ({'configuration': 'nuwa_ios18_16k_defconfig'}, {'patches': self.series[::-1]},
                       {'kernel_command_line_bytes': 1}):
            put(self.img / 'package.manifest.json', {**self.man, **change})
            with self.subTest(key=next(iter(change))), self.assertRaises(ValueError):
                self.resolve()
        put(self.img / 'package.manifest.json', self.man)
        put(self.img / 'cust.img', b'invalid!')
        with self.assertRaises(ValueError):
            self.resolve()

    def test_baseband_is_explicit(self):
        roots(self.base)
        with self.assertRaises(ValueError):
            self.resolve(baseband=True)
        line = self.man['kernel_command_line'].replace('sensors=1011', 'sensors=1011 baseband=1')
        put(self.img / 'package.manifest.json', dict(self.man, kernel_command_line=line,
                                                      kernel_command_line_bytes=len(line.encode())))
        self.resolve(baseband=True)
        with self.assertRaises(ValueError):
            self.resolve()

    def test_original_seed_and_no_root_update(self):
        seed(self.old)
        roots(self.old)
        self.assertTrue(self.resolve(self.old)[3].is_relative_to(self.old))
        for data, uuid in [(b'changed', 'test-volume'), (b'test data', 'other')]:
            seed(self.old, data, uuid)
            with self.assertRaises(ValueError):
                self.resolve(self.old)
        seed(self.old)
        put(directory(self.old, 'installation-seed') / 'seed/data.dbr', b'damaged')
        with self.assertRaises(ValueError):
            self.resolve(self.old)

    def test_no_mixed_root_sets_or_self_backup(self):
        roots(self.old)
        seed(self.old)
        with self.assertRaises(ValueError):
            self.resolve()
        roots(self.base)
        with self.assertRaises(ValueError):
            self.resolve(self.base)
        piece = directory(self.base, 'unixnu-pieces-b') / 'sparse/piece-17.simg'
        piece.unlink()
        with self.assertRaises(ValueError):
            self.resolve(self.old)
        put(directory(self.base, 'unixnu-pieces-a') / piece.name, b'x')
        with self.assertRaises(ValueError):
            self.resolve(self.old)

    def test_plans_and_sequence(self):
        roots(self.base)
        pieces = [dict(file=str(p), sha256=inputs.sha256_file(p)) for p in self.resolve()[5].values()]
        for mode in ('new', 'update'):
            plan = pack.build_plan(mode, self.base.parent, 'a', 'b', pieces)
            self.assertEqual([c['target'] for c in plan['commands']],
                             ['boot_b', 'cust'] + (['unixnu'] * 32 if mode == 'new' else []))
            self.assertEqual('unixnu' in plan['forbidden_targets'], mode == 'update')
        with self.assertRaises(ValueError):
            pack.build_plan('new', self.base.parent, 'a', 'b', pieces[::-1])

    def test_no_report_on_bad_cli_input(self):
        out = self.base.parent / 'out'
        result = subprocess.run([sys.executable, '-B', str(SCRIPTS / 'prepare-usb-flash.py'),
                                 '--actions-dir', str(self.base), '--revision', self.rev, '--run-id', '9',
                                 '--mode', 'new', '--output', str(out), '--sevenzip', sys.executable],
                                capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b'Run ID', result.stderr)
        self.assertFalse(out.exists())

    def test_empty_archive_or_duplicate_seed_record(self):
        roots(self.base)
        path = self.logs / 'archive-17-build-nuwa-usb-debug.log'
        put(path, b'')
        with self.assertRaises(ValueError):
            self.resolve()
        put(path, b'log')
        put(directory(self.base, 'installation-seed') / 'other/inputs.json', {})
        with self.assertRaises(ValueError):
            self.resolve()

    def test_root_index_must_be_in_order_before_reading_images(self):
        roots(self.base)
        _, _, _, report, index, pieces, _, _ = self.resolve()
        put(index, {'pieces': [{'file': name} for name in reversed(pieces)]})
        with self.assertRaisesRegex(ValueError, 'numeric order'):
            pack.verify_root_pieces(index, pieces, report, 122486239232)

    def test_adt_root_identity(self):
        attrs = {'name': 'device-tree', 'model': 'iPhone14,3', 'compatible': 'D64AP\0nuwa',
                 'serial-number': 'example', 'mlb-serial-number': 'example-mlb'}
        board = {'adt': {'root': {'string': attrs}}}
        data = bytearray(struct.pack('<II', len(attrs), 0))
        for name, value in attrs.items():
            raw = value.encode() + b'\0'
            data.extend(struct.pack('<32sI', name.encode(), len(raw)) + raw + bytes(-len(raw) % 4))
        pack.check_adt(bytes(data), board)
        for invalid in (data[:-8], data.replace(b'D64AP', b'D93AP'), data.replace(b'example', b'invalid')):
            with self.assertRaises(ValueError):
                pack.check_adt(bytes(invalid), board)

    def test_menu_completeness_and_reset_confirmation(self):
        expected = {'xnu': 'usb=2', 'install': 'usb=2', 'xnu-ids': 'usb=2 ids=1',
                    'xnu-usb-debug': 'qcom-usb-debug=1 qcom-usb-ctl=1'}
        menu = dict(boot={'default': 'xnu'}, entry=[dict(type='xnu', id=k, args=v) for k, v in expected.items()])
        menu['entry'][1]['confirm_args'] = ['data-reset=1']
        pack.check_menu(menu, expected)
        for index in (0, 1):
            bad = copy.deepcopy(menu)
            bad['entry'][index]['confirm_args'] = ['data-reset=1'] if not index else []
            with self.assertRaises(ValueError):
                pack.check_menu(bad, expected)
        with self.assertRaises(ValueError):
            pack.check_menu(dict(menu, entry=menu['entry'][:-1]), expected)
        with self.assertRaises(ValueError):
            pack.check_menu(dict(menu, entry=menu['entry'] * 2), expected)


if __name__ == '__main__':
    unittest.main()
