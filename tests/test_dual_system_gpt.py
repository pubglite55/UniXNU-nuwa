# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Synthetic GPT files only. No ADB, fastboot or real device needed."""

import contextlib
import importlib.util
import io
from pathlib import Path
import struct
import tempfile
import unittest
import uuid
import zlib

SCRIPT = Path(__file__).resolve().parents[1] / 'scripts/dual-system-gpt.py'
spec = importlib.util.spec_from_file_location('dual_system_gpt', SCRIPT)
gpt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gpt)


def stock_pair(total=61850624, wrong_name=False):
    sector = 4096
    mbr = bytearray(sector)
    mbr[450] = 0xee
    mbr[510:512] = b'\x55\xaa'
    table = bytearray(sector)
    ends = gpt.STOCK_STARTS[1:] + (61850619,)
    for i, (name, start, end) in enumerate(zip(gpt.STOCK_NAMES, gpt.STOCK_STARTS, ends, strict=True)):
        if wrong_name and i == 29:
            name = 'other'
        struct.pack_into('<16s16sQQQ72s', table, 128 * i, uuid.uuid4().bytes_le, uuid.uuid4().bytes_le,
                         start, end - 1, 0, name.encode('utf-16le'))
    disk = uuid.uuid4().bytes_le

    def header(lba, other, entries):
        result = bytearray(sector)
        struct.pack_into('<8sIIIIQQQQ16sQIII', result, 0, b'EFI PART', 0x10000, 92, 0, 0, lba, other,
                         3, total - 3, disk, entries, 32, 128, zlib.crc32(table))
        struct.pack_into('<I', result, 16, zlib.crc32(result[:92]))
        return bytes(result)

    return (bytes(mbr) + header(1, total - 1, 2) + bytes(table) + bytes(3 * sector),
            bytes(3 * sector) + bytes(table) + header(total - 1, 1, total - 2))


def flip(data, i):
    out = bytearray(data)
    out[i] ^= 1
    return bytes(out)


class LayoutTests(unittest.TestCase):
    def test_exact_split(self):
        before = stock_pair()
        after = gpt.plan_windows(before)
        gpt.verify_windows(after, 'dual', match=after, stock=before)
        state, obj = gpt.decode_windows(*after)
        self.assertEqual(state, 'dual')
        self.assertEqual(obj.h['count'], 128)
        self.assertEqual(obj.table[:31 * 128], before[0][8192:8192 + 31 * 128])
        self.assertEqual([(p['index'], p['name'], p['start'], p['end']) for p in obj.entries[-2:]],
                         [(32, 'userdata', 3110976, 31946751), (33, 'unixnu', 31946752, 61850618)])
        self.assertEqual((len(after[0]), len(after[1])), (24576, 20480))
        self.assertEqual(after[0][:4096], before[0][:4096])

    def test_other_capacity_or_variant(self):
        for other in (stock_pair(123701248), stock_pair(wrong_name=True)):
            with self.assertRaises(SystemExit):
                gpt.plan_windows(other)

    def test_incomplete_or_damaged(self):
        head, tail = stock_pair()
        for bad in [(head[:-1], tail), (head, tail[4096:]), (flip(head, 510), tail),
                    (flip(head, 4096 + 60), tail), (head, flip(tail, -1 - 4096)),
                    (head, flip(tail, -4096 + 70)), (head, stock_pair()[1])]:
            with self.assertRaises(SystemExit):
                gpt.decode_windows(*bad)

    def test_nonzero_expansion_gaps(self):
        head, tail = stock_pair()
        for pair in ((flip(head, 12288), tail), (head, flip(tail, 0))):
            with self.assertRaisesRegex(SystemExit, 'nonzero'):
                gpt.plan_windows(pair)

    def test_no_repartition_or_cross_device_match(self):
        stock = stock_pair()
        dual = gpt.plan_windows(stock)
        with self.assertRaises(SystemExit):
            gpt.plan_windows(dual)
        with self.assertRaises(SystemExit):
            gpt.verify_windows(dual, 'stock')
        with self.assertRaises(SystemExit):
            gpt.verify_windows(dual, 'dual', stock=stock_pair())
        with self.assertRaises(SystemExit):
            gpt.verify_windows(dual, 'dual', match=gpt.plan_windows(stock))
        with self.assertRaises(SystemExit):
            gpt.verify_windows(stock, 'stock', match=stock_pair())

    def test_each_maintenance_checkpoint_is_exact(self):
        old = stock_pair()
        new = gpt.plan_windows(old)
        stages = {'stock': old, 'backup-only': (old[0], new[1]), 'dual': new,
                  'rollback-backup': (new[0], old[1])}
        for expected in stages:
            for name, pair in stages.items():
                if name == expected:
                    gpt.check_transition(pair, old, new, expected)
                else:
                    with self.assertRaises(SystemExit):
                        gpt.check_transition(pair, old, new, expected)
        with self.assertRaises(SystemExit):
            gpt.verify_windows(stages['backup-only'], 'dual')
        with self.assertRaises(SystemExit):
            gpt.check_transition(new, stock_pair(), new, 'dual')

    def test_host_files_do_not_overwrite(self):
        with tempfile.TemporaryDirectory() as folder, contextlib.redirect_stdout(io.StringIO()):
            path = Path(folder) / 'plan'
            before = stock_pair()
            after = gpt.plan_windows(before)
            gpt.save_windows(path, after, before)
            self.assertEqual(gpt.load_windows(path), after)
            with self.assertRaises(FileExistsError):
                gpt.save_windows(path, before)
            self.assertEqual(gpt.load_windows(path), after)
            (path / 'primary.bin').write_bytes(b'short')
            with self.assertRaises(SystemExit):
                gpt.load_windows(path)


if __name__ == '__main__':
    unittest.main()
