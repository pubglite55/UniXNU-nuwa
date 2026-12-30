#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Build the 2 GiB FAT32 `cust` image for the nuwa dual-system layout.

Layout (all bytes from the start of the cust GPT partition, 2048 MiB):

  0x00000000 .. 0x7F000000  FAT32 volume, 4 KiB logical sectors, 2032 MiB
                            volume label NUWAESP, OEM tag MTOO4043
  0x7F000000 .. 0x80000000  trailing 16 MiB raw log area (not part of the FAT)

The FAT volume carries the complete `EFI/UniXNU` payload tree copied from the
payload image produced by the payload step, plus a visible `/diag/` directory.
UEFI's ShengBootMemoryDxe writes its NUWABOOT counter/diagnostic block into the
last block of the trailing 16 MiB raw area, so it never touches boot_b.

Validation is offline and does not access any phone.  An existing output file
is only replaced after the candidate image passed every check.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

PARTITION_BYTES = 2048 * 1024 * 1024
LOG_BYTES = 16 * 1024 * 1024
FAT_BYTES = PARTITION_BYTES - LOG_BYTES
SECTOR = 4096
SECTORS = FAT_BYTES // SECTOR
OEM = b'MTOO4043'
LABEL = 'NUWAESP'
SERIAL = '53484e47'
MIB = 1024 * 1024


def require(condition, message):
    if not condition:
        raise SystemExit(f'build-cust-image: {message}')


def run_tool(command, env=None):
    result = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode != 0:
        tail = result.stderr.decode('utf-8', errors='replace')[-2000:]
        raise SystemExit(f'build-cust-image: {" ".join(map(str, command))[:200]} failed ({result.returncode}): {tail}')
    return result.stdout


def geometry(partition_mib=2048, log_mib=16, sector=4096):
    """Return (partition_bytes, fat_bytes, sectors) for the requested geometry."""
    require(partition_mib > log_mib > 0 and sector in (512, 1024, 2048, 4096),
            'invalid cust geometry')
    partition_bytes = partition_mib * MIB
    log_bytes = log_mib * MIB
    fat_bytes = partition_bytes - log_bytes
    require(fat_bytes % sector == 0 and log_bytes >= MIB, 'cust regions must be sector aligned')
    return partition_bytes, fat_bytes, fat_bytes // sector


def parse_boot_sector(data):
    """Parse the fields the FAT32 cust volume must carry."""
    require(len(data) >= 512, 'short boot sector')
    oem = bytes(data[3:11])
    by_sector, = struct.unpack_from('<H', data, 11)
    sec_per_cluster = data[13]
    reserved, = struct.unpack_from('<H', data, 14)
    fats = data[16]
    total16, = struct.unpack_from('<H', data, 19)
    fat_size16, = struct.unpack_from('<H', data, 22)
    total32, = struct.unpack_from('<I', data, 32)
    fat_size32, = struct.unpack_from('<I', data, 36)
    root_cluster, = struct.unpack_from('<I', data, 44)
    boot_sig = data[66]
    label = bytes(data[71:82])
    fs_type = bytes(data[82:90])
    return {
        'oem': oem,
        'by_sector': by_sector,
        'sec_per_cluster': sec_per_cluster,
        'reserved': reserved,
        'fats': fats,
        'total16': total16,
        'fat_size16': fat_size16,
        'total32': total32,
        'fat_size32': fat_size32,
        'root_cluster': root_cluster,
        'boot_sig': boot_sig,
        'label': label.rstrip(b' \x00').decode('ascii', errors='replace'),
        'fs_type': fs_type.rstrip(b' \x00').decode('ascii', errors='replace'),
    }


