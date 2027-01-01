#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Inspect a nuwa 4K GPT pair or plan a split on a PC. No device writes.

Only capture and check-live contact an already authorized recovery. They read
fixed LUN0 metadata windows twice. All other commands use regular host files.
A plan is NOT a filesystem resize, a backup of Android data, or proof that
any device can boot. See docs/guides/nuwa-4k-partitions.md first.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tomllib
import sys
import uuid
import zlib

SECTOR = 4096
OLD_USERDATA_START = 3110976
OLD_USERDATA_END = 61850618
NEW_USERDATA_START = 3110976
NEW_USERDATA_END = 31946751
UNIXNU_START = 31946752
UNIXNU_END = 61850618
NEW_ENTRY_COUNT = 128
UNIXNU_BYTES = (UNIXNU_END - UNIXNU_START + 1) * SECTOR
NEW_USERDATA_BYTES = (NEW_USERDATA_END - NEW_USERDATA_START + 1) * SECTOR
OLD_USERDATA_BYTES = (OLD_USERDATA_END - OLD_USERDATA_START + 1) * SECTOR
LINUX_DATA = uuid.UUID('0fc63daf-8483-4772-8e79-3d69d8477de4').bytes_le
MIB = 1 << 20


def require(condition, message):
    if not condition:
        raise SystemExit(f'dual-system-gpt: {message}')


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def entry_blocks(count, width, sector):
    return (count * width + sector - 1) // sector


def parse_header(data, sector, expected_lba, total=None):
    require(len(data) == sector, f'GPT header must be exactly {sector} bytes')
    values = struct.unpack_from('<8sIIIIQQQQ16sQIII', data)
    sig, revision, length, crc, reserved, here, other, first, last, disk_guid, table_lba, count, width, table_crc = values
    require(sig == b'EFI PART' and revision == 0x10000 and length == 92 and reserved == 0,
            'invalid GPT header signature/revision/size')
    if total is None:
        total = other + 1 if expected_lba == 1 else expected_lba + 1
    require(here == expected_lba, f'GPT header LBA {here} != {expected_lba}')
    require(other == (total - 1 if expected_lba == 1 else 1),
            f'GPT alternate LBA {other} inconsistent with total {total}')
    require(width == 128 and 1 <= count <= 4096, 'unsupported GPT entry width/count')
    blocks = entry_blocks(count, width, sector)
    require(table_lba == (2 if expected_lba == 1 else total - 1 - blocks),
            f'GPT entry table LBA {table_lba} is not contiguous')
    require(2 + blocks <= first <= last < total - 1 - blocks, 'GPT usable range overlaps metadata')
    check = bytearray(data[:length])
    struct.pack_into('<I', check, 16, 0)
    require(zlib.crc32(check) == crc, 'GPT header CRC mismatch')
    require(disk_guid != bytes(16), 'missing disk GUID')
    return {'revision': revision, 'length': length, 'crc': crc, 'lba': here, 'other': other,
            'first': first, 'last': last, 'disk_guid': disk_guid, 'table_lba': table_lba,
            'count': count, 'width': width, 'table_crc': table_crc, 'blocks': blocks,
            'total': total, 'sector': sector}


