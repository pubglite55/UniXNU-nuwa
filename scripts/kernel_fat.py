# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Read just the 22G100 kernel from local FAT32 products; never mount or extract to disk."""
from __future__ import annotations

import hashlib
import mmap
import struct

from kernel_pages import one, require


MAX_KERNEL = 256 * 1024 * 1024
MEMBER = ('EFI', 'UniXNU', 'Payloads', 'kernel.macho')


def long_name(parts, short):
    checksum = 0
    for value in short:
        checksum = (((checksum & 1) << 7) + (checksum >> 1) + value) & 255
    raw = bytearray()
    for i, part in enumerate(reversed(parts), 1):
        seq = i | (0x40 if i == len(parts) else 0)
        require(part[0] == seq and part[12] == 0 and part[13] == checksum and part[26:28] == b'\0\0',
                'broken FAT long name sequence or checksum')
        raw.extend(part[1:11] + part[14:26] + part[28:32])
    name, nul, padding = raw.decode('utf-16le').partition('\0')
    require(0 < len(name) <= 255 and '\uffff' not in name and not padding.strip('\uffff'), 'invalid FAT long name')
    return name


def lookup(directory, name, is_dir):
    parts, matches = [], []
    for at in range(0, len(directory), 32):
        entry = directory[at:at + 32]
        if not entry[0]:
            break
        if entry[0] == 0xE5:  # deleted
            parts.clear()
            continue
        attr = entry[11]
        if attr == 15:
            require(len(parts) < 20, 'oversized FAT long name')
            parts.append(entry)
            continue
        short = entry[:8].rstrip().decode('ascii')
        if entry[8:11].strip():
            short += '.' + entry[8:11].rstrip().decode('ascii')
        full = long_name(parts, entry[:11]) if parts else short
        parts.clear()
        if name.lower() not in (short.lower(), full.lower()):
            continue
        require(not attr & 0xC8 and bool(attr & 0x10) == is_dir, f'invalid FAT entry for {name}')
        high, = struct.unpack_from('<H', entry, 20)
        low, size = struct.unpack_from('<HI', entry, 26)
        matches.append(((high << 16) | low, size))
    require(not parts, 'orphaned FAT long name')
    return one(matches, f'FAT entry {name}')


class Fat32:
    """A bounded reader for the mirrored FAT32 volumes made by mtools."""
    def __init__(self, data, base, length):
        require(512 <= length <= len(data) - base, 'invalid FAT image bounds')
        boot = data[base:base + 512]
        sector, sectors, reserved, copies, roots, total16, _, fat16 = struct.unpack_from('<HBHBHHBH', boot, 11)
        total, fat, flags, version, self.root = struct.unpack_from('<IIHHI', boot, 32)
        require(boot[510:] == b'\x55\xaa' and sector in (512, 1024, 2048, 4096)
                and 1 <= sectors <= 128 and sectors & (sectors - 1) == 0 and reserved and copies == 2
                and not (roots or total16 or fat16 or flags or version) and total * sector <= length,
                'invalid or unsupported FAT32 boot sector')
        first = reserved + copies * fat
        self.clusters = (total - first) // sectors
        size = fat * sector
        require(65525 <= self.clusters and (self.clusters + 2) * 4 <= size <= 32 * 1024 * 1024,
                'invalid FAT32 data or allocation table bounds')
        addr = base + reserved * sector
        self.fat = data[addr:addr + size]
        require(self.fat == data[addr + size:addr + 2 * size], 'FAT mirror mismatch')
        self.data, self.first, self.unit = data, base + first * sector, sector * sectors
        self.used = set()

    def read(self, cluster, size=None):
        limit = size if size is not None else 2 * 1024 * 1024
        buf = bytearray()
        while True:
            require(2 <= cluster < self.clusters + 2 and cluster not in self.used, 'invalid or cyclic FAT chain')
            self.used.add(cluster)
            at = self.first + (cluster - 2) * self.unit
            require(len(buf) < limit, 'overlong FAT chain')
            buf.extend(self.data[at:at + min(self.unit, limit - len(buf))])
            cluster = struct.unpack_from('<I', self.fat, 4 * cluster)[0] & 0x0FFFFFFF
            if cluster >= 0x0FFFFFF8:
                break
        require(size is None or len(buf) == size, 'truncated FAT chain')
        return buf

    def kernel(self):
        cluster = self.root
        for name in MEMBER[:-1]:
            cluster, size = lookup(self.read(cluster), name, True)
            require(not size, f'invalid FAT directory size for {name}')
        cluster, size = lookup(self.read(cluster), MEMBER[-1], False)
        require(0 < size <= MAX_KERNEL, 'invalid kernel.macho size')
        return self.read(cluster, size)


def read_kernel(path, kind):
    require(path.is_file(), f'not a regular file: {path}')
    size = path.stat().st_size
    if kind == 'kernel':
        require(0 < size <= MAX_KERNEL, 'invalid kernel.macho size')
        return path.read_bytes(), None
    require(4096 <= size <= 4 * 1024**3, 'invalid image length')
    with path.open('rb') as src, mmap.mmap(src.fileno(), 0, access=mmap.ACCESS_READ) as data:
        base, length = 0, size
        if kind == 'boot':
            magic, kernel, length, _, header_size = struct.unpack_from('<8s4I', data)
            version, = struct.unpack_from('<I', data, 40)
            require(magic == b'ANDROID!' and version == 3 and header_size == 1580 and kernel,
                    'expected Android v3 boot image')
            base = 4096 + ((kernel + 4095) & ~4095)
            require(length and base + length <= size, 'invalid Android ramdisk extent')
        digest = None
        if kind in ('boot', 'payload'):
            with memoryview(data)[base:base + length] as ramdisk:
                digest = hashlib.sha256(ramdisk).hexdigest()
        return Fat32(data, base, length).kernel(), digest
