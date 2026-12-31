# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Small, independent Mach-O and fragmented FAT32 fixtures. No XNU checkout needed."""
from __future__ import annotations

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

SCRIPTS = Path(__file__).resolve().parents[1] / 'scripts'
sys.path.insert(0, str(SCRIPTS))
from kernel_fat import read_kernel
from kernel_pages import inspect_kernel


BASE = 0xFFFFFFF007004000
NATIVE, USER, KERNEL = 0x3100, 0x3108, 0x3110
A4, A16, AU, AK = 0x3200, 0x3280, 0x3300, 0x3380
L4, L16, LK = 0x1800, 0x1900, 0x1A00
ARM, SYMS, STRINGS, STARTS, FIX = 0x7100, 0x8100, 0x8400, 0x8600, 0x8800
TCR = 17 | (2 << 14) | (25 << 16) | (1 << 30)


def pack(fmt, *fields):
    return struct.pack('<' + fmt, *fields)


def segment(name, addr, file, size, section=None):
    raw = b''
    if section:
        label, start, length = section
        raw = pack('16s16sQQ8I', label, name, BASE + addr + start - file, length, start, 3, 0, 0, 0, 0, 0, 0)
    return pack('II16s4Q4I', 0x19, 72 + len(raw), name, BASE + addr, size, file, size,
                5, 5, int(bool(raw)), 0) + raw


def header(kind, commands):
    blob = b''.join(commands)
    return pack('8I', 0xFEEDFACF, 0x0100000C, 2, kind, len(commands), len(blob), 0, 0) + blob


