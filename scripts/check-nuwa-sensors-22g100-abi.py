#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Validate the pinned 22G100 IOHIDEventDriver/IOHIDEvent ABI fixture used by the nuwa sensor HID hooks.

With --kernelcache (and kits/XnuPrelink/kc_image.py, or --kc-image DIR) this also re-qualifies every recorded vtable
slot and the two IOHIDEvent constructor bodies against the original 22G100 kernelcache.
"""
import argparse
import hashlib
import json
import re
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]


def load_image_class(kc_dir):
    if kc_dir:
        sys.path.insert(0, str(kc_dir))
    from kc_image import Image
    return Image


def check_fixture(fixture, raw=None, image_cls=None):
    errors = []
    required = ('kernelcache_sha256', 'collection_slide', 'driver_vtable', 'driver_slot_count', 'driver_methods',
                'driver_slots', 'bindings', 'qualification')
    for key in required:
        if key not in fixture:
            errors.append(f'missing fixture key {key}')
    if errors:
        return errors
    sha = fixture['kernelcache_sha256']
    if not isinstance(sha, str) or len(sha) != 64 or any(c not in '0123456789abcdef' for c in sha):
        errors.append('kernelcache_sha256 is not a lowercase sha256')
    slide = int(fixture['collection_slide'], 16)
    vtable = int(fixture['driver_vtable'], 16)
    slots = fixture['driver_slots']
    count = int(fixture['driver_slot_count'])
    if count != 220 or len(slots) != 220:
        errors.append(f'driver_slots must be 220 entries (count={count}, len={len(slots)})')
    if vtable + count * 8 - 1 >= 1 << 64:
        errors.append('driver_vtable range overflows')
    for index, entry in enumerate(slots):
        if len(entry) != 2:
            errors.append(f'slot {index}: expected [target, diversity]')
            continue
        target, diversity = int(entry[0], 16), int(entry[1], 16)
        if not (0xfffffff000000000 <= target <= 0xffffffffffffffff):
            errors.append(f'slot {index}: target {target:#x} is not a kernel text address')
        if diversity > 0xffff:
            errors.append(f'slot {index}: diversity {diversity:#x} does not fit 16 bits')
    methods = {k: int(v) for k, v in fixture['driver_methods'].items()}
    if methods != {'setProperties': 44, 'dispatchEvent': 198, 'copyEvent': 201}:
        errors.append(f'unexpected driver_methods {methods}')
    bindings = {k: int(v, 16) for k, v in fixture['bindings'].items()}
    for name in bindings:
        if not re.fullmatch(r'_[A-Za-z_][A-Za-z0-9_]*', name):
            errors.append(f'binding {name!r} is not a Mach-O symbol (leading underscore + identifier)')
    for slot, name in ((44, '_nuwa_hid_driver_set_properties'), (198, '_nuwa_hid_driver_dispatch_event'),
                       (201, '_nuwa_hid_driver_copy_event')):
        if slot < len(slots) and bindings.get(name) != int(slots[slot][0], 16):
            errors.append(f'{name} does not match slot {slot}')
    for name in ('_nuwa_event_ambient_light', '_nuwa_event_proximity'):
        if not bindings.get(name):
            errors.append(f'missing binding {name}')
    source_path = ROOT / 'package/NuwaSensorHid.cpp'
    if source_path.is_file():
        source = source_path.read_text(encoding='utf-8')
        for name in sorted(set(re.findall(r'\b(nuwa_(?:event|hid_driver)_[A-Za-z0-9_]+)\s*\(', source))):
            if f'_{name}' not in bindings:
                errors.append(f'package/NuwaSensorHid.cpp references {name} but fixture has no _{name} binding')
    else:
        errors.append('missing package/NuwaSensorHid.cpp')
    qualification = fixture['qualification']
    for name in ('ambient_light', 'proximity'):
        body = qualification.get(name, {})
        if not body.get('va') or not body.get('size') or len(body.get('sha256', '')) != 64:
            errors.append(f'qualification.{name} is incomplete')
    for name in ('set_properties_prefix', 'copy_event_prefix'):
        if not qualification.get(name):
            errors.append(f'qualification.{name} is missing')
    if raw is None:
        return errors
    if hashlib.sha256(raw).hexdigest() != sha:
        errors.append('kernelcache sha256 does not match the fixture pin')
        return errors
    if image_cls is None:
        errors.append('kernelcache image parser not available')
        return errors
    image = image_cls(raw)
    fixups = image.fixups()
    if image.read(vtable - 16, 16) != b'\x00' * 16:
        errors.append('original IOHIDEventDriver vtable header is not zero')
    for index, entry in enumerate(slots):
        found = fixups.get(vtable + 8 * index)
        if not found:
            errors.append(f'slot {index}: no chained fixup at {vtable + 8 * index:#x}')
            continue
        target, auth, key, diversity, addr_div = found
        if (auth, key, addr_div) != (1, 0, 1):
            errors.append(f'slot {index}: unexpected fixup auth={auth} key={key} addr_div={addr_div}')
        if target + slide != int(entry[0], 16) or diversity != int(entry[1], 16):
            errors.append(f'slot {index}: kernelcache {target:#x}/{diversity:#x} != fixture {entry}')
    for name in ('ambient_light', 'proximity'):
        body = qualification[name]
        va, size = int(body['va'], 16), int(body['size'])
        data = image.read(va, size)
        if len(data) != size or hashlib.sha256(data).hexdigest() != body['sha256']:
            errors.append(f'qualification.{name}: constructor bytes differ from {body["sha256"]}')
    for name, key, binding in (('set_properties_prefix', 'set_properties_prefix', '_nuwa_hid_driver_set_properties'),
                               ('copy_event_prefix', 'copy_event_prefix', '_nuwa_hid_driver_copy_event')):
        prefix = bytes.fromhex(qualification[key])
        data = image.read(bindings[binding], len(prefix))
        if data != prefix:
            errors.append(f'qualification.{name}: method prefix differs from the pinned bytes')
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--fixture', type=Path, default=ROOT / 'scripts/hid-event-22G100-d64ap.json')
    parser.add_argument('--kernelcache', type=Path, default=None)
    parser.add_argument('--kc-image', type=Path, default=None, help='directory containing kc_image.py')
    args = parser.parse_args()
    fixture = json.loads(args.fixture.read_text(encoding='utf-8'))
    raw = None
    image_cls = None
    if args.kernelcache:
        raw = args.kernelcache.read_bytes()
        kc_dir = args.kc_image
        if kc_dir is None and (ROOT / 'kits/XnuPrelink/kc_image.py').is_file():
            kc_dir = ROOT / 'kits/XnuPrelink'
        image_cls = load_image_class(kc_dir)
    errors = check_fixture(fixture, raw, image_cls)
    if errors:
        for error in errors:
            print(f'FAIL nuwa hid event 22G100 ABI: {error}', file=sys.stderr)
        return 1
    mode = 'fixture + kernelcache' if raw is not None else 'fixture only'
    print(f'PASS nuwa hid event 22G100 ABI: 220 slots, ambient light type 12, proximity type 14 ({mode})')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