def check_boot_sector(data, expected_sectors=SECTORS, expected_label=LABEL):
    fields = parse_boot_sector(data)
    require(fields['oem'] == OEM, f'OEM tag is {fields["oem"]!r}, expected {OEM!r}')
    require(fields['by_sector'] == SECTOR, f'logical sector size is {fields["by_sector"]}, expected {SECTOR}')
    require(fields['sec_per_cluster'] > 0 and (fields['sec_per_cluster'] & (fields['sec_per_cluster'] - 1)) == 0,
            'sectors/cluster is not a power of two')
    require(fields['reserved'] >= 1 and fields['fats'] >= 2, 'invalid reserved/FAT count')
    require(fields['fat_size16'] == 0 and fields['fat_size32'] != 0, 'volume is not FAT32')
    require(fields['total16'] == 0 and fields['total32'] == expected_sectors,
            f'FAT total sectors {fields["total32"]} != {expected_sectors}')
    require(fields['root_cluster'] >= 2, 'invalid root cluster')
    require(fields['boot_sig'] == 0x29, f'extended boot signature {fields["boot_sig"]:#x} != 0x29')
    require(fields['label'] == expected_label, f'volume label {fields["label"]!r} != {expected_label!r}')
    require('FAT32' in fields['fs_type'].upper(), f'filesystem type {fields["fs_type"]!r} is not FAT32')
    fat_sectors = fields['fats'] * fields['fat_size32']
    data_sectors = fields['total32'] - fields['reserved'] - fat_sectors
    require(data_sectors > 0, 'FAT32 data area is empty')
    clusters = data_sectors // fields['sec_per_cluster']
    require(clusters >= 65525, f'FAT32 cluster count {clusters} is below the 65525 minimum')
    fat_bytes = fat_sectors * fields['by_sector']
    used = fields['reserved'] * fields['by_sector'] + fat_bytes
    require(used <= FAT_BYTES, f'FAT structures ({used}) exceed the FAT region ({FAT_BYTES})')
    return fields


def sha256_file(path, chunk=8 * MIB):
    digest = hashlib.sha256()
    with open(path, 'rb') as handle:
        for block in iter(lambda: handle.read(chunk), b''):
            digest.update(block)
    return digest.hexdigest()


def extract_tree(payload, stage, env):
    """Extract EFI from the payload FAT image into stage, via mtools."""
    run_tool(['mcopy', '-i', str(payload), '-s', '-n', '-Q', '-m', '::/EFI', str(stage)], env=env)
    candidates = list(stage.rglob('unixnu.toml'))
    require(len(candidates) == 1, f'expected one EFI/UniXNU/unixnu.toml in payload, found {len(candidates)}')
    uni = candidates[0].parent
    root = stage / 'root'
    (root / 'EFI').mkdir(parents=True, exist_ok=True)
    if uni.parent.name.lower() == 'efi':
        shutil.copytree(uni.parent, root / 'EFI', dirs_exist_ok=True)
    else:
        shutil.copytree(uni, root / 'EFI' / 'UniXNU')
    require((root / 'EFI/UniXNU/Payloads/kernel.macho').is_file(), 'payload EFI tree lacks Payloads/kernel.macho')
    (root / 'diag').mkdir(parents=True, exist_ok=True)
    return root


