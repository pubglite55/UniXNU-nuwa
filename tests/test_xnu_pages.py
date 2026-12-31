#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Synthetic fail-closed tests, independent of an XNU checkout or compiler."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from xnu_pages import SWITCH, page_flags, sync_cases, verify_assym, verify_geometry, verify_sync


def sample(profile, page):
    """Test values, not evidence. Exercise unrelated TCR bits independently of the real board."""
    large = page == 16384
    wide = profile == 'D64' and not large
    shift, l1, l2 = (14, 36, 25) if large else (12, 30, 21)
    tcr = (1 << 37) | (0x40198011 if large else 0x801a001a)
    pool = (8 if large else 34) * page
    kernel = 0x7000000000 if large else 0x3fc0000000
    identity = 0x7ff000000000 if large else kernel
    user_tcr = (tcr & ~63) | 17
    values = dict(PGSHIFT=shift, PGBYTES=page, ARM_PGSHIFT=shift, ARM_PGBYTES=page,
                  KERNEL_STACK_SIZE=32768, INTSTACK_SIZE=16384, EXCEPSTACK_SIZE=16384,
                  BOOTSTRAP_TABLE_BYTES=pool, BOOTSTRAP_TABLE_SIZE=pool, CLEARED=pool,
                  POOL=pool, POOL_ALIGN=page, LIMIT=pool, L2_STRIDE=page, TTBR1_OFFSET=page,
                  TTBR1_BUILD=page, SR_RESTORE_TCR_EL1=0, RESTORE_OFFSET=0,
                  INIT_SHIFT=shift, TCR_EL1_BOOT=tcr, SYSREG_TCR=tcr, ASM_TCR_EL1_BOOT=tcr,
                  ASM_ARM_PGSHIFT=shift, ASM_ARM_PGBYTES=page, ASM_TTE_PGENTRIES=page // 8,
                  ASM_TTE_SHIFT=3, ASM_ARM_TT_L2_SHIFT=l2, L1_SHIFT=l1, KERN_MASK=kernel,
                  ID_MASK=identity, SELECTOR=1 << 55, KVA_LAST=7 if large else 255,
                  ROOT_UNIT=16384 if large else 2048, KVA_TCR=user_tcr | 128, USER_TCR=user_tcr,
                  VM_KERNEL_STRIP_MASK=(1 << 64) - (1 << (39 if large else 38)),
                  VM_USER_STRIP_MASK=(1 << (47 if large or wide else 38)) - 1)
    for side in ('USER', 'KERN'):
        level0 = side == 'USER' and wide
        row = dict(root_level=0 if level0 else 1, max_level=3, commpage_level=2 if large else 1,
                   pagezero_size=page, page_size=page, page_shift=shift, tcr_value=tcr,
                   shift=39 if level0 else l1, index_mask=kernel if side == 'KERN' else identity,
                   root_bytes=(64 if large else 2048) if side == 'KERN' else (16384 if large else 2048))
        if level0:
            row.update(index_mask=0xff8000000000, root_bytes=4096)
        values.update({side + '_' + key: value for key, value in row.items()})
    return values


