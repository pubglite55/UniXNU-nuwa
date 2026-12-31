#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Cross-check two local D93AP 22G100 raw APFS files against one capture; print candidate JSON only."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import stat
import struct
import uuid
from xml.parsers.expat import ExpatError

# Customer Erase, iPhone17,1. This identifies the stated source, NOT the raw disk bytes.
MANIFEST_SHA256 = 'f757c62b79b1440bdbccfbe2f2af616638b3b9e9483320da1baf2cc4324994f8'
MEMBERS = {'OS': '043-19259-102.dmg.aea', 'SystemOS': '043-19349-102.dmg.aea'}
D64_UUIDS = {'3AD4A2B9-F93B-466B-BDF1-F8E2A146872B', 'FDB3455B-C83F-40BC-9457-EA84D76983CC'}
D64_HASHES = {'7e2255175610bda5971a8b99945565289844cc6feb28057df076b006d65f826f',
              'aae754f0e985ce733b588abeede9504c56a27a969e424f5024ddc39764a59061'}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def local_directory(argument):
    raw = os.fspath(argument).replace('\\', '/')
    require(not raw.startswith('//') and ':' not in os.path.splitdrive(raw)[1], 'local directory required')
    path = Path(os.path.abspath(raw))
    namespaces = {'dev', 'proc', 'sys', 'device', 'globalroot', '??'}
    require(not path.as_posix().startswith('//') and len(path.parts) > 1 and
            path.parts[1].lower() not in namespaces, 'device or network path refused')
    for parent in (*reversed(path.parents), path):
        if os.name == 'nt' and parent.name:
            reserved = os.path.isreserved(parent.name) if hasattr(os.path, 'isreserved') else parent.is_reserved()
            require(not reserved, 'reserved device path refused')
        require(parent.name.lower() not in ('userdata', 'zero-stub-repair'), 'excluded directory')
        info = parent.lstat()
        require(stat.S_ISDIR(info.st_mode) and not reparse(info), 'real local directory required (no links)')
    return path


def reparse(info):
    return getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT


@contextmanager
def regular(path):
    before = path.lstat()
    require(stat.S_ISREG(before.st_mode) and not reparse(before), f'{path.name}: regular file required')
    flags = getattr(os, 'O_NOFOLLOW', 0) | getattr(os, 'O_NONBLOCK', 0)
    with open(path, 'rb', opener=lambda p, f: os.open(p, f | flags)) as stream:
        current = os.fstat(stream.fileno())
        require(stat.S_ISREG(current.st_mode) and os.path.samestat(before, current), f'{path.name}: file changed')
        yield stream, current.st_size
        after = os.fstat(stream.fileno())
        require(os.path.samestat(after, path.lstat()) and after.st_size == current.st_size and
                after.st_mtime_ns == current.st_mtime_ns, f'{path.name}: input changed during read')


def metadata(path):
    with regular(path) as (stream, size):
        require(0 < size <= 8 * 1024**2, f'{path.name}: invalid metadata size')
        data = stream.read(size + 1)
        require(len(data) == size, f'{path.name}: size changed')
        return data


def identifier(value):
    require(isinstance(value, str), 'expected a UUID string')
    parsed = uuid.UUID(value)
    text = str(parsed).upper()
    require(parsed.int and text == value.upper() and text not in D64_UUIDS, 'invalid or D64 APFS UUID')
    return text


