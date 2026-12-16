#!/usr/bin/env python3
"""Offline USB-candidate packaging. No adb, fastboot, device access or source-image writes.

Derives the native corecrypto HMAC range from the emitted Mach-O, checks the
embedded metadata, patches the known 22G100 APFS branch only outside that range,
and verifies the extracted copy and exact one-byte deltas in both containers.
An existing output directory is always refused. A report marks host validation,
not successful boot, USB enumeration, or permission to flash automatically.
"""
import argparse
import datetime
import hashlib
import hmac
import json
from pathlib import Path
import re
import struct
import subprocess
import tomllib

PATCH_OFF = 0x32189C4
OLD_WORD, NEW_WORD = 0x54000483, 0x5400048B
MAX_BOOT_PARTITION = 0xC000000
KERNEL = r'EFI\UniXNU\Payloads\kernel.macho'
CONFIG = r'EFI\UniXNU\unixnu.toml'
META = KERNEL + '.crypto-hmac.json'


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def extract(sevenzip, image, member):
    p = subprocess.run([str(sevenzip), 'x', '-so', str(image), member], capture_output=True)
    require(p.returncode == 0 and p.stdout, f'Cannot extract {member}: {p.stderr.decode(errors="replace")}')
    return p.stdout


def unique_offset(container, member):
    start = container.find(member)
    require(start >= 0 and container.find(member, start + 1) < 0,
            'Member must be unique and contiguous; fragmented/ambiguous FAT is not supported')
    return start


def crypto_layout(data):
    """Independent read-only interpretation of the source-provider seal contract."""
    def header(at):
        require(0 <= at <= len(data)-32, 'Mach-O header outside file')
        magic, cpu, subtype, kind, ncmds, commands = struct.unpack_from('<6I', data, at)
        require(magic == 0xfeedfacf and cpu == 0x100000c and subtype & 255 == 2,
                'Expected arm64e Mach-O')
        require(ncmds < 65536 and at+32+commands <= len(data), 'Invalid load commands')
        return kind, ncmds, at+32+commands
    def commands(at):
        _, count, end = header(at)
        off = at+32
        for _ in range(count):
            require(off+8 <= end, 'Truncated command')
            cmd, size = struct.unpack_from('<II', data, off)
            require(size >= 8 and off+size <= end, 'Invalid command size')
            yield cmd, off, size
            off += size
    at = 0
    if header(0)[0] == 12:
        candidates = []
        for cmd, off, size in commands(0):
            if cmd != 0x80000035:
                continue
            nameoff = struct.unpack_from('<I', data, off+24)[0]
            require(32 <= nameoff < size, 'Invalid fileset name')
            name = data[off+nameoff:off+size].split(b'\0', 1)[0]
            if name == b'com.apple.kernel':
                candidates.append(struct.unpack_from('<Q', data, off+16)[0])
        require(len(candidates) == 1, 'Expected one com.apple.kernel entry')
        at = candidates[0]
    require(header(at)[0] == 2, 'Expected source MH_EXECUTE kernel')
    code, integrity, text_base = None, None, None
    for cmd, off, size in commands(at):
        if cmd != 0x19:
            continue
        require(size >= 72, 'Short segment')
        name, va, _, _, _ = struct.unpack_from('<16s4Q', data, off+8)
        if name.rstrip(b'\0') == b'__TEXT':
            text_base = va
        count = struct.unpack_from('<I', data, off+64)[0]
        require(72+count*80 <= size, 'Invalid section array')
        for i in range(count):
            section, segment, addr, length, pos = struct.unpack_from('<16s16sQQI', data, off+72+i*80)
            if section.rstrip(b'\0') == b'__text' and segment.rstrip(b'\0') in (b'__TEXT', b'__TEXT_EXEC') and code is None:
                code = (pos, length, addr)
            if section.rstrip(b'\0') == b'__fips_hmacs':
                require(integrity is None and length == 32, 'Expected one 32-byte HMAC')
                integrity = pos
    require(code is not None and integrity is not None and text_base is not None, 'Missing crypto sections')
    begin, length, address = code
    require(address-text_base == begin-at, 'Unexpected header-relative text contract')
    require(begin+length <= len(data) and integrity+32 <= len(data), 'Crypto range outside file')
    require(not begin <= integrity < begin+length, 'HMAC is inside its hash range')
    return begin, begin+length, integrity


