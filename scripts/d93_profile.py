#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Validate nuwa's D93AP preflight configuration. No device, network, seed or mount operations."""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import tomllib
import zipfile

from d93_samples import MANIFEST_SHA256, verify_handoff, verify_samples

DEVICE = Path(__file__).resolve().parents[1]
D64 = 'ios-18.6.2-22G100'
D93 = D64 + '-d93ap'
D94 = 'ios-27.0.1-24A446'
PROFILE = DEVICE / 'os-profiles' / D93
CONFIG = 'nuwa_ios18_defconfig'
STORAGE = f'build-sheng-source-storage.py --policy-dir scripts/policies/{D93}'


def require(ok, message):
    if not ok:
        raise ValueError(f'D93AP: {message}')


def read_toml(path):
    with path.open('rb') as stream:
        return tomllib.load(stream)


def check_overlay(board):
    """Cheap checks run from check-board-overrides.py, without a UniXNU checkout."""
    profile = read_toml(PROFILE / 'profile.toml')
    require(board['board']['os_profile'] == D93 and not board['board'].get('example'), 'default must be D93AP')
    require(board['os_overrides'][D64]['board']['example'] is True, 'D64AP must remain reference-only')
    require(board['package']['defconfig'][D93] == board['package']['defconfig'][D64] == CONFIG,
            'both iOS 18 builds use the same 16K defconfig')
    require(board['package']['defconfig'][D94] == 'nuwa_ios27_defconfig', 'lost iOS 27')
    selected = board['os_overrides'][D93]
    require(not selected.get('board', {}).get('example'), 'D93AP must be packageable once root and ABI are pinned')
    require(profile['os']['name'] == D93 and profile['os']['xnu_version'] == '11417.140.69', 'wrong OS')
    spec = profile['ipsw']
    require((spec['version'], spec['build'], spec['product'], spec['device_class'], spec['chip_id'], spec['board_id'])
            == ('18.6.2', '22G100', 'iPhone17,1', 'd93ap', 0x8140, 12), 'wrong donor identity')
    require(profile['donor']['manifest_sha256'] == MANIFEST_SHA256 and len(spec['sha256']) == 4,
            'missing donor pins')
    root = profile.get('root', {})
    require(root.get('os_volume_uuid') == '8BDA1B7A-F665-458E-96FD-E1914AD304D2' and
            root.get('os_image_sha256') == 'd195d4bdf17db4db51cadfa62fbad05ae8039288b337ef5d3f0ed6e5e30de10b' and
            root.get('systemos_volume_uuid') == 'F6484D3D-765B-4F68-95A6-D3EBB41FC775' and
            root.get('systemos_image_sha256') == '158962670a8c1cb0e0b153dbb655aa7b5a42c76b5f7dc80d136534845fbb269c' and
            profile.get('payload', {}).get('adt', {}).get('root_match_volume_uuid') == root.get('os_volume_uuid'),
            'missing or wrong D93AP verified raw root pins')
    require(not board.get('root') and not selected.get('root'), 'raw root pins belong in profile.toml')
    fixups = selected['payload'].get('text_fixups', [])
    require(len(fixups) == 15 and
            sum(f.startswith('dyld_shared_cache_arm64e.03,') for f in fixups) == 3 and
            {'dyld_shared_cache_arm64e.01,491e708,28008052,08008052',
             'dyld_shared_cache_arm64e.01,4893094,68030037,c4000014',
             'dyld_shared_cache_arm64e.29,644a18,a808e8d20a01679e,0ad0651e1f2003d5',
             'dyld_shared_cache_arm64e.13,1d2b9b4,01c545fd,0190621e'} <= set(fixups) and
            sum(f.startswith('VirtualAudio,') for f in fixups) == 8 and
            not board['payload'].get('text_fixups'),
            'D93AP text_fixups must contain verified UIKitCore (.03), QuartzCore Medina (.01), Dynamic Island (.29/.13) and byte-guarded 22G100 VirtualAudio entries')
    require(profile['kernel']['prelink'].get('early_security_init') ==
            'com.apple.driver.AppleMobileFileIntegrity=0xfffffff0094b6abc' and
            '--allow-missing' not in profile['kernel']['prelink']['extra_args'],
            'invalid D93AP prelink early_security_init or --allow-missing')
    kernel = selected['kernel']
    require(kernel['patch_series'] == ['os:patches/xnu/series'], 'inherited D64AP patch stack')
    require(kernel['embedded_components']['ShengUfs'] == STORAGE and
            [item for item in kernel['archives'] if '--policy-dir' in item] == [STORAGE], 'storage policy mismatch')
    require(kernel['embedded_components']['QcaBluetooth'] in kernel['archives'] and
            'QcaBluetooth' in selected['components']['include'], 'inconsistent Bluetooth selection')
    args = selected['payload']['kernel_args']
    keys = [arg.partition('=')[0] for arg in args]
    require(len(set(keys)) == len(keys) and not {'baseband', 'baseband-data', 'baseband-ims'} & set(keys),
            'duplicate or unqualified kernel argument')
    require({'fb-logical-w=1206', 'fb-logical-h=2622', 'usb=2', 'gpu-owned-coherent=1', 'audio=5', 'log-audio=1'} <= set(args),
            'expected 1206x2622, normal USB, coherent GPU, and audio/haptics bring-up')
    prod = selected['adt']['product']
    require(selected['payload']['adt']['chip_id'] == '8140' and prod['u32']['artwork-device-subtype'] == 2622
            and prod['audio']['u32']['acoustic-id'] == 8016 and prod['string']['baseband-chipset'] == 'mav24'
            and selected['adt']['defaults']['u32']['aod-max-mem'] == 300, 'D64AP value in board override')
    require(board['arch']['page_size'] == 16384 and board['userdata']['lba_bytes'] == 4096 and
            board['payload']['dram_size'] == board['payload']['adt']['owned_memory_size'] == '0x200000000',
            'expected 16 KiB CPU, 4 KiB UFS and 8 GiB software DRAM')
    return profile