def volume_info(containers, row, container_uuid, size):
    # Bind by exact physical store AND NXSB UUID, not by label, disk prefix or list order.
    store, volume = row['store'], row['volume']
    require(re.fullmatch(r'disk\d+(?:s\d+)?', store), 'expected a physical store identifier, not a path')
    hits = [c for c in containers if any(s['DeviceIdentifier'] == store for s in c['PhysicalStores'])]
    require(len(hits) == 1 and len(hits[0]['PhysicalStores']) == 1, f'{store}: need one single-store container')
    container = hits[0]
    require(identifier(container['APFSContainerUUID']) == container_uuid and
            sum(c['APFSContainerUUID'].upper() == container_uuid for c in containers) == 1,
            f'{store}: NXSB UUID absent, ambiguous or mismatched')
    require(container.get('CapacityCeiling', size) == size, f'{store}: APFS capacity mismatch')
    reference = container['ContainerReference']
    require(re.fullmatch(r'disk\d+', reference) and re.fullmatch(reference + r's\d+', volume),
            f'{store}: selected volume is not under its container')
    matches = [v for v in container['Volumes'] if v['DeviceIdentifier'] == volume]
    require(len(matches) == 1, f'{store}: selected volume absent or ambiguous')
    chosen = matches[0]
    # A role-less volume needs the explicit capture-time selector too. Never infer its purpose.
    require(chosen['Roles'] in ([], ['System']), f'{volume}: unsupported volume roles; manual review required')
    for item in (container, container['PhysicalStores'][0], chosen):
        readonly = ('ReadOnly', 'ReadOnlyMedia', 'ReadOnlyVolume', 'MediaReadOnly', 'VolumeReadOnly')
        require(all(item.get(k, True) is True for k in readonly) and item.get('Writable', False) is False,
                f'{volume}: contradictory read-only evidence')
    identity = identifier(chosen['APFSVolumeUUID'])
    require(sum(v['APFSVolumeUUID'].upper() == identity for c in containers for v in c['Volumes']) == 1,
            f'{volume}: duplicate volume UUID')
    return identity, chosen['Roles']


def window(directory, name, row, containers):
    require(row['member'] == MEMBERS[name], f'{name}: unexpected D93AP member')
    expected = row['image_sha256'].lower()
    require(re.fullmatch('[0-9a-f]{64}', expected) and expected not in D64_HASHES, f'{name}: invalid or D64 SHA-256')
    with regular(directory / f'{name}.raw.dmg') as (stream, size):
        header = stream.read(4096)
        require(len(header) == 4096 and header[32:36] == b'NXSB', f'{name}: expected a raw APFS container at byte 0')
        block, count = struct.unpack_from('<IQ', header, 36)
        require(block in (4096, 8192, 16384, 32768, 65536) and block * count == size,
                f'{name}: NXSB geometry does not cover the file')
        container_uuid = identifier(str(uuid.UUID(bytes=header[72:88])))
        volume_uuid, roles = volume_info(containers, row, container_uuid, size)
        digest = hashlib.sha256(header)
        for chunk in iter(lambda: stream.read(8 * 1024**2), b''):
            digest.update(chunk)
        require(stream.tell() == size and digest.hexdigest() == expected, f'{name}: raw SHA-256 mismatch')
    return {'member': MEMBERS[name], 'image_sha256': digest.hexdigest(), 'image_bytes': size,
            'container_uuid': container_uuid, 'volume_uuid': volume_uuid, 'roles': roles}


def unique_fields(pairs):
    fields = dict(pairs)
    require(len(fields) == len(pairs), 'duplicate capture field')
    return fields


def check(argument):
    directory = local_directory(argument)
    receipt = metadata(directory / 'capture.json')
    capture = json.loads(receipt, object_pairs_hook=unique_fields)
    require(capture['manifest_sha256'] == MANIFEST_SHA256 and capture['read_only'] is True,
            'expected a D93AP 22G100 read-only capture')
    listing = metadata(directory / 'apfs-list.plist')
    listing_hash = hashlib.sha256(listing).hexdigest()
    require(capture['apfs_list_sha256'] == listing_hash, 'APFS listing is not from this capture')
    containers = plistlib.loads(listing)['Containers']
    rows = capture['windows']
    require(set(rows) == set(MEMBERS) and len({rows[n][k] for n in MEMBERS for k in ('store', 'volume')}) == 4,
            'need two distinct windows, stores and volumes')
    windows = {name: window(directory, name, rows[name], containers) for name in MEMBERS}
    identities = {w[key] for w in windows.values() for key in ('container_uuid', 'volume_uuid')}
    require(len(identities) == 4, 'reused APFS container or volume UUID')
    return {'status': 'candidate-only', 'target': 'iPhone17,1 / D93AP / 22G100',
            'capture_sha256': hashlib.sha256(receipt).hexdigest(), 'apfs_list_sha256': listing_hash,
            'windows': windows}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', help='capture.json, apfs-list.plist, OS.raw.dmg and SystemOS.raw.dmg go here')
    args = parser.parse_args()
    try:
        result = check(args.directory)
    except (OSError, ValueError, KeyError, TypeError, AttributeError, plistlib.InvalidFileException, ExpatError) as exc:
        parser.error(f'capture rejected: {exc}')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
