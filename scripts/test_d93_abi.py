#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2027 pubglite55
"""Exercise both 22G100 identities without the SDK or a donor download."""
import json
from pathlib import Path
import runpy
import tempfile
import unittest

import nuwa_abi as abi


SCRIPTS = Path(__file__).resolve().parent
CHECK = runpy.run_path(str(SCRIPTS / 'check-d93-abi.py'))
PROFILE = CHECK['PROFILE']


class DonorSelection(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.d93 = abi.load_profile('22G100', PROFILE)

    def test_build_number_alone_is_not_identity(self):
        for path in (None, ''):
            with self.assertRaisesRegex(ValueError, 'UNIXNU_OS_PROFILE'):
                abi.accelerator_plan('22G100', path)
        with self.assertRaisesRegex(ValueError, 'identity'):
            abi.load_profile('24A446', PROFILE)

    def test_identity_is_read_from_contents(self):
        p = self.root / 'profile.toml'
        src = PROFILE.read_text(encoding='utf-8')
        p.write_text(src, encoding='utf-8')
        self.assertEqual(abi.accelerator_plan('22G100', p).name, 'ioaccelerator-base-abi-22G100-d93ap.json')
        for old, new in [('iPhone17,1', 'iPhone14,3'), ('"d93ap"', '"d64ap"'), (abi.D93_PIN, abi.D64_PIN)]:
            with self.subTest(field=old), self.assertRaises(ValueError):
                p.write_text(src.replace(old, new), encoding='utf-8')
                abi.load_profile('22G100', p)

    def test_all_six_inputs(self):
        for name, count in CHECK['TABLES'].items():
            with self.subTest(name=name):
                path = abi.fixture_path(self.d93, name)
                self.assertEqual(path, SCRIPTS / (name + '-22G100-d93ap.json'))
                data = json.loads(path.read_bytes())
                self.assertEqual(data['kernelcache_sha256'], abi.D93_PIN)
                self.assertEqual(data.get('virtual_entries', len(data.get('driver_slots', data.get('slots', [])))), count)

    def test_no_generic_or_renamed_fallback(self):
        for name in CHECK['TABLES']:
            with self.subTest(name=name):
                generic = self.root / (name + '-22G100.json')
                generic.parent.mkdir(exist_ok=True)
                generic.write_text(json.dumps(dict(kernelcache_sha256=abi.D64_PIN, collection_slide='0x0')))
                with self.assertRaises(FileNotFoundError):
                    abi.fixture_path(self.d93, name, self.root)
                renamed = self.root / (name + '-22G100-d93ap.json')
                renamed.write_bytes(generic.read_bytes())
                with self.assertRaisesRegex(ValueError, 'wrong donor'):
                    abi.fixture_path(self.d93, name, self.root)

    def test_wrong_raw_input_fails_before_parse(self):
        with self.assertRaisesRegex(ValueError, 'wrong D93AP'):
            CHECK['check'](b'not a kernel', None)

    def test_explicit_reference(self):
        spec = self.root / 'ref.toml'
        spec.write_text('[os]\nname="ios-18.6.2-22G100"\narch="arm64e"\n[ipsw]\n'
                        'build="22G100"\nproduct="iPhone14,3"\ndevice_class="d64ap"\n'
                        f'[kernel.prelink]\nkernelcache_sha256="{abi.D64_PIN}"\n')
        ref = abi.load_profile('22G100', spec)
        self.assertEqual(abi.fixture_path(ref, 'hid-device').name, 'hid-device-22G100-d64ap.json')
        self.assertEqual(abi.fixture_path(ref, 'usb-xdci').name, 'usb-xdci-22G100.json')
        self.assertEqual(abi.accelerator_plan('22G100', spec).name, 'ioaccelerator-base-abi-22G100.json')

    def test_fileset_symbols(self):
        record = json.loads((SCRIPTS / 'fileset-22G100-d93ap-symbols.json').read_bytes())
        self.assertEqual(record['inputs'], {'kernelcache_sha256': abi.D93_PIN, 'entry': 'com.apple.kernel'})
        self.assertEqual(len(record['functions']), 99)
        self.assertEqual(len(record['data']), 14)
        self.assertEqual(len(record['sites']), 1)
        self.assertEqual(len({entry['original'] for entry in record['functions']}), 99)
        self.assertEqual(len({entry['original'] for entry in record['data']}), 14)
        self.assertEqual(record['sites'][0]['native_symbol'], '_unixnu_kernel_stack_shift')
        for entry in record['functions']:
            self.assertRegex(entry['original_sha256'], r'^[0-9a-f]{64}$')
            self.assertGreater(entry['original_size'], 0)
            self.assertTrue(entry['evidence'])

    def test_usb_and_display_declarations(self):
        display = runpy.run_path(str(SCRIPTS / 'check-ios-display-attrs.py'))
        display['check_fixtures']()
        usb = json.loads(abi.fixture_path(self.d93, 'usb-xdci').read_bytes())
        self.assertEqual(usb['private_offsets'], dict(map='0x238', va='0x240', periodic='0x37c', params='0x2418'))
        self.assertEqual(usb['base_slots'], 168)
        for i in range(168, 273):
            method = usb['methods'][str(i)]
            name = method['name']
            suffix = {'': 'v', 'uint32_t': 'j'}[method['parameters']]
            symbol = f'_ZN12AppleUSBXDCI{len(name)}{name}E{suffix}'
            self.assertEqual(display['discriminator'](symbol), int(usb['slots'][i][1], 16), i)

    def test_16k_ml_io_unmap_alignment(self):
        pkg = SCRIPTS.parent / 'package'
        boot_reset = (pkg / 'BootReset.c').read_text(encoding='utf-8')
        self.assertIn('#include <mach/vm_param.h>', boot_reset)
        self.assertIn('trunc_page(va)', boot_reset)
        self.assertIn('round_page((vm_size_t)(va - base) + (vm_size_t)size)', boot_reset)
        self.assertNotIn('ml_io_unmap((vm_offset_t)m->a.core, SpmiCoreSize)', boot_reset)
        self.assertNotIn('ml_io_unmap((vm_offset_t)m->a.cnfg, SpmiCnfgSize)', boot_reset)
        self.assertNotRegex(boot_reset, r'obs_size\s*=.*0xfff')

        gpu_probe = (pkg / 'GpuPowerProbe.cpp').read_text(encoding='utf-8')
        self.assertIn('#include <mach/vm_param.h>', gpu_probe)
        self.assertNotRegex(gpu_probe, r'ml_io_unmap\s*\([^)]*0x1000')
        self.assertNotIn('pmap_cache_attributes(unsigned(pa >> 12))', gpu_probe)
        self.assertIn('pmap_cache_attributes(unsigned(pa >> PAGE_SHIFT))', gpu_probe)

        for src in sorted(pkg.glob('*.[ch]*')):
            txt = src.read_text(encoding='utf-8', errors='replace')
            self.assertNotRegex(txt, r'ml_io_unmap\s*\([^;\n]*(?:0x1000|0x2000|0x3000|4096)', src.name)

    def test_d93_quartzcore_medina_sil_fixups(self):
        import tomllib
        board = tomllib.loads((SCRIPTS.parent / 'board.toml').read_text(encoding='utf-8'))
        fixups = board['os_overrides']['ios-18.6.2-22G100-d93ap']['payload'].get('text_fixups', [])
        self.assertIn('dyld_shared_cache_arm64e.01,491e708,28008052,08008052', fixups)
        self.assertIn('dyld_shared_cache_arm64e.01,4893094,68030037,c4000014', fixups)
        self.assertIn('dyld_shared_cache_arm64e.29,644a18,a808e8d20a01679e,0ad0651e1f2003d5', fixups)
        self.assertIn('dyld_shared_cache_arm64e.13,1d2b9b4,01c545fd,0190621e', fixups)
        self.assertEqual(len(fixups), 15)
        self.assertEqual(sum(1 for f in fixups if f.startswith('VirtualAudio,')), 8)
        p2 = (SCRIPTS.parent / 'patches/nativemetal/0002-nuwa-ios18-backboardd-quartzcore-and-backlight.patch').read_text(encoding='utf-8')
        self.assertIn('CAEnableMedina', p2)
        self.assertIn('0x1eb317778', p2)

    def test_d93_torch_haptics_baseband_fixes(self):
        import tomllib
        root = SCRIPTS.parent
        cam = (root / 'package/NuwaCameraService.cpp').read_text(encoding='utf-8')
        self.assertIn('"cameracaptured,mediaserverd,SpringBoard,backboardd"', cam)

        hap = (root / 'package/NuwaHapticsProbe.cpp').read_text(encoding='utf-8')
        self.assertIn('#include <mach/vm_param.h>', hap)
        self.assertIn('mmioPageSize()', hap)
        self.assertIn('getVirtualAddress() + pageOff', hap)

        audio = (root / 'package/AudioProbe.cpp').read_text(encoding='utf-8')
        self.assertIn('#include <mach/vm_param.h>', audio)
        self.assertIn('mmioPageSize()', audio)
        self.assertIn('static_cast<uintptr_t>(pageOff)', audio)

        reinsert = (root / 'drivers/QcomSdx70Baseband/commcenter/MarbleReinsert.inc').read_text(encoding='utf-8')
        self.assertIn('mr_slot_eligible(', reinsert)
        self.assertIn('mr_dms_allows_provisioning(', reinsert)

        uim_rec = (root / 'drivers/QcomSdx70Baseband/commcenter/CommCenterUimRecovery.inc').read_text(encoding='utf-8')
        self.assertIn('uint32_t flag = 1;', uim_rec)

        nas = (root / 'drivers/QcomSdx70Baseband/commcenter/MarbleNasBridge.inc').read_text(encoding='utf-8')
        self.assertIn('kNasLteSystemInfo=0x19', nas)
        self.assertIn('mnPromoteDomain(p,bytes,kNasLteSystemInfo)', nas)

        mpss = (root / 'drivers/QcomSdx70Baseband/transport/QcomSdx70Mpss.cpp').read_text(encoding='utf-8')
        self.assertIn('#include <mach/vm_param.h>', mpss)
        self.assertIn('mmioPageSize()', mpss)
        self.assertIn('getVirtualAddress() + pageOff', mpss)

        board = tomllib.loads((root / 'board.toml').read_text(encoding='utf-8'))
        self.assertEqual(board['adt']['chosen']['u32'].get('xigua-uim-reprovision'), 1)
        d93_args = board['os_overrides']['ios-18.6.2-22G100-d93ap']['payload']['kernel_args']
        self.assertIn('audio=5', d93_args)
        self.assertIn('log-audio=1', d93_args)
        boot_log = (root / 'package/BootLog.c').read_text(encoding='utf-8')
        self.assertIn('[baseband] p=%d', boot_log)
        self.assertIn('[radio] dms=%d/%d/%d', boot_log)

    def test_d93_idle_freeze_guards(self):
        import tomllib
        armcpu_patch = SCRIPTS.parent / 'patches/armcpu/0001-enforce-runaway-irq-storm-protection.patch'
        raw = armcpu_patch.read_bytes()
        self.assertNotIn(b'\r\n', raw, 'ArmCpu patch must stay LF-only')
        txt = raw.decode('utf-8')
        for needle in (
            'kSpiStormLimit = 16384',
            'kIrqDrainPanicLimit = 200000',
            'armcpu_spi_storm_count',
            'armcpu_spi_storm_id',
            'spi_storm=%llu(id=%u)',
        ):
            self.assertIn(needle, txt)
        board = tomllib.loads((SCRIPTS.parent / 'board.toml').read_text(encoding='utf-8'))
        args = board['os_overrides']['ios-18.6.2-22G100-d93ap']['payload']['kernel_args']
        self.assertIn('armcpu-psci-idle=0', args)
        self.assertIn('log-power=1', args)
        self.assertNotIn('platform-sleep=1', args)
        boot_log = (SCRIPTS.parent / 'package/BootLog.c').read_text(encoding='utf-8')
        self.assertIn('boot_reset_wdt_stats[3]', boot_log)


if __name__ == '__main__':
    unittest.main()
