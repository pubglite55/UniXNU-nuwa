#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Negative checks for D93AP profile separation. No Apple firmware or network needed."""
from copy import deepcopy
import hashlib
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
        self.assertNotIn('root', self.profile)
        self.assertNotIn('root_match_volume_uuid', self.profile.get('payload', {}).get('adt', {}))
        self.assertNotIn('--allow-missing', self.profile['kernel']['prelink']['extra_args'])

    def test_no_cross_donor_fallback(self):
        for field, wrong in [('board.example', False), ('payload.adt.chip_id', '8110'),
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
