#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Synthetic declarations only. No Apple files, lzfse, network, device or ABI inputs."""
import hashlib
from pathlib import Path
import plistlib
import runpy
import struct
import tempfile
import unittest
import uuid

HERE = Path(__file__).resolve().parent
TOOL = runpy.run_path(str(HERE / 'check-d93-interfaces.py'))
inspect = TOOL['inspect_collection']
HID = 'com.apple.iokit.IOHIDFamily'
EVENT = 'com.apple.iokit.IOHIDEventDriver'
GRAPHICS = 'com.apple.iokit.IOMobileGraphicsFamily'
SURFACE = 'com.apple.iokit.IOSurface'
PAGE = 2048  # deliberately non-kernel stride for tiny synthetic images


def command(code, data):
    data += bytes(-len(data) % 8)
    return struct.pack('<2I', code, len(data) + 8) + data


def segment(name, start, size, section=None):
    payload = struct.pack('<16s4Q4I', name, start, size, start, size, 0, 0, int(bool(section)), 0)
    if section:
        key, pos, n = section
        payload += struct.pack('<16s16sQQ8I', key, name, pos, n, pos, 0, 0, 0, 0, 0, 0, 0)
    return command(0x19, payload)


def header(kind, commands, subtype=0xc0000002):
    data = b''.join(commands)
    return struct.pack('<8I', 0xfeedfacf, 0x0100000c, subtype, kind, len(commands), len(data), 0, 0) + data


class Collection:
    """Small fileset with one executable, one image per family, and a codeless HID event record."""
    def __init__(self):
        self.rows = {}
        self.names = {}
        self.subtype = {}
        self.ids = {}
        for index, (key, (ver, compat, markers)) in enumerate(TOOL['BUNDLES'].items(), 1):
            self.ids[key] = uuid.UUID(int=index).bytes
            self.rows[key] = {'CFBundleIdentifier': key, 'CFBundleExecutable': key.split('.')[-1],
                              'CFBundleVersion': ver, 'OSBundleCompatibleVersion': compat, 'OSBundleUUID': self.ids[key]}
            self.names[key] = list(markers)
        self.rows[EVENT] = {'CFBundleIdentifier': EVENT, 'CFBundleVersion': '2.0.0', 'IOKitPersonalities': {
            str(i): {'IOClass': 'IOHIDEventDriver', 'IOProviderClass': 'IOHIDInterface', 'CFBundleIdentifier': HID}
            for i in range(4)}}
        for child, (parent, version) in TOOL['DEPENDENCIES'].items():
            self.rows[child]['OSBundleLibraries'] = {parent: version}

    def build(self):
        children, items = [], []
        for i, key in enumerate(['com.apple.kernel', *self.names], 1):
            start = i * PAGE
            items.append(command(0x80000035, struct.pack('<QQII', start, start, 32, 0) + key.encode() + b'\0'))
            strings = b'\0'.join(s.encode() for s in self.names.get(key, [])) + b'\0'
            commands = [segment(b'__TEXT', start, PAGE, (b'__cstring', start + 512, len(strings))),
                        segment(b'__LINKEDIT', 0, 0), command(0x1b, self.ids.get(key, bytes([1]) * 16)),
                        command(2, bytes(16))]
            if i == 1:
                commands.append(command(0x32, struct.pack('<6I', 2, 0x120600, 0x120600, 1, 0, 0)))
            image = header(2 if i == 1 else 11, commands, self.subtype.get(key, 0xc0000002))
            children.append((image.ljust(512, b'\0') + strings).ljust(PAGE, b'\0'))
        metadata = plistlib.dumps({'_PrelinkInfoDictionary': list(self.rows.values())})
        start = PAGE * (1 + len(children))
        outer = header(12, [segment(b'__TEXT', 0, PAGE), segment(b'__PRELINK_TEXT', PAGE, start - PAGE),
                            segment(b'__PRELINK_INFO', start, len(metadata), (b'__info', start, len(metadata))),
                            segment(b'__LINKEDIT', 0, 0), *items], subtype=2)
        return outer.ljust(PAGE, b'\0') + b''.join(children) + metadata