def fixture(shift=14, *, user=None, split=False, page=16384):
    """Non-identity VA/file layout; both page constants exist in every fixture."""
    data = bytearray(0x9000)

    def put(at, raw):
        data[at:at + len(raw)] = raw

    text = segment(b'__PRELINK_TEXT', 0x1000, 0x1000, 0x2000)
    const = segment(b'__KERN_CONST', 0x8000, 0x3000, 0x4000)
    execute = segment(b'__KERN_TEXT_EXEC', 0xC000, 0x7000, 0x1000)
    link = segment(b'__LINKEDIT', 0x10000, 0x8000, 0x1000)
    entry = pack('IIQQII24s', 0x80000035, 56, BASE + 0x1000, 0x1000, 32, 0, b'com.apple.kernel')
    # The outer starts table has five segments. Segment 2 covers data symbols.
    fix = pack('7I', 0, 28, 28, 28, 0, 1, 0) + pack('6I', 5, 0, 0, 24, 0, 0)
    fix += pack('IHHQIHH', 24, page, 8, 0x8000, 0, 1, NATIVE - 0x3000)
    put(FIX, fix)
    put(0, header(12, [segment(b'__TEXT', 0, 0, 0x1000), text, const, execute, link,
                       entry, pack('4I', 0x80000034, 16, FIX, len(fix))]))
    sym = {'_native_pt_attr': NATIVE, '_pmap_pt_attr_4k': A4, '_pmap_pt_attr_16k': A16,
           '_PAGE_SHIFT_CONST': 0x3600, '_arm_init': ARM, '_sysreg_restore': 0x3610,
           '_pmap_table_level_info_4k': L4, '_pmap_table_level_info_16k': L16}
    boot = TCR if split else ((1 << 30) | (17 << 16) | (2 << 14) | 17)
    put(0x3610, pack('Q', boot if shift == 14 else 0x80032A51A251A))
    chain = {NATIVE: A16 if shift == 14 else A4, A4: L4, A16: L16}
    attrs = {A4: 12, A16: 14}
    if user:
        sym.update({'_native_user_pt_attr': USER, f'_pmap_pt_attr_{(1 << user) // 1024}k_user': AU})
        attrs[AU] = user
        chain.update({USER: AU, AU: L4 if user == 12 else L16})
    if split:
        sym.update({'_kernel_pt_attr': KERNEL, '_bcm2837_16k_kernel_pt_attr': AK,
                    '_bcm2837_16k_kernel_levels': LK})
        attrs[AK] = 14
        chain.update({KERNEL: AK, AK: LK})
    for loc, width, entries in ((L4, 12, 256), (L16, 14, 2048), (LK, 14, 8)):
        for level, exponent in enumerate((39, 30, 21, 12) if width == 12 else (47, 36, 25, 14)):
            n = entries if level == 1 else 1 << (width - 3)
            if level == 0:
                n = 1 << (48 - exponent)
            flags = (3, 2, 2) if level == 3 else (1, 2, 0)
            put(loc + 56 * level, pack('7Q', 1 << exponent, (1 << exponent) - 1, exponent,
                                      (n - 1) << exponent, *flags))
    for at, width in attrs.items():
        put(at + 64, pack('4I4Q', 0 if at == AU and width == 12 else 1, 2 if width == 14 else 1, 3, 0,
                          TCR if split and width == 14 else 0, 1 << width, 1 << width, width))
    ordered = sorted(chain)
    for src, nxt in zip(ordered, ordered[1:] + [ordered[-1]]):
        target = chain[src]
        put(src, pack('Q', ((nxt - src) // 4 << 51) | (target + 0x5000 if target >= 0x3000 else target)))
    # ADRP x21, -4 pages; ADD x21, x21, #0x600; MOVZ w8, #shift; STR w8, [x21].
    put(ARM, pack('4I', 0x90FFFFF5, 0x911802B5, 0x52800008 | (shift << 5), 0xB90002A8))
    # _arm_init lives at inner __TEXT + 0xb100; next routine starts 16 bytes later.
    put(STARTS, b'\x80\xe2\x02\x10\0')
    strings = b'\0'
    for i, (name, at) in enumerate(sym.items()):
        section = 1 if at < 0x3000 else 3 if at == ARM else 2
        addr = BASE + at + (0 if section == 1 else 0x5000)
        put(SYMS + 16 * i, pack('IBBHQ', len(strings), 15, section, 0, addr))
        strings += name.encode() + b'\0'
    put(STRINGS, strings)
    put(0x1000, header(2, [segment(b'__TEXT', 0x1000, 0x1000, 0x2000, (b'__const', L4, 0x800)),
                           segment(b'__DATA_CONST', 0x8000, 0x3000, 0x4000, (b'__const', NATIVE, 0x800)),
                           segment(b'__TEXT_EXEC', 0xC000, 0x7000, 0x1000, (b'__text', ARM, 0x100)), link,
                           pack('6I', 2, 24, SYMS, len(sym), STRINGS, len(strings)),
                           pack('4I', 0x26, 16, STARTS, 5), pack('II16s', 0x1B, 24, b'fixture-uuid-001')]))
    return data


class KernelTests(unittest.TestCase):
    def test_competing_tables_and_fixup_granule(self):
        for shift, user, page in ((12, 12, 16384), (14, None, 4096), (14, 14, 16384)):
            item = inspect_kernel(fixture(shift, user=user, page=page))
            self.assertEqual(item['binary_cpu_page'], 1 << shift)
            self.assertEqual(item['native']['fixup_page'], page)
            self.assertEqual(item['arm_init_page_shift'], shift)
            self.assertEqual(item.get('user', {}).get('page_shift'), user)

    def test_split_16k(self):
        item = inspect_kernel(fixture(split=True))
        self.assertTrue(item['split_16k'])
        self.assertEqual(item['kernel']['l1_index_mask'], '0x7000000000')
        self.assertEqual(item['native']['l1_index_mask'], '0x7ff000000000')
        self.assertNotIn('user', item)
        self.assertEqual(item['boot_tcr'], dict(value=hex(TCR), tg0=2, tg1=1, t0sz=17, t1sz=25))

    def test_4k_separate_user_l0(self):
        for offset, fmt, value in ((A4 + 64, 'I', 0), (AU + 64, 'I', 1), (L4 + 24, 'Q', 16),
                                   (L4 + 80, 'Q', 1 << 44), (0x3610, 'Q', 0x80032A51A2519)):
            data = fixture(12, user=12)
            struct.pack_into('<' + fmt, data, offset, value)
            with self.subTest(offset=hex(offset)), self.assertRaises(ValueError):
                inspect_kernel(data)

    def test_user_and_native_disagree(self):
        with self.assertRaisesRegex(ValueError, 'user.*shift=12'):
            inspect_kernel(fixture(14, user=12))

    def test_reject_malformed_and_conflicts(self):
        cases = [
            (0, 'I', 0, 'filetype'), (12, 'I', 2, 'filetype'), (36, 'I', 0, 'command'),
            (0x1000 + 12, 'I', 12, 'filetype'), (0x1000 + 32 + 152 + 24, 'Q', BASE + 4, 'section'),
            (SYMS, 'I', 99999999, 'string index'), (SYMS + 4, 'B', 1, 'undefined'),
            (SYMS + 5, 'B', 0, 'undefined'), (SYMS + 16, 'I', 1, 'duplicate'),
            (FIX, 'I', 1, 'fixups header'), (FIX + 8, 'I', 100000, 'fixups header'),
            (FIX + 28, 'I', 8, 'segment count'),
            (FIX + 52, 'I', 0x8000, 'chained fixups'), (FIX + 58, 'H', 1, 'chained fixups'),
            (FIX + 74, 'H', 0xFFFF, 'chain'), (FIX + 74, 'H', A4 - 0x3000, 'not a member'),
            (NATIVE, 'Q', 0x40008280, 'cache level'), (NATIVE, 'Q', 0x8280, 'not a member'),
            (NATIVE, 'Q', (4 << 51) | 0x8288, 'target'), (A16 + 88, 'Q', 4096, 'inconsistent pmap'),
            (A16 + 96, 'Q', 4096, 'inconsistent pmap'), (A16 + 104, 'Q', 0xFFFFFFFF, 'inconsistent pmap'),
            (A16 + 80, 'Q', 0, 'TCR_EL1'), (AK + 80, 'Q', TCR ^ (1 << 30), 'granules'),
            (0x3610, 'Q', TCR ^ (1 << 15), 'TG0/TG1'), (0x3610, 'Q', TCR ^ 1, 'T0SZ/T1SZ'),
            (0x3610, 'Q', TCR ^ (1 << 45), 'TCR_EL1'),
            (L16 + 168, 'Q', 4096, 'L3 page'), (L16 + 112, 'Q', 0, 'L2 page'),
            (AK + 68, 'I', 0, 'commpage'), (AK, 'Q', L16, 'level_info reference'),
            (LK + 80, 'Q', 2047 << 36, 'L1 selector'), (KERNEL, 'Q', (60 << 51) | 0x8280, 'L1 selector'),
            (ARM + 8, 'I', 0x52800188, 'PAGE_SHIFT_CONST=12'), (ARM + 8, 'I', 0x528001C9, 'unresolved'),
            (ARM + 12, 'I', 0xB90002C8, '_arm_init store'), (ARM + 4, 'I', 0x14000001, '_arm_init store'),
            (STARTS + 3, 'B', 12, '_arm_init store'), (STARTS + 4, 'B', 4, 'unterminated'),
        ]
        for offset, fmt, value, reason in cases:
            with self.subTest(offset=hex(offset), value=value):
                data = fixture(split=True)
                struct.pack_into('<' + fmt, data, offset, value)
                with self.assertRaisesRegex(ValueError, reason):
                    inspect_kernel(data)

    def test_missing_evidence(self):
        data = fixture(split=True)
        for label in (b'com.apple.kernel', b'_native_pt_attr', b'_kernel_pt_attr', b'_PAGE_SHIFT_CONST',
                      b'_sysreg_restore', b'_bcm2837_16k_kernel_pt_attr'):
            with self.subTest(label=label), self.assertRaises(ValueError):
                inspect_kernel(data.replace(label, b'X' * len(label), 1))
        for length in (0, 8, 27, 40, 0x1100, len(data) - 1):
            with self.subTest(length=length), self.assertRaises(ValueError):
                inspect_kernel(data[:length])

    def test_startup_reachability(self):
        # Valid-looking sequence after a return, branch, loop or trap is not evidence.
        for op in (0xD65F03C0, 0xD65F0FFF, 0xD61F0020, 0x14000005, 0x14000000, 0xD4200000, 0xB40000BF):
            with self.subTest(op=hex(op)), self.assertRaisesRegex(ValueError, '_arm_init store'):
                data = fixture()
                data[ARM + 4:ARM + 20] = data[ARM:ARM + 16]
                data[STARTS + 3] = 20
                struct.pack_into('<I', data, ARM, op)
                inspect_kernel(data)
        # Branching over an early return must still find the reachable sequence.
        for op in (0x14000002, 0x54000040, 0x34000040, 0x37000040):
            with self.subTest(op=hex(op)):
                data = fixture()
                data[ARM + 8:ARM + 24] = data[ARM:ARM + 16]
                data[STARTS + 3] = 24
                struct.pack_into('<2I', data, ARM, op, 0xD65F03C0)
                self.assertEqual(inspect_kernel(data)['arm_init_page_shift'], 14)

    def test_direct_str_and_duplicate_store(self):
        data = fixture(split=True)
        struct.pack_into('<4I', data, ARM, 0x528001C8, 0x90FFFFF5, 0xD503201F, 0xB90602A8)
        self.assertEqual(inspect_kernel(data)['arm_init_page_shift'], 14)
        data[ARM + 16:ARM + 32] = data[ARM:ARM + 16]
        data[STARTS + 3] = 32
        with self.assertRaisesRegex(ValueError, 'found 2'):
            inspect_kernel(data)


# Sparse FAT32: mirrored FATs, four directories and a non-contiguous file chain.
SECTOR, FAT_SECTORS = 512, 512
FIRST = (32 + 2 * FAT_SECTORS) * SECTOR
VOLUME = FIRST + 65528 * SECTOR


def fat_file(path, data, *, boot=False):
    start = 8192 if boot else 0
    with path.open('xb') as file:
        file.truncate(start + VOLUME)
        if boot:
            file.write(pack('8s9I', b'ANDROID!', 4096, VOLUME, 0, 1580, 0, 0, 0, 0, 3))
        file.seek(start + 11)
        file.write(pack('HBHBHHBH', SECTOR, 1, 32, 2, 0, 0, 248, 0))
        file.seek(start + 32)
        file.write(pack('IIHHI', VOLUME // SECTOR, FAT_SECTORS, 0, 0, 2))
        file.seek(start + 510)
        file.write(b'\x55\xaa')
        records = [0xFFFFFF8, 0xFFFFFFF] + [0xFFFFFFF] * 4
        for index in range(0, len(data), SECTOR):
            file.seek(start + FIRST + (len(records) - 2) * SECTOR)
            file.write(data[index:index + SECTOR])
            records.extend((len(records) + 2 if index + SECTOR < len(data) else 0xFFFFFFF, 0))
        for copy in (0, 1):
            file.seek(start + (32 + copy * FAT_SECTORS) * SECTOR)
            file.write(pack(f'{len(records)}I', *records))
        for i, name in enumerate((b'EFI', b'UNIXNU', b'PAYLOADS')):
            file.seek(start + FIRST + i * SECTOR)
            file.write(pack('11sB14xHI', name.ljust(11), 16, 3 + i, 0))
        file.seek(start + FIRST + 3 * SECTOR)
        name = 'kernel.macho\0'.encode('utf-16le')
        file.write(pack('B10sBBB12sH4s', 65, name[:10], 15, 0, 22, name[10:22], 0, name[22:]))
        file.write(pack('11sB14xHI', b'KERNEL~1MAC', 32, 6, len(data)))


class CommandTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.kernel = self.root / 'kernel.macho'
        self.kernel.write_bytes(fixture(split=True))

    def cli(self, *args, expect=16384, status=0):
        command = [sys.executable, '-B', '-O', SCRIPTS / 'check-kernel-pages.py', '--kernel', self.kernel,
                   '--expect', str(expect), *args]
        proc = subprocess.run(command, capture_output=True, text=True)
        self.assertEqual(proc.returncode, status, proc.stderr)
        self.assertNotIn('Traceback', proc.stderr)
        if status != 2:
            report = json.loads(proc.stdout)
            self.assertEqual(report['ok'], status == 0)
            self.assertIsNone(report['runtime_cpu_page'])
            self.assertIsNone(report['compiled_cpu_page'])
            return report

    def test_exclusive_report_and_unknown(self):
        report = self.root / 'check.json'
        self.assertEqual(self.cli('--report', report, '--require-split'), json.loads(report.read_text()))
        before = self.kernel.read_bytes()
        self.cli('--report', self.kernel, status=1)
        self.assertEqual(before, self.kernel.read_bytes())
        self.cli('--report', report, status=1)
        self.kernel.write_bytes(b'no kernel')
        self.assertIsNone(self.cli(status=1)['binary_cpu_page'])

    def test_request_never_supplies_measurement(self):
        self.kernel.write_bytes(fixture())
        self.cli('--require-split', status=1)
        self.kernel.write_bytes(fixture(12, user=12))
        self.assertEqual(self.cli(status=1)['binary_cpu_page'], 4096)
        self.cli(expect=4096)
        self.cli('--cust', self.root / 'cust.img', status=2)
        self.cli('--payload', self.root / 'payload.img', status=2)

    def test_fragments_and_paired_products(self):
        data = fixture(split=True)
        data[-1] = 5  # legitimate standalone/packaging byte differences
        boot, cust, payload = (self.root / name for name in ('boot.img', 'cust.img', 'payload.img'))
        fat_file(boot, data, boot=True)
        fat_file(cust, data)
        fat_file(payload, data)
        args = ('--boot', boot, '--cust', cust, '--payload', payload, '--require-split')
        result = self.cli(*args)
        self.assertEqual(set(result['images']), {'kernel', 'boot', 'cust', 'payload'})
        with payload.open('r+b') as file:
            file.seek(100)
            file.write(b'X')
        self.assertIn('payload differs from boot ramdisk', self.cli(*args, status=1)['errors'])
        with cust.open('r+b') as file:
            file.seek(FIRST + 4 * SECTOR + 31)
            file.write(b'Y')
        self.assertIn('different embedded kernel bytes', self.cli(*args[:4], status=1)['errors'])
        self.kernel.write_bytes(self.kernel.read_bytes().replace(b'fixture-uuid-001', b'fixture-uuid-002'))
        self.assertIn('different com.apple.kernel UUIDs', self.cli(*args[:4], status=1)['errors'])

    def test_fat_errors(self):
        cases = ((FIRST + 3 * SECTOR + 13, 1, 'checksum'), (32 * SECTOR + 24, 0, 'mirror'),
                 (FIRST + 3 * SECTOR + 32 + 26, 2, 'cyclic'), (13, 0, 'boot sector'))
        for i, (at, value, reason) in enumerate(cases):
            image = self.root / f'bad{i}.img'
            fat_file(image, fixture())
            with image.open('r+b') as file:
                file.seek(at)
                file.write(bytes([value]))
            with self.subTest(at=at), self.assertRaisesRegex(ValueError, reason):
                read_kernel(image, 'cust')


if __name__ == '__main__':
    unittest.main()
