#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Prepare offline nuwa 4K images from an extracted GitHub Actions package run.

See docs/guides/ios18-4k-build-and-flash.md for the download layout.
This tool never opens a phone, invokes fastboot, or writes to an input image.

Checks performed:
  * board.toml kernel argument budgets and exact embedded arguments for every entry;
  * Android boot header v3, embedded FAT paired with the payload files;
  * APFS compatibility instruction must match both its unique surrounding signature
    and the known 4K location. Exactly one byte changes outside the FIPS range;
    the original FIPS HMAC must remain valid and unchanged;
  * the same one-byte kernel change is applied to the kernel embedded in the
    cust FAT image, and every other byte is proven unchanged;
  * cust boot sector: 4 KiB sectors, FAT32, 2032 MiB FAT volume, OEM MTOO4043,
    volume label NUWAESP, trailing 16 MiB raw log area zero;
  * unixnu root image: pinned SHNGROOT v2 manifest/image SHA-256, piece SHA-256
    and sparse structure, reassembled raw image SHA-256, partition capacity;
  * only fresh installation plans include root writes; update plans list boot_b and cust only.

An existing output directory is always refused.  A report marks host validation,
not hardware boot or permission to flash automatically.
"""
import argparse
import datetime
import hashlib
import hmac
import json
import mmap
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import tomllib
import sys

from nuwa_flash_inputs import read_json, require, resolve_actions, sha256_file

PATCH_OFF_LEGACY = 0x32189C4
OLD_WORD, NEW_WORD = 0x54000483, 0x5400048B
# 128-byte __text context around the legacy patch offset in the 22G100 kernel.
# The patch word 0x54000483 sits at offset 64 of this signature.
APFS_SIGNATURE = bytes.fromhex(
    '4083813cbf0e00f1e904005415488852f501a072bfff38a9a0e301d1c3337394a88358f8'
    'a90399b80825159b692e40f9080109cb09389c52891ca0721f0109eb8304005408428452'
    '9602088bbfff38a9a0e301d1b5337394a88358f8a90399b80825159b692e40f9080109cb'
    '699b86d2c9f6baf249d0dbf26963e8f2087dc99b')
APFS_SIGNATURE_CENTER = 64
# Offsets 28 and 84 of the context are pc-relative branch displacements to neighbouring
# functions; a build that adds code shifts them without changing the APFS patch site.
APFS_SIGNATURE_VARIABLE = ((28, 32), (84, 88))
APFS_SIGNATURE_ANCHOR = APFS_SIGNATURE[:24]
MAX_BOOT_PARTITION = 0xC000000
KERNEL = r'EFI\UniXNU\Payloads\kernel.macho'
CONFIG = r'EFI\UniXNU\unixnu.toml'
META = KERNEL + '.crypto-hmac.json'
CUST_PARTITION_BYTES = 2048 * 1024 * 1024
CUST_LOG_BYTES = 16 * 1024 * 1024
CUST_FAT_BYTES = CUST_PARTITION_BYTES - CUST_LOG_BYTES
CUST_SECTOR = 4096
CUST_SECTORS = CUST_FAT_BYTES // CUST_SECTOR
CUST_OEM = b'MTOO4043'
CUST_LABEL = 'NUWAESP'
EXPECTED_UNIXNU_BYTES = 122486239232
EXPECTED_ROOT_IMAGE_BYTES = 12471762944
EXPECTED_ROOT_MANIFEST_SHA256 = '6c4769d2b1180f380965658ef0db417dce133fa415e3bdd16dde5a28af4411f7'
EXPECTED_ROOT_IMAGE_SHA256 = '54afec58feeee6ce7d2e14b6b2412e551c24791b385a9f150512a452be0c9dcf'
SPARSE_MAGIC = 0xED26FF3A
CHUNK_RAW = 0xCAC1
CHUNK_DONT_CARE = 0xCAC3
CHUNK = 8 << 20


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


def unique_mmap_offset(path, needle, label):
    require(needle, f'{label}: empty search needle')
    size = path.stat().st_size
    require(size >= len(needle), f'{label}: file shorter than needle')
    with open(path, 'rb') as handle:
        with mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as view:
            first = view.find(needle)
            require(first >= 0, f'{label}: not found in {path.name}')
            second = view.find(needle, first + 1)
            require(second < 0, f'{label}: not unique/contiguous in {path.name}')
            return first


def locate_apfs_patch(kernel):
    first = kernel.find(APFS_SIGNATURE)
    if first >= 0:
        require(kernel.find(APFS_SIGNATURE, first + 1) < 0, 'APFS signature is not unique in kernel.macho')
    else:
        fixed = []
        at = 0
        for start, end in APFS_SIGNATURE_VARIABLE:
            fixed.append(APFS_SIGNATURE[at:start])
            at = end
        fixed.append(APFS_SIGNATURE[at:])
        hits = []
        pos = kernel.find(APFS_SIGNATURE_ANCHOR)
        while pos >= 0:
            window = kernel[pos:pos + len(APFS_SIGNATURE)]
            if len(window) == len(APFS_SIGNATURE):
                ok = True
                chunk_at, var_at = 0, 0
                for start, end in APFS_SIGNATURE_VARIABLE:
                    if window[chunk_at:start] != fixed[var_at]:
                        ok = False
                        break
                    chunk_at = end
                    var_at += 1
                if ok and window[chunk_at:] == fixed[var_at]:
                    hits.append(pos)
            pos = kernel.find(APFS_SIGNATURE_ANCHOR, pos + 1)
        require(len(hits) == 1, 'APFS signature is not unique in kernel.macho')
        first = hits[0]
    offset = first + APFS_SIGNATURE_CENTER
    require(struct.unpack_from('<I', kernel, offset)[0] == OLD_WORD,
            f'APFS instruction at {offset:#x} is not the expected 0x{OLD_WORD:08x}')
    return offset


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


def verify_file_delta(before_path, after_path, offset):
    require(before_path.stat().st_size == after_path.stat().st_size, 'cust image resized unexpectedly')
    position = 0
    checked = False
    with open(before_path, 'rb') as before, open(after_path, 'rb') as after:
        while True:
            a = before.read(CHUNK)
            b = after.read(CHUNK)
            if not a and not b:
                break
            require(len(a) == len(b), 'cust image truncated while comparing')
            if position <= offset < position + len(a):
                index = offset - position
                require(a[:index] == b[:index] and a[index+1:] == b[index+1:], 'Unexpected cust image delta')
                require(a[index] == 0x83 and b[index] == 0x8b, 'Expected exactly the APFS condition byte in cust')
                checked = True
            else:
                require(a == b, f'Unexpected change outside patch offset at {position:#x}')
            position += len(a)
    require(checked, 'patch offset not visited while comparing cust image')


def check_cust_boot_sector(data):
    fields = {
        'oem': bytes(data[3:11]),
        'by_sector': struct.unpack_from('<H', data, 11)[0],
        'sec_per_cluster': data[13],
        'reserved': struct.unpack_from('<H', data, 14)[0],
        'fats': data[16],
        'total16': struct.unpack_from('<H', data, 19)[0],
        'fat16': struct.unpack_from('<H', data, 22)[0],
        'total32': struct.unpack_from('<I', data, 32)[0],
        'fat32': struct.unpack_from('<I', data, 36)[0],
        'root_cluster': struct.unpack_from('<I', data, 44)[0],
        'boot_sig': data[66],
        'label': bytes(data[71:82]).rstrip(b' \0').decode('ascii', errors='replace'),
        'fs_type': bytes(data[82:90]).rstrip(b' \0').decode('ascii', errors='replace'),
    }
    require(fields['oem'] == CUST_OEM, f'cust OEM tag is {fields["oem"]!r}')
    require(fields['by_sector'] == CUST_SECTOR, f'cust logical sector size is {fields["by_sector"]}')
    require(fields['sec_per_cluster'] > 0 and not (fields['sec_per_cluster'] & (fields['sec_per_cluster'] - 1)),
            'cust sectors/cluster invalid')
    require(fields['reserved'] >= 1 and fields['fats'] >= 2, 'cust reserved/FAT count invalid')
    require(fields['fat16'] == 0 and fields['fat32'] != 0 and fields['total16'] == 0, 'cust is not FAT32')
    require(fields['total32'] == CUST_SECTORS, f'cust FAT total sectors {fields["total32"]} != {CUST_SECTORS}')
    require(fields['root_cluster'] >= 2 and fields['boot_sig'] == 0x29, 'cust root cluster/boot signature invalid')
    require(fields['label'] == CUST_LABEL, f'cust volume label {fields["label"]!r} != {CUST_LABEL!r}')
    require('FAT32' in fields['fs_type'].upper(), f'cust filesystem type {fields["fs_type"]!r}')
    data_sectors = fields['total32'] - fields['reserved'] - fields['fats'] * fields['fat32']
    clusters = data_sectors // fields['sec_per_cluster']
    require(data_sectors > 0 and clusters >= 65525,
            f'cust FAT32 cluster count {clusters} is below the 65525 minimum')
    return fields


def verify_root_pieces(pieces_path, paths, root_report, board_capacity):
    pieces = read_json(pieces_path)
    report = read_json(root_report)
    require([entry['file'] for entry in pieces['pieces']] == [f'piece-{i:02d}.simg' for i in range(1, 33)],
            'Expected the 32 root pieces in numeric order')
    require(report.get('version') == 2, 'root report is not SHNGROOT v2')
    require(report.get('image_bytes') == EXPECTED_ROOT_IMAGE_BYTES,
            f'root image bytes {report.get("image_bytes")} != {EXPECTED_ROOT_IMAGE_BYTES}')
    require(report.get('manifest_sha256') == EXPECTED_ROOT_MANIFEST_SHA256, 'root manifest SHA-256 mismatch')
    require(report.get('image_sha256') == EXPECTED_ROOT_IMAGE_SHA256, 'root image SHA-256 report mismatch')
    require(board_capacity == EXPECTED_UNIXNU_BYTES,
            f'board.toml unixnu capacity {board_capacity} != {EXPECTED_UNIXNU_BYTES}')
    require(report.get('partition_bytes') == board_capacity,
            f'root report partition {report.get("partition_bytes")} != board {board_capacity}')
    require(pieces.get('image_bytes') == EXPECTED_ROOT_IMAGE_BYTES, 'pieces.json image_bytes mismatch')
    require(pieces.get('image_sha256') == EXPECTED_ROOT_IMAGE_SHA256,
            f'pieces.json image_sha256 {pieces.get("image_sha256")} != pinned {EXPECTED_ROOT_IMAGE_SHA256}')
    require(pieces.get('image_sha256') == report.get('image_sha256'),
            'pieces.json image_sha256 differs from root report')
    require(pieces.get('partition_bytes') == board_capacity, 'pieces.json partition_bytes mismatch')
    require(pieces.get('block_size') == 4096, 'pieces.json block size is not 4096')
    total_blocks = board_capacity // 4096
    require(pieces.get('partition_blocks') == total_blocks, 'pieces.json partition_blocks mismatch')
    entries = report.get('entries') or []
    require([entry.get('name') for entry in entries] == ['OS', 'SystemOS', 'OS.vroot', 'SystemOS.vroot'],
            'root report entries are not OS/SystemOS/OS.vroot/SystemOS.vroot')
    image_blocks = EXPECTED_ROOT_IMAGE_BYTES // 4096
    expected_start = 0
    image_hash = hashlib.sha256()
    raw_seen = 0
    piece_reports = []
    for spec in pieces.get('pieces') or []:
        name = spec.get('file')
        path = paths[name]
        require(path.is_file(), f'missing root piece: {path}')
        require(spec.get('start_block') == expected_start,
                f'{name}: start_block {spec.get("start_block")} != {expected_start}')
        blocks = spec.get('blocks')
        require(isinstance(blocks, int) and blocks > 0, f'{name}: invalid block count')
        require(spec.get('raw_bytes') == blocks * 4096, f'{name}: raw_bytes mismatch')
        file_hash = hashlib.sha256()
        file_size = 0
        with open(path, 'rb') as handle:
            header = handle.read(28)
            file_hash.update(header)
            file_size += len(header)
            magic, major, minor, file_hdr, chunk_hdr, block_size, total_blks, chunk_count, image_checksum = \
                struct.unpack('<IHHHHIIII', header)
            require(magic == SPARSE_MAGIC and major == 1 and file_hdr == 28 and chunk_hdr == 12,
                    f'{name}: invalid Android sparse header')
            require(block_size == 4096 and total_blks == total_blocks and chunk_count > 0,
                    f'{name}: sparse geometry mismatch')
            before = spec['start_block']
            raw_blocks = 0
            after_blocks = 0
            seen_raw = False
            for _ in range(chunk_count):
                chunk = handle.read(12)
                require(len(chunk) == 12, f'{name}: truncated chunk header')
                file_hash.update(chunk)
                file_size += 12
                kind, reserved, chunk_blocks, total_sz = struct.unpack('<HHII', chunk)
                require(reserved == 0 and chunk_blocks <= total_blks, f'{name}: invalid chunk fields')
                if kind == CHUNK_DONT_CARE:
                    require(total_sz == 12, f'{name}: DONT_CARE total_sz is not 12')
                    if seen_raw:
                        after_blocks += chunk_blocks
                    else:
                        require(chunk_blocks == before, f'{name}: leading DONT_CARE blocks mismatch')
                elif kind == CHUNK_RAW:
                    require(not seen_raw and chunk_blocks == blocks, f'{name}: RAW chunk blocks mismatch')
                    require(total_sz == 12 + chunk_blocks * 4096, f'{name}: RAW total_sz mismatch')
                    remaining = chunk_blocks * 4096
                    while remaining:
                        data = handle.read(min(CHUNK, remaining))
                        require(data, f'{name}: short RAW chunk')
                        file_hash.update(data)
                        image_hash.update(data)
                        file_size += len(data)
                        remaining -= len(data)
                    raw_blocks = chunk_blocks
                    seen_raw = True
                else:
                    raise ValueError(f'{name}: unsupported sparse chunk type {kind:#x}')
            require(seen_raw, f'{name}: no RAW slice')
            require(after_blocks == total_blocks - before - blocks, f'{name}: trailing DONT_CARE blocks mismatch')
            require(raw_blocks == blocks, f'{name}: RAW block count mismatch')
            require(file_size == path.stat().st_size, f'{name}: trailing bytes after chunks')
            require(file_size == spec.get('sparse_bytes'), f'{name}: size differs from pieces.json')
            require(file_hash.hexdigest() == spec.get('sha256'), f'{name}: piece SHA-256 mismatch')
        expected_start += blocks
        raw_seen += blocks * 4096
        piece_reports.append({'file': str(path), 'sparse_bytes': file_size,
                              'sha256': file_hash.hexdigest(), 'start_block': spec['start_block'],
                              'blocks': blocks})
    require(expected_start == image_blocks, f'root pieces cover {expected_start} blocks, expected {image_blocks}')
    require(raw_seen == EXPECTED_ROOT_IMAGE_BYTES, 'root pieces raw byte count mismatch')
    require(image_hash.hexdigest() == EXPECTED_ROOT_IMAGE_SHA256,
            f'reassembled root image SHA-256 {image_hash.hexdigest()} != pinned {EXPECTED_ROOT_IMAGE_SHA256}')
    return {'pieces': piece_reports, 'manifest_sha256': report['manifest_sha256'],
            'image_sha256': report['image_sha256'], 'image_bytes': report['image_bytes'],
            'partition_bytes': board_capacity}


def check_menu(config, expected):
    require(config['boot']['default'] == 'xnu', 'Boot default is not xnu')
    names = set()
    xnu = set()
    for entry in config['entry']:
        eid = entry.get('id')
        require(eid and eid not in names, 'Missing or duplicate boot entry id')
        names.add(eid)
        confirm = ['data-reset=1'] if eid == 'install' else []
        require(entry.get('confirm_args', []) == confirm, 'Unexpected reset confirmation in boot menu')
        if entry.get('type') != 'xnu':
            continue
        xnu.add(eid)
        args = entry.get('args')
        require(eid in expected and args == expected[eid] and len(args.encode()) < 1000,
                'Embedded arguments differ from pinned board')
        require(not any(arg.startswith('data-reset=') for arg in args.split()), 'Unsafe boot arguments')
    require(xnu == set(expected), 'Missing XNU menu entries')
    normal = expected['xnu'].split()
    debug = expected['xnu-usb-debug'].split()
    require('usb=2' in normal and 'usb=2' not in debug and
            all(arg in debug and arg not in normal for arg in ('qcom-usb-debug=1', 'qcom-usb-ctl=1')),
            'Unexpected USB configuration')


def check_adt(data, board):
    # Only the root properties are needed. Do not log device identifiers.
    require(len(data) >= 8, 'Truncated ADT root')
    count, _ = struct.unpack_from('<II', data)
    pos = 8
    props = {}
    for _ in range(count):
        require(pos + 36 <= len(data), 'Truncated ADT property')
        name, size = struct.unpack_from('<32sI', data, pos)
        pos += 36
        size &= 0xffffff
        key = name.split(b'\0', 1)[0]
        require(key and key not in props and pos + size <= len(data), 'Invalid ADT property')
        props[key] = data[pos:pos + size].rstrip(b'\0')
        pos += (size + 3) & ~3
    require(pos <= len(data) and props.get(b'name') == b'device-tree' and
            props.get(b'model') == b'iPhone14,3' and
            props.get(b'compatible', b'').split(b'\0', 1)[0] == b'D64AP', 'Unexpected ADT platform')
    for name in ('serial-number', 'mlb-serial-number'):
        expected = board['adt']['root']['string'][name].encode('ascii')
        require(expected and props.get(name.encode()) == expected, 'ADT identifier mismatch')


def check_pair(sevenzip, payload, cust, board, manifest, kernel, config, meta):
    # The manifest hashes the standalone kernel and the whole boot ramdisk.
    # The final kernel inside that ramdisk has its own build-time metadata.
    require(sha(kernel) == json.loads(meta)['kernel_sha256'], 'Embedded kernel digest mismatch')
    for path, value in ((KERNEL, kernel), (CONFIG, config), (META, meta)):
        require(extract(sevenzip, cust, path) == value, f'Boot/cust mismatch: {path}')
    runtime = manifest['runtime']['inputs']
    for path, role in ((KERNEL + '.adt', None), (KERNEL + '.vroot', None),
                       (KERNEL + '.gpuaddon', 'gpu_addon'), (KERNEL + '.trustcache', 'trust_cache'),
                       (r'EFI\UniXNU\Payloads\scratch-data.img', 'data_ramdisk')):
        value = extract(sevenzip, payload, path)
        require(value and extract(sevenzip, cust, path) == value, f'Boot/cust mismatch: {path}')
        if role:
            require(sha(value) == runtime[role], f'Runtime digest mismatch: {role}')
        if path == KERNEL + '.adt':
            check_adt(value, board)


def build_plan(mode, output, boot_digest, cust_digest, pieces):
    require(mode in ('new', 'update'), 'Unknown installation mode')
    require([Path(p['file']).name for p in pieces] == [f'piece-{i:02d}.simg' for i in range(1, 33)],
            'Cannot plan with missing or out-of-order root files')
    commands = [
        {'target': 'boot_b', 'file': str(output / 'boot.img'), 'sha256': boot_digest},
        {'target': 'cust', 'file': str(output / 'cust.img'), 'sha256': cust_digest},
    ]
    allowed = ['boot_b', 'cust']
    forbidden = ['boot_a', 'userdata', 'super', 'recovery_a', 'recovery_b']
    if mode == 'new':
        allowed.append('unixnu')
        for piece in pieces:
            commands.append({'target': 'unixnu', 'file': piece['file'], 'sha256': piece['sha256']})
    else:
        forbidden.append('unixnu')
    require(all(cmd['target'] in allowed and cmd['target'] not in forbidden for cmd in commands),
            'Flash plan contains a forbidden target')
    return {'allowed_targets': allowed, 'forbidden_targets': forbidden, 'commands': commands}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--actions-dir', required=True, type=Path, help='run.json + extracted artifact directories')
    parser.add_argument('--mode', required=True, choices=['new', 'update'])
    parser.add_argument('--previous', type=Path, help='original installation artifacts (required for update)')
    parser.add_argument('--baseband', action='store_true', help='only if the run used baseband=true')
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--revision', required=True)
    parser.add_argument('--run-id', required=True)
    parser.add_argument('--sevenzip', type=Path, default=Path(r'C:\Program Files\7-Zip\7z.exe'))
    args = parser.parse_args()
    output = args.output.resolve()
    for base in (args.actions_dir, args.previous):
        if base is not None:
            require(not output.is_relative_to(base.resolve()), 'Keep output separate from input directories')
    require(args.sevenzip.is_file(), 'Install 7-Zip or specify --sevenzip')
    require(not output.exists(), 'Refusing to overwrite output directory')
    require(not any('zero-stub-repair' in p.lower() or p.lower().startswith('images-ios-') for p in output.parts),
            'Protected output path')
    require(re.fullmatch(r'[0-9a-f]{40}', args.revision) is not None and args.run_id.isdigit(),
            'Require full source revision and CI run ID')
    board, source_boot, source_cust, root_report, pieces_path, paths, manifest, cust_sha = resolve_actions(
        args.actions_dir, args.revision, args.run_id, args.mode, args.previous, args.baseband)
    require(board['payload']['runtime'].get('data_gib') == 100, 'board.toml data_gib must be 100')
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
    userdata = board['userdata']
    require((userdata['first_lba'], userdata['last_lba'], userdata.get('lba_bytes', 4096))
            == (31946752, 61850618, 4096), 'Unexpected unixnu LBA layout')
    board_capacity = (userdata['last_lba'] - userdata['first_lba'] + 1) * userdata.get('lba_bytes', 4096)
    require(board_capacity == EXPECTED_UNIXNU_BYTES,
            f'board.toml [userdata] capacity {board_capacity} != {EXPECTED_UNIXNU_BYTES}')
    require(4096 <= source_boot.stat().st_size <= MAX_BOOT_PARTITION, 'Invalid boot image size')
    boot = source_boot.read_bytes()
    require(len(boot) <= MAX_BOOT_PARTITION, 'boot img exceeds boot partition capacity')
    require(boot[:8] == b'ANDROID!' and struct.unpack_from('<I', boot, 40)[0] == 3,
            'Expected Android boot header v3')
    stage1, ramdisk = struct.unpack_from('<II', boot, 8)
    fat_offset = 4096 + ((stage1 + 4095) // 4096) * 4096
    require(ramdisk > 0 and fat_offset + ramdisk <= len(boot), 'boot.img embedded ramdisk bounds invalid')
    payload = boot[fat_offset:fat_offset + ramdisk]
    payload_record = manifest['outputs']['payload.img']
    require(payload_record['bytes'] == len(payload) and payload_record['sha256'] == sha(payload),
            'Boot ramdisk does not match the payload manifest')
    require(len(payload) <= MAX_BOOT_PARTITION, 'embedded payload exceeds boot capacity')
    cust = source_cust.resolve()
    require(cust.stat().st_size == CUST_PARTITION_BYTES,
            f'cust image is {cust.stat().st_size} bytes, expected {CUST_PARTITION_BYTES}')
    with open(cust, 'rb') as handle:
        check_cust_boot_sector(handle.read(CUST_SECTOR))
        handle.seek(CUST_FAT_BYTES)
        remaining = CUST_LOG_BYTES
        while remaining:
            block = handle.read(min(CHUNK, remaining))
            require(len(block) == min(CHUNK, remaining) and block == bytes(len(block)),
                    'cust trailing 16 MiB raw log area is not zero')
            remaining -= len(block)
    with tempfile.TemporaryDirectory(prefix='prepare-usb-') as scratch:
        temp = Path(scratch)
        payload_source = temp / 'payload-source.img'
        payload_source.write_bytes(payload)
        kernel = extract(args.sevenzip, payload_source, KERNEL)
        toml_bytes = extract(args.sevenzip, payload_source, CONFIG)
        meta_bytes = extract(args.sevenzip, payload_source, META)
        config, meta = tomllib.loads(toml_bytes.decode('utf-8')), json.loads(meta_bytes)
        check_menu(config, expected_by_id)
        check_pair(args.sevenzip, payload_source, cust, board, manifest, kernel, toml_bytes, meta_bytes)
        require(b'11417.140.69' in kernel, 'Unexpected XNU build')
        patch_off = locate_apfs_patch(kernel)
        require(patch_off == PATCH_OFF_LEGACY, 'Unexpected 4K APFS location; review this build')
        begin, end, integrity = crypto_layout(kernel)
        require(end <= patch_off or patch_off + 4 <= begin,
                'APFS patch overlaps real FIPS range; stop instead of resealing')
        require(int(meta['code_file_offset'], 16) == begin and meta['code_bytes'] == end - begin
                and int(meta['hmac_file_offset'], 16) == integrity,
                'Seal metadata disagrees with Mach-O')
        original_hmac = hmac.digest(b'\0', kernel[begin:end], 'sha256')
        require(original_hmac == kernel[integrity:integrity + 32] == bytes.fromhex(meta['hmac_sha256']),
                'Original FIPS HMAC verification failed')
        kernel_offset = unique_offset(payload, kernel)
        patched_kernel = bytearray(kernel)
        struct.pack_into('<I', patched_kernel, patch_off, NEW_WORD)
        patched_payload = bytearray(payload)
        patched_payload[kernel_offset + patch_off] = 0x8b
        patched_boot = bytearray(boot)
        patched_boot[fat_offset + kernel_offset + patch_off] = 0x8b
        check_delta(kernel, patched_kernel, patch_off)
        check_delta(payload, patched_payload, patch_off + kernel_offset)
        check_delta(boot, patched_boot, fat_offset + kernel_offset + patch_off)
        # cust FAT image: prove the same kernel/config/meta are embedded there.
        cust_kernel_offset = unique_mmap_offset(cust, kernel, 'cust kernel')
        require(cust_kernel_offset + len(kernel) <= CUST_FAT_BYTES, 'cust kernel lies outside FAT region')
        unique_mmap_offset(cust, toml_bytes, 'cust unixnu.toml')
        unique_mmap_offset(cust, meta_bytes, 'cust crypto-hmac metadata')
        root_info = verify_root_pieces(pieces_path, paths, root_report, board_capacity)
        output.mkdir(parents=True)
        (output / 'boot.img').write_bytes(patched_boot)
        shutil.copyfile(cust, output / 'cust.img')
        with open(output / 'cust.img', 'r+b') as handle:
            handle.seek(cust_kernel_offset + patch_off)
            handle.write(b'\x8b')
        verify_file_delta(cust, output / 'cust.img', cust_kernel_offset + patch_off)
        # Serialized output checks.
        disk_boot = (output / 'boot.img').read_bytes()
        check_delta(boot, disk_boot, fat_offset + kernel_offset + patch_off)
        require(disk_boot[fat_offset:fat_offset + ramdisk] == bytes(patched_payload), 'boot/payload mismatch')
        patched_payload_source = temp / 'payload-patched.img'
        patched_payload_source.write_bytes(bytes(patched_payload))
        test = subprocess.run([str(args.sevenzip), 't', str(patched_payload_source)], capture_output=True)
        require(test.returncode == 0, '7z integrity check failed on patched embedded payload')
        verified_kernel = extract(args.sevenzip, patched_payload_source, KERNEL)
        require(verified_kernel == bytes(patched_kernel), 'Re-extracted kernel differs')
        require(extract(args.sevenzip, patched_payload_source, CONFIG) == toml_bytes, 'TOML changed')
        require(extract(args.sevenzip, patched_payload_source, META) == meta_bytes, 'Build seal metadata changed')
        require(hmac.digest(b'\0', verified_kernel[begin:end], 'sha256') == original_hmac, 'FIPS HMAC changed')
        # The patched cust still holds the exact patched kernel at the same unique offset.
        with open(output / 'cust.img', 'rb') as handle:
            handle.seek(cust_kernel_offset)
            require(handle.read(len(kernel)) == bytes(patched_kernel),
                    'Serialized cust kernel differs from patched kernel')
    plan = build_plan(args.mode, output, sha(disk_boot), sha256_file(output / 'cust.img'), root_info['pieces'])
    report = {
        'verified_offline': True, 'hardware_verified': False, 'automatic_flash': False,
        'created_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'mode': args.mode, 'source_revision': args.revision, 'ci_run_id': args.run_id,
        'args_bytes': len(expected_args.encode()), 'args': expected_args,
        'patch': {'offset': hex(patch_off), 'legacy_offset': hex(PATCH_OFF_LEGACY),
                  'signature_matched': True, 'old': hex(OLD_WORD), 'new': hex(NEW_WORD),
                  'kernel_changed_bytes': 1},
        'crypto': {'begin': hex(begin), 'end_exclusive': hex(end), 'hmac_sha256': original_hmac.hex(),
                   'resealed': False, 'metadata_kernel_sha_is_build_provenance': meta.get('kernel_sha256')},
        'inputs': {
            'boot': {'path': str(source_boot), 'sha256': sha(boot)},
            'cust': {'path': str(source_cust), 'sha256': cust_sha},
            'kernel_sha256': sha(kernel),
            'root': root_info,
        },
        'outputs': {
            'boot_b': {'file': 'boot.img', 'bytes': len(disk_boot), 'sha256': sha(disk_boot)},
            'cust': {'file': 'cust.img', 'bytes': CUST_PARTITION_BYTES,
                     'sha256': plan['commands'][1]['sha256']},
            'kernel_sha256': sha(bytes(verified_kernel)),
            'unixnu_pieces': [{'file': piece['file'], 'sparse_bytes': piece['sparse_bytes'],
                               'sha256': piece['sha256']} for piece in root_info['pieces']],
        },
        'flash_plan': plan,
        'checks': ['Actions run, revisions and prelink 0/0', 'installation seed and runtime digests',
                   'paired menu, ADT, vroot, kernel metadata, trust cache, GPU and scratch data',
                   '7z test', 'exact pinned arguments', 'unique APFS signature location',
                   'one-byte kernel/payload/boot/cust delta', 'paired embedded FAT',
                   'original FIPS range and HMAC unchanged', 'cust FAT32 4K geometry and zero log tail',
                   'pinned SHNGROOT v2 manifest/image SHA', 'all root sparse pieces rehashed',
                   'no boot_a/userdata/super write targets'],
    }
    (output / '_verification.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'Offline package verified ({args.mode}). Report: {output / "_verification.json"}')
    print('No device accessed. No partition written.')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, TypeError, KeyError, IndexError, struct.error, subprocess.CalledProcessError) as exc:
        sys.exit(f'prepare-usb-flash: STOP: {exc}')