class PageTests(unittest.TestCase):
    def test_modes(self):
        for board in ('D64', 'D93'):
            for page in (4096, 16384):
                with self.subTest(board=board, page=page):
                    values = sample(board, page)
                    verify_assym(values, page, 'DEVELOPMENT')
                    verify_geometry(board, page, values)

    def test_32k_stack_does_not_prove_page_size(self):
        old = sample('D64', 4096)
        self.assertEqual(old['KERNEL_STACK_SIZE'], 32768)
        with self.assertRaisesRegex(ValueError, 'PGSHIFT=12'):
            verify_assym(old, 16384, 'DEVELOPMENT')
        with self.assertRaisesRegex(ValueError, 'KERNEL_STACK_SIZE'):
            verify_assym(old, 4096, 'RELEASE')

    def test_16k_requires_all_sources(self):
        values = sample('D64', 16384)
        for key in ('ASM_ARM_PGSHIFT', 'ASM_ARM_PGBYTES', 'SYSREG_TCR', 'ASM_TCR_EL1_BOOT',
                    'INIT_SHIFT', 'KERN_index_mask', 'USER_index_mask', 'SELECTOR', 'ROOT_UNIT',
                    'KERN_root_level', 'USER_root_bytes', 'USER_tcr_value', 'KERN_tcr_value',
                    'KERN_commpage_level', 'USER_page_shift', 'ID_MASK', 'KERN_MASK', 'KVA_LAST',
                    'L2_STRIDE', 'TTBR1_BUILD', 'TTBR1_OFFSET', 'RESTORE_OFFSET', 'POOL_ALIGN', 'CLEARED', 'LIMIT'):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                verify_geometry('D64', 16384, dict(values, **{key: values[key] ^ 1}))

    def test_4k_subsets_have_different_user_geometry(self):
        for key in ('USER_shift', 'USER_root_level', 'USER_root_bytes', 'VM_USER_STRIP_MASK',
                    'USER_TCR', 'KVA_TCR'):
            values = sample('D64', 4096)
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                verify_geometry('D64', 4096, dict(values, **{key: values[key] ^ 1}))
        with self.assertRaises(ValueError):
            verify_geometry('D93', 4096, sample('D64', 4096))

    def test_matching_wrong_tcr(self):
        for bit in (0, 14, 16, 30):
            values = sample('D93', 16384)
            for name in ('TCR_EL1_BOOT', 'SYSREG_TCR', 'ASM_TCR_EL1_BOOT', 'USER_tcr_value', 'KERN_tcr_value'):
                values[name] ^= 1 << bit
            with self.subTest(bit=bit), self.assertRaisesRegex(ValueError, 'TG0/TG1|TTBR0/1'):
                verify_geometry('D93', 16384, values)

    def test_capacity_includes_unaligned_bases(self):
        for page, minimum in ((4096, 20), (16384, 6)):
            for pages in (minimum, minimum - 1):
                values = sample('D93', page)
                for name in ('POOL', 'BOOTSTRAP_TABLE_SIZE', 'BOOTSTRAP_TABLE_BYTES', 'CLEARED', 'LIMIT'):
                    values[name] = page * pages
                if pages == minimum:
                    verify_geometry('D93', page, values)
                else:
                    with self.assertRaisesRegex(ValueError, 'cannot fit'):
                        verify_geometry('D93', page, values)

    def test_physical_sync_boundaries(self):
        for page in (4096, 16384):
            cases = sync_cases(page)
            self.assertIn(0x8c0004000, cases)
            self.assertIn(0xac0004000 - page, cases)
            for edge in (1 << 32, 9 << 32, 10 << 32):
                self.assertTrue({edge - page, edge, edge + page}.issubset(cases))
            values = {f'{tag}_PA_{pa:x}': pa for pa in cases for tag in ('ARM', 'SPTM')}
            values.update(ARM_SYNC_LEN=page, SPTM_SYNC_LEN=page)
            verify_sync(values, page)
            for tag in ('ARM', 'SPTM'):
                for pa in cases:
                    if pa >= 1 << 32:
                        truncated = {f'{tag}_PA_{pa:x}': pa & 0xffffffff}
                        with self.subTest(page=page, tag=tag, pa=pa), self.assertRaisesRegex(ValueError, tag):
                            verify_sync(values | truncated, page)
                with self.assertRaisesRegex(ValueError, 'sync length'):
                    verify_sync(values | {tag + '_SYNC_LEN': page // 2}, page)

    def test_flag_forwarding(self):
        make = ('MACHINE_FLAGS_ARM64_BCM2837 = -DARM64_BOARD_CONFIG_BCM2837\n'
                'CFLAGS = MACHINE_FLAGS_$(CURRENT_ARCH_CONFIG)_ $(CFLAGS_EXTRA)\n'
                'SFLAGS = MACHINE_FLAGS_$(CURRENT_ARCH_CONFIG)_ $(SFLAGS_GEN)\n'
                'SFLAGS_GEN = -D__ASSEMBLER__ -DASSEMBLER $(OTHER_CFLAGS)')
        template = '${GENASSYM_KCC} ${CFLAGS}'
        c, asm = page_flags(make, template, 1)
        self.assertIn(SWITCH, c)
        self.assertNotIn(SWITCH, asm)
        make += f' $(filter {SWITCH},$(CFLAGS_EXTRA))'
        for flag in (1, 0, None):
            for args in page_flags(make, template, flag):
                self.assertEqual(SWITCH in args, flag == 1)
        with self.assertRaises(ValueError):
            page_flags(make, '${GENASSYM_KCC} ${SFLAGS}', 1)


if __name__ == '__main__':
    unittest.main()
