#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Finish the SHNGROOT v2 root image for the `unixnu` partition.

Input is the version 1 raw image written by `unixnu build userdata` (manifest
block, OS window, SystemOS window, 1 MiB aligned).  The script:

  1. validates every window against the signed root policy header
     (`scripts/policies/<profile>/<window>/manifest.header.bin`):
     window size, block count, SHA-256 of the whole window and SHA-256 of the
     concatenated per-4 KiB-block SHA-256 table (the table hash);
  2. appends the deterministic `<window>.vroot` tables as data objects
     (block_size 4096, flags 3) after the windows, 1 MiB aligned;
  3. rewrites the manifest as version 2 (OS, SystemOS, OS.vroot, SystemOS.vroot)
     with the manifest SHA-256 trailer, in place;
  4. optionally splits the finished raw image into sequential Android sparse
     piece files for safe fastboot flashing of the large `unixnu` partition.

All checks are offline; no phone access is performed.  Running the script on
an already version 2 image verifies the existing objects and manifest instead
of rewriting them.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import tempfile

try:
    import tomllib
except ModuleNotFoundError:  # pragma: no cover
    tomllib = None

MIB = 1 << 20
BLOCK = 4096
CHUNK = 8 * MIB
MAGIC = b'SHNGROOT'
POLICY_MAGIC = b'VROOT01\x00'
WINDOWS = ('OS', 'SystemOS')
SPARSE_MAGIC = 0xED26FF3A
CHUNK_RAW = 0xCAC1
CHUNK_DONT_CARE = 0xCAC3
ZERO = bytes(BLOCK)


def require(condition, message):
    if not condition:
        raise SystemExit(f'build-unixnu-root: {message}')


def align(value, unit=MIB):
    return (value + unit - 1) // unit * unit


def sha256_file(path, chunk=CHUNK):
    digest = hashlib.sha256()
    with open(path, 'rb') as handle:
        for data in iter(lambda: handle.read(chunk), b''):
            digest.update(data)
    return digest.hexdigest()


def read_header_block(path):
    with open(path, 'rb') as handle:
        return handle.read(4096)


def parse_manifest(header):
    require(len(header) == 4096 and header[:8] == MAGIC, 'not a SHNGROOT manifest block')
    version, count, image_bytes = struct.unpack_from('<IIQ', header, 8)
    require(1 <= version <= 2 and 1 <= count <= (8 if version == 2 else 4), f'invalid manifest version/count {version}/{count}')
    require(header[4064:4096] == hashlib.sha256(header[:4064]).digest(), 'manifest SHA-256 mismatch')
    entries = []
    for index in range(count):
        base = 24 + 128 * index
        name_raw = header[base:base + 32]
        name = name_raw.split(b'\x00', 1)[0].decode('ascii', errors='strict')
        offset, size, block_size, flags = struct.unpack_from('<QQII', header, base + 32)
        digest = header[base + 56:base + 88]
        require(offset >= 4096 and offset % BLOCK == 0 and size > 0 and offset + size <= image_bytes,
                f'{name}: offsets/size outside manifest image')
        require(block_size == 512 and flags == 1 or block_size == 4096 and flags == 3,
                f'{name}: unexpected block_size/flags {block_size}/{flags}')
        entries.append({'name': name, 'offset': offset, 'size': size,
                        'block_size': block_size, 'flags': flags, 'sha256': digest})
    names = [entry['name'] for entry in entries]
    require(len(set(names)) == len(names), 'duplicate manifest entry names')
    ordered = sorted(entries, key=lambda item: item['offset'])
    for earlier, later in zip(ordered, ordered[1:]):
        require(earlier['offset'] + align(earlier['size'], BLOCK) <= later['offset'], 'overlapping manifest entries')
    return {'version': version, 'count': count, 'image_bytes': image_bytes, 'entries': entries,
            'manifest_sha256': header[4064:4096].hex(),
            'block_sha256': hashlib.sha256(header).hexdigest()}


