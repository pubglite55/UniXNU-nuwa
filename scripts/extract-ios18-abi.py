#!/usr/bin/env python3
"""Extract iOS 18 IPSW binary truths (AEA/UUID/VerifiedRoot/KernelCache/ADT/QuartzCore) on macOS."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
from pathlib import Path

PROFILES = {
    'iPhone14,3-22G100': {
        'os_profile': 'ios-18.6.2-22G100',
        'url': 'https://updates.cdn-apple.com/2025SummerFCS/fullrestores/093-21153/ED308811-5B2F-4A08-A50A-CCA10C7C9A8C/iPhone14,3_18.6.2_22G100_Restore.ipsw',
        'product': 'iPhone14,3',
        'version': '18.6.2',
        'build': '22G100',
        'device_class': 'd64ap',
        'chip_id': 0x8110,
        'board_id': 0x0E,
    },
    'iPhone11,6-22H384': {
        'os_profile': 'ios-18.7.11-22H384',
        'url': 'https://updates.cdn-apple.com/2026WinterFCS/81ee8c78-5e14-4c22-ba1b-27c9270911b6/iPhone11,2,iPhone11,4,iPhone11,6_18.7.11_22H384_Restore.ipsw',
        'product': 'iPhone11,6',
        'version': '18.7.11',
        'build': '22H384',
        'device_class': 'd331pap',
        'chip_id': 0x8020,
        'board_id': 0x0A,
    },
}

EXPECTED_ROOTS = [
    'com.apple.AppleFSCompression.AppleFSCompressionTypeZlib',
    'com.apple.driver.AppleARMPlatform',
    'com.apple.driver.AppleARMWatchdogTimer',
    'com.apple.driver.AppleAudioClockLibs',
    'com.apple.driver.AppleEffaceableStorage',
    'com.apple.driver.AppleIISController',
    'com.apple.driver.AppleM2ScalerCSCDriver',
    'com.apple.driver.AppleMobileFileIntegrity',
    'com.apple.driver.ApplePMGR',
    'com.apple.driver.IODARTFamily',
    'com.apple.filesystems.apfs',
    'com.apple.iokit.CoreAnalyticsFamily',
    'com.apple.iokit.IOAVFamily',
    'com.apple.iokit.IOAudio2Family',
    'com.apple.iokit.IOCECFamily',
    'com.apple.iokit.IOCryptoAcceleratorFamily',
    'com.apple.iokit.IOGPUFamily',
    'com.apple.iokit.IOHDCPFamily',
    'com.apple.iokit.IOMobileGraphicsFamily',
    'com.apple.iokit.IOReportFamily',
    'com.apple.iokit.IOSlowAdaptiveClockingFamily',
    'com.apple.iokit.IOStorageFamily',
    'com.apple.iokit.IOSurface',
    'com.apple.kec.Libm',
    'com.apple.kec.corecrypto',
    'com.apple.kec.pthread',
    'com.apple.kext.AppleMatch',
    'com.apple.kext.CoreTrust',
    'com.apple.security.AppleImage4',
    'com.apple.security.sandbox',
    'com.apple.iokit.IOHIDFamily',
    'com.apple.iokit.IOHIDEventDriver',
]


def log(msg: str) -> None:
    print(f'[extract-ios18] {msg}', flush=True)


def run_cmd(cmd: list[str], *, check: bool = True) -> subprocess.CompletedProcess:
    cmd = [str(c) for c in cmd]
    log('+ ' + ' '.join(cmd))
    return subprocess.run(cmd, capture_output=True, text=True, check=check)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as f:
        for chunk in iter(lambda: f.read(4 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


class MiniCtx:
    def __init__(self, board: dict, out_root: Path):
        self.board = board
        self.out_root = out_root

    def option_text(self, _name: str, env_name: str | None = None) -> str | None:
        return os.environ.get(env_name) if env_name else None


def parse_adt(data: bytes, offset: int = 0) -> tuple[dict, int]:
    n_props, n_children = struct.unpack_from('<II', data, offset)
    pos = offset + 8
    props = {}
    children = []
    for _ in range(n_props):
        raw_name, size = struct.unpack_from('<32sI', data, pos)
        pos += 36
        size &= 0x7fffffff
        name = raw_name.split(b'\0', 1)[0].decode('utf-8', 'replace')
        val = data[pos:pos + size]
        pos += (size + 3) & ~3
        props[name] = val
    for _ in range(n_children):
        child, pos = parse_adt(data, pos)
        children.append(child)
    return {'props': props, 'children': children}, pos


def decode_adt_payload(payload: bytes) -> bytes:
    if payload[:3] != b'bvx':
        return payload
    with tempfile.TemporaryDirectory(prefix='adt-lzfse-') as tmp:
        src_p = Path(tmp) / 'dt.lzfse'
        dst_p = Path(tmp) / 'dt.raw'
        src_p.write_bytes(payload)
        subprocess.run(['/usr/bin/compression_tool', '-decode', '-a', 'lzfse', '-i', str(src_p), '-o', str(dst_p)],
                       check=True, capture_output=True, text=True)
        return dst_p.read_bytes()


def decode_adt_value(name: str, raw: bytes) -> dict:
    info: dict = {'len': len(raw), 'hex': raw.hex()}
    if len(raw) == 4:
        info['u32'] = struct.unpack('<I', raw)[0]
    elif len(raw) == 8:
        info['u64'] = struct.unpack('<Q', raw)[0]
    if raw and raw.endswith(b'\0') and all(32 <= b < 127 or b == 0 for b in raw):
        parts = [p.decode('ascii') for p in raw.rstrip(b'\0').split(b'\0')]
        info['str'] = parts[0] if len(parts) == 1 else parts
    return info


def adt_node_by_path(root: dict, path: list[str]) -> dict | None:
    cur = root
    for seg in path:
        nxt = None
        for ch in cur['children']:
            nm = ch['props'].get('name', b'').rstrip(b'\0').decode('utf-8', 'replace')
            if nm == seg:
                nxt = ch
                break
        if nxt is None:
            return None
        cur = nxt
    return cur


def inspect_apfs_image(dmg_path: Path, work: Path, window_name: str, ud_mod) -> dict:
    info = {'dmg_path': str(dmg_path), 'dmg_size': dmg_path.stat().st_size, 'dmg_sha256': sha256_file(dmg_path)}
    hdr = dmg_path.open('rb').read(64)
    is_raw_apfs = len(hdr) >= 36 and hdr[32:36] == b'NXSB'
    info['is_raw_apfs'] = is_raw_apfs

    dev = ud_mod.attach(dmg_path)
    try:
        apfs_res = subprocess.run(['diskutil', 'apfs', 'list', '-plist', dev], capture_output=True)
        if apfs_res.returncode != 0:
            apfs_res = subprocess.run(['diskutil', 'apfs', 'list', '-plist'], capture_output=True, check=True)
        plist = plistlib.loads(apfs_res.stdout)
        volumes = []
        dev_base = dev.replace('/dev/', '')
        for c in plist.get('Containers', []):
            stores = ' '.join(str(s.get('DeviceIdentifier', '')) for s in c.get('PhysicalStores', []))
            cref = c.get('ContainerReference', '')
            if dev_base in stores or dev_base in cref or len(plist.get('Containers', [])) == 1:
                for v in c.get('Volumes', []):
                    volumes.append({
                        'name': v.get('Name'),
                        'uuid': v.get('APFSVolumeUUID'),
                        'roles': v.get('Roles', []),
                        'device': v.get('DeviceIdentifier'),
                    })
        info['volumes'] = volumes
    finally:
        subprocess.run(['hdiutil', 'detach', dev], capture_output=True)

    if is_raw_apfs:
        raw_path = dmg_path
    else:
        raw_path = work / f'{window_name}.raw.dmg'
        total = ud_mod.image_size(dmg_path)
        log(f'Converting {dmg_path.name} ({total} bytes) to raw APFS image...')
        with raw_path.open('wb') as out_f:
            for chunk in ud_mod.disk_blocks(dmg_path, total):
                out_f.write(chunk)
        info['raw_sha256'] = sha256_file(raw_path)
        info['raw_size'] = raw_path.stat().st_size
    info['raw_path'] = str(raw_path)
    if 'raw_sha256' not in info:
        info['raw_sha256'] = info['dmg_sha256']
        info['raw_size'] = info['dmg_size']
    return info


def decode_adrp_add_targets(img, seg_va: int, seg_bytes: bytes) -> dict[int, list[tuple[int, str]]]:
    """Find `adrp xD, page; add xD, xD, #off` (where D==base or any reg pair) pointing to ASCII cstrings."""
    # Track last adrp per register in straight-line windows.
    last_adrp: dict[int, tuple[int, int]] = {}
    hits: dict[int, list[tuple[int, str]]] = {}
    for off in range(0, len(seg_bytes), 4):
        insn = struct.unpack_from('<I', seg_bytes, off)[0]
        pc = seg_va + off
        # ADRP: op=1 (bit31), 10000 at bits[28:24]
        if (insn & 0x9f000000) == 0x90000000:
            rd = insn & 0x1f
            imm = (((insn >> 5) & 0x7ffff) << 2) | ((insn >> 29) & 3)
            if imm & (1 << 20):
                imm -= 1 << 21
            last_adrp[rd] = (pc, (pc & ~0xfff) + (imm << 12))
            continue
        # ADD (immediate 64-bit): 0x91000000 mask 0xffc00000 (shift 0 or 12)
        if (insn & 0xff800000) == 0x91000000:
            rd = insn & 0x1f
            rn = (insn >> 5) & 0x1f
            shift = (insn >> 22) & 1
            imm12 = ((insn >> 10) & 0xfff) << (12 if shift else 0)
            if rn in last_adrp and pc - last_adrp[rn][0] <= 64:
                target = last_adrp[rn][1] + imm12
                try:
                    s = img.cstring(target)
                except Exception:
                    s = None
                if s:
                    hits.setdefault(pc, []).append((target, s))
                if rd == rn:
                    last_adrp.pop(rn, None)
            continue
        # Clear clobbered register if branch or non-matching write
        if (insn & 0x7c000000) == 0x14000000 or insn == 0xd65f03c0:
            last_adrp.clear()
    return hits


def find_vtables(kc_bytes: bytes, img, kext_img, fixups: dict, text_ranges: list[tuple[int, int]]) -> list[dict]:
    """Locate C++ vtables in a kext's __DATA_CONST / __AUTH_CONST using chained fixups + 16B zero prefix."""
    def in_exec(va: int) -> bool:
        return any(lo <= va < hi for lo, hi in text_ranges)

    vtables = []
    for seg in kext_img.segments:
        if seg['name'] not in ('__DATA_CONST', '__AUTH_CONST', '__DATA'):
            continue
        base_va, size = seg['va'], seg['filesize']
        pos = 0
        while pos + 32 <= size:
            va = base_va + pos
            # Check 16-byte RTTI/offset-to-top header = 0 at vptr-16 (when not in fixups)
            if all(va + 8 * k not in fixups for k in range(2)):
                hdr = img.read(va, 16)
                if hdr == b'\x00' * 16:
                    vptr = va + 16
                    slots = []
                    k = 0
                    while vptr + 8 * k < base_va + size:
                        fp = fixups.get(vptr + 8 * k)
                        if not fp or fp[1:3] != (1, 0) or not in_exec(fp[0]):
                            break
                        slots.append([hex(fp[0]), hex(fp[3])])
                        k += 1
                    if k >= 10:
                        vtables.append({
                            'vtable_start': hex(va),
                            'vptr': hex(vptr),
                            'segment': seg['name'],
                            'slot_count': k,
                            'slot0': slots[0],
                            'slot7_getMetaClass': slots[7],
                            'slots': slots,
                        })
                        pos += 16 + k * 8
                        continue
            pos += 8
    return vtables


