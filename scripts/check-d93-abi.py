#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2027 pubglite55
"""Compare nuwa's static D93AP fixtures with the stock, decoded kernel collection."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

from nuwa_abi import D93_PIN, SCRIPTS, fixture_path, load_profile

PROFILE = SCRIPTS.parent / 'os-profiles/ios-18.6.2-22G100-d93ap/profile.toml'
GPU = 'data/ioaccelerator-base-abi'
TABLES = {'legacy-display': 368, 'hid-device': 207, 'hid-event': 220,
          'usb-xdci': 273, 'usb-xhci': 308, GPU: 168}
SYMBOLS = 'fileset-22G100-d93ap-symbols.json'


def require(ok, message):
    if not ok:
        raise ValueError(message)


def text_range(image, name):
    entry = type(image)(image.data, image.entries[name][1])
    seg = next(s for s in entry.segments if s['name'] == '__TEXT_EXEC')
    # XNU includes __hib_text before __text; alignment padding is not code.
    return seg['va'], seg['va'] + seg['filesize']


def check_callers(image, display, bounds):
    # A pure-virtual entry can have a different discriminator from its typed callers.
    overrides = display['caller_diversity']
    require(set(overrides) == {'212', '214', '247'}, 'unexpected display declarations')
    for index, record in overrides.items():
        target, declared = display['slots'][int(index)]
        require(target == display['pure_target'] and record['diversity'] == declared, f'slot {index}: declaration')
        callers = record['callers']
        require(len(set(callers)) == len(callers) == (2 if index == '214' else 1), f'slot {index}: callers')
        for address in callers:
            va = int(address, 16)
            require(bounds[0] <= va <= bounds[1] - 8, f'slot {index}: caller outside display family')
            mov, call = struct.unpack('<II', image.read(va, 8))
            require(mov == 0xf2e00011 | (int(declared, 16) << 5) and call & 0xffdffc1f == 0xd71f0811,
                    f'slot {index}: typed call differs')


def check_table(name, record, image, fixups, kernel, gpu):
    event = name == 'hid-event'
    base = int(record['vptr' if name == GPU else 'driver_vtable' if event else 'vtable'], 16)
    count = TABLES[name]
    slots = record.get('driver_slots' if event else 'slots', [])
    require(image.read(base - 16, 16) == bytes(16) and base + count * 8 not in fixups, f'{name}: table bounds')
    if name == GPU:
        require(record['virtual_entries'] == count and record['instance_bytes'] == 136 and
                record['metadata_overrides'] == [0, 1, 7] and record['operational_overrides'] == [], 'GPU layout')
    else:
        require(len(slots) == count, f'{name}: slot count')
    for i in range(count):
        target, auth, key, diversity, addr = fixups[base + i * 8]
        require((auth, key, addr) == (1, 0, 1), f'{name} slot {i}: pointer attributes')
        if name == GPU:
            lo, hi = gpu if i in (0, 1, 7) else kernel
            require(lo <= target < hi, f'GPU slot {i}: unexpected owner')
            if i == 7:
                require(target == int(record['get_meta_class'], 16), 'GPU metaclass accessor')
        else:
            va, declared = slots[i]
            original = record.get('caller_diversity', {}).get(str(i), {}).get('vtable_diversity', declared)
            require((target, diversity) == (int(va, 16), int(original, 16)), f'{name} slot {i}: target or diversity')


def check_fileset_symbols(image, image_cls, fixups):
    kernel = image_cls(image.data, image.entries['com.apple.kernel'][1])
    seg = next(s for s in kernel.segments if s['name'] == '__TEXT_EXEC')
    lo, hi = seg['va'], seg['va'] + seg['filesize']
    starts = sorted(a for a in set(kernel.function_starts()) if lo <= a < hi)
    ends = {a: (starts[i + 1] if i + 1 < len(starts) else hi) for i, a in enumerate(starts)}
    record = json.loads((SCRIPTS / SYMBOLS).read_bytes())
    require(record['inputs'] == {'kernelcache_sha256': D93_PIN, 'entry': 'com.apple.kernel'},
            'fileset symbol pin')
    addresses = set()
    for entry in record['functions']:
        va = int(entry['original'], 16)
        symbol = entry['native_symbol']
        require(va not in addresses, f'fileset symbol {symbol}: duplicate address')
        addresses.add(va)
        require(va in ends, f'fileset symbol {symbol}: not a function start')
        size = ends[va] - va
        require(size == entry['original_size'], f'fileset symbol {symbol}: size differs')
        require(hashlib.sha256(kernel.read(va, size)).hexdigest() == entry['original_sha256'],
                f'fileset symbol {symbol}: bytes differ')
        require(bool(entry.get('evidence')), f'fileset symbol {symbol}: missing evidence')
    data_addrs = set()
    for entry in record.get('data', []):
        va = int(entry['original'], 16)
        require(va not in data_addrs and entry.get('addend', 0) == 0 and bool(entry.get('evidence')),
                f'fileset data {entry.get("native_symbol")}: invalid entry')
        require(any(s['va'] <= va < s['va'] + s['size'] for s in kernel.segments),
                f'fileset data {entry["native_symbol"]}: outside kernel segments')
        data_addrs.add(va)
    amfi = image_cls(image.data, image.entries['com.apple.driver.AppleMobileFileIntegrity'][1])
    amfi_dc = next(s for s in amfi.segments if s['name'] == '__DATA_CONST')
    for entry in record.get('sites', []):
        site = int(entry['site'], 16)
        require(amfi_dc['va'] <= site < amfi_dc['va'] + amfi_dc['filesize'] and site in fixups,
                f'fileset site {entry["site"]}: not an AMFI __DATA_CONST fixup')
        require(bool(entry.get('evidence')), f'fileset site {entry["site"]}: missing evidence')
    return len(record['functions']), len(record.get('data', [])), len(record.get('sites', []))


def check(raw, image_cls):
    require(hashlib.sha256(raw).hexdigest() == D93_PIN, 'wrong D93AP decoded kernelcache')
    profile = load_profile('22G100', PROFILE)
    image = image_cls(raw)
    fixups = image.fixups()
    kernel = text_range(image, 'com.apple.kernel')
    gpu = text_range(image, 'com.apple.iokit.IOGPUFamily')
    family = text_range(image, 'com.apple.iokit.IOMobileGraphicsFamily')
    records = {name: json.loads(fixture_path(profile, name).read_bytes()) for name in TABLES}
    for name, record in records.items():
        check_table(name, record, image, fixups, kernel, gpu)
    display = records['legacy-display']
    require(display['family_text'] == list(map(hex, family)), 'wrong graphics range')
    require(records['usb-xhci']['kernel_text'] == list(map(hex, kernel)), 'wrong XHCI kernel range')
    require(records['usb-xdci']['pure_virtual_target'] == display['pure_target'], 'pure virtual target mismatch')
    check_callers(image, display, family)
    fileset_functions, fileset_data, fileset_sites = check_fileset_symbols(image, image_cls, fixups)
    return dict(status='static-only', kernelcache_sha256=D93_PIN, slots=TABLES,
                total=sum(TABLES.values()), fileset_functions=fileset_functions,
                fileset_data=fileset_data, fileset_sites=fileset_sites,
                target_link_verified=False, runtime_verified=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kernelcache', type=Path, required=True, help='decoded stock D93AP MH_FILESET')
    parser.add_argument('--kc-image', type=Path, required=True, help='pinned XnuPrelink directory')
    args = parser.parse_args()
    sys.path.insert(0, str(args.kc_image))
    from kc_image import Image
    try:
        result = check(args.kernelcache.read_bytes(), Image)
    except (OSError, KeyError, ValueError, IndexError, TypeError, StopIteration, struct.error) as exc:
        parser.error(f'rejected D93AP ABI: {exc}')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