def build_manifest(version, image_bytes, entries):
    header = bytearray(4096)
    header[:8] = MAGIC
    struct.pack_into('<IIQ', header, 8, version, len(entries), image_bytes)
    for index, entry in enumerate(entries):
        base = 24 + 128 * index
        name = entry['name'].encode('ascii')
        require(0 < len(name) < 32, f'bad entry name {entry["name"]!r}')
        header[base:base + len(name)] = name
        struct.pack_into('<QQII', header, base + 32, entry['offset'], entry['size'],
                         entry['block_size'], entry['flags'])
        header[base + 56:base + 88] = entry['sha256']
    header[4064:4096] = hashlib.sha256(header[:4064]).digest()
    return bytes(header)


def read_policy(path):
    require(path.is_file(), f'missing signed policy header: {path}')
    data = path.read_bytes()
    require(len(data) >= 160, f'{path}: short policy header')
    magic, version, header_bytes, block_bytes, flags = struct.unpack_from('<8s4I', data, 0)
    image_bytes, block_count = struct.unpack_from('<2Q', data, 24)
    require(magic == POLICY_MAGIC and version == 1 and header_bytes == 160 and block_bytes == BLOCK,
            f'{path}: unexpected root policy header format')
    return {'header_sha256': hashlib.sha256(data).hexdigest(),
            'image_bytes': image_bytes, 'block_count': block_count,
            'image_sha': data[56:88], 'table_sha': data[88:120],
            'image_sha256': data[56:88].hex(), 'table_sha256': data[88:120].hex()}


def table_from_window(image_path, entry, policy, table_path):
    require(entry['size'] == policy['image_bytes'],
            f'{entry["name"]}: window {entry["size"]} != signed {policy["image_bytes"]}')
    require(entry['size'] % BLOCK == 0 and entry['size'] // BLOCK == policy['block_count'],
            f'{entry["name"]}: block count mismatch')
    image_hash = hashlib.sha256()
    table_hash = hashlib.sha256()
    count = 0
    with open(image_path, 'rb') as source, open(table_path, 'wb') as table:
        source.seek(entry['offset'])
        remaining = entry['size']
        while remaining:
            want = min(CHUNK, remaining)
            chunk = source.read(want)
            require(len(chunk) == want, f'{entry["name"]}: short read at {entry["size"] - remaining}')
            image_hash.update(chunk)
            for at in range(0, len(chunk), BLOCK):
                block = chunk[at:at + BLOCK]
                digest = hashlib.sha256(block).digest()
                table_hash.update(digest)
                table.write(digest)
                count += 1
            remaining -= len(chunk)
    require(count == policy['block_count'], f'{entry["name"]}: table block count {count} != {policy["block_count"]}')
    require(image_hash.digest() == policy['image_sha'], f'{entry["name"]}: window SHA-256 differs from signed policy')
    require(table_hash.digest() == policy['table_sha'], f'{entry["name"]}: vroot table hash differs from signed policy')
    return table_path.stat().st_size, hashlib.sha256(table_path.read_bytes()).digest()


def verify_objects(image_path, manifest, policies):
    by_name = {entry['name']: entry for entry in manifest['entries']}
    for window in WINDOWS:
        obj = by_name.get(window + '.vroot')
        policy = policies[window]
        require(obj is not None, f'missing object {window}.vroot in manifest')
        require(obj['block_size'] == 4096 and obj['flags'] == 3, f'{window}.vroot: bad block_size/flags')
        require(obj['size'] == policy['block_count'] * 32,
                f'{window}.vroot: size {obj["size"]} != signed table size {policy["block_count"] * 32}')
        digest = hashlib.sha256()
        with open(image_path, 'rb') as handle:
            handle.seek(obj['offset'])
            remaining = obj['size']
            while remaining:
                chunk = handle.read(min(CHUNK, remaining))
                require(chunk, f'{window}.vroot: short read')
                digest.update(chunk)
                remaining -= len(chunk)
        require(digest.digest() == policy['table_sha'],
                f'{window}.vroot: table SHA-256 differs from signed policy')
        require(digest.digest() == obj['sha256'], f'{window}.vroot: manifest SHA differs from object bytes')