def trace_get_metaclass_body(img, va: int) -> int | None:
    """Decode simple getMetaClass: adrp x0, page; add x0, x0, #off; ret -> metaClass VA."""
    try:
        insns = struct.unpack('<3I', img.read(va, 12))
    except Exception:
        return None
    a, b, c = insns
    if (a & 0x9f00001f) == 0x90000000 and (b & 0xffc003ff) == 0x91000000 and c == 0xd65f03c0:
        imm = (((a >> 5) & 0x7ffff) << 2) | ((a >> 29) & 3)
        if imm & (1 << 20):
            imm -= 1 << 21
        page = (va & ~0xfff) + (imm << 12)
        off = ((b >> 10) & 0xfff) << (12 if ((b >> 22) & 1) else 0)
        return page + off
    return None


def inspect_kernelcache(kc_path: Path, out_dir: Path, kc_image_mod) -> dict:
    kc_bytes = kc_path.read_bytes()
    kc_sha = sha256_file(kc_path)
    top = kc_image_mod.Image(kc_bytes)
    fixups = top.fixups()

    entries_list = sorted(top.entries.keys())
    roots_check = {r: (r in top.entries) for r in EXPECTED_ROOTS}

    interesting = [
        'com.apple.kernel',
        'com.apple.driver.AppleMobileFileIntegrity',
        'com.apple.iokit.IOMobileGraphicsFamily',
        'com.apple.iokit.IOGPUFamily',
        'com.apple.iokit.IOHIDFamily',
        'com.apple.iokit.IOSurface',
    ]
    kexts_info = {}
    classes_report = {}

    for bid in interesting:
        if bid not in top.entries:
            kexts_info[bid] = {'present': False}
            continue
        va, fileoff = top.entries[bid]
        kimg = kc_image_mod.Image(kc_bytes, fileoff)
        segs = [{'name': s['name'], 'va': hex(s['va']), 'size': hex(s['size']), 'fileoff': hex(s['fileoff'])}
                for s in kimg.segments]
        kexts_info[bid] = {'present': True, 'entry_va': hex(va), 'fileoff': hex(fileoff), 'segments': segs}

        if bid == 'com.apple.kernel':
            continue

        exec_ranges = [(s['va'], s['va'] + s['filesize']) for s in kimg.segments
                       if s['name'] in ('__TEXT_EXEC', '__TEXT') and s['filesize'] > 0]
        # Scan cstring references to target class names
        target_strings = ('IOMobileFramebufferLegacy', 'IOMFBDisplay', 'IOHIDDevice',
                          'IOAcceleratorES', 'IOSurface', 'AMFI', 'initializeAppleMobileFileIntegrity')
        str_refs = []
        for s in kimg.segments:
            if s['name'] == '__TEXT_EXEC' and s['filesize'] > 0:
                code = kimg.read(s['va'], s['filesize'])
                hits = decode_adrp_add_targets(top, s['va'], code)
                for pc, pairs in hits.items():
                    for tva, stxt in pairs:
                        if any(k in stxt for k in target_strings):
                            str_refs.append({'pc': hex(pc), 'target': hex(tva), 'string': stxt})

        # Extract __mod_init_func entries if present
        mod_inits = []
        for sec in kimg.sections:
            if sec['name'] == '__mod_init_func':
                for off in range(0, sec['size'], 8):
                    fp = fixups.get(sec['va'] + off)
                    mod_inits.append(hex(fp[0]) if fp else hex(struct.unpack('<Q', kimg.read(sec['va'] + off, 8))[0]))

        vtables = find_vtables(kc_bytes, top, kimg, fixups, exec_ranges)
        compact_vtables = []
        for vt in vtables:
            gmc_va = int(vt['slot7_getMetaClass'][0], 16)
            meta_va = trace_get_metaclass_body(top, gmc_va)
            vt_entry = {
                'vtable_start': vt['vtable_start'],
                'vptr': vt['vptr'],
                'segment': vt['segment'],
                'slot_count': vt['slot_count'],
                'slot0': vt['slot0'],
                'slot7_getMetaClass': vt['slot7_getMetaClass'],
                'metaclass_candidate': hex(meta_va) if meta_va else None,
            }
            # Include full slots for candidate matching vtables (IOHIDDevice ~170..230, IOAcceleratorES 168, Legacy ~320..420)
            if 160 <= vt['slot_count'] <= 450:
                vt_entry['slots'] = vt['slots']
            compact_vtables.append(vt_entry)

        classes_report[bid] = {
            'string_refs': str_refs[:200],
            'mod_init_func': mod_inits,
            'vtables': compact_vtables,
        }

    kc_summary = {
        'kernelcache_sha256': kc_sha,
        'entry_count': len(entries_list),
        'roots_check': roots_check,
        'missing_roots': [r for r, ok in roots_check.items() if not ok],
        'entries': entries_list,
        'kexts': kexts_info,
    }
    (out_dir / 'kernelcache-summary.json').write_text(json.dumps(kc_summary, indent=2) + '\n')
    (out_dir / 'kernelcache-classes.json').write_text(json.dumps(classes_report, indent=2) + '\n')
    return kc_summary


