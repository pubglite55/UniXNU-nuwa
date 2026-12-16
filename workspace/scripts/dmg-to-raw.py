#!/usr/bin/env python3
"""Expand a UDIF disk image (the "dmg" files inside an IPSW) into a raw disk image.

unixnu's userdata step attaches these images with macOS hdiutil and reads the whole device;
this does the same job by decoding the UDIF block table directly, so the images can be
prepared on any host.

  python3 scripts/dmg-to-raw.py INPUT.dmg OUTPUT.img [--verify]

Supported run types: zero (0x0/0x2), raw (0x1), zlib (0x80000005), bzip2 (0x80000006) and
LZFSE (0x80000007). Anything else fails loudly instead of writing a hole.

Some IPSW components are already raw APFS containers (their nx_superblock sits at offset 0,
so there is no `koly` trailer). Those are copied unchanged.
"""
import argparse
import base64
import bz2
import os
import plistlib
import struct
import sys
import zlib

RUN_ZERO = 0x00000002
RUN_RAW = 0x00000001
RUN_IGNORE = 0x00000000
RUN_ZLIB = 0x80000005
RUN_BZIP2 = 0x80000006
RUN_LZFSE = 0x80000007
RUN_COMMENT = 0x7FFFFFFE
RUN_LAST = 0xFFFFFFFF


def lzfse_decompress(blob):
    from pyimg4 import lzfse
    return lzfse.decompress(blob)


def describe(path):
    with open(path, 'rb') as handle:
        handle.seek(-512, os.SEEK_END)
        trailer = handle.read(512)
    if trailer[:4] != b'koly':
        return None
    xml_offset, xml_length = struct.unpack_from('>QQ', trailer, 216)
    data_offset, = struct.unpack_from('>Q', trailer, 24)
    sectors, = struct.unpack_from('>Q', trailer, 492)
    return {'xml_offset': xml_offset, 'xml_length': xml_length,
            'data_offset': data_offset, 'sectors': sectors}


def runs_of(blkx):
    count, = struct.unpack_from('>I', blkx, 200)
    for index in range(count):
        kind, comment, sector, span, offset, length = struct.unpack_from('>IIQQQQ', blkx, 204 + index * 40)
        yield kind, sector, span, offset, length


def expand(source, target):
    """Decode every partition of the UDIF into one raw disk image."""
    info = describe(source)
    total = info['sectors'] * 512
    with open(source, 'rb') as handle:
        handle.seek(info['xml_offset'])
        table = plistlib.loads(handle.read(info['xml_length']))
        with open(target, 'wb') as out:
            out.truncate(total)
            written = 0
            for entry in table['resource-fork']['blkx']:
                blkx = entry['Data']
                if isinstance(blkx, str):
                    blkx = base64.b64decode(blkx)
                if blkx[:4] != b'mish':
                    raise SystemExit(f'not a mish block: {blkx[:4]!r}')
                # Run sector numbers are relative to the partition this blkx entry describes,
                # not to the start of the disk; the entry's own start sector is at offset 8.
                base, = struct.unpack_from('>Q', blkx, 8)
                for kind, sector, span, offset, length in runs_of(blkx):
                    if kind in (RUN_ZERO, RUN_IGNORE):
                        continue                      # the image is already truncated to zeros
                    if kind in (RUN_COMMENT, RUN_LAST):
                        continue
                    handle.seek(info['data_offset'] + offset)
                    blob = handle.read(length)
                    if kind == RUN_RAW:
                        data = blob
                    elif kind == RUN_ZLIB:
                        data = zlib.decompress(blob)
                    elif kind == RUN_BZIP2:
                        data = bz2.decompress(blob)
                    elif kind == RUN_LZFSE:
                        data = lzfse_decompress(blob)
                    else:
                        raise SystemExit(f'unsupported run type {kind:#x} in {entry["Name"]}')
                    if len(data) != span * 512:
                        raise SystemExit(f'{entry["Name"]}: run at sector {sector} is {len(data)} bytes, '
                                         f'expected {span * 512}')
                    out.seek((base + sector) * 512)
                    out.write(data)
                    written += len(data)
    print(f'{os.path.basename(source)}: {total} bytes ({total / 2**30:.2f} GiB), wrote {written / 2**30:.2f} GiB')
    return total


def copy_raw(source, target):
    size = os.path.getsize(source)
    with open(source, 'rb') as src, open(target, 'wb') as dst:
        while True:
            chunk = src.read(8 << 20)
            if not chunk:
                break
            dst.write(chunk)
    print(f'{os.path.basename(source)}: raw image, {size} bytes ({size / 2**30:.2f} GiB)')
    return size


def verify(path):
    """Report the GPT partitions and whether the first one is an APFS container."""
    with open(path, 'rb') as handle:
        header = handle.read(1024)
        if header[512:520] != b'EFI PART':
            print('  no GPT at LBA1')
            return
        entries_lba, count, entry_size = struct.unpack_from('<QII', header, 512 + 72)
        handle.seek(entries_lba * 512)
        table = handle.read(count * entry_size)
    print(f'  GPT: {count} entries, {entry_size} bytes each')
    for index in range(count):
        entry = table[index * entry_size:(index + 1) * entry_size]
        if entry[:16] == b'\0' * 16:
            continue
        first, last = struct.unpack_from('<QQ', entry, 32)
        name = entry[56:128].decode('utf-16-le').split('\0')[0]
        print(f'  [{index}] {name:20s} sectors {first}..{last}  {(last - first + 1) * 512 / 2**30:.2f} GiB')
        if index == 0:
            with open(path, 'rb') as handle:
                handle.seek(first * 512)
                magic = handle.read(64)
            print(f'      magic at +32: {magic[32:36]!r}')
            if magic[32:36] == b'NXSB':
                block_size, = struct.unpack_from('<I', magic, 36)
                block_count, = struct.unpack_from('<Q', magic, 40)
                print(f'      APFS container: block {block_size}, {block_count} blocks '
                      f'({block_count * block_size / 2**30:.2f} GiB)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source')
    parser.add_argument('target')
    parser.add_argument('--verify', action='store_true', help='print the GPT and APFS header of the result')
    args = parser.parse_args()
    if describe(args.source) is None:
        copy_raw(args.source, args.target)
    else:
        expand(args.source, args.target)
    if args.verify:
        verify(args.target)


if __name__ == '__main__':
    main()