def convert(image_path, policies_dir, partition_bytes=None, sparse_dir=None, sparse_pieces=32,
            report_path=None, verify_windows=True):
    require(image_path.is_file(), f'image not found: {image_path}')
    policies = {}
    for window in WINDOWS:
        policies[window] = read_policy(policies_dir / window / 'manifest.header.bin')
    raw_header = read_header_block(image_path)
    manifest = parse_manifest(raw_header)
    names = [entry['name'] for entry in manifest['entries']]
    image_size = image_path.stat().st_size
    require(image_size >= manifest['image_bytes'], 'image file shorter than manifest image_bytes')
    windows_rehashed = False
    if manifest['version'] == 1:
        require(sorted(names) == sorted(WINDOWS), f'version 1 manifest entries are {names}, expected OS/SystemOS')
        by_name = {entry['name']: entry for entry in manifest['entries']}
        final_entries = list(manifest['entries'])
        cursor = image_size
        with tempfile.TemporaryDirectory(prefix='.vroot-', dir=image_path.parent) as scratch:
            temp = Path(scratch)
            objects = []
            for window in WINDOWS:
                table_path = temp / f'{window}.vroot'
                size, digest = table_from_window(image_path, by_name[window], policies[window], table_path)
                cursor = align(cursor)
                objects.append((window + '.vroot', table_path, cursor, size, digest))
                cursor = align(cursor + size)
            with open(image_path, 'r+b') as handle:
                for name, table_path, offset, size, digest in objects:
                    handle.seek(offset)
                    with open(table_path, 'rb') as table:
                        for chunk in iter(lambda: table.read(CHUNK), b''):
                            handle.write(chunk)
                    final_entries.append({'name': name, 'offset': offset, 'size': size,
                                          'block_size': 4096, 'flags': 3, 'sha256': digest})
                handle.truncate(cursor)
                handle.seek(0)
                handle.write(build_manifest(2, cursor, final_entries))
        windows_rehashed = True
        manifest = parse_manifest(read_header_block(image_path))
    else:
        require(sorted(names) == sorted([*WINDOWS, *(w + '.vroot' for w in WINDOWS)]),
                f'version 2 manifest entries are {names}')
        by_name = {entry['name']: entry for entry in manifest['entries']}
        for window in WINDOWS:
            require(by_name[window]['size'] == policies[window]['image_bytes'],
                    f'{window}: window size differs from signed policy')
        verify_objects(image_path, manifest, policies)
        cursor = manifest['image_bytes']
        require(image_size >= cursor, 'version 2 image file shorter than manifest image_bytes')
    if partition_bytes is not None:
        require(cursor <= partition_bytes, f'root image {cursor} exceeds partition {partition_bytes}')
    if sparse_dir is not None:
        require(partition_bytes is not None, 'sparse output needs --partition-bytes or --board')
        sparse_manifest, image_sha256 = write_sparse_pieces(image_path, cursor, partition_bytes, sparse_dir, sparse_pieces)
    else:
        sparse_manifest, image_sha256 = None, sha256_file(image_path)
    report = {
        'image': str(image_path),
        'image_bytes': cursor,
        'image_sha256': image_sha256,
        'manifest_sha256': manifest['block_sha256'],
        'manifest_trailer_sha256': manifest['manifest_sha256'],
        'version': manifest['version'],
        'windows_rehashed': windows_rehashed,
        'entries': [{'name': entry['name'], 'offset': entry['offset'], 'size': entry['size'],
                     'block_size': entry['block_size'], 'flags': entry['flags'],
                     'sha256': entry['sha256'].hex()} for entry in manifest['entries']],
        'policies': {window: {'image_sha256': policies[window]['image_sha256'],
                              'table_sha256': policies[window]['table_sha256'],
                              'header_sha256': policies[window]['header_sha256'],
                              'block_count': policies[window]['block_count']} for window in WINDOWS},
        'partition_bytes': partition_bytes,
        'hardware_tested': False,
    }
    if sparse_manifest is not None:
        report['sparse'] = sparse_manifest
    target = report_path or (image_path.parent / 'unixnu-root-v2.json')
    target.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    return report