class InterfaceTest(unittest.TestCase):
    def test_roles_and_distinct_version_fields(self):
        data = Collection().build()
        info = inspect(data)
        self.assertEqual((info['fileset_entries'], info['metadata_rows']), (9, 9))
        self.assertEqual(info['kernel']['scope'], 'identity-only')
        bundles = info['bundles']
        self.assertEqual(bundles[GRAPHICS]['checked_dependency'],
                         {'bundle': SURFACE, 'declared_version': '52.7.0', 'observed_bundle_version': '372.5.2'})
        self.assertEqual(bundles[SURFACE]['declared_compatible_version'], '1.0')
        self.assertTrue(bundles[EVENT]['metadata_only'])
        self.assertEqual(bundles[EVENT]['executable_bundle'], HID)
        self.assertEqual(bundles[EVENT]['checked_dependency']['declared_version'], '1.5')
        self.assertEqual(bundles[HID]['bundle_version'], '2.0.0')
        self.assertIn('IOHIDDevice', bundles[HID]['class_name_markers'])
        self.assertEqual(TOOL['GROUPS'], {
            'legacy-display': GRAPHICS, 'hid-device': HID, 'hid-event': EVENT, 'fileset-symbols': 'com.apple.kernel',
            'usb-xdci': 'com.apple.driver.AppleUSBXDCI', 'usb-xhci': 'com.apple.driver.usb.AppleUSBXHCI',
            'ioaccelerator-base': 'com.apple.iokit.IOGPUFamily',
        })
        self.assertEqual(len(bundles), 9)
        self.assertEqual(sum('checked_dependency' in b for b in bundles.values()), 5)

    def test_required_local_samples(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp).resolve()
            with self.assertRaises(FileNotFoundError):
                TOOL['check'](directory)
            manifest = directory / 'BuildManifest.plist'
            manifest.write_bytes(bytes(471671))
            with self.assertRaisesRegex(ValueError, 'SHA-256'):
                TOOL['check'](directory)
            self.assertEqual(manifest.read_bytes(), bytes(471671))
            with self.assertRaises(FileNotFoundError):
                TOOL['read_sample'](directory, TOOL['KC_NAME'], 0, '')
            (directory / TOOL['KC_NAME']).mkdir()
            with self.assertRaisesRegex(ValueError, 'regular file'):
                TOOL['read_sample'](directory, TOOL['KC_NAME'], 0, '')
            with self.assertRaisesRegex(ValueError, 'wrong size'):
                TOOL['read_sample'](directory, manifest.name, 471670, hashlib.sha256(bytes(471671)).hexdigest())
        for path in ('/dev/never-open', '//invalid/never-open', r'\\.\PhysicalDrive0'):
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, 'device|local directory'):
                TOOL['check'](path)

    def test_donor_selection(self):
        record = {'Info': {'Variant': 'Customer Erase Install (IPSW)', 'DeviceClass': 'd93ap'},
                  'Ap,Target': 'D93AP', 'Ap,ProductType': 'iPhone17,1', 'ApChipID': '0x8140', 'ApBoardID': '0x0C',
                  'Manifest': {'KernelCache': {'Info': {'Path': 'kernelcache.release.iphone17'}, 'Digest': bytes(48)}}}
        manifest = {'ProductVersion': '18.6.2', 'ProductBuildVersion': '22G100',
                    'SupportedProductTypes': ['iPhone17,1'], 'BuildIdentities': [record]}
        self.assertEqual(TOOL['kernel_digest'](manifest), bytes(48))
        for node, key, bad in ((manifest, 'SupportedProductTypes', ['iPhone14,3']), (record, 'Ap,Target', 'D94AP'),
                               (record, 'Ap,ProductType', 'iPhone17,2'), (record['Info'], 'Variant', 'Recovery'),
                               (record['Manifest']['KernelCache']['Info'], 'Path', '../other')):
            original = node[key]
            node[key] = bad
            with self.subTest(key=key), self.assertRaises(ValueError):
                TOOL['kernel_digest'](manifest)
            node[key] = original

    def test_lzfse_field_bounds(self):
        fields = b'\x16\x04IM4P\x16\x04krnl\x16\x01x\x04\x04bvx2'
        raw = b'\x30' + bytes([len(fields)]) + fields
        self.assertEqual(TOOL['compressed_kernel'](raw), b'bvx2')
        for bad in (raw[:-1], raw + b'!', raw.replace(b'krnl', b'dtre'), raw.replace(b'bvx2', b'????'),
                    raw.replace(b'\x04\x04bvx2', b'\x04\x7fbvx2'), b'\x30\x80', b'\x30\x85'):
            with self.subTest(data=bad), self.assertRaises(ValueError):
                TOOL['compressed_kernel'](bad)

    def test_wrong_architecture_truncation_or_mapping(self):
        obj = Collection()
        obj.subtype[HID] = 2  # low bits alone match, full inner flags don't
        with self.assertRaisesRegex(ValueError, 'subtype'):
            inspect(obj.build())
        data = Collection().build()
        for bad in (data[:18], data[:PAGE], data[:-1], data[:8] + bytes(4) + data[12:],
                    data[:PAGE + 4] + bytes(4) + data[PAGE + 8:]):
            with self.subTest(size=len(bad)), self.assertRaises(ValueError):
                inspect(bad)
        # Put the first child outside the outer segment's file mapping.
        at = data.index(b'com.apple.kernel\0') - 32
        with self.assertRaisesRegex(ValueError, 'fileset entry'):
            inspect(data[:at + 16] + struct.pack('<Q', PAGE + 8) + data[at + 24:])

    def test_event_metadata_not_an_image(self):
        obj = Collection()
        obj.names[EVENT] = ['IOHIDEventDriver']
        with self.assertRaisesRegex(ValueError, 'standalone'):
            inspect(obj.build())
        for attr, value in [('CFBundleExecutable', 'IOHIDEventDriver'), ('OSBundleUUID', bytes(16)),
                            ('CFBundleIdentifier', EVENT + 'SafeBoot'), ('IOKitPersonalities', {})]:
            obj = Collection()
            obj.rows[EVENT][attr] = value
            with self.subTest(attr=attr), self.assertRaises(ValueError):
                inspect(obj.build())
        for key in ('IOClass', 'IOProviderClass', 'CFBundleIdentifier'):
            obj = Collection()
            obj.rows[EVENT]['IOKitPersonalities']['3'][key] = 'other'
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, 'conflicting HID'):
                inspect(obj.build())

    def test_metadata_conflicts_and_missing_dependencies(self):
        for key, value in [('CFBundleIdentifier', GRAPHICS), ('CFBundleVersion', '3.0'),
                           ('OSBundleCompatibleVersion', '0'), ('CFBundleExecutable', 'Other'),
                           ('OSBundleUUID', bytes(16))]:
            obj = Collection()
            obj.rows[HID][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                inspect(obj.build())
        obj = Collection()
        obj.ids[HID] = obj.rows[HID]['OSBundleUUID'] = obj.ids[GRAPHICS]
        with self.assertRaisesRegex(ValueError, 'duplicate image UUID'):
            inspect(obj.build())
        for key, (provider, _) in TOOL['DEPENDENCIES'].items():
            for wrong in ({}, {provider: '99.0'}):
                obj = Collection()
                obj.rows[key]['OSBundleLibraries'] = wrong
                with self.subTest(key=key, declaration=wrong), self.assertRaisesRegex(ValueError, 'dependency'):
                    inspect(obj.build())
        for table in ('names', 'rows'):
            obj = Collection()
            del getattr(obj, table)[SURFACE]
            with self.subTest(table=table), self.assertRaisesRegex(ValueError, 'missing fileset'):
                inspect(obj.build())

    def test_class_names_must_be_exact_and_in_the_owner(self):
        for key, name in [(GRAPHICS, 'IOMobileFramebufferLegacy'), (HID, 'IOHIDDevice'), (HID, 'IOHIDEventDriver'),
                          ('com.apple.driver.AppleUSBXDCI', 'AppleUSBXDCI'),
                          ('com.apple.driver.usb.AppleUSBXHCI', 'AppleUSBXHCI'),
                          ('com.apple.iokit.IOGPUFamily', 'IOAcceleratorES')]:
            obj = Collection()
            obj.names[key].remove(name)
            obj.names[key].append(name + 'Extra')
            obj.names[SURFACE].append(name)
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, 'class-name marker'):
                inspect(obj.build())


if __name__ == '__main__':
    unittest.main()
