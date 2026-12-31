#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Only tiny fabricated headers, data and plist objects; no disk utilities or real images."""
import hashlib
import json
from pathlib import Path
import plistlib
import runpy
import struct
import tempfile
import unittest
import uuid

HERE = Path(__file__).resolve().parent
TOOL = runpy.run_path(str(HERE / 'check-d93-root.py'))
check = TOOL['check']


class RootTest(unittest.TestCase):
    def setUp(self):
        self.dir = Path(self.enterContext(tempfile.TemporaryDirectory(dir=HERE)))
        self.containers = []
        self.rows = {}
        self.capture = {'manifest_sha256': TOOL['MANIFEST_SHA256'], 'read_only': True, 'windows': self.rows}
        for i, name in enumerate(('OS', 'SystemOS'), 1):
            container = uuid.UUID(int=i)
            raw = bytearray(8192)
            struct.pack_into('<4sIQ', raw, 32, b'NXSB', 4096, 2)
            raw[72:88] = container.bytes
            raw[-1] = i
            (self.dir / f'{name}.raw.dmg').write_bytes(raw)
            store, ref = ('disk4', 'disk5') if i == 1 else ('disk40', 'disk41')
            volume = {'APFSVolumeUUID': str(uuid.UUID(int=i + 10)), 'DeviceIdentifier': ref + 's1',
                      'Roles': ['System'] if i == 1 else [], 'VolumeReadOnly': True}
            self.containers.append({'APFSContainerUUID': str(container), 'ContainerReference': ref,
                                    'CapacityCeiling': len(raw), 'PhysicalStores': [{'DeviceIdentifier': store}],
                                    'Volumes': [volume]})
            self.rows[name] = {'member': TOOL['MEMBERS'][name], 'image_sha256': hashlib.sha256(raw).hexdigest(),
                               'store': store, 'volume': volume['DeviceIdentifier']}

    def save(self):
        plist = plistlib.dumps({'Containers': self.containers[::-1]}, fmt=plistlib.FMT_BINARY)
        (self.dir / 'apfs-list.plist').write_bytes(plist)
        self.capture['apfs_list_sha256'] = hashlib.sha256(plist).hexdigest()
        (self.dir / 'capture.json').write_text(json.dumps(self.capture), encoding='utf-8')

    def test_candidate_skips_other_volumes_and_never_writes(self):
        self.containers[0]['Volumes'].insert(0, {'DeviceIdentifier': 'disk5s2', 'Roles': ['Data'],
                                                'APFSVolumeUUID': str(uuid.UUID(int=123))})
        self.save()
        before = {f.name: f.read_bytes() for f in self.dir.iterdir()}
        result = check(self.dir)
        self.assertEqual(result['status'], 'candidate-only')
        self.assertEqual(result['windows']['OS']['volume_uuid'], str(uuid.UUID(int=11)).upper())
        self.assertEqual(result['windows']['SystemOS']['roles'], [])
        self.assertEqual(before, {f.name: f.read_bytes() for f in self.dir.iterdir()})

    def test_wrong_capture_or_mutated_tail(self):
        self.save()
        (self.dir / 'apfs-list.plist').write_bytes(b'unrelated')
        with self.assertRaisesRegex(ValueError, 'listing'):
            check(self.dir)
        self.save()
        with (self.dir / 'SystemOS.raw.dmg').open('r+b') as target:
            target.seek(-1, 2)
            target.write(b'X')
        with self.assertRaisesRegex(ValueError, 'raw SHA-256'):
            check(self.dir)

    def test_mixed_or_ambiguous_evidence(self):
        entry = self.containers[0]
        for obj, key, wrong in ((self.capture, 'read_only', False), (self.capture, 'manifest_sha256', '0' * 64),
                                (self.rows['OS'], 'member', self.rows['SystemOS']['member']),
                                (self.rows['SystemOS'], 'image_sha256', next(iter(TOOL['D64_HASHES']))),
                                (entry, 'APFSContainerUUID', str(uuid.UUID(int=19))),
                                (entry, 'CapacityCeiling', 4096), (entry, 'Volumes', entry['Volumes'] * 2),
                                (entry['Volumes'][0], 'Roles', ['Data']), (entry['Volumes'][0], 'VolumeReadOnly', False),
                                (entry['Volumes'][0], 'APFSVolumeUUID', next(iter(TOOL['D64_UUIDS']))),
                                (entry['Volumes'][0], 'APFSVolumeUUID', str(uuid.UUID(int=12))),
                                (self.rows['OS'], 'store', 'disk40'), (self.rows['OS'], 'volume', 'disk41s1')):
            with self.subTest(key=key, wrong=wrong):
                old = obj[key]
                obj[key] = wrong
                self.save()
                with self.assertRaises(ValueError):
                    check(self.dir)
                obj[key] = old

    def test_reject_relabelled_windows_and_duplicate_capture_keys(self):
        a = self.dir / 'OS.raw.dmg'
        b = self.dir / 'SystemOS.raw.dmg'
        first, second = a.read_bytes(), b.read_bytes()
        a.write_bytes(second)
        b.write_bytes(first)
        self.rows['OS']['image_sha256'] = hashlib.sha256(second).hexdigest()
        self.rows['SystemOS']['image_sha256'] = hashlib.sha256(first).hexdigest()
        self.save()
        with self.assertRaisesRegex(ValueError, 'NXSB UUID'):
            check(self.dir)
        (self.dir / 'capture.json').write_text('{"read_only": false, "read_only": true}', encoding='utf-8')
        with self.assertRaisesRegex(ValueError, 'duplicate capture field'):
            check(self.dir)

    def test_wrong_geometry_and_non_regular_input(self):
        self.save()
        sample = self.dir / 'OS.raw.dmg'
        with sample.open('r+b') as target:
            target.seek(40)
            target.write(struct.pack('<Q', 3))
        with self.assertRaisesRegex(ValueError, 'geometry'):
            check(self.dir)
        sample.rename(self.dir / 'synthetic-bytes')
        sample.mkdir()
        with self.assertRaisesRegex(ValueError, 'regular file'):
            check(self.dir)
        for rejected in ('/dev/never-open', r'\\.\PhysicalDrive0', '//invalid/never-open'):
            with self.subTest(path=rejected), self.assertRaisesRegex(ValueError, 'device|local directory'):
                check(rejected)


if __name__ == '__main__':
    unittest.main()