class GPT:
    def __init__(self, primary, backup, sector=SECTOR, total=None):
        require(len(primary) >= 2 * sector and len(backup) >= sector, 'short GPT dump')
        h = parse_header(primary[sector:2 * sector], sector, 1, total)
        total = h['total']
        require(len(primary) == (2 + h['blocks']) * sector, 'primary GPT dump size mismatch')
        require(len(backup) == (1 + h['blocks']) * sector, 'backup GPT dump size mismatch')
        b = parse_header(backup[-sector:], sector, total - 1, total)
        require(all(h[k] == b[k] for k in ('first', 'last', 'disk_guid', 'count', 'width', 'blocks', 'table_crc')),
                'primary and backup GPT headers disagree')
        require(primary[510:512] == b'\x55\xaa', 'missing protective MBR signature')
        mbr_types = [primary[446 + i * 16 + 4] for i in range(4)]
        require(mbr_types.count(0xee) == 1 and all(t in (0, 0xee) for t in mbr_types),
                'hybrid or missing protective MBR')
        table = primary[2 * sector:2 * sector + h['count'] * h['width']]
        require(table == backup[:len(table)], 'primary and backup GPT tables differ')
        require(zlib.crc32(table) == h['table_crc'], 'GPT entry table CRC mismatch')
        self.primary, self.backup, self.h, self.table, self.sector, self.total = primary, backup, h, table, sector, total
        self.entries = []
        for i in range(h['count']):
            raw = table[i * h['width']:(i + 1) * h['width']]
            if raw[:16] == bytes(16):
                require(raw == bytes(h['width']), f'GPT entry {i + 1} has zero type GUID but nonzero payload')
                continue
            type_guid = str(uuid.UUID(bytes_le=raw[:16]))
            unique_guid = str(uuid.UUID(bytes_le=raw[16:32]))
            require(raw[16:32] != bytes(16), f'GPT entry {i + 1} lacks unique GUID')
            start, end, attrs = struct.unpack_from('<QQQ', raw, 32)
            require(h['first'] <= start <= end <= h['last'], f'GPT entry {i + 1} outside usable range')
            name = raw[56:128].decode('utf-16-le', errors='strict').split('\x00', 1)[0]
            self.entries.append({'index': i + 1, 'type_guid': type_guid, 'guid': unique_guid,
                                 'start': start, 'end': end, 'attrs': attrs, 'name': name, 'raw': raw})
        ordered = sorted(self.entries, key=lambda e: e['start'])
        require(all(a['end'] < b['start'] for a, b in zip(ordered, ordered[1:])),
                'overlapping GPT partitions')
        names = [e['name'] for e in self.entries]
        require(len(names) == len(set(names)), 'duplicate GPT partition names')
        guids = [e['guid'] for e in self.entries]
        require(len(guids) == len(set(guids)), 'duplicate partition GUIDs')


def find_one(entries, name):
    matches = [e for e in entries if e['name'] == name]
    require(len(matches) == 1, f'expected exactly one {name!r} partition, found {len(matches)}')
    return matches[0]


def make_header_like(template_header, lba, other, table_crc, first, last, table_lba, count, width):
    header = bytearray(template_header)
    struct.pack_into('<Q', header, 24, lba)
    struct.pack_into('<Q', header, 32, other)
    struct.pack_into('<Q', header, 40, first)
    struct.pack_into('<Q', header, 48, last)
    struct.pack_into('<Q', header, 72, table_lba)
    struct.pack_into('<I', header, 80, count)
    struct.pack_into('<I', header, 84, width)
    struct.pack_into('<I', header, 88, table_crc)
    struct.pack_into('<I', header, 16, 0)
    struct.pack_into('<I', header, 16, zlib.crc32(header[:92]))
    return bytes(header)