def write_sparse_pieces(image_path, image_bytes, partition_bytes, sparse_dir, pieces):
    require(partition_bytes % BLOCK == 0 and image_bytes % BLOCK == 0 and partition_bytes >= image_bytes,
            'partition/image size not 4 KiB aligned or image larger than partition')
    total_blocks = partition_bytes // BLOCK
    image_blocks = image_bytes // BLOCK
    per_piece = (image_blocks + pieces - 1) // pieces
    sparse_dir = Path(sparse_dir)
    sparse_dir.mkdir(parents=True, exist_ok=True)
    manifest_pieces = []
    image_digest = hashlib.sha256()
    with open(image_path, 'rb') as source:
        for index in range(pieces):
            start = index * per_piece
            count = min(per_piece, image_blocks - start)
            if count <= 0:
                break
            path = sparse_dir / f'piece-{index + 1:02d}.simg'
            before = start
            after = total_blocks - start - count
            chunks = []
            if before:
                chunks.append((CHUNK_DONT_CARE, before, 0))
            chunks.append((CHUNK_RAW, count, count * BLOCK))
            if after:
                chunks.append((CHUNK_DONT_CARE, after, 0))
            source.seek(start * BLOCK)
            remaining = count * BLOCK
            with open(path, 'wb') as out:
                out.write(struct.pack('<IHHHHIIII', SPARSE_MAGIC, 1, 0, 28, 12, BLOCK,
                                      total_blocks, len(chunks), 0))
                for kind, chunk_blocks, data_bytes in chunks:
                    out.write(struct.pack('<HHII', kind, 0, chunk_blocks, 12 + data_bytes))
                    if kind == CHUNK_RAW:
                        while remaining:
                            data = source.read(min(CHUNK, remaining))
                            require(data, 'short read while writing sparse pieces')
                            image_digest.update(data)
                            out.write(data)
                            remaining -= len(data)
            manifest_pieces.append({'file': path.name, 'start_block': start, 'blocks': count,
                                    'raw_bytes': count * BLOCK, 'sparse_bytes': path.stat().st_size,
                                    'sha256': sha256_file(path)})
    require(sum(entry['blocks'] for entry in manifest_pieces) == image_blocks,
            'sparse pieces do not cover the complete root image')
    digest_text = image_digest.hexdigest()
    manifest = {'image': str(image_path), 'image_bytes': image_bytes, 'image_sha256': digest_text,
                'block_size': BLOCK, 'partition_bytes': partition_bytes, 'partition_blocks': total_blocks,
                'pieces': manifest_pieces}
    (sparse_dir / 'pieces.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    return manifest, digest_text


def partition_bytes_from_board(path):
    require(tomllib is not None, 'Python 3.11+ (tomllib) is required for --board')
    board = tomllib.loads(path.read_text(encoding='utf-8'))
    spec = board['userdata']
    capacity = (spec['last_lba'] - spec['first_lba'] + 1) * spec.get('lba_bytes', 4096)
    return capacity


def make_policy(image_bytes, block_count, image_sha, table_sha):
    header = bytearray(544)
    struct.pack_into('<8s4I', header, 0, POLICY_MAGIC, 1, 160, BLOCK, 0)
    struct.pack_into('<2Q', header, 24, image_bytes, block_count)
    header[56:88] = image_sha
    header[88:120] = table_sha
    return bytes(header)


def self_test():
    with tempfile.TemporaryDirectory(prefix='unixnu-root-selftest-') as scratch:
        work = Path(scratch)
        image = work / 'root.img'
        policies = work / 'policies'
        windows = {'OS': bytes(range(256)) * 32, 'SystemOS': bytes(reversed(range(256))) * 32}
        entries = []
        cursor = MIB
        table_map = {}
        for name in WINDOWS:
            data = windows[name]
            offset = cursor
            entries.append({'name': name, 'offset': offset, 'size': len(data), 'block_size': 512,
                            'flags': 1, 'sha256': hashlib.sha256(data).digest()})
            cursor = align(offset + len(data))
            table = b''.join(hashlib.sha256(data[at:at + BLOCK]).digest() for at in range(0, len(data), BLOCK))
            table_map[name] = table
            target = policies / name
            target.mkdir(parents=True)
            (target / 'manifest.header.bin').write_bytes(
                make_policy(len(data), len(data) // BLOCK, hashlib.sha256(data).digest(), hashlib.sha256(table).digest()))
        total = cursor
        with open(image, 'wb') as handle:
            handle.truncate(total)
            handle.seek(0)
            handle.write(build_manifest(1, total, entries))
            for entry in entries:
                handle.seek(entry['offset'])
                handle.write(windows[entry['name']])
        report = convert(image, policies, partition_bytes=64 * MIB, sparse_dir=work / 'sparse', sparse_pieces=2)
        require(report['version'] == 2 and report['windows_rehashed'], 'self-test did not upgrade to v2')
        require(report['manifest_sha256'] == hashlib.sha256(read_header_block(image)).hexdigest(),
                'self-test manifest SHA-256 is not the full 4 KiB block hash')
        manifest = parse_manifest(read_header_block(image))
        names = [entry['name'] for entry in manifest['entries']]
        require(names == ['OS', 'SystemOS', 'OS.vroot', 'SystemOS.vroot'], f'self-test entries {names}')
        for name in WINDOWS:
            obj = next(entry for entry in manifest['entries'] if entry['name'] == name + '.vroot')
            require(obj['size'] == len(table_map[name]), 'self-test table size mismatch')
        pieces = json.loads((work / 'sparse/pieces.json').read_text())
        require(len(pieces['pieces']) == 2 and pieces['pieces'][0]['sha256'], 'self-test sparse pieces missing')
        # A second run on the finished v2 image must verify idempotently.
        again = convert(image, policies)
        require(not again['windows_rehashed'] and again['version'] == 2, 'self-test v2 verify failed')
        # A tampered window must be refused when rebuilding from v1.
        tampered = work / 'tampered.img'
        with open(tampered, 'wb') as handle:
            handle.truncate(total)
            handle.seek(0)
            handle.write(build_manifest(1, total, entries))
            handle.seek(entries[0]['offset'])
            handle.write(b'\x01' + windows['OS'][1:])
            handle.seek(entries[1]['offset'])
            handle.write(windows['SystemOS'])
        try:
            convert(tampered, policies)
        except SystemExit:
            pass
        else:
            raise SystemExit('build-unixnu-root: self-test accepted a tampered window')
    print('build-unixnu-root self-test: OK')
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--image', type=Path, help='userdata-root.img from unixnu build userdata')
    parser.add_argument('--policies', type=Path, help='policy directory (scripts/policies/<profile>)')
    parser.add_argument('--board', type=Path, help='board.toml for [userdata] partition capacity')
    parser.add_argument('--partition-bytes', type=int, help='capacity of the unixnu partition')
    parser.add_argument('--sparse-dir', type=Path, help='write sequential Android sparse pieces here')
    parser.add_argument('--sparse-pieces', type=int, default=32, help='number of sparse pieces')
    parser.add_argument('--report', type=Path, help='JSON report path')
    parser.add_argument('--expect-manifest-sha256', help='require this manifest SHA-256 (pinned root image)')
    parser.add_argument('--expect-image-bytes', type=int, help='require this root image size in bytes')
    parser.add_argument('--expect-image-sha256', help='require this full root image SHA-256')
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not args.image or not args.policies:
        parser.error('--image and --policies are required unless --self-test is used')
    capacity = args.partition_bytes
    if args.board:
        board_capacity = partition_bytes_from_board(args.board)
        if capacity is not None:
            require(capacity == board_capacity, '--partition-bytes differs from board.toml [userdata]')
        capacity = board_capacity
    report = convert(args.image.resolve(), args.policies.resolve(), capacity,
                     args.sparse_dir.resolve() if args.sparse_dir else None,
                     args.sparse_pieces, args.report.resolve() if args.report else None)
    if args.expect_manifest_sha256:
        require(report['manifest_sha256'] == args.expect_manifest_sha256.lower(),
                f'manifest SHA-256 {report["manifest_sha256"]} != expected {args.expect_manifest_sha256}')
    if args.expect_image_bytes is not None:
        require(report['image_bytes'] == args.expect_image_bytes,
                f'image size {report["image_bytes"]} != expected {args.expect_image_bytes}')
    if args.expect_image_sha256:
        require(report['image_sha256'] == args.expect_image_sha256.lower(),
                f'image SHA-256 {report["image_sha256"]} != expected {args.expect_image_sha256}')
    print(json.dumps(report, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