def check_resolved(unixnu, soc):
    """Use the real four-layer resolver, not a second implementation of TOML merge rules."""
    sys.path.insert(0, str(unixnu / 'scripts'))
    from unixnu import cli, config, patches, profiles
    from unixnu.util import Error
    require(Path(config.__file__).resolve().parent == unixnu / 'scripts/unixnu', 'unexpected resolver')
    options = ['status', '-D', str(DEVICE), '--local-module', f'soc:sm8550={soc}']
    try:
        ctx = config.Context(cli.parser().parse_args(options))
        for selector in ('ios-18', 'ios-18.6', 'ios-18.6.2', D93):
            explicit = config.Context(cli.parser().parse_args(options + ['--os', selector]))
            require(explicit.board == ctx.board and explicit.config_name == ctx.config_name,
                    f'--os {selector} differs from default; apply the current unixnu-patches')
        retired = config.Context(cli.parser().parse_args(options + ['--os', D64]))
        require(retired.example and retired.board['ipsw']['device_class'] == 'd64ap',
                'explicit D64AP must be reference-only')
        require(ctx.profile_roots['os'].resolve() == PROFILE, 'another profile shadows the device donor')
        b = ctx.board
        require(not ctx.example and b['board']['os_profile'] == D93 and ctx.config_name == CONFIG, 'wrong selection')
        require(b['payload']['dram_size'] == b['payload']['adt']['owned_memory_size'] == '0x200000000'
                and b['arch']['page_size'] == 16384 and b['userdata']['lba_bytes'] == 4096,
                'resolved memory window, CPU or UFS size changed')
        require(b['payload']['extra_entries'] == ctx.raw_board['payload']['extra_entries'], 'menu not inherited')
        require(b['root']['os_volume_uuid'] == '8BDA1B7A-F665-458E-96FD-E1914AD304D2' and
                b['payload']['adt']['root_match_volume_uuid'] == '8BDA1B7A-F665-458E-96FD-E1914AD304D2',
                'missing resolved D93AP root pin')
        require(len(b['payload'].get('text_fixups', [])) == 15 and
                'dyld_shared_cache_arm64e.01,491e708,28008052,08008052' in b['payload']['text_fixups'] and
                'dyld_shared_cache_arm64e.01,4893094,68030037,c4000014' in b['payload']['text_fixups'] and
                'dyld_shared_cache_arm64e.29,644a18,a808e8d20a01679e,0ad0651e1f2003d5' in b['payload']['text_fixups'] and
                'dyld_shared_cache_arm64e.13,1d2b9b4,01c545fd,0190621e' in b['payload']['text_fixups'] and
                b['kernel']['prelink'].get('early_security_init') ==
                'com.apple.driver.AppleMobileFileIntegrity=0xfffffff0094b6abc',
                'missing resolved D93AP UIKitCore/Medina/DynamicIsland/VirtualAudio fixups or AMFI early_security_init')
        require('camera_tool' not in b['payload']['runtime'] and
                b['payload']['runtime'].get('audio_tool') == 'scripts/build-sheng-audio-hal.py',
                'unexpected D93AP HAL selection')
        require(not {'model-number', 'regulatory-model-number', 'region-info'} & b['adt']['root']['string'].keys(),
                'old retail fields survived')
        fragments = [profiles.resolve_path(ctx, part) for part in b['kernel']['config_fragments']]
        fragments.append(DEVICE / 'configs' / ctx.config_name)
        cfg = config.parse_config('\n'.join(path.read_text(encoding='utf8') for path in fragments))
        require(cfg['XNU_ARM64_16K_PAGES'] and not cfg['XNU_NATIVE_CS_HASH_CACHE'], 'wrong effective page options')
        plan = patches.plan(ctx, {})
        require(any(p.name == 'nuwa-32k-kernel-stack.patch' for p in plan) and
                all('d64' not in p.name.lower() for p in plan), 'unexpected D93AP patch selection')
        require(len(plan) == 138, 'unexpected D93AP runtime patch count')
        return b, len(plan)
    except Error as exc:
        raise ValueError(str(exc)) from exc


