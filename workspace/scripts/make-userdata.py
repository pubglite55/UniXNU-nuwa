#!/usr/bin/env python3
"""Assemble the SHNGROOT root image for the nuwa userdata partition.

The IPSW disk images are copied byte for byte behind a 1 MiB manifest block -- the layout the
native UFS root driver validates (work/NativeUfs/RootLayout.h):

    0x000000  manifest block, 4096 bytes, zero padded to 1 MiB
    0x100000  window "OS"        the whole OS disk image (GPT + APFS inside)
    ......    window "SystemOS"  the whole SystemOS APFS container (bare NXSB at 0)

Manifest (little endian):
    'SHNGROOT' (8) | u32 version=1 | u32 count | u64 image_bytes
    then count * 128-byte entries:
        name[32]        printable ASCII, NUL terminated, <= 31
        u64 offset      4 KiB aligned, >= 4096
        u64 size        512 aligned
        u32 block_size  must be 512
        u32 flags       must be 1 (read-only)
        u8  sha256[32]
        40 reserved bytes
    bytes 4064..4095 hold sha256 of bytes 0..4063

Why this exists instead of "unixnu build userdata": that path needs macOS hdiutil to attach the
DMGs. Here the OS image is already unpacked (scripts/dmg-to-raw.py) and the SystemOS component is
already a bare APFS container, so plain file IO is enough and the step runs on Windows too.

Self-checks (always on unless --no-verify):
  * every window: 4 KiB aligned offset, 512 aligned size, no overlap, inside image_bytes
  * manifest digest, and every window SHA-256 recomputed from the written file
  * the OS window still starts with a GPT and its APFS volume UUID equals board.toml
    [payload.adt] root_match_volume_uuid -- the identity the kernel will root by
  * image_bytes fits the partition computed from board.toml [userdata]

Usage:
  python3 scripts/make-userdata.py --os .tmp/os-raw.img \
      --systemos .tmp/ipsw/087-86593-047.dmg --output .tmp/userdata-root.img \
      --board work/UniXNU-nuwa/board.toml
  python3 scripts/make-userdata.py --verify-only .tmp/userdata-root.img --board work/UniXNU-nuwa/board.toml
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import uuid

try:
    import tomllib
except ModuleNotFoundError:                                  # pragma: no cover
    tomllib = None

MIB = 1 << 20
CHUNK = 8 * MIB
MAGIC = b'SHNGROOT'
GPT_APFS_TYPE = uuid.UUID('7C3457EF-0000-11AA-AA11-00306543ECAC')


class Failure(Exception):
    pass


def align(value, unit=MIB):
    return (value + unit - 1) // unit * unit


def read_header(path):
    with open(path, 'rb') as handle:
        header = handle.read(4096)
    if len(header) != 4096 or header[0:8] != MAGIC:
        raise Failure(f'{path}: not a SHNGROOT image')
    version, count, image_bytes = struct.unpack_from('<IIQ', header, 8)
    entries = []
    for index in range(count):
        name, offset, size, block_size, flags = struct.unpack_from('<32sQQII', header, 24 + 128 * index)
        digest = header[24 + 128 * index + 56:24 + 128 * index + 88]
        entries.append({'name': name.split(b'\x00')[0].decode('ascii', 'replace'),
                        'offset': offset, 'size': size, 'block_size': block_size,
                        'flags': flags, 'sha256': digest.hex(), 'name_raw': name})
    return {'version': version, 'count': count, 'image_bytes': image_bytes,
            'entries': entries,
            'manifest_sha256': header[4064:4096].hex(),
            'computed_manifest_sha256': hashlib.sha256(header[:4064]).hexdigest()}


def window_digest(path, offset, size):
    digest = hashlib.sha256()
    with open(path, 'rb') as handle:
        handle.seek(offset)
        done = 0
        while done < size:
            data = handle.read(min(CHUNK, size - done))
            if not data:
                raise Failure(f'{path}: short read at {offset + done}')
            digest.update(data)
            done += len(data)
    return digest.digest()


def gpt_apfs_partition(handle, base):
    """Byte offset (inside the file) of the APFS partition of the GPT that starts at base."""
    handle.seek(base + 512)
    header = handle.read(512)
    if header[0:8] != b'EFI PART':
        return None
    entries_lba, count, esize = struct.unpack_from('<QII', header, 72)
    handle.seek(base + entries_lba * 512)
    table = handle.read(esize * count)
    for index in range(count):
        entry = table[index * esize:(index + 1) * esize]
        if not any(entry):
            break
        if uuid.UUID(bytes_le=bytes(entry[0:16])) == GPT_APFS_TYPE:
            return base + struct.unpack_from('<Q', entry, 32)[0] * 512
    return None


def volume_identity(path, base, limit):
    """(uuid, name) of the single APFS volume inside the window [base, base + limit).

    Accepts a window that is a whole disk with a GPT (the OS image) or a bare container (SystemOS).
    Same scan as scripts/apfs-info.py; see that file for why the layout is located through the
    printable volume name instead of one hardcoded offset.
    """
    with open(path, 'rb') as handle:
        handle.seek(base + 32)
        if handle.read(4) == b'NXSB':
            container = base
        else:
            container = gpt_apfs_partition(handle, base)
            if container is None:
                raise Failure(f'{path}: no GPT APFS partition and no bare NXSB in the window')
        handle.seek(container)
        sb = handle.read(4096)
        block_size = struct.unpack_from('<I', sb, 36)[0]
        block_count = struct.unpack_from('<Q', sb, 40)[0]
        end = min(container + block_size * block_count, base + limit)
        found = {}
        position = container
        while position < end:
            handle.seek(position)
            data = handle.read(min(1 << 25, end - position))
            if not data:
                break
            at = 0
            while True:
                at = data.find(b'APSB', at)
                if at < 0:
                    break
                magic_at = position + at
                if magic_at - 32 >= container and (magic_at - 32 - container) % block_size == 0:
                    handle.seek(magic_at - 32)
                    volume = handle.read(4096)
                    found.setdefault(locator(volume), set()).add((magic_at - 32 - container) // block_size)
                at += 1
            position += len(data)
    if not found:
        raise Failure(f'{path}: no APSB volume superblock inside the window')
    if len(found) != 1:
        raise Failure(f'{path}: window holds several volumes {list(found)}')
    identity, blocks = list(found.items())[0]
    return identity[0], identity[1], len(blocks)


def locator(volume):
    """(uuid, name) of a volume superblock; tolerates the 4-byte layout shift of this APFS build."""
    name_offset, best = None, 0
    for start in range(0x2A0, 0x340):
        run = 0
        while run < 256 and 32 <= volume[start + run] < 127:
            run += 1
        if run >= 10 and run > best:
            name_offset, best = start, run
    if name_offset is None:
        raise Failure('volume superblock has no printable name')
    shift = 0x2C0 - name_offset
    uuid_offset = 0xF0 - shift
    name = volume[name_offset:name_offset + 256].split(b'\x00')[0]
    return str(uuid.UUID(bytes=bytes(volume[uuid_offset:uuid_offset + 16]))), name.decode('ascii', 'replace')


def load_board(path):
    if tomllib is None:
        raise Failure('Python 3.11+ is required for tomllib')
    with open(path, 'rb') as handle:
        return tomllib.load(handle)


def assemble(board, os_path, systemos_path, output):
    spec = board['userdata']
    capacity = (spec['last_lba'] - spec['first_lba'] + 1) * spec.get('lba_bytes', 4096)
    windows = spec['windows']
    sources = {'OS': os_path, 'SystemOS': systemos_path}
    if [window['name'] for window in windows] != ['OS', 'SystemOS']:
        raise Failure('board.toml [userdata] windows must be OS then SystemOS, in that order')
    for window in windows:
        if window['name'] not in sources or not sources[window['name']]:
            raise Failure(f'no image given for window {window["name"]}')

    layout, cursor = [], MIB
    for window in windows:
        path = sources[window['name']]
        size = os.path.getsize(path)
        layout.append((window['name'], path, cursor, size))
        cursor += align(size)
    total = cursor
    if total > capacity:
        raise Failure(f'image would be {total} bytes, the partition only has {capacity}')

    print(f'userdata: {len(layout)} windows, image {total} bytes ({total / 2**30:.3f} GiB), '
          f'partition {capacity} bytes')
    for name, path, offset, size in layout:
        print(f'  {name:9s} offset {offset:#x} size {size:>12} ({size / 2**30:.3f} GiB) <- {path}')

    entries = []
    with open(output, 'wb') as target:
        target.truncate(total)
        for name, path, offset, size in layout:
            digest = hashlib.sha256()
            target.seek(offset)
            done = 0
            with open(path, 'rb', buffering=0) as source:
                while done < size:
                    data = source.read(min(CHUNK, size - done))
                    if len(data) != min(CHUNK, size - done):
                        raise Failure(f'{path}: short read at {done}')
                    digest.update(data)
                    target.write(data)
                    done += len(data)
            entries.append((name, offset, size, digest.digest()))
            print(f'  wrote {name} sha256 {digest.hexdigest()}')
        header = bytearray(4096)
        header[0:8] = MAGIC
        struct.pack_into('<IIQ', header, 8, 1, len(entries), total)
        for index, (name, offset, size, digest) in enumerate(entries):
            struct.pack_into('<32sQQII32s40s', header, 24 + 128 * index,
                             name.encode(), offset, size, 512, 1, digest, bytes(40))
        header[4064:4096] = hashlib.sha256(bytes(header[:4064])).digest()
        target.seek(0)
        target.write(header)
    return total, capacity, layout


def verify(board, image, check_uuid=True):
    """Re-read the image and prove every invariant RootLayout.h enforces, plus the root identity."""
    spec = board['userdata']
    capacity = (spec['last_lba'] - spec['first_lba'] + 1) * spec.get('lba_bytes', 4096)
    report = read_header(image)
    problems = []

    if report['version'] != 1:
        problems.append(f'manifest version {report["version"]}')
    if report['count'] != 2:
        problems.append(f'manifest count {report["count"]}')
    if report['manifest_sha256'] != report['computed_manifest_sha256']:
        problems.append('manifest digest mismatch')
    if not (4096 <= report['image_bytes'] and report['image_bytes'] % 4096 == 0):
        problems.append(f'image_bytes {report["image_bytes"]} not 4 KiB aligned')
    if report['image_bytes'] > capacity:
        problems.append('image larger than the partition')

    names = [entry['name'] for entry in report['entries']]
    if sorted(names) != ['OS', 'SystemOS']:
        problems.append(f'windows are {names}')

    for entry in report['entries']:
        if entry['offset'] % 4096 or entry['offset'] < 4096:
            problems.append(f'{entry["name"]}: offset {entry["offset"]} not 4 KiB aligned')
        if entry['size'] % 512 or not entry['size']:
            problems.append(f'{entry["name"]}: size {entry["size"]} not 512 aligned')
        if entry['offset'] >= report['image_bytes'] or \
           align(entry['size'], 4096) > report['image_bytes'] - entry['offset']:
            problems.append(f'{entry["name"]}: window escapes image_bytes')
        if entry['block_size'] != 512 or entry['flags'] != 1:
            problems.append(f'{entry["name"]}: block_size/flags {entry["block_size"]}/{entry["flags"]}')
        raw = entry['name_raw']
        if not entry['name'] or len(entry['name']) >= 32 or raw[len(entry['name'])] != 0:
            problems.append(f'{entry["name"]}: name is not a NUL terminated printable string')
    ordered = sorted(report['entries'], key=lambda item: item['offset'])
    for earlier, later in zip(ordered, ordered[1:]):
        if earlier['offset'] + align(earlier['size'], 4096) > later['offset']:
            problems.append(f'windows overlap: {earlier["name"]} / {later["name"]}')

    for entry in report['entries']:
        recomputed = window_digest(image, entry['offset'], entry['size'])
        if recomputed.hex() == entry['sha256']:
            print(f'  {entry["name"]:9s} offset {entry["offset"]:#x} size {entry["size"]:>12} sha256 ok')
        else:
            print(f'  {entry["name"]:9s} SHA256 MISMATCH')
            problems.append(f'{entry["name"]}: stored sha256 does not match the image')

    os_entry = next(entry for entry in report['entries'] if entry['name'] == 'OS')
    with open(image, 'rb') as handle:
        handle.seek(os_entry['offset'] + 512)
        if handle.read(8) != b'EFI PART':
            problems.append('OS window does not start with a GPT')

    if check_uuid:
        want = str(board.get('payload', {}).get('adt', {}).get('root_match_volume_uuid') or '').lower()
        got, name, copies = volume_identity(image, os_entry['offset'], os_entry['size'])
        print(f'  OS volume uuid {got} name {name!r} checkpoints {copies}')
        if want and got.lower() != want:
            problems.append(f'OS volume uuid {got} != board.toml root_match_volume_uuid {want}')

    print(f'  image_bytes {report["image_bytes"]} partition {capacity} '
          f'headroom {capacity - report["image_bytes"]}')
    if problems:
        for problem in problems:
            print(f'  FAIL {problem}')
        raise Failure(f'{len(problems)} problem(s) in {image}')
    print(f'  OK: {image} ({os.path.getsize(image)} bytes on disk)')
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--board', default='work/UniXNU-nuwa/board.toml')
    parser.add_argument('--os')
    parser.add_argument('--systemos')
    parser.add_argument('--output')
    parser.add_argument('--verify-only')
    parser.add_argument('--no-verify', action='store_true')
    args = parser.parse_args()
    board = load_board(args.board)

    if args.verify_only:
        verify(board, args.verify_only)
        return
    if not (args.os and args.systemos and args.output):
        parser.error('--os, --systemos and --output are required (or use --verify-only)')

    total, capacity, layout = assemble(board, args.os, args.systemos, args.output)
    os_uuid, os_name, os_copies = volume_identity(args.os, 0, os.path.getsize(args.os))
    print(f'  OS source volume {os_uuid} name {os_name!r} checkpoints {os_copies}')
    systemos_uuid, systemos_name, systemos_copies = volume_identity(
        args.systemos, 0, os.path.getsize(args.systemos))
    print(f'  SystemOS volume {systemos_uuid} name {systemos_name!r} checkpoints {systemos_copies}')
    report = {'image': args.output, 'image_bytes': total, 'partition_bytes': capacity,
              'windows': [{'name': name, 'offset': offset, 'size': size, 'source': path}
                          for name, path, offset, size in layout],
              'os_volume_uuid': os_uuid, 'os_volume_name': os_name, 'os_checkpoint_copies': os_copies,
              'systemos_volume_uuid': systemos_uuid, 'systemos_volume_name': systemos_name,
              'systemos_checkpoint_copies': systemos_copies}
    if not args.no_verify:
        print('verify:')
        verify(board, args.output)
    with open(args.output + '.json', 'w') as handle:
        json.dump(report, handle, indent=2)
        handle.write('\n')
    print(f'report: {args.output}.json')


if __name__ == '__main__':
    try:
        main()
    except Failure as error:
        print(f'make-userdata: {error}', file=sys.stderr)
        raise SystemExit(1)