def inspect_quartzcore(mount_points: list[Path], out_dir: Path) -> dict:
    dsc_candidates = []
    for mp in mount_points:
        for rel in (
            'System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e',
            'System/Cryptexes/OS/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e',
        ):
            p = mp / rel
            if p.is_file():
                dsc_candidates.append(p)
    result: dict = {'found': [str(p) for p in dsc_candidates]}
    if not dsc_candidates:
        return result

    dsc = dsc_candidates[0]
    hdr = dsc.open('rb').read(0x70)
    magic = hdr[:16].split(b'\0', 1)[0].decode('ascii', 'replace')
    dsc_uuid = hdr[0x58:0x68]
    result['primary_dsc'] = str(dsc)
    result['magic'] = magic
    result['uuid_hex'] = dsc_uuid.hex()
    result['uuid_str'] = str(uuid.UUID(bytes=dsc_uuid)).upper()
    result['uuid_c_array'] = '{' + ', '.join(f'0x{b:02x}' for b in dsc_uuid) + '}'

    ipsw_bin = shutil.which('ipsw')
    if ipsw_bin:
        cmds = {
            'CARenderServerStart': [ipsw_bin, 'dyld', 'symaddr', str(dsc), 'CARenderServerStart'],
            'ca_debug_options': [ipsw_bin, 'dyld', 'symaddr', str(dsc), '_ca_debug_options'],
            'QuartzCore_macho': [ipsw_bin, 'dyld', 'macho', str(dsc), 'QuartzCore'],
            'QuartzCore_str_virtualized': [ipsw_bin, 'dyld', 'str', str(dsc), '--image', 'QuartzCore', 'virtualized'],
            'QuartzCore_disass_fb_fmt': [ipsw_bin, 'dyld', 'disass', str(dsc), '--image', 'QuartzCore',
                                         '--symbol', 'IOMFBDisplay::framebuffer_pixel_format'],
        }
        outputs = {}
        for key, cmd in cmds.items():
            proc = run_cmd(cmd, check=False)
            outputs[key] = {'rc': proc.returncode, 'stdout': proc.stdout[:16000], 'stderr': proc.stderr[:2000]}
        if all(outputs[k]['rc'] != 0 for k in ('QuartzCore_macho', 'CARenderServerStart')):
            for help_key, help_cmd in (('dyld_info_help', [ipsw_bin, 'dyld', 'info', '--help']),
                                       ('dyld_macho_help', [ipsw_bin, 'dyld', 'macho', '--help'])):
                proc = run_cmd(help_cmd, check=False)
                outputs[help_key] = {'rc': proc.returncode, 'stdout': proc.stdout[:4000], 'stderr': proc.stderr[:1000]}
        result['ipsw_dyld'] = outputs
        (out_dir / 'quartzcore-disass.txt').write_text(
            '\n'.join(f'=== {k} (rc={v["rc"]}) ===\n{v["stdout"]}\n{v["stderr"]}' for k, v in outputs.items())
        )
    (out_dir / 'quartzcore-sites.json').write_text(json.dumps(result, indent=2) + '\n')
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--profile', choices=sorted(PROFILES.keys()), default='iPhone14,3-22G100')
    parser.add_argument('--unixnu', type=Path, required=True, help='Path to checked-out UniXNU tree')
    parser.add_argument('--out', type=Path, required=True, help='Output directory for extracted metadata/policies')
    args = parser.parse_args()

    prof = PROFILES[args.profile]
    unixnu = args.unixnu.resolve()
    out_dir = args.out.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    sys.path.insert(0, str(unixnu / 'scripts'))
    sys.path.insert(0, str(unixnu / 'kits/XnuPrelink'))
    import unixnu.ipsw as ipsw_mod
    import unixnu.userdata as ud_mod
    import kc_image as kc_image_mod

    board = {
        'ipsw': {k: prof[k] for k in ('url', 'product', 'version', 'build', 'device_class', 'chip_id', 'board_id')},
        'kernel': {'prelink': {}},
        'userdata': {'windows': [{'name': 'OS', 'component': 'OS'},
                                 {'name': 'SystemOS', 'component': 'Cryptex1,SystemOS', 'optional': True}]},
        'root': {},
    }
    work_root = unixnu / 'out'
    ctx = MiniCtx(board, work_root)
    summary: dict = {'profile': args.profile, 'os_profile': prof['os_profile'], 'gates': {}}

    src = ipsw_mod.Ipsw(ctx)

    try:
        # Gate C: DeviceTree ADT (non-fatal)
        try:
            dt_path = src.extract('DeviceTree')
            dt_payload = decode_adt_payload(ipsw_mod.im4p_payload(dt_path.read_bytes()))
            adt_tree, _ = parse_adt(dt_payload)
            adt_dump = {}
            for label, node_path in (('root', []), ('chosen', ['chosen']), ('product', ['product'])):
                node = adt_node_by_path(adt_tree, node_path)
                adt_dump[label] = {k: decode_adt_value(k, v) for k, v in sorted(node['props'].items())} if node else None
            (out_dir / 'devicetree-adt.json').write_text(json.dumps(adt_dump, indent=2) + '\n')
            summary['gates']['devicetree'] = {'ok': adt_dump['product'] is not None, 'dt_sha256': sha256_file(dt_path)}
        except Exception as exc:
            summary['gates']['devicetree'] = {'ok': False, 'error': str(exc)}
            log(f'WARNING: Gate C devicetree failed: {exc}')

        # TrustCaches
        tc_info = {}
        for comp in ('StaticTrustCache', 'Cryptex1,SystemTrustCache'):
            try:
                p = src.extract(comp)
                tc_info[comp] = {'member': src.member(comp), 'sha256': sha256_file(p), 'size': p.stat().st_size}
            except Exception as exc:
                tc_info[comp] = {'error': str(exc)}
        summary['trustcaches'] = tc_info

        # Gate B: KernelCache MH_FILESET
        kc_path = ipsw_mod.kernelcache(ctx, src)
        kc_sum = inspect_kernelcache(kc_path, out_dir, kc_image_mod)
        summary['gates']['kernelcache'] = {
            'ok': True,
            'sha256': kc_sum['kernelcache_sha256'],
            'entry_count': kc_sum['entry_count'],
            'missing_roots': kc_sum['missing_roots'],
        }

        # Gate A: AEA Decryption + APFS Volume UUIDs + VerifiedRoot Policies
        raw_dir = work_root / 'raw-images'
        raw_dir.mkdir(parents=True, exist_ok=True)
        os_dmg = src.disk_image('OS')
        for aea_f in src.cache.glob('*.aea'):
            log(f'Removing decrypted AEA archive {aea_f.name} to free disk space')
            aea_f.unlink(missing_ok=True)
        sysos_dmg = src.disk_image('Cryptex1,SystemOS')
        for aea_f in src.cache.glob('*.aea'):
            log(f'Removing decrypted AEA archive {aea_f.name} to free disk space')
            aea_f.unlink(missing_ok=True)
        os_info = inspect_apfs_image(os_dmg, raw_dir, 'OS', ud_mod)
        sysos_info = inspect_apfs_image(sysos_dmg, raw_dir, 'SystemOS', ud_mod)

        os_uuid = next((v['uuid'] for v in os_info['volumes'] if v.get('uuid')), None)
        sysos_uuid = next((v['uuid'] for v in sysos_info['volumes'] if v.get('uuid')), None)
        if not os_uuid or not sysos_uuid:
            raise RuntimeError(f'Missing APFS Volume UUID: OS={os_info["volumes"]} SystemOS={sysos_info["volumes"]}')

        pol_dir = out_dir / 'policies' / prof['os_profile']
        run_cmd([
            sys.executable, str(unixnu / 'scripts/make-root-policies.py'),
            '--tree', str(unixnu),
            '--output', str(pol_dir),
            '--window', f'OS={os_info["raw_path"]}:{os_uuid}',
            '--window', f'SystemOS={sysos_info["raw_path"]}:{sysos_uuid}',
        ])
        summary['gates']['aea_and_policies'] = {
            'ok': True,
            'os_volume_uuid': os_uuid,
            'os_image_sha256': os_info['raw_sha256'],
            'os_info': os_info,
            'systemos_volume_uuid': sysos_uuid,
            'systemos_image_sha256': sysos_info['raw_sha256'],
            'systemos_info': sysos_info,
        }

        # Gate D: Mount SystemOS & OS read-only to locate dyld_shared_cache_arm64e and inspect QuartzCore (non-fatal)
        try:
            with tempfile.TemporaryDirectory(prefix='ios18-mnt-') as tmp:
                tmp_p = Path(tmp)
                mounts = []
                try:
                    for tag, dmg in (('sysos', sysos_dmg), ('os', os_dmg)):
                        mp = tmp_p / tag
                        mp.mkdir()
                        res = subprocess.run(['hdiutil', 'attach', '-readonly', '-nobrowse', '-noverify', '-mountpoint', str(mp), str(dmg)],
                                             capture_output=True, text=True)
                        if res.returncode == 0:
                            mounts.append(mp)
                    qc_res = inspect_quartzcore(mounts, out_dir)
                    summary['gates']['quartzcore'] = {'ok': bool(qc_res.get('primary_dsc')), 'uuid': qc_res.get('uuid_str')}
                finally:
                    for mp in mounts:
                        subprocess.run(['hdiutil', 'detach', str(mp)], capture_output=True)
        except Exception as exc:
            summary['gates']['quartzcore'] = {'ok': False, 'error': str(exc)}
            log(f'WARNING: Gate D quartzcore failed: {exc}')
    except Exception as exc:
        summary['error'] = str(exc)
        (out_dir / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
        raise

    (out_dir / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    log('DONE: wrote summary.json')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