def verify_ipsw(path, profile):
    """Check the complete public restore archive before comparing its members."""
    donor = profile['donor']
    require(path.is_file() and not path.is_symlink() and path.stat().st_size == donor['ipsw_bytes'],
            'wrong restore file type or size')
    with path.open('rb') as stream:
        digest = hashlib.file_digest(stream, 'sha256').hexdigest()
        require(digest == donor['ipsw_sha256'], 'whole IPSW SHA-256 mismatch')
        with zipfile.ZipFile(stream) as archive:
            manifest = archive.read('BuildManifest.plist')
            require(hashlib.sha256(manifest).hexdigest() == MANIFEST_SHA256, 'wrong IPSW manifest')
            members = {}
            for name in donor['manifest_digests']:
                with archive.open(name) as member:
                    members[name] = hashlib.file_digest(member, 'sha256').hexdigest()
    return {'sha256': digest, 'member_sha256': members}


def verify_archives(directory, profile, ipsw):
    """Compare both encrypted copies with the exact members of a validated IPSW, never raw APFS."""
    expected = ipsw['member_sha256']
    require(set(expected) == set(profile['donor']['manifest_digests']) ==
            {'043-19259-102.dmg.aea', '043-19349-102.dmg.aea'}, 'wrong archive set')
    sizes = {}
    for name, digest in expected.items():
        path = directory / name
        require(path.is_file() and not path.is_symlink(), f'missing regular file: {name}')
        with path.open('rb') as stream:
            require(hashlib.file_digest(stream, 'sha256').hexdigest() == digest, f'IPSW member SHA-256 mismatch: {name}')
        sizes[name] = path.stat().st_size
    return sizes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--unixnu', type=Path, required=True, help='patched UniXNU checkout')
    parser.add_argument('--soc', type=Path, required=True, help='local pinned SM8550 SoC checkout')
    parser.add_argument('--dtb', type=Path, help='compiled nuwa hardware.dtb, not a firmware or Android DTB')
    parser.add_argument('--samples', type=Path, help='flat BuildManifest.plist and four original IM4P files')
    parser.add_argument('--ipsw', type=Path, help='complete local D93AP 22G100 restore ZIP')
    parser.add_argument('--archives', type=Path, help='two local stock AEA members to compare with --ipsw')
    args = parser.parse_args()
    if args.archives and not args.ipsw:
        parser.error('--archives requires --ipsw; manifest Digest fields are not full archive hashes')
    try:
        profile = check_overlay(read_toml(DEVICE / 'board.toml'))
        board, count = check_resolved(args.unixnu.resolve(), args.soc.resolve())
        report = dict(profile=D93, product=board['ipsw']['product'], device_class=board['ipsw']['device_class'],
                      requested_cpu_page=board['arch']['page_size'], ufs_lba=board['userdata']['lba_bytes'],
                      preflight_only=True, patch_count=count, donor_samples=None, stock_archive_bytes=None,
                      root_verified=False, prelink_verified=False, hardware_verified=False, flash_ready=False)
        if args.samples:
            report['donor_samples'] = verify_samples(args.samples, board, args.unixnu.resolve(), DEVICE)
        if args.dtb:
            report['adt_roundtrip'] = verify_handoff(args.dtb, board, DEVICE)
        if args.ipsw:
            report['ipsw'] = verify_ipsw(args.ipsw, profile)
        if args.archives:
            report['stock_archive_bytes'] = verify_archives(args.archives, profile, report['ipsw'])
    except (OSError, ValueError, KeyError, ImportError, zipfile.BadZipFile) as exc:
        parser.error(str(exc))
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
