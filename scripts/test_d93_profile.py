#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Negative checks for D93AP profile separation. No Apple firmware or network needed."""
from copy import deepcopy
import hashlib
import runpy
import tempfile
from pathlib import Path
import unittest

import d93_profile as pro


class DonorTest(unittest.TestCase):
    def setUp(self):
        self.board = pro.read_toml(pro.DEVICE / 'board.toml')
        self.profile = pro.check_overlay(self.board)

    def test_overlay_is_read_only(self):
        before = deepcopy(self.board)
        pro.check_overlay(self.board)
        self.assertEqual(before, self.board)
        self.assertEqual(self.profile['root']['os_volume_uuid'], '8BDA1B7A-F665-458E-96FD-E1914AD304D2')
        self.assertEqual(self.profile['payload']['adt']['root_match_volume_uuid'], '8BDA1B7A-F665-458E-96FD-E1914AD304D2')
        self.assertNotIn('--allow-missing', self.profile['kernel']['prelink']['extra_args'])

    def test_retired_profile_cannot_be_default_or_packaged(self):
        board = deepcopy(self.board)
        board['board']['os_profile'] = pro.D64
        with self.assertRaisesRegex(ValueError, 'default must be D93AP'):
            pro.check_overlay(board)
        board = deepcopy(self.board)
        board['os_overrides'][pro.D64]['board']['example'] = False
        with self.assertRaisesRegex(ValueError, 'reference-only'):
            pro.check_overlay(board)

    def test_ci_donor_defaults_and_package_guards(self):
        # Pre-push runs with the standard library only. Check the selectors and
        # the first package switch, not historical references in later steps.
        workflows = pro.DEVICE / '.github/workflows'
        cloud = (pro.DEVICE / 'bitrise.yml').read_text(encoding='utf-8')
        package = (workflows / 'package.yml').read_text(encoding='utf-8')
        self.assertIn(f'- OS_PROFILE: "{pro.D93}"', cloud)
        self.assertIn('OS_PROFILE="${OS_PROFILE:-' + pro.D93 + '}"', cloud)
        self.assertIn("OS_PROFILE: ${{ inputs.os || '" + pro.D93 + "' }}", package)
        for source in (cloud, package):
            switch = source.split('case "$OS_PROFILE" in', 1)[1].split('esac', 1)[0]
            self.assertNotIn('exit 1', switch.split(pro.D93, 1)[1].split(';;', 1)[0])
            self.assertIn('exit 1', switch.split(pro.D64 + ')', 1)[1].split(';;', 1)[0])
        for name in ('package.yml', 'symbolicate.yml'):
            selector = (workflows / name).read_text(encoding='utf-8').split('      os:\n', 1)[1].split('\n      runner:', 1)[0]
            self.assertIn(f'default: "{pro.D93}"', selector)
            self.assertNotIn(f'"{pro.D64}"', selector)
        abi = (workflows / 'extract-ios18-abi.yml').read_text(encoding='utf-8')
        self.assertIn('default: "iPhone17,1-22G100"', abi)
        self.assertNotIn('iPhone14,3-22G100', abi)

    def test_extraction_uses_pinned_donor_and_separate_cache(self):
        extract = runpy.run_path(str(pro.DEVICE / 'scripts/extract-ios18-abi.py'))
        self.assertEqual(extract['DEFAULT_PROFILE'], 'iPhone17,1-22G100')
        ctx = extract['extraction_context'](extract['DEFAULT_PROFILE'], Path('tree'))
        old = extract['extraction_context']('iPhone14,3-22G100', Path('tree'))
        self.assertNotEqual(ctx.out_root, old.out_root)
        self.assertEqual(ctx.board['ipsw'], self.profile['ipsw'])
        self.assertEqual(ctx.board['kernel']['prelink'], self.profile['kernel']['prelink'])
        roots = ctx.board['kernel']['prelink']['roots']
        self.assertEqual(sum(not root.startswith('!') for root in roots), 41)
        self.assertNotIn('com.apple.iokit.IOHIDEventDriver', roots)

    def test_no_cross_donor_fallback(self):
        for field, wrong in [('payload.adt.chip_id', '8110'),
                             ('adt.product.u32.artwork-device-subtype', 2778),
                             ('adt.product.audio.u32.acoustic-id', 8004),
                             ('adt.product.string.baseband-chipset', 'mav21'),
                             ('adt.defaults.u32.aod-max-mem', 0),
                             ('kernel.patch_series', self.board['kernel']['patch_series']),
                             ('kernel.archives', self.board['kernel']['archives']),
                             ('kernel.embedded_components.ShengUfs', self.board['kernel']['embedded_components']['ShengUfs']),
                             ('payload.kernel_args', self.board['payload']['kernel_args']),
                             ('root', {'os_volume_uuid': 'unqualified'})]:
            with self.subTest(field=field):
                board = deepcopy(self.board)
                node = board['os_overrides'][pro.D93]
                parts = field.split('.')
                for part in parts[:-1]:
                    node = node[part]
                node[parts[-1]] = wrong
                with self.assertRaises(ValueError):
                    pro.check_overlay(board)

    def test_page_size_and_ufs_are_independent(self):
        for table, key, wrong in [('arch', 'page_size', 4096), ('userdata', 'lba_bytes', 16384),
                                  ('payload', 'dram_size', '0x300000000')]:
            with self.subTest(field=key):
                board = deepcopy(self.board)
                board[table][key] = wrong
                with self.assertRaises(ValueError):
                    pro.check_overlay(board)

    def test_archive_mismatch_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            expected = {'member_sha256': {}}
            for name in self.profile['donor']['manifest_digests']:
                blob = name.encode('ascii')
                (root / name).write_bytes(blob)
                expected['member_sha256'][name] = hashlib.sha256(blob).hexdigest()
            self.assertEqual(len(pro.verify_archives(root, self.profile, expected)), 2)
            (root / name).write_bytes(b'wrong')
            with self.assertRaisesRegex(ValueError, 'SHA-256'):
                pro.verify_archives(root, self.profile, expected)

    def test_incomplete_or_wrong_restore_rejected_before_zip(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'sample.ipsw'
            path.write_bytes(b'not a firmware image')
            with self.assertRaisesRegex(ValueError, 'size'):
                pro.verify_ipsw(path, self.profile)
            self.profile['donor']['ipsw_bytes'] = path.stat().st_size
            with self.assertRaisesRegex(ValueError, 'whole IPSW SHA-256'):
                pro.verify_ipsw(path, self.profile)


if __name__ == '__main__':
    unittest.main()
