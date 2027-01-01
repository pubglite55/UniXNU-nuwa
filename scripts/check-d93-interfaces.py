#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Check D93AP 22G100 stock device declarations, not ABI, link or runtime behavior.

Read only BuildManifest.plist and kernelcache.release.iphone17 in --samples.
Python 3.11+ and lzfse. No IPSW, device, network, ABI fixtures or generated files.
"""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import runpy
import struct
import sys
from xml.parsers.expat import ExpatError

if __name__ == '__main__':
    sys.dont_write_bytecode = True

import d93_profile
import d93_samples
from kernel_pages import (Image, LC_FILESET_ENTRY, LC_SYMTAB, LC_UUID, MH_FILESET,
                          one, require, unpack)

# Share only the bounded local-input helpers. Never run a volume check here.
LOCAL = runpy.run_path(str(Path(__file__).with_name('check-d93-root.py')))
KC_NAME = 'kernelcache.release.iphone17'
KERNEL = 'com.apple.kernel'
GRAPHICS = 'com.apple.iokit.IOMobileGraphicsFamily'
SURFACE = 'com.apple.iokit.IOSurface'
HID = 'com.apple.iokit.IOHIDFamily'
EVENT = 'com.apple.iokit.IOHIDEventDriver'
XDCI = 'com.apple.driver.AppleUSBXDCI'
XHCI = 'com.apple.driver.usb.AppleUSBXHCI'
DEVICE = 'com.apple.iokit.IOUSBDeviceFamily'
HOST = 'com.apple.iokit.IOUSBHostFamily'
GPU = 'com.apple.iokit.IOGPUFamily'
MH_KEXT_BUNDLE, LC_BUILD_VERSION = 11, 0x32

# Observed in this pinned donor only: CFBundleVersion, OSBundleCompatibleVersion,
# and exact class-name markers scoped to that one's __TEXT,__cstring. A marker
# is not a symbol, an export, a class registration or a method signature.
BUNDLES = {
    GRAPHICS: ('343.0.0', '1.0', ('IOMobileFramebufferLegacy', 'IOMobileFramebuffer')),
    SURFACE: ('372.5.2', '1.0', ('IOSurface', 'IOSurfaceRoot')),
    HID: ('2.0.0', '1.0.0b1', ('IOHIDDevice', 'IOHIDInterface', 'IOHIDEventDriver', 'IOHIDEventService', 'IOHIDEvent')),
    XDCI: ('1.0', '1.0.0', ('AppleUSBXDCI',)),
    XHCI: ('1.2', '1.2', ('AppleUSBXHCI',)),
    DEVICE: ('2.0.0', '2.0.0', ('IOUSBDeviceController',)),
    HOST: ('1.2', '1.0.1', ('IOUSBHostDevice',)),
    GPU: ('104.6.1', '2.0.0', ('IOAcceleratorES',)),
}
# Consumer -> (provider, version declared in OSBundleLibraries). These are
# independently pinned declarations, NOT equality checks against provider versions.
DEPENDENCIES = {
    GRAPHICS: (SURFACE, '52.7.0'), EVENT: (HID, '1.5'), GPU: (SURFACE, '52.6.0'),
    XDCI: (DEVICE, '2.0'), XHCI: (HOST, '1.2'),
}
GROUPS = {
    'legacy-display': GRAPHICS, 'hid-device': HID, 'hid-event': EVENT,
    'usb-xdci': XDCI, 'usb-xhci': XHCI, 'ioaccelerator-base': GPU, 'fileset-symbols': KERNEL,
}


class UniqueFields(dict):
    def __setitem__(self, key, value):
        require(key not in self, 'duplicate plist key')
        super().__setitem__(key, value)


def read_sample(directory, name, expected_size, digest):
    with LOCAL['regular'](directory / name) as (f, size):
        require(size == expected_size, f'{name}: wrong size')
        data = f.read(size + 1)
    require(len(data) == expected_size and hashlib.sha256(data).hexdigest() == digest,
            f'{name}: SHA-256 mismatch')
    return data


def kernel_digest(manifest):
    first = manifest['BuildIdentities'][0]
    require((manifest['ProductVersion'], manifest['ProductBuildVersion'], manifest['SupportedProductTypes']) ==
            ('18.6.2', '22G100', ['iPhone17,1']), 'wrong release or model')
    require((first['Info']['Variant'], first['Info']['DeviceClass'], first['Ap,Target'], first['Ap,ProductType'],
             first['ApChipID'], first['ApBoardID']) ==
            ('Customer Erase Install (IPSW)', 'd93ap', 'D93AP', 'iPhone17,1', '0x8140', '0x0C'),
            'wrong Customer Erase identity')
    item = first['Manifest']['KernelCache']
    require(item['Info']['Path'] == KC_NAME and isinstance(item['Digest'], bytes) and len(item['Digest']) == 48,
            'unexpected KernelCache manifest record')
    return item['Digest']


def compressed_kernel(raw):
    """Read only the definite-length, plain LZFSE field of an already hash-checked IM4P."""
    def field(data, pos, tag):
        require(pos + 2 <= len(data) and data[pos] == tag, 'invalid IM4P field')
        size = data[pos + 1]
        pos += 2
        if size & 0x80:
            width = size & 0x7f
            require(1 <= width <= 4 and pos + width <= len(data) and data[pos], 'invalid IM4P length')
            size = int.from_bytes(data[pos:pos + width], 'big')
            require(size >= 128, 'noncanonical IM4P length')
            pos += width
        require(pos + size <= len(data), 'truncated IM4P')
        return data[pos:pos + size], pos + size

    seq, end = field(memoryview(raw), 0, 0x30)
    require(end == len(raw), 'trailing IM4P bytes')
    tag, at = field(seq, 0, 0x16)
    kind, at = field(seq, at, 0x16)
    _, at = field(seq, at, 0x16)
    payload, _ = field(seq, at, 4)
    require(tag == b'IM4P' and kind == b'krnl' and payload[:4] == b'bvx2', 'expected plain LZFSE KernelCache')
    return bytes(payload)


def section(image, name):
    region = one((s for s in image.sections if s.name == name), name)
    require(region.size, f'empty {name}')
    return image.data[region.offset:region.offset + region.size]


def index_bundles(data):
    rows = plistlib.loads(data.rstrip(b'\0'), dict_type=UniqueFields)['_PrelinkInfoDictionary']
    require(isinstance(rows, list), 'invalid prelink metadata')
    by_id = {}
    for row in rows:
        key = row['CFBundleIdentifier']
        require(isinstance(key, str) and key and key not in by_id, 'invalid or duplicate metadata ID')
        by_id[key] = row
    return by_id


def check_event(rows):
    event = rows.get(EVENT, {})
    require(event.get('CFBundleVersion') == '2.0.0' and 'CFBundleExecutable' not in event and
            'OSBundleUUID' not in event, 'expected the metadata-only IOHIDEventDriver bundle')
    personalities = event.get('IOKitPersonalities')
    require(isinstance(personalities, dict) and len(personalities) == 4, 'expected four HID event personalities')
    for entry in personalities.values():
        require((entry.get('IOClass'), entry.get('IOProviderClass'), entry.get('CFBundleIdentifier')) ==
                ('IOHIDEventDriver', 'IOHIDInterface', HID), 'conflicting HID event personality')
    return {'bundle_version': event['CFBundleVersion'], 'metadata_only': True, 'personalities': len(personalities),
            'class': 'IOHIDEventDriver', 'provider_class': 'IOHIDInterface', 'executable_bundle': HID}


def image_id(image):
    # Preserve the exact CPU subtype (including its high bits) in this donor.
    require(unpack(image.data, image.text.offset + 8, 'I') == (0xc0000002,), 'unexpected inner arm64e subtype')
    require(unpack(image.data, image.command(LC_SYMTAB, 24), '4I')[1] == 0, 'expected stripped symbol table')
    start = image.command(LC_UUID, 24)
    value = image.data[start:start + 16]
    require(any(value), 'empty image UUID')
    return value


def check_bundle(outer, location, key, row):
    vm, start = location
    image = Image(outer.data, start, MH_KEXT_BUNDLE)
    require(image.text.vm == vm, f'{key}: fileset header mismatch')
    for segment in image.segments:
        if segment.size:
            require(outer.offset(segment.vm, segment.size) == segment.offset, f'{key}: inconsistent fileset mapping')
    require(image_id(image) == row.get('OSBundleUUID'), f'{key}: bundle/image UUID mismatch')
    version, compatible, markers = BUNDLES[key]
    require((row.get('CFBundleExecutable'), row.get('CFBundleVersion'), row.get('OSBundleCompatibleVersion')) ==
            (key.rsplit('.', 1)[1], version, compatible), f'{key}: conflicting bundle declarations')
    pool = section(image, '__TEXT,__cstring')
    require(pool.endswith(b'\0'), f'{key}: truncated class-name pool')
    names = set(pool.split(b'\0'))
    require(all(name.encode('ascii') in names for name in markers), f'{key}: missing exact class-name marker')
    return {'arch': 'arm64e', 'bundle_version': version, 'declared_compatible_version': compatible,
            'uuid_matches_image': True, 'class_name_markers': list(markers), 'symtab_entries': 0}


def inspect_collection(kc):
    outer = Image(kc, 0, MH_FILESET)
    require(unpack(kc, 8, 'I') == (2,), 'unexpected fileset arm64e subtype')
    # kernel() validates ALL entry names, uniqueness, mapped headers and the kernel segments.
    kernel = outer.kernel()
    kernel_id = image_id(kernel)
    build = unpack(kc, kernel.command(LC_BUILD_VERSION, 32), '4I')
    require(build == (2, 0x120600, 0x120600, 1), 'unexpected kernel platform or build version')
    entries = {}
    for pos, length in outer.commands[LC_FILESET_ENTRY]:
        vm, offset, index, _ = unpack(kc, pos + 8, 'QQII')
        key = kc[pos + index:pos + length].split(b'\0', 1)[0].decode('ascii')
        entries[key] = (vm, offset)
    require(EVENT not in entries, 'IOHIDEventDriver must not be a standalone fileset image')
    rows = index_bundles(section(outer, '__PRELINK_INFO,__info'))
    bundles = {EVENT: check_event(rows)}
    for key in BUNDLES:
        require(key in entries and key in rows, f'{key}: missing fileset image or metadata')
        bundles[key] = check_bundle(outer, entries[key], key, rows[key])
    uuids = [kernel_id, *(rows[key]['OSBundleUUID'] for key in BUNDLES)]
    require(len(set(uuids)) == len(uuids), 'duplicate image UUID')
    for consumer, (provider, declared) in DEPENDENCIES.items():
        requested = rows[consumer].get('OSBundleLibraries', {}).get(provider)
        require(requested == declared, f'{consumer}: missing or conflicting {provider} dependency')
        bundles[consumer]['checked_dependency'] = {'bundle': provider, 'declared_version': requested,
                                                    'observed_bundle_version': bundles[provider]['bundle_version']}
    return {'fileset_entries': len(entries), 'metadata_rows': len(rows), 'bundles': bundles,
            'kernel': {'arch': 'arm64e', 'platform': 'iOS', 'min_os': '18.6.0', 'sdk': '18.6.0',
                       'symtab_entries': 0, 'scope': 'identity-only'}}


def check(samples):
    directory = LOCAL['local_directory'](samples)
    profile = d93_profile.check_overlay(d93_profile.read_toml(d93_profile.DEVICE / 'board.toml'))
    prelink = profile['kernel']['prelink']
    require(profile['os']['arch'] == 'arm64e' and BUNDLES.keys() <= set(prelink['roots']) and
            EVENT not in prelink['roots'], 'wrong D93AP architecture or device roots')
    manifest = read_sample(directory, 'BuildManifest.plist', 471671, d93_samples.MANIFEST_SHA256)
    expected = kernel_digest(plistlib.loads(manifest, dict_type=UniqueFields))
    original = profile['ipsw']['sha256'][KC_NAME]
    raw = read_sample(directory, KC_NAME, d93_samples.SAMPLE_SIZES['KernelCache'], original)
    require(hashlib.sha384(raw).digest() == expected, 'KernelCache manifest SHA-384 mismatch')
    import lzfse
    try:
        kc = lzfse.decompress(compressed_kernel(raw))
    except lzfse.error as exc:
        raise ValueError('KernelCache decompression failed') from exc
    digest = hashlib.sha256(kc).hexdigest()
    require(len(kc) == 68419584 and digest == prelink['kernelcache_sha256'], 'decoded KernelCache identity mismatch')
    d93_samples._fileset(kc, prelink['roots'])
    result = inspect_collection(kc)
    require(result['metadata_rows'] == 313, 'unexpected prelink metadata count')
    return {'status': 'declarations-only', 'profile': d93_profile.D93, 'product': 'iPhone17,1',
            'manifest_sha256': d93_samples.MANIFEST_SHA256, 'im4p_sha256': original, 'kernelcache_sha256': digest,
            'preflight_only': True, 'abi_verified': False, 'kernel_symbols_verified': False,
            'target_link_verified': False, 'prelink_verified': False, 'hardware_verified': False,
            'dependency_compatibility_verified': False, 'group_sources': GROUPS, **result}


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument('--samples', required=True, help='flat donor directory; no IPSW or mounted volume')
    args = parser.parse_args()
    try:
        result = check(args.samples)
    except ImportError:
        parser.error('the Python lzfse module is required for the sample check')
    except OSError:
        parser.error('expected readable local BuildManifest.plist and kernelcache.release.iphone17')
    except ValueError as exc:
        parser.error(f'D93AP declarations rejected: {exc}')
    except (KeyError, IndexError, AttributeError, TypeError, struct.error, plistlib.InvalidFileException, ExpatError):
        parser.error('invalid D93AP profile, manifest or collection metadata')
    print(json.dumps(result, indent=2, sort_keys=True))


if __name__ == '__main__':
    main()
