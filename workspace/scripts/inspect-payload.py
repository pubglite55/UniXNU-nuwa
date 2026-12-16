#!/usr/bin/env python3
"""List the files of a UniXNU payload volume (the FAT image written into boot_b) and hash them.

The payload is what the boot manager reads at boot: `EFI/UniXNU/unixnu.toml`, the patched
kernel, its ADT sidecar and, for a ramdisk root, `Payloads/scratch-data.img`. Being able to
read it offline is how a build is checked before it costs a flash cycle.

  python3 scripts/inspect-payload.py downloads/boot-payload-92/payload/payload.img

Notes that cost time to learn:
  * The volume uses 4096-byte logical sectors (mformat -M 4096), so every offset here scales
    by the BPB's bytes-per-sector, never by 512.
  * Long file names arrive in several LFN entries that must be concatenated in **ascending**
    sequence order. Descending gives the tail of the name only ("img" for scratch-data.img).
  * Directory entry names are UTF-16BE in the FAT directory, but the payload file contents
    (e.g. an HFS+ catalog) are a different encoding question.

The report compares the extracted hashes with payload.json, so a payload whose bytes differ
from its own manifest is visible immediately.
"""
import argparse
import hashlib
import json
import os
import struct
import sys


def read_bpb(data):
    return {
        'bytes_per_sector': struct.unpack_from('<H', data, 11)[0],
        'sectors_per_cluster': data[13],
        'reserved': struct.unpack_from('<H', data, 14)[0],
        'fat_count': data[16],
        'root_entries': struct.unpack_from('<H', data, 17)[0],
        'fat_sectors': struct.unpack_from('<H', data, 22)[0],
    }


class Volume:
    def __init__(self, data):
        self.data = data
        bpb = read_bpb(data)
        self.bps = bpb['bytes_per_sector']
        self.cluster_bytes = self.bps * bpb['sectors_per_cluster']
        self.fat_offset = bpb['reserved'] * self.bps
        self.root_offset = (bpb['reserved'] + bpb['fat_count'] * bpb['fat_sectors']) * self.bps
        self.root_bytes = bpb['root_entries'] * 32
        self.data_offset = self.root_offset + self.root_bytes

    def chain(self, cluster):
        out, current = [], cluster
        while 2 <= current < 0xFFF8:
            out.append(current)
            current = struct.unpack_from('<H', self.data, self.fat_offset + current * 2)[0]
            if len(out) > 1 << 20:
                raise SystemExit('cluster chain runs away; not a FAT16 volume?')
        return out

    def cluster_bytes_of(self, cluster):
        start = self.data_offset + (cluster - 2) * self.cluster_bytes
        return self.data[start:start + self.cluster_bytes]

    def read(self, cluster, size):
        blob = b''.join(self.cluster_bytes_of(c) for c in self.chain(cluster))
        return blob[:size]

    def entries(self, cluster):
        if cluster:
            raw = b''.join(self.cluster_bytes_of(c) for c in self.chain(cluster))
        else:
            raw = self.data[self.root_offset:self.root_offset + self.root_bytes]
        lfn = []
        for index in range(len(raw) // 32):
            entry = raw[index * 32:index * 32 + 32]
            if entry[0] == 0:
                break
            if entry[0] == 0xE5:
                lfn = []
                continue
            attribute = entry[11]
            if attribute == 0x0F:
                chunk = (entry[1:11] + entry[14:26] + entry[28:32]).decode('utf-16-le', 'ignore')
                lfn.append((entry[0] & 0x3F, chunk))
                continue
            if entry[0] == 0x2E:
                lfn = []
                continue
            short = entry[0:11].decode('ascii', 'replace')
            short = (short[:8].rstrip() + '.' + short[8:].rstrip()).strip('.')
            name = ''.join(chunk for _, chunk in sorted(lfn)).split('\x00')[0] if lfn else short
            yield name, attribute, struct.unpack_from('<I', entry, 28)[0], struct.unpack_from('<H', entry, 26)[0]
            lfn = []

    def walk(self, cluster=0, prefix=''):
        for name, attribute, size, first in self.entries(cluster):
            path = prefix + name
            yield path, attribute, size, first
            if attribute & 0x10:
                yield from self.walk(first, path + '/')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image')
    parser.add_argument('--dump', metavar='PATH', help='extract the file with this exact path')
    args = parser.parse_args()

    data = open(args.image, 'rb').read()
    volume = Volume(data)
    print(f'{args.image}: {len(data)} bytes, {volume.bps}-byte sectors, {volume.cluster_bytes}-byte clusters')

    manifest = None
    report = os.path.join(os.path.dirname(os.path.dirname(args.image)), 'payload', 'payload.json')
    if not os.path.isfile(report):
        report = os.path.join(os.path.dirname(args.image), 'payload.json')
    if os.path.isfile(report):
        manifest = json.load(open(report))
        print(f"payload.json: kernel_args = {manifest.get('kernel_args', '')[:80]}...")
        print(f"              panic_screen={manifest.get('panic_screen')} "
              f"data_ramdisk={'yes' if manifest.get('data_ramdisk_sha256') else 'no'}")

    for path, attribute, size, first in volume.walk():
        if attribute & 0x10:
            print(f'DIR  {path}')
            continue
        blob = volume.read(first, size)
        digest = hashlib.sha256(blob).hexdigest()
        print(f'     {path:44s} {size:10d}  sha256={digest[:16]}')
        if args.dump and (path == args.dump or path.endswith('/' + args.dump)):
            out = os.path.basename(path)
            open(out, 'wb').write(blob)
            print(f'     extracted to {out}')
        if manifest:
            for key, value in manifest.items():
                if key.endswith('_sha256') and value == digest:
                    print(f'     ^ matches payload.json {key}')
        if path.endswith('unixnu.toml'):
            print('     ---- unixnu.toml ----')
            for line in blob.decode('utf-8', 'replace').splitlines():
                print('     ' + line)
        if path.endswith('.adt'):
            print(f"     ADT: RAMDisk={b'RAMDisk' in blob} "
                  f"PackedRAMDisk={b'PackedRAMDisk' in blob} "
                  f"root-matching={b'root-matching' in blob}")


if __name__ == '__main__':
    main()
