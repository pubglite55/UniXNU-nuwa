#!/usr/bin/env python3
"""Read an APFS container out of a raw disk image or a bare container and print its volumes.

Why this exists: board.toml pins the userdata geometry and [payload.adt] root_match_volume_uuid
needs the exact volume UUID of the OS / SystemOS images. This tool answers that offline, with no
macOS and no hdiutil, which is the 3-minute path the handoff asked for instead of a CI job.

Input forms
  * a whole disk with a GPT (the raw image made by scripts/dmg-to-raw.py): the APFS partition is
    found through its GPT type GUID 7C3457EF-0000-11AA-AA11-00306543ECAC (stored mixed-endian);
  * a bare APFS container (Cryptex1,SystemOS dmg is exactly that: NXSB at offset 32).

Printed per image
  container base offset, block size/count, transaction id, container UUID
  every volume: UUID, name, fs_index, role, and how many checkpoint copies agreed on it.

Layout notes (measured on iOS 16.7.16, APFS 1677.41.3.101.1)
  object header 32 B = cksum 8 + oid 8 + xid 8 + type 4 + subtype 4
  nx_magic @32, nx_block_size @36, nx_block_count @40, nx_uuid @72,
  nx_max_file_systems @180, nx_fs_oid[] @184
  nx_fs_oid entries are OIDs, *not* physical blocks -- the physical location comes from the
  checkpoint / container-omap mapping. Volumes are therefore located by scanning 4 KiB-aligned
  "APSB" magic (a volume superblock is an ordinary physical object once checkpointed).
  This build stores vol_uuid at 0xF0 / volname at 0x2C0 / role at 0x3C4, i.e. 4 bytes later than
  the classic macOS layout; the name is located first and the rest is derived from it, so both
  the classic and shifted layouts work.

Usage: python3 scripts/apfs-info.py <image> [<image> ...]
"""
import os
import struct
import sys
import uuid

GPT_APFS_TYPE = uuid.UUID('7C3457EF-0000-11AA-AA11-00306543ECAC')
ROLES = {0: 'none', 1: 'system', 2: 'user', 4: 'recovery', 8: 'vm', 0x10: 'preboot',
         0x20: 'installer', 0x40: 'data', 0x80: 'baseband', 0xC0: 'update'}


def gpt_apfs_partition(f):
    """Byte offset of the first APFS partition in a GPT image, or None."""
    f.seek(512)
    hdr = f.read(512)
    if hdr[0:8] != b'EFI PART':
        return None
    entries_lba, count, esize = struct.unpack_from('<QII', hdr, 72)
    f.seek(entries_lba * 512)
    table = f.read(esize * count)
    for index in range(count):
        entry = table[index * esize:(index + 1) * esize]
        if not any(entry):
            break
        if uuid.UUID(bytes_le=bytes(entry[0:16])) == GPT_APFS_TYPE:
            return struct.unpack_from('<Q', entry, 32)[0] * 512, \
                   struct.unpack_from('<Q', entry, 40)[0] * 512
    return None


def container_base(f):
    """Container offset for a bare container (NXSB @32) or a GPT image."""
    f.seek(32)
    if f.read(4) == b'NXSB':
        return 0
    partition = gpt_apfs_partition(f)
    if partition is None:
        return None
    f.seek(partition[0] + 32)
    return partition[0] if f.read(4) == b'NXSB' else None


def printable(data, limit=256):
    out = data[:limit].split(b'\x00')[0]
    return out.decode('ascii', 'replace') if out else ''


def volume_superblocks(f, base, block_size, block_count):
    """(block, bytes) for each 4 KiB-aligned APSB volume superblock in the container."""
    end = base + block_size * block_count
    pos, chunk = base, 1 << 25
    while pos < end:
        f.seek(pos)
        data = f.read(min(chunk, end - pos))
        if not data:
            break
        at = 0
        while True:
            at = data.find(b'APSB', at)
            if at < 0:
                break
            magic_at = pos + at
            if magic_at - 32 >= base and (magic_at - 32 - base) % block_size == 0:
                yield (magic_at - 32 - base) // block_size
            at += 1
        pos += len(data)


def volume_fields(sb):
    """(uuid, name, role) with the 4-byte layout shift tolerated."""
    name_offset, best = None, 0
    for start in range(0x2A0, 0x340):
        run = 0
        while run < 256 and 32 <= sb[start + run] < 127:
            run += 1
        if run >= 10 and run > best:
            name_offset, best = start, run
    if name_offset is None:
        return None
    shift = 0x2C0 - name_offset          # 0 for the classic layout, 4 for this build
    uuid_offset = 0xF0 - shift
    role_offset = 0x3C4 - shift
    if uuid_offset < 32 or role_offset + 2 > 4096:
        return None
    return (uuid.UUID(bytes=bytes(sb[uuid_offset:uuid_offset + 16])),
            printable(sb[name_offset:name_offset + 256], 256),
            struct.unpack_from('<H', sb, role_offset)[0])


def inspect(path):
    size = os.path.getsize(path)
    with open(path, 'rb') as f:
        base = container_base(f)
        if base is None:
            print(f'{path}: no APFS container found')
            return None
        f.seek(base)
        sb = f.read(4096)
        block_size = struct.unpack_from('<I', sb, 36)[0]
        block_count = struct.unpack_from('<Q', sb, 40)[0]
        xid = struct.unpack_from('<Q', sb, 16)[0]
        print(f'{path}: {size} bytes')
        print(f'  container base={base} block_size={block_size} block_count={block_count} xid={xid}')
        print(f'  container_uuid={uuid.UUID(bytes=bytes(sb[72:88]))}')
        found = {}
        for block in volume_superblocks(f, base, block_size, block_count):
            f.seek(base + block * block_size)
            block_data = f.read(4096)
            fields = volume_fields(block_data)
            if fields is None:
                continue
            vol_uuid, name, role = fields
            index = struct.unpack_from('<I', block_data, 36)[0]
            found.setdefault((vol_uuid, name, index, role), []).append(block)
        for key in sorted(found, key=lambda k: (k[2], k[3])):
            vol_uuid, name, index, role = key
            blocks = sorted(found[key])
            print(f'  volume: uuid={vol_uuid} name={name!r} fs_index={index} '
                  f'role={ROLES.get(role, hex(role))} copies={len(blocks)} first_block={blocks[0]}')
        return found


if __name__ == '__main__':
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    for argument in sys.argv[1:]:
        inspect(argument)