def edit_dual_system(gpt, unixnu_guid=None):
    check_geometry(gpt, 'stock')
    require(UNIXNU_BYTES == 122486239232 and NEW_USERDATA_BYTES == 118111338496,
            'unexpected plan geometry constants')
    require((OLD_USERDATA_END - OLD_USERDATA_START + 1) * SECTOR == 240597577728,
            'old userdata geometry constant mismatch')
    require(UNIXNU_START == NEW_USERDATA_END + 1 and UNIXNU_END == OLD_USERDATA_END,
            'plan split must exactly partition old userdata')
    require(UNIXNU_START % (MIB // gpt.sector) == 0, 'unixnu start must be 1 MiB aligned')
    require(not any(e['name'] == 'unixnu' for e in gpt.entries), 'unixnu already exists in GPT')
    require(gpt.h['count'] <= NEW_ENTRY_COUNT, f'GPT already has {gpt.h["count"]} entries (> {NEW_ENTRY_COUNT})')
    user = find_one(gpt.entries, 'userdata')
    require(user['start'] == OLD_USERDATA_START and user['end'] == OLD_USERDATA_END,
            f'userdata geometry {user["start"]}..{user["end"]} differs from expected '
            f'{OLD_USERDATA_START}..{OLD_USERDATA_END}')
    require(user['end'] == max(e['end'] for e in gpt.entries), 'userdata is not the last partition')
    require(not any(OLD_USERDATA_START <= e['start'] <= OLD_USERDATA_END or
                    OLD_USERDATA_START <= e['end'] <= OLD_USERDATA_END
                    for e in gpt.entries if e['name'] != 'userdata'),
            'another partition overlaps userdata')
    new_blocks = entry_blocks(NEW_ENTRY_COUNT, 128, gpt.sector)
    first_usable = 2 + new_blocks
    last_usable = gpt.total - 1 - new_blocks - 1
    require(first_usable <= NEW_USERDATA_START and UNIXNU_END <= last_usable,
            f'expanded GPT usable range {first_usable}..{last_usable} cannot hold the split')
    require(not any(e['start'] < first_usable for e in gpt.entries),
            'existing partition starts before expanded GPT usable range')
    require(not any(e['end'] > last_usable for e in gpt.entries),
            'existing partition ends past expanded GPT usable range')
    table = bytearray(NEW_ENTRY_COUNT * 128)
    table[:len(gpt.table)] = gpt.table
    used = {e['index'] for e in gpt.entries}
    empty = next((i for i in range(1, NEW_ENTRY_COUNT + 1) if i not in used), None)
    require(empty is not None, 'no free GPT entry slot after expansion')
    if unixnu_guid is None:
        unixnu_guid = uuid.uuid4()
    elif isinstance(unixnu_guid, str):
        unixnu_guid = uuid.UUID(unixnu_guid)
    existing_guids = {e['guid'] for e in gpt.entries}
    require(str(unixnu_guid) not in existing_guids, 'unixnu GUID collides with existing partition')
    struct.pack_into('<Q', table, (user['index'] - 1) * 128 + 40, NEW_USERDATA_END)
    entry = bytearray(128)
    entry[:16] = LINUX_DATA
    entry[16:32] = unixnu_guid.bytes_le
    struct.pack_into('<QQQ', entry, 32, UNIXNU_START, UNIXNU_END, 0)
    entry[56:68] = 'unixnu'.encode('utf-16-le')
    table[(empty - 1) * 128:empty * 128] = entry
    table_crc = zlib.crc32(table)
    primary = bytearray((2 + new_blocks) * gpt.sector)
    primary[:gpt.sector] = gpt.primary[:gpt.sector]
    primary[gpt.sector:2 * gpt.sector] = make_header_like(
        gpt.primary[gpt.sector:2 * gpt.sector], 1, gpt.total - 1, table_crc,
        first_usable, last_usable, 2, NEW_ENTRY_COUNT, 128)
    primary[2 * gpt.sector:(2 + new_blocks) * gpt.sector] = table
    backup_lba = gpt.total - 1 - new_blocks
    backup = bytearray((1 + new_blocks) * gpt.sector)
    backup[:new_blocks * gpt.sector] = table
    backup[new_blocks * gpt.sector:] = make_header_like(
        gpt.backup[-gpt.sector:], gpt.total - 1, 1, table_crc,
        first_usable, last_usable, backup_lba, NEW_ENTRY_COUNT, 128)
    primary, backup = bytes(primary), bytes(backup)
    new_gpt = GPT(primary, backup, gpt.sector, gpt.total)
    check_geometry(new_gpt, 'dual')
    new_user = find_one(new_gpt.entries, 'userdata')
    require(new_user['start'] == NEW_USERDATA_START and new_user['end'] == NEW_USERDATA_END,
            'edited userdata geometry is wrong')
    new_unixnu = find_one(new_gpt.entries, 'unixnu')
    require(new_unixnu['start'] == UNIXNU_START and new_unixnu['end'] == UNIXNU_END,
            'new unixnu geometry is wrong')
    require(new_unixnu['index'] == empty and new_unixnu['type_guid'] == str(uuid.UUID(bytes_le=LINUX_DATA)),
            'new unixnu entry metadata is wrong')
    require(new_unixnu['guid'] == str(unixnu_guid), 'new unixnu GUID mismatch')
    layout = {
        'userdata_index': user['index'],
        'unixnu_index': empty,
        'unixnu_guid': str(unixnu_guid),
        'entry_count_before': gpt.h['count'],
        'entry_count_after': NEW_ENTRY_COUNT,
        'entry_blocks_before': gpt.h['blocks'],
        'entry_blocks_after': new_blocks,
        'first_usable_lba_after': first_usable,
        'last_usable_lba_after': last_usable,
        'userdata_start': NEW_USERDATA_START,
        'userdata_end': NEW_USERDATA_END,
        'userdata_bytes': NEW_USERDATA_BYTES,
        'unixnu_start': UNIXNU_START,
        'unixnu_end': UNIXNU_END,
        'unixnu_bytes': UNIXNU_BYTES,
        'old_userdata_bytes': OLD_USERDATA_BYTES,
        'tail_gap_bytes': 0,
        'backup_lba': backup_lba,
        'primary_blocks': 2 + new_blocks,
        'backup_blocks': 1 + new_blocks,
    }
    return primary, backup, layout, new_gpt


# Only the recorded LUN0 geometry. Capacity labels alone are not a match.
TOTAL = 61850624
HEAD = 6
TAIL = 5
STOCK_NAMES = ('switch ssd dbg bk01 bk02 bk03 bk04 keystore frp countrycode misc bk05 logfs ffu '
               'devinfo oops metadata persist mtdblk crash_history minidump rawdump bk010 '
               'vbmeta_system_a vbmeta_system_b mem opconfig mbnconfig rescue cust super userdata').split()
STOCK_STARTS = (6, 8, 16, 24, 32, 64, 128, 256, 384, 512, 1024, 2048, 4096, 6144, 8192, 12288,
                16384, 32768, 49152, 57344, 72192, 96768, 173568, 180224, 180256, 180288, 181312,
                186432, 194624, 227392, 751680, OLD_USERDATA_START)


def check_geometry(gpt, state):
    require(state in ('stock', 'dual'), 'unknown layout')
    dual = state == 'dual'
    require(gpt.sector == SECTOR and gpt.total == TOTAL, 'unsupported LUN0 size or sector size')
    require((gpt.h['count'], gpt.h['first'], gpt.h['last']) ==
            ((128, 6, UNIXNU_END) if dual else (32, 3, TOTAL - 3)), 'unexpected GPT header layout')
    names = STOCK_NAMES + (['unixnu'] if dual else [])
    starts = STOCK_STARTS + ((UNIXNU_START,) if dual else ())
    ends = starts[1:] + (UNIXNU_END + 1,)
    require(len(gpt.entries) == len(names), 'unexpected number of occupied slots')
    for i, (entry, name, start, stop) in enumerate(zip(gpt.entries, names, starts, ends, strict=True), 1):
        require((entry['index'], entry['name'], entry['start'], entry['end']) == (i, name, start, stop - 1),
                f'unexpected partition name or bounds at slot {i}; stop')
    if dual:
        unix = gpt.entries[-1]
        require(unix['raw'][:16] == LINUX_DATA and unix['attrs'] == 0, 'wrong unixnu type or attributes')


def decode_windows(head, tail):
    # Keep a full 6+5 sector snapshot even before expansion. The stock GPT
    # itself uses 3+2 sectors. Refuse to expand into nonzero gap sectors.
    require(len(head) == HEAD * SECTOR and len(tail) == TAIL * SECTOR, 'need 6 + 5 complete sectors')
    h = parse_header(head[SECTOR:2 * SECTOR], SECTOR, 1, TOTAL)
    require(h['count'] in (32, 128), 'unsupported entry count')
    state = 'stock' if h['count'] == 32 else 'dual'
    gpt = GPT(head[:(2 + h['blocks']) * SECTOR], tail[-(1 + h['blocks']) * SECTOR:], SECTOR, TOTAL)
    check_geometry(gpt, state)
    return state, gpt


def load_windows(folder):
    result = []
    for name, count in [('primary.bin', HEAD), ('backup.bin', TAIL)]:
        f = folder / name
        require(f.is_file() and not f.is_symlink() and f.stat().st_size == count * SECTOR,
                f'{name}: need a regular file of {count * SECTOR} bytes')
        result.append(f.read_bytes())
    return tuple(result)


def print_pair(pair):
    state, gpt = decode_windows(*pair)
    print(f'PASS layout={state} LUN0={gpt.total}x{gpt.sector} GPT={gpt.h["count"]} CRC=OK')
    for e in gpt.entries[31:]:
        print(f'  #{e["index"]} {e["name"]}: {e["start"]}..{e["end"]} '
              f'({(e["end"] - e["start"] + 1) * SECTOR} bytes)')
    for name, data in zip(('primary.bin', 'backup.bin'), pair):
        print(f'  {name} SHA256={sha256_bytes(data)}')


def save_windows(folder, pair, source=None):
    state, _ = decode_windows(*pair)
    repo = Path(__file__).resolve().parents[1]
    require(not folder.resolve().is_relative_to(repo), 'keep private snapshots outside the checkout')
    folder.mkdir(parents=True, exist_ok=False)
    report = {'layout': state, 'sector_bytes': SECTOR, 'total_lbas': TOTAL,
              'kind': 'offline-plan' if source else 'read-only-capture', 'windows': {}}
    for name, start, data in [('backup.bin', TOTAL - TAIL, pair[1]), ('primary.bin', 0, pair[0])]:
        with (folder / name).open('xb') as out:
            out.write(data)
        report['windows'][name] = {'first_lba': start, 'count': len(data) // SECTOR,
                                   'bytes': len(data), 'sha256': sha256_bytes(data)}
    if source:
        report['source_primary_sha256'], report['source_backup_sha256'] = map(sha256_bytes, source)
    require(load_windows(folder) == pair, 'host file readback failed')
    with (folder / 'layout.json').open('x', encoding='utf-8') as out:
        json.dump(report, out, indent=2)
        out.write('\n')
    print_pair(pair)


def plan_windows(pair, guid=None):
    state, gpt = decode_windows(*pair)
    require(state == 'stock', 'already partitioned; never split twice')
    require(not any(pair[0][len(gpt.primary):]) and not any(pair[1][:-len(gpt.backup)]),
            'nonzero GPT expansion gaps; preserve the snapshot and stop')
    board = tomllib.loads((Path(__file__).resolve().parents[1] / 'board.toml').read_text(encoding='utf-8'))
    part = board['userdata']
    require((board['board']['name'], board['arch']['page_size'], part['first_lba'],
             part['last_lba'], part['lba_bytes']) == ('nuwa', 4096, UNIXNU_START, UNIXNU_END, SECTOR),
            'checkout is not the expected nuwa 4K layout')
    primary, backup, _, new = edit_dual_system(gpt, guid)
    require(primary[:SECTOR] == pair[0][:SECTOR] and new.h['disk_guid'] == gpt.h['disk_guid'],
            'protective MBR or disk identity changed')
    old = bytearray(gpt.table)
    struct.pack_into('<Q', old, 31 * 128 + 40, NEW_USERDATA_END)
    require(new.table[:len(old)] == bytes(old), 'existing GPT entries changed unexpectedly')
    return primary, backup


def verify_windows(pair, state, match=None, stock=None):
    actual, gpt = decode_windows(*pair)
    require(state == actual, f'expected {state}, got {actual}')
    if match is not None:
        require(pair == match, 'snapshot differs from reference; do not continue')
    if stock is not None:
        require(state == 'dual', '--stock only applies to a dual layout')
        expected = plan_windows(stock, gpt.entries[-1]['guid'])
        require(pair == expected, 'not a split of this exact stock snapshot')


def check_transition(live, original, planned, stage):
    # A mixed pair is a maintenance checkpoint, never a bootable layout.
    verify_windows(planned, 'dual', stock=original)
    if stage == 'backup-only':
        expected = (original[0], planned[1])
    elif stage == 'rollback-backup':
        expected = (planned[0], original[1])
    else:
        require(stage in ('stock', 'dual'), 'unknown checkpoint')
        expected = original if stage == 'stock' else planned
    require(live == expected, 'unexpected combination of live GPT windows; stop and keep recovery open')


def capture(serial):
    """Read only the two metadata windows, never a filesystem or data partition."""
    require(re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9._:-]*', serial), 'bad adb serial')

    def adb(*argv):
        result = subprocess.run(['adb', '-s', serial, *argv], capture_output=True, timeout=40)
        require(result.returncode == 0, 'adb failed; check the authorized recovery and connection')
        return result.stdout

    def shell(*args):
        return adb('shell', *args).decode('utf-8').strip()

    require(adb('get-state').strip() == b'recovery' or shell('getprop', 'ro.bootmode') == 'recovery',
            'a supported recovery is required')
    require(shell('getprop', 'ro.product.device') == 'nuwa', 'unexpected product')
    require(shell('id', '-u') == '0', 'recovery does not provide authorized access')
    disk = '/dev/block/sda'
    for name, idx in (('cust', 30), ('super', 31), ('userdata', 32)):
        require(shell('readlink', '-f', '/dev/block/by-name/' + name) == disk + str(idx),
                'unexpected LUN0 mapping')
    require(shell('blockdev', '--getss', disk) == str(SECTOR) and
            shell('blockdev', '--getsize64', disk) == str(TOTAL * SECTOR), 'unsupported LUN0 geometry')

    def read_pair():
        windows = []
        for start, count in ((0, HEAD), (TOTAL - TAIL, TAIL)):
            data = adb('exec-out', 'dd', 'if=' + disk, f'bs={SECTOR}', f'skip={start}',
                       f'count={count}', '2>/dev/null')
            require(len(data) == count * SECTOR, 'short or contaminated metadata read')
            windows.append(data)
        return tuple(windows)

    pair = read_pair()
    require(pair == read_pair(), 'metadata changed between reads')
    return pair


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    snap = sub.add_parser('capture', help='read metadata twice from an authorized nuwa recovery')
    snap.add_argument('--serial', required=True)
    snap.add_argument('--out', required=True, type=Path)
    live = sub.add_parser('check-live', help='read both metadata windows and compare a maintenance checkpoint')
    live.add_argument('--serial', required=True)
    live.add_argument('--stock', required=True, type=Path)
    live.add_argument('--plan', required=True, type=Path)
    live.add_argument('--expect', required=True, choices=('stock', 'backup-only', 'dual', 'rollback-backup'))
    plan = sub.add_parser('plan', help='derive the proposed GPT pair from a local stock snapshot')
    plan.add_argument('folder', type=Path)
    plan.add_argument('--out', required=True, type=Path)
    verify = sub.add_parser('verify', help='check a local snapshot, optionally against a reference')
    verify.add_argument('folder', type=Path)
    verify.add_argument('--state', required=True, choices=('stock', 'dual'))
    verify.add_argument('--match', type=Path, help='exact reference snapshot or plan')
    verify.add_argument('--stock', type=Path, help='require derivation from this original stock pair')
    args = parser.parse_args()
    if args.command == 'capture':
        require(not args.out.exists(), 'use a new snapshot directory')
        save_windows(args.out, capture(args.serial))
    elif args.command == 'check-live':
        original, planned = load_windows(args.stock), load_windows(args.plan)
        check_transition(capture(args.serial), original, planned, args.expect)
        print(f'MATCH checkpoint={args.expect}')
        if args.expect in ('backup-only', 'rollback-backup'):
            print('Mixed GPT windows: maintenance only. Do not reboot or mount filesystems.')
    elif args.command == 'plan':
        stock = load_windows(args.folder)
        save_windows(args.out, plan_windows(stock), stock)
        print('Offline plan only. No device, filesystem or Android data was changed.')
    else:
        pair = load_windows(args.folder)
        verify_windows(pair, args.state, load_windows(args.match) if args.match else None,
                       load_windows(args.stock) if args.stock else None)
        print_pair(pair)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, struct.error, KeyError, subprocess.SubprocessError) as error:
        sys.exit(f'dual-system-gpt: STOP: {error}')
