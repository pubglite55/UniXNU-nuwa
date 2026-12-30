#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Read-only validation of the version-locked 22G100 Bluetooth site manifest.

No patch generation, signing, device access, or external image distribution.
The report proves binary layout checks only, not Bluetooth hardware operation.
"""
import argparse
import hashlib
import json
import struct
import uuid
from pathlib import Path


def require(ok, message):
    if not ok:
        raise ValueError(message)


def read_image(data):
    require(len(data) >= 32, 'truncated image')
    magic, cpu, subtype, kind, count, size = struct.unpack_from('<6I', data)
    require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x100000c, 0x80000002, 2),
            'not the expected thin arm64e executable')
    end = 32 + size
    require(end <= len(data), 'load commands outside image')
    result = dict(data=data, segments=[], sections=[], uuid=None, command_end=end)
    at = 32
    for _ in range(count):
        require(at + 8 <= end, 'truncated command')
        cmd, length = struct.unpack_from('<II', data, at)
        require(length >= 8 and at + length <= end, 'invalid command size')
        if cmd == 0x19:
            require(length >= 72, 'short segment')
            name, va, vs, off, fs, maximum, initial, nsects, flags = struct.unpack_from('<16s4Q4I', data, at + 8)
            require(72 + nsects * 80 <= length and off + fs <= len(data), 'invalid segment bounds')
            result['segments'].append(dict(name=name.rstrip(b'\0').decode(), va=va, size=vs,
                                           offset=off, file_bytes=fs, protection=initial))
            for index in range(nsects):
                sname, seg, addr, nbytes, offset = struct.unpack_from('<16s16sQQI', data, at + 72 + index * 80)
                result['sections'].append(dict(name=sname.rstrip(b'\0').decode(), segment=seg.rstrip(b'\0').decode(),
                                               va=addr, size=nbytes, offset=offset))
        elif cmd == 0x1b:
            require(length == 24 and result['uuid'] is None, 'invalid duplicate UUID')
            result['uuid'] = str(uuid.UUID(bytes=data[at + 8:at + 24])).upper()
        elif cmd == 0x80000034:
            result['fixup_payload'] = struct.unpack_from('<II', data, at + 8)
        at += length
    require(at == end, 'load command count/size mismatch')
    result['base'] = next(s['va'] for s in result['segments'] if s['name'] == '__TEXT')
    return result


def offset(image, address, size=1):
    for seg in image['segments']:
        if seg['va'] <= address and address + size <= seg['va'] + seg['file_bytes']:
            return seg['offset'] + address - seg['va']
    raise ValueError(f'unbacked VA {address:#x}+{size}')


def chained_fixups(image):
    data = image['data']
    payload, length = image['fixup_payload']
    end = payload + length
    require(end <= len(data) and length >= 28, 'invalid chained fixup payload')
    version, starts = struct.unpack_from('<II', data, payload)
    require(version == 0, 'unsupported fixup version')
    starts += payload
    require(payload <= starts and starts + 4 <= end, 'invalid starts offset')
    count = struct.unpack_from('<I', data, starts)[0]
    require(count == len(image['segments']) and starts + 4 + 4 * count <= end, 'fixup segment count mismatch')
    result = {}
    for index, seg in enumerate(image['segments']):
        delta = struct.unpack_from('<I', data, starts + 4 + index * 4)[0]
        if not delta:
            continue
        header = starts + delta
        require(payload <= header and header + 22 <= end, 'fixup header outside payload')
        size, page_size, form, relative, _, pages = struct.unpack_from('<IHHQIH', data, header)
        require(form == 12 and page_size == 16384, 'requires ARM64E_USERLAND24/16K')
        require(size >= 22 + pages * 2 and header + size <= end, 'invalid page array')
        require(image['base'] + relative == seg['va'], 'fixup segment VA mismatch')
        for page in range(pages):
            first = struct.unpack_from('<H', data, header + 22 + page * 2)[0]
            if first == 0xffff:
                continue
            require(not first & 0x8000 and first < page_size, 'unsupported multi-start page')
            page_va = seg['va'] + page * page_size
            va = page_va + first
            while True:
                require(va not in result and va + 8 <= page_va + page_size, 'chain loop/page overflow')
                raw = struct.unpack_from('<Q', data, offset(image, va, 8))[0]
                result[va] = raw
                step = (raw >> 51) & 0x7ff
                if not step:
                    break
                va += step * 8
    return result


def check_blocks(image, manifest):
    for block in manifest['site_blocks']:
        va, size = int(block['address'], 16), block['size']
        at = offset(image, va, size)
        expected = bytes.fromhex(block['expected_hex'])
        require(at == int(block['file_offset'], 16) and len(expected) == size, 'site mapping ' + block['name'])
        require(image['data'][at:at + size] == expected, 'site bytes ' + block['name'])
        require(hashlib.sha256(expected).hexdigest() == block['sha256'], 'site digest ' + block['name'])


def validate(data, manifest):
    ident = manifest['identity']
    require(len(data) == ident['bytes'] and hashlib.sha256(data).hexdigest() == ident['sha256'], 'input SHA-256/size mismatch')
    image = read_image(data)
    require(image['uuid'] == ident['uuid'], 'input UUID mismatch')
    c = {k: int(v, 16) for k, v in manifest['constants'].items()}
    require(image['base'] == c['BASE'], 'base address mismatch')
    check_blocks(image, manifest)
    fixups = chained_fixups(image)
    for entry in manifest['model_capabilities']:
        va = int(entry['address'], 16)
        raw = fixups.get(va)
        require(raw == int(entry['raw'], 16), 'vtable chain ' + entry['name'])
        require(raw >> 62 == 2 and (raw >> 49) & 3 == 0 and (raw >> 48) & 1, 'vtable PAC form')
        require(image['base'] + (raw & 0xffffffff) == int(entry['target'], 16), 'vtable target')
        require((raw >> 32) & 65535 == int(entry['diversity'], 16), 'vtable diversity')
    for descriptor in manifest['descriptors']:
        va = c['DESCRIPTORS'] + int(descriptor['index'], 16) * c['DESCRIPTOR_BYTES']
        at = offset(image, va, 24)
        require(data[at:at + 24] == bytes.fromhex(descriptor['expected_hex']), 'descriptor ' + descriptor['opcode'])
        opcode, bits = struct.unpack_from('<HH', data, at + 2)
        require(opcode == int(descriptor['opcode'], 16) and bits == int(descriptor['support_bits'], 16), 'opcode/index mismatch')
        require(bits >> 8 < c['SUPPORT_BYTES'], 'descriptor support bitmap bound')
    cave, cave_end = c['CAVE'], c['CAVE_END']
    at = offset(image, cave, cave_end - cave)
    require(not any(data[at:at + cave_end - cave]), 'cave not empty')
    text = next(s for s in image['segments'] if s['name'] == '__TEXT')
    require(text['protection'] & 4, 'cave segment not executable')
    state, state_end = c['NATIVE_STATE'], c['NATIVE_STATE'] + c['NATIVE_STATE_BYTES']
    seg = next(s for s in image['segments'] if s['name'] == '__DATA')
    require(seg['protection'] & 2 and seg['va'] + seg['file_bytes'] <= state < state_end <= seg['va'] + seg['size'], 'state not writable zero-fill')
    for s in image['sections']:
        require(not (max(cave, s['va']) < min(cave_end, s['va'] + s['size'])), 'cave section overlap')
        require(not (max(state, s['va']) < min(state_end, s['va'] + s['size'])), 'state section overlap')
    require(not any(state <= va < state_end for va in fixups), 'state fixup overlap')
    first = min(s['offset'] for s in image['sections'] if s['segment'] == '__TEXT')
    end = image['command_end']
    library = manifest['guards']['native_library'].encode()
    command_size = (24 + len(library) + 1 + 7) & ~7
    require(end == int(manifest['guards']['load_commands_end'], 16) and first == int(manifest['guards']['first_text_section'], 16), 'load command layout')
    require(end + command_size <= first and not any(data[end:end + command_size]), 'no room for library command')
    require(c['ADV_CAPACITY'] * c['ADV_RECORD_BYTES'] == 35, 'advertising storage bound')
    def word(va):
        return struct.unpack_from('<I', data, offset(image, va, 4))[0]
    require(word(c['ADV_START']) == 0xd503237f and word(c['ADV_START'] + 4) == c['ADV_START_DISPLACED'], 'broadcaster PAC/prologue')
    require(word(c['ADV_START'] + 4) == 0xd10003ff | (c['ADV_STACK_BYTES'] << 10), 'broadcaster stack contract')
    require(word(0x10067e374) == 0xb9400268 | ((c['ADV_MODE'] // 4) << 10) and c['ADV_MODE'] % 4 == 0, 'broadcaster mode field')
    require(word(0x10024affc) == 0x52800003 | ((c['ADV_CAPACITY'] * c['ADV_RECORD_BYTES']) << 5), 'advertising checked bound')
    require(c['ADV_RECORDS'] + c['ADV_CAPACITY'] * c['ADV_RECORD_BYTES'] == 0x100a4ebb0, 'advertising adjacent storage')
    require(word(0x1000312c4) == 0x7100001f | (c['DESCRIPTOR_COUNT'] << 10), 'descriptor count instruction')
    require(word(0x1000312d8) == 0x52800009 | (c['DESCRIPTOR_BYTES'] << 5), 'descriptor stride instruction')
    require(word(0x1001db22c) == 0x7100013f | ((c['SUPPORT_BYTES'] - 1) << 10), 'support length guard')
    for key, block_name in [('REGISTER', 'registration_bounds'), ('VENDOR_INIT', 'vendor_entry'), ('H4_PRESTOP', 'h4_prestop'),
                            ('ADDRESS_REFRESH', 'address_refresh'), ('ADV_ADDRESS_CACHED', 'adv_address_cached'), ('ADDRESS_FALLBACK', 'address_fallback')]:
        require(c[key] == int(next(b['address'] for b in manifest['site_blocks'] if b['name'] == block_name), 16), 'constant/site mismatch ' + key)
    for block in manifest['site_blocks']:
        if block['name'].startswith('SET_'):
            require(c[block['name']] == int(block['address'], 16), 'setter/site mismatch')
    h4 = offset(image, c['H4_TABLE'], 0x68)
    require(struct.unpack_from('<I', data, h4)[0] == 1 and struct.unpack_from('<Q', data, h4 + 0x60)[0] == 0, 'H4 table type/prestop')
    require(c['MODEL_GETTER'] != c['CONFIG_GETTER'], 'controller/config conflated')
    require(len(manifest['callbacks']) == 1 and manifest['callbacks'][0]['kind'] == 0, 'unsupported callback')
    return dict(passed=True, image_sha256=ident['sha256'], uuid=image['uuid'], site_blocks=len(manifest['site_blocks']),
                authenticated_slots=len(manifest['model_capabilities']), descriptors=len(manifest['descriptors']),
                chain_entries=len(fixups), cave_bytes=cave_end - cave, state_bytes=state_end - state,
                load_command_room=first - end, read_only=True, patch_implemented=False, hardware_verified=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('--manifest', type=Path, default=Path(__file__).with_name('data') / 'bluetooth-22G100-sites.json')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    report = validate(args.image.read_bytes(), manifest)
    text = json.dumps(report, indent=2) + '\n'
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text, encoding='utf-8')
    print(text, end='')


if __name__ == '__main__':
    main()