def check_delta(before, after, offset):
    require(len(before) == len(after), 'Image resized unexpectedly')
    require(before[:offset] == after[:offset] and before[offset+1:] == after[offset+1:], 'Unexpected image delta')
    require(before[offset] == 0x83 and after[offset] == 0x8b, 'Expected exactly the APFS condition byte')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--boot', required=True, type=Path)
    parser.add_argument('--payload', required=True, type=Path)
    parser.add_argument('--board', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--revision', required=True)
    parser.add_argument('--run-id', required=True)
    parser.add_argument('--sevenzip', type=Path, default=Path(r'C:\Program Files\7-Zip\7z.exe'))
    args = parser.parse_args()
    source_boot, source_payload = args.boot.resolve(), args.payload.resolve()
    output = args.output.resolve()
    require(not output.exists(), 'Refusing to overwrite output directory')
    require(not any('zero-stub-repair' in p.lower() or p.lower().startswith('images-ios-') for p in output.parts), 'Protected output path')
    require(re.fullmatch(r'[0-9a-f]{40}', args.revision) is not None and args.run_id.isdigit(), 'Require full source revision and CI run ID')
    board = tomllib.loads(args.board.read_text(encoding='utf-8'))
    base_args = list(board['payload']['kernel_args'])
    expected_args = ' '.join(base_args)
    require(len(expected_args.encode()) < 1000, 'Kernel argument budget exceeded')
    expected_by_id = {'xnu': expected_args, 'install': expected_args}
    for extra in board['payload'].get('extra_entries', []):
        drop_names = set(extra.get('drop_args', []))
        add_list = list(extra.get('add_args', []))
        add_names = {item.split('=', 1)[0] for item in add_list}
        extra_args = [item for item in base_args if item.split('=', 1)[0] not in (drop_names | add_names)] + add_list
        extra_line = ' '.join(extra_args)
        require(len(extra_line.encode()) < 1000, f'Extra entry {extra["id"]} argument budget exceeded')
        expected_by_id[extra['id']] = extra_line
    boot, payload = source_boot.read_bytes(), source_payload.read_bytes()
    require(len(boot) <= MAX_BOOT_PARTITION and len(payload) <= MAX_BOOT_PARTITION, 'Image exceeds recorded boot partition capacity')
    require(boot[:8] == b'ANDROID!' and struct.unpack_from('<I', boot, 40)[0] == 3, 'Expected Android boot header v3')
    stage1, ramdisk = struct.unpack_from('<II', boot, 8)
    fat_offset = 4096 + ((stage1+4095)//4096)*4096
    require(ramdisk == len(payload) and boot[fat_offset:fat_offset+ramdisk] == payload, 'boot/payload are not a matched pair')
    kernel = extract(args.sevenzip, source_payload, KERNEL)
    toml_bytes = extract(args.sevenzip, source_payload, CONFIG)
    meta_bytes = extract(args.sevenzip, source_payload, META)
    config, meta = tomllib.loads(toml_bytes.decode('utf-8')), json.loads(meta_bytes)
    require(config['boot']['default'] == 'xnu', 'Boot default is not xnu')
    for entry in config['entry']:
        if entry.get('type') == 'xnu':
            eid = entry.get('id')
            require(eid in expected_by_id, f'Unexpected xnu entry id: {eid}')
            require(entry.get('args') == expected_by_id[eid], f'Embedded arguments differ from pinned board for {eid}')
    require(b'11417.140.69' in kernel, 'Unexpected XNU build')
    require(struct.unpack_from('<I', kernel, PATCH_OFF)[0] == OLD_WORD, 'APFS source instruction mismatch; do not guess another offset')
    begin, end, integrity = crypto_layout(kernel)
    require(end <= PATCH_OFF or PATCH_OFF+4 <= begin, 'APFS patch overlaps real FIPS range; stop instead of resealing')
    require(int(meta['code_file_offset'], 16) == begin and meta['code_bytes'] == end-begin and int(meta['hmac_file_offset'], 16) == integrity, 'Seal metadata disagrees with Mach-O')
    original_hmac = hmac.digest(b'\0', kernel[begin:end], 'sha256')
    require(original_hmac == kernel[integrity:integrity+32] == bytes.fromhex(meta['hmac_sha256']), 'Original FIPS HMAC verification failed')
    kernel_offset = unique_offset(payload, kernel)
    patched_kernel = bytearray(kernel)
    struct.pack_into('<I', patched_kernel, PATCH_OFF, NEW_WORD)
    patched_payload = bytearray(payload)
    patched_payload[kernel_offset+PATCH_OFF] = 0x8b
    patched_boot = bytearray(boot)
    patched_boot[fat_offset+kernel_offset+PATCH_OFF] = 0x8b
    check_delta(kernel, patched_kernel, PATCH_OFF)
    check_delta(payload, patched_payload, kernel_offset+PATCH_OFF)
    check_delta(boot, patched_boot, fat_offset+kernel_offset+PATCH_OFF)
    output.mkdir(parents=True)
    (output/'boot.img').write_bytes(patched_boot)
    (output/'payload.img').write_bytes(patched_payload)
    test = subprocess.run([str(args.sevenzip), 't', str(output/'payload.img')], capture_output=True)
    require(test.returncode == 0, '7z integrity check failed')
    verified_kernel = extract(args.sevenzip, output/'payload.img', KERNEL)
    require(verified_kernel == patched_kernel, 'Re-extracted kernel differs')
    require(extract(args.sevenzip, output/'payload.img', CONFIG) == toml_bytes, 'TOML changed')
    require(extract(args.sevenzip, output/'payload.img', META) == meta_bytes, 'Build seal metadata changed')
    require(hmac.digest(b'\0', verified_kernel[begin:end], 'sha256') == original_hmac, 'FIPS HMAC changed')
    # Verify serialized outputs, not only in-memory construction.
    disk_boot, disk_payload = (output/'boot.img').read_bytes(), (output/'payload.img').read_bytes()
    check_delta(boot, disk_boot, fat_offset+kernel_offset+PATCH_OFF)
    check_delta(payload, disk_payload, kernel_offset+PATCH_OFF)
    require(disk_boot[fat_offset:fat_offset+ramdisk] == disk_payload, 'Serialized pair mismatch')
    require(sha(source_boot.read_bytes()) == sha(boot) and sha(source_payload.read_bytes()) == sha(payload), 'Immutable inputs changed')
    report = {
        'verified_offline': True, 'hardware_verified': False, 'automatic_flash': False,
        'created_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'source_revision': args.revision, 'ci_run_id': args.run_id,
        'args_bytes': len(expected_args.encode()), 'args': expected_args,
        'patch': {'offset': hex(PATCH_OFF), 'old': hex(OLD_WORD), 'new': hex(NEW_WORD), 'kernel_changed_bytes': 1},
        'crypto': {'begin': hex(begin), 'end_exclusive': hex(end), 'hmac_sha256': original_hmac.hex(), 'resealed': False,
                   'metadata_kernel_sha_is_build_provenance': meta.get('kernel_sha256')},
        'inputs': {'boot': {'path': str(source_boot), 'sha256': sha(boot)}, 'payload': {'path': str(source_payload), 'sha256': sha(payload)}, 'kernel_sha256': sha(kernel)},
        'outputs': {'boot_a': {'file':'boot.img', 'bytes':len(disk_boot), 'sha256':sha(disk_boot)}, 'boot_b': {'file':'payload.img', 'bytes':len(disk_payload), 'sha256':sha(disk_payload)}, 'kernel_sha256':sha(verified_kernel)},
        'checks': ['7z test', 'exact pinned arguments', 'one-byte kernel/payload/boot delta', 'paired embedded FAT', 'source SHA unchanged', 'derived FIPS range and HMAC unchanged'],
    }
    (output/'_verification.json').write_text(json.dumps(report, indent=2)+'\n', encoding='utf-8')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