def copy_in(image, root, env):
    for entry in sorted(root.iterdir()):
        run_tool(['mcopy', '-i', str(image), '-s', '-Q', '-m', str(entry), '::/'], env=env)
    probe = subprocess.run(['mdir', '-i', str(image), '::/diag'], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if probe.returncode != 0:
        run_tool(['mmd', '-i', str(image), '::/diag'], env=env)


def verify_candidate(image, payload, root, env, work):
    size = image.stat().st_size
    require(size == PARTITION_BYTES, f'image is {size} bytes, expected {PARTITION_BYTES}')
    with open(image, 'rb') as handle:
        boot = handle.read(SECTOR)
        check_boot_sector(boot)
        handle.seek(FAT_BYTES)
        remaining = LOG_BYTES
        while remaining:
            block = handle.read(min(8 * MIB, remaining))
            require(len(block) == min(8 * MIB, remaining), 'short read in trailing log area')
            require(block == bytes(len(block)), 'trailing 16 MiB raw log area is not zero')
            remaining -= len(block)
    if payload is not None and root is not None:
        out = work / 'check-file'
        for source in sorted(path for path in root.rglob('*') if path.is_file()):
            remote = '/' + source.relative_to(root).as_posix()
            out.unlink(missing_ok=True)
            run_tool(['mcopy', '-i', str(image), '-n', f'::{remote}', str(out)], env=env)
            require(out.read_bytes() == source.read_bytes(), f'{remote} differs from the payload source')
            out.unlink()
    run_tool(['mdir', '-i', str(image), '::/diag'], env=env)


def build(payload, output, partition_mib=2048, log_mib=16):
    require(payload.is_file(), f'payload image not found: {payload}')
    require(not output.exists(), f'refusing to overwrite existing output: {output}')
    for tool in ('mformat', 'mcopy', 'mmd', 'mdir'):
        require(shutil.which(tool), f'{tool} not found in PATH (install mtools)')
    partition_bytes, fat_bytes, sectors = geometry(partition_mib, log_mib)
    require(partition_bytes == PARTITION_BYTES and fat_bytes == FAT_BYTES and sectors == SECTORS,
            'cust geometry differs from the 2 GiB / 16 MiB layout UEFI expects')
    env = dict(os.environ, MTOOLS_SKIP_CHECK='1', TZ='UTC')
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.cust-', dir=output.parent) as scratch:
        work = Path(scratch)
        stage = work / 'stage'
        stage.mkdir()
        root = extract_tree(payload, stage, env)
        candidate = work / 'cust.img'
        run_tool(['mformat', '-C', '-F', '-M', str(SECTOR), '-c', '4', '-T', str(sectors),
                  '-v', LABEL, '-N', SERIAL, '-i', str(candidate), '::'], env=env)
        require(candidate.stat().st_size == fat_bytes,
                f'mformat produced {candidate.stat().st_size} bytes, expected {fat_bytes}')
        with open(candidate, 'r+b') as handle:
            handle.seek(3)
            handle.write(OEM)
        copy_in(candidate, root, env)
        with open(candidate, 'r+b') as handle:
            handle.seek(3)
            handle.write(OEM)
            handle.truncate(partition_bytes)
        verify_candidate(candidate, payload, root, env, work)
        report = {
            'image': str(output.name),
            'bytes': partition_bytes,
            'sha256': sha256_file(candidate),
            'fat_bytes': fat_bytes,
            'log_bytes': log_mib * MIB,
            'log_offset': fat_bytes,
            'sector_bytes': SECTOR,
            'fat_sectors': sectors,
            'volume_label': LABEL,
            'oem': OEM.decode('ascii'),
            'hardware_tested': False,
            'checks': ['FAT32 4 KiB BPB', 'OEM/label/tail log area', 'payload EFI file hashes', '/diag exists'],
        }
        shutil.move(str(candidate), str(output))
    output.with_suffix('.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    return report


def self_test():
    partition_bytes, fat_bytes, sectors = geometry()
    require(partition_bytes == 2048 * MIB and fat_bytes == 2032 * MIB and sectors == 520192,
            'unexpected cust geometry')
    sector = bytearray(SECTOR)
    sector[0:3] = b'\xeb\x58\x90'
    sector[3:11] = OEM
    struct.pack_into('<H', sector, 11, SECTOR)
    sector[13] = 4
    struct.pack_into('<H', sector, 14, 32)
    sector[16] = 2
    struct.pack_into('<I', sector, 32, sectors)
    struct.pack_into('<I', sector, 36, 256)
    struct.pack_into('<I', sector, 44, 2)
    sector[66] = 0x29
    sector[71:82] = LABEL.encode('ascii').ljust(11, b' ')
    sector[82:90] = b'FAT32   '
    parsed = check_boot_sector(sector)
    require(parsed['total32'] == 520192 and parsed['label'] == LABEL, 'self-test parse failed')
    bad = bytearray(sector)
    struct.pack_into('<H', bad, 11, 512)
    try:
        check_boot_sector(bad)
    except SystemExit:
        pass
    else:
        raise SystemExit('build-cust-image: self-test accepted a 512-byte logical sector image')
    sparse_fat = bytearray(sector)
    sparse_fat[13] = 16
    try:
        check_boot_sector(sparse_fat)
    except SystemExit:
        pass
    else:
        raise SystemExit('build-cust-image: self-test accepted too few FAT32 clusters')
    try:
        geometry(2048, 2048)
    except SystemExit:
        pass
    else:
        raise SystemExit('build-cust-image: self-test accepted an empty FAT region')
    print('build-cust-image self-test: OK')
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--payload', type=Path, help='payload.img from the payload step')
    parser.add_argument('--output', type=Path, help='output cust.img path')
    parser.add_argument('--self-test', action='store_true', help='run offline geometry/BPB self-test')
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not args.payload or not args.output:
        parser.error('--payload and --output are required unless --self-test is used')
    report = build(args.payload.resolve(), args.output.resolve())
    print(json.dumps(report, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
