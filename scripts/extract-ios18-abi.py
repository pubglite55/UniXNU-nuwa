#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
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
import tomllib
import urllib.request
import uuid
from pathlib import Path

DEFAULT_PROFILE = 'iPhone17,1-22G100'
PROFILES = {
    DEFAULT_PROFILE: {'os_profile': 'ios-18.6.2-22G100-d93ap'},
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

LEGACY_ROOTS = [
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


def extraction_context(profile: str, unixnu: Path) -> MiniCtx:
    spec = PROFILES[profile]
    name = spec['os_profile']
    if profile == DEFAULT_PROFILE:
        # Unlike the historical profiles, D93AP has device-owned hashes and roots.
        path = Path(__file__).resolve().parents[1] / 'os-profiles' / name / 'profile.toml'
        with path.open('rb') as stream:
            donor = tomllib.load(stream)
        ipsw = donor['ipsw']
        prelink = donor['kernel']['prelink']
        if (donor['os']['name'], ipsw['product'], ipsw['build'], ipsw['device_class'],
                ipsw['chip_id'], ipsw['board_id']) != (name, 'iPhone17,1', '22G100', 'd93ap', 0x8140, 12):
            raise ValueError('D93AP extraction profile mismatch')
        if not prelink.get('kernelcache_sha256') or not prelink.get('roots'):
            raise ValueError('missing D93AP kernelcache pin or roots')
    else:
        ipsw = {k: v for k, v in spec.items() if k != 'os_profile'}
        prelink = {'roots': LEGACY_ROOTS}
    board = {
        'ipsw': ipsw, 'kernel': {'prelink': prelink},
        'userdata': {'windows': [{'name': 'OS', 'component': 'OS'},
                                 {'name': 'SystemOS', 'component': 'Cryptex1,SystemOS', 'optional': True}]},
        'root': {},
    }
    # Upstream caches by build only. D64AP and D93AP both use 22G100.
    return MiniCtx(board, unixnu / 'out' / name)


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
        raw_path = work / f'{window_name}.raw.dmg'
        if dmg_path.resolve() != raw_path.resolve():
            shutil.move(str(dmg_path), str(raw_path))
    else:
        raw_path = work / f'{window_name}.raw.dmg'
        total = ud_mod.image_size(dmg_path)
        log(f'Converting {dmg_path.name} ({total} bytes) to raw APFS image...')
        with raw_path.open('wb') as out_f:
            for chunk in ud_mod.disk_blocks(dmg_path, total):
                out_f.write(chunk)
        info['raw_sha256'] = sha256_file(raw_path)
        info['raw_size'] = raw_path.stat().st_size
        dmg_path.unlink(missing_ok=True)
    info['raw_path'] = str(raw_path)
    if 'raw_sha256' not in info:
        info['raw_sha256'] = info['dmg_sha256']
        info['raw_size'] = info['dmg_size']
    return info


def capture_d93_root(raw_dir: Path, out_dir: Path, os_info: dict, sysos_info: dict, ud_mod) -> dict:
    """Attach both raw APFS images read-only together, emit capture.json + apfs-list.plist, and run check-d93-root.py."""
    os_raw = Path(os_info['raw_path'])
    sysos_raw = Path(sysos_info['raw_path'])
    members = {'OS': '043-19259-102.dmg.aea', 'SystemOS': '043-19349-102.dmg.aea'}
    manifest_sha256 = 'f757c62b79b1440bdbccfbe2f2af616638b3b9e9483320da1baf2cc4324994f8'

    def nxsb_uuid(path: Path) -> str:
        hdr = path.open('rb').read(4096)
        if len(hdr) < 88 or hdr[32:36] != b'NXSB':
            raise RuntimeError(f'{path.name}: expected NXSB at offset 32')
        return str(uuid.UUID(bytes=hdr[72:88])).upper()

    want_cuuid = {'OS': nxsb_uuid(os_raw), 'SystemOS': nxsb_uuid(sysos_raw)}
    attached = []
    try:
        for path in (os_raw, sysos_raw):
            attached.append(ud_mod.attach(path))
        apfs_plist_bytes = subprocess.run(
            ['diskutil', 'apfs', 'list', '-plist'],
            capture_output=True, check=True,
        ).stdout
    finally:
        for dev in reversed(attached):
            subprocess.run(['hdiutil', 'detach', dev], capture_output=True)

    plist_path = raw_dir / 'apfs-list.plist'
    plist_path.write_bytes(apfs_plist_bytes)
    (out_dir / 'apfs-list.plist').write_bytes(apfs_plist_bytes)
    parsed = plistlib.loads(apfs_plist_bytes)
    containers = parsed.get('Containers', [])

    windows_cap = {}
    for name, info in (('OS', os_info), ('SystemOS', sysos_info)):
        cuuid = want_cuuid[name]
        matches = [c for c in containers if str(c.get('APFSContainerUUID', '')).upper() == cuuid]
        if len(matches) != 1:
            raise RuntimeError(f'{name}: expected 1 APFS container for {cuuid}, found {len(matches)}')
        c = matches[0]
        stores = c.get('PhysicalStores', [])
        if len(stores) != 1:
            raise RuntimeError(f'{name}: expected 1 physical store, found {len(stores)}')
        vols = [v for v in c.get('Volumes', []) if v.get('Roles', []) in ([], ['System'])]
        if not vols:
            raise RuntimeError(f'{name}: no System or role-less volume in container {cuuid}: {c.get("Volumes")}')
        chosen = next((v for v in vols if v.get('Roles') == ['System']), vols[0])
        windows_cap[name] = {
            'member': members[name],
            'store': stores[0]['DeviceIdentifier'],
            'volume': chosen['DeviceIdentifier'],
            'image_sha256': info['raw_sha256'],
        }

    capture_doc = {
        'manifest_sha256': manifest_sha256,
        'read_only': True,
        'apfs_list_sha256': hashlib.sha256(apfs_plist_bytes).hexdigest(),
        'windows': windows_cap,
    }
    cap_text = json.dumps(capture_doc, indent=2) + '\n'
    (raw_dir / 'capture.json').write_text(cap_text, encoding='utf-8')
    (out_dir / 'capture.json').write_text(cap_text, encoding='utf-8')

    checker = Path(__file__).resolve().with_name('check-d93-root.py')
    proc = run_cmd([sys.executable, '-B', str(checker), str(raw_dir)], check=True)
    (out_dir / 'check-d93-root.json').write_text(proc.stdout, encoding='utf-8')
    return json.loads(proc.stdout)


def read_ascii_at(img, va: int, maxlen: int = 160) -> str | None:
    try:
        off = img.offset(va, 1)
    except Exception:
        return None
    end = img.data.find(b'\0', off, off + maxlen)
    if end <= off:
        return None
    raw = img.data[off:end]
    if all(32 <= b < 127 for b in raw):
        return raw.decode('ascii')
    return None


def decode_adrp_add_targets(img, seg_va: int, seg_bytes: bytes) -> dict[int, list[tuple[int, str]]]:
    """Find `adrp xD, page; add xD, xD, #off` pointing to ASCII cstrings."""
    last_adrp: dict[int, tuple[int, int]] = {}
    hits: dict[int, list[tuple[int, str]]] = {}
    for off in range(0, len(seg_bytes), 4):
        insn = struct.unpack_from('<I', seg_bytes, off)[0]
        pc = seg_va + off
        if (insn & 0x9f000000) == 0x90000000:
            rd = insn & 0x1f
            imm = (((insn >> 5) & 0x7ffff) << 2) | ((insn >> 29) & 3)
            if imm & (1 << 20):
                imm -= 1 << 21
            last_adrp[rd] = (pc, (pc & ~0xfff) + (imm << 12))
            continue
        if (insn & 0xff800000) == 0x91000000:
            rd = insn & 0x1f
            rn = (insn >> 5) & 0x1f
            shift = (insn >> 22) & 1
            imm12 = ((insn >> 10) & 0xfff) << (12 if shift else 0)
            if rn in last_adrp and pc - last_adrp[rn][0] <= 64:
                target = last_adrp[rn][1] + imm12
                s = read_ascii_at(img, target)
                if s:
                    hits.setdefault(pc, []).append((target, s))
                if rd == rn:
                    last_adrp.pop(rn, None)
            continue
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
    """Decode simple getMetaClass: optional bti c / pacibsp + adrp x0, page; add x0, x0, #off; ret/retab."""
    try:
        words = list(struct.unpack('<6I', img.read(va, 24)))
    except Exception:
        return None
    idx = 0
    pc = va
    while idx < len(words) and words[idx] in (0xd503245f, 0xd503237f):  # bti c, pacibsp
        idx += 1
        pc += 4
    if idx + 3 > len(words):
        return None
    a, b, c = words[idx:idx + 3]
    if (a & 0x9f00001f) == 0x90000000 and (b & 0xffc003ff) == 0x91000000 and c in (0xd65f03c0, 0xd65f0fff):
        imm = (((a >> 5) & 0x7ffff) << 2) | ((a >> 29) & 3)
        if imm & (1 << 20):
            imm -= 1 << 21
        page = (pc & ~0xfff) + (imm << 12)
        off = ((b >> 10) & 0xfff) << (12 if ((b >> 22) & 1) else 0)
        return page + off
    return None


def decode_insn_summary(va: int, w: int, last_adrp: dict, top) -> str:
    """Lightweight ARM64 decoder for C2/D2/init ranges."""
    if w == 0xd503245f:
        return 'bti c'
    if w == 0xd503237f:
        return 'pacibsp'
    if w == 0xd50323bf:
        return 'autibsp'
    if w == 0xd65f03c0:
        last_adrp.clear()
        return 'ret'
    if w == 0xd65f0fff:
        last_adrp.clear()
        return 'retab'
    if (w & 0xfc000000) == 0x94000000:
        imm = w & 0x3ffffff
        if imm & (1 << 25):
            imm -= 1 << 26
        return f'bl {va + imm * 4:#x}'
    if (w & 0xfc000000) == 0x14000000:
        imm = w & 0x3ffffff
        if imm & (1 << 25):
            imm -= 1 << 26
        last_adrp.clear()
        return f'b {va + imm * 4:#x}'
    if (w & 0x9f000000) == 0x90000000:
        rd = w & 0x1f
        imm = (((w >> 5) & 0x7ffff) << 2) | ((w >> 29) & 3)
        if imm & (1 << 20):
            imm -= 1 << 21
        page = (va & ~0xfff) + (imm << 12)
        last_adrp[rd] = page
        return f'adrp x{rd}, {page:#x}'
    if (w & 0xff800000) == 0x91000000:
        rd, rn = w & 0x1f, (w >> 5) & 0x1f
        shift = (w >> 22) & 1
        imm12 = ((w >> 10) & 0xfff) << (12 if shift else 0)
        note = ''
        if rn in last_adrp:
            tgt = last_adrp[rn] + imm12
            s = read_ascii_at(top, tgt)
            note = f' ; -> {tgt:#x}' + (f' "{s}"' if s else '')
        return f'add x{rd}, x{rn}, {imm12:#x}{note}'
    return f'.word {w:#010x}'


def dump_22g100_target_ranges(kc_path: Path, out_dir: Path, kc_image_mod) -> dict:
    """Dump decoded instructions & resolved C2/D2/gMetaClass for verified 22G100 target classes."""
    kc_bytes = kc_path.read_bytes()
    top = kc_image_mod.Image(kc_bytes)
    fix = top.fixups()
    ranges = [
        ('IOMobileFramebufferLegacy', 0xfffffff007dc6f50, 368, 0xfffffff009d1e300, 0xfffffff009d1e3e0),
        ('IOHIDDevice', 0xfffffff007daefa8, 207, 0xfffffff009c6de60, 0xfffffff009c6df70),
        ('IOAcceleratorES', 0xfffffff007d99e40, 168, 0xfffffff009c1b390, 0xfffffff009c1b510),
    ]
    lines = []
    resolved = {}
    for cname, vptr, nslots, lo, hi in ranges:
        fp7 = fix.get(vptr + 7 * 8)
        mc = trace_get_metaclass_body(top, fp7[0]) if fp7 else None
        fp0 = fix.get(vptr)
        lines.append(f'=== {cname} vptr={vptr:#x} slots={nslots} s0={hex(fp0[0]) if fp0 else None} s7={hex(fp7[0]) if fp7 else None} gMetaClass={hex(mc) if mc else None} ===')
        last_adrp: dict = {}
        c2_cands, d2_cands = [], []
        for va in range(lo, hi, 4):
            w = struct.unpack('<I', top.read(va, 4))[0]
            txt = decode_insn_summary(va, w, last_adrp, top)
            lines.append(f'  {va:#x}: {w:08x}  {txt}')
            if f'-> {vptr:#x}' in txt:
                c2_cands.append(hex(va))
            if txt.startswith('b ') and fp0 and va < fp0[0]:
                d2_cands.append(hex(va))
        slots_out = []
        for i in range(nslots):
            fp = fix.get(vptr + 8 * i)
            slots_out.append([hex(fp[0]), hex(fp[3])] if fp else ['0x0', '0x0'])
        resolved[cname] = {
            'vptr': hex(vptr),
            'ztv': hex(vptr - 16),
            'slot_count': nslots,
            's0': hex(fp0[0]) if fp0 else None,
            's7_getMetaClass': hex(fp7[0]) if fp7 else None,
            'gMetaClass': hex(mc) if mc else None,
            'vptr_store_pcs': c2_cands,
            'slots': slots_out,
        }
    (out_dir / 'target-disass.txt').write_text('\n'.join(lines) + '\n')
    (out_dir / 'target-classes-resolved.json').write_text(json.dumps(resolved, indent=2) + '\n')
    return {k: {kk: vv for kk, vv in v.items() if kk != 'slots'} for k, v in resolved.items()}


def inspect_kernelcache(kc_path: Path, out_dir: Path, kc_image_mod, roots: list[str]) -> dict:
    kc_bytes = kc_path.read_bytes()
    kc_sha = sha256_file(kc_path)
    top = kc_image_mod.Image(kc_bytes)
    fixups = top.fixups()

    entries_list = sorted(top.entries.keys())
    # A !name excludes a root from prelink, not from the stock fileset.
    roots_check = {r: (r in top.entries) for r in roots if not r.startswith('!')}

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

    top_exec_ranges = [
        (s['va'], s['va'] + s['filesize'])
        for bid_any in top.entries
        for kany in [kc_image_mod.Image(kc_bytes, top.entries[bid_any][1])]
        for s in kany.segments
        if s['name'] in ('__TEXT_EXEC', '__TEXT_BOOT_EXEC', '__TEXT') and s['filesize'] > 0
    ]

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

        vtables = find_vtables(kc_bytes, top, kimg, fixups, top_exec_ranges)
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


REF_22H384_URL = 'https://updates.cdn-apple.com/2026WinterFCS/226d78bb-5511-4c5e-acb2-afd14875b940/iPhone11,8_18.7.11_22H384_Restore.ipsw'
REF_22H384_LEGACY_URL = 'https://raw.githubusercontent.com/FoXLinne/UniXNU_marble/main/profiles/legacy-display-22H384.json'
ADDR_RE = re.compile(r'^0xfffffff0[0-9a-f]{8}$')


class PortFileset:
    def __init__(self, path: Path):
        self.data = path.read_bytes()
        self.sha256 = hashlib.sha256(self.data).hexdigest()
        self.segments = []
        self.entries = {}
        for cmd, at in self._cmds(0):
            if cmd == 0x19:
                name, vm, vs, fo = self._seg(at)
                self.segments.append((name, vm, vs, fo))
            elif cmd == 0x80000035:
                _, fo, name_at = struct.unpack_from('<QQI', self.data, at + 8)
                ident = self.data[at + name_at:self.data.index(b'\0', at + name_at)].decode()
                self.entries[ident] = {
                    n: (vm, vs)
                    for c, a in self._cmds(fo) if c == 0x19
                    for n, vm, vs, _ in [self._seg(a)]
                }
        self.base = self.segments[0][1]

    def _cmds(self, hdr: int):
        count, = struct.unpack_from('<I', self.data, hdr + 16)
        at = hdr + 32
        for _ in range(count):
            cmd, size = struct.unpack_from('<II', self.data, at)
            yield cmd, at
            at += size

    def _seg(self, at: int):
        name = self.data[at + 8:at + 24].rstrip(b'\0').decode()
        vm, vs, fo, _ = struct.unpack_from('<4Q', self.data, at + 24)
        return name, vm, vs, fo

    def offset(self, va: int) -> int:
        for _, vm, vs, fo in self.segments:
            if vm <= va < vm + vs:
                return fo + va - vm
        raise ValueError(f'{va:#x} outside fileset')

    def word(self, va: int, size: int = 4) -> int:
        off = self.offset(va)
        return int.from_bytes(self.data[off:off + size], 'little')

    def locate(self, va: int):
        hits = [
            (ident, seg, va - vm)
            for ident, segs in self.entries.items()
            for seg, (vm, vs) in segs.items()
            if vm <= va < vm + vs and seg != '__LINKEDIT'
        ]
        if len(hits) != 1:
            raise ValueError(f'{va:#x} in {len(hits)} entry segments')
        return hits[0]

    def chained(self, va: int):
        raw = self.word(va, 8)
        if not (raw >> 63):
            return None
        return self.base + (raw & 0x3fffffff), (raw >> 32) & 0xffff, (raw >> 48) & 1, (raw >> 49) & 3


def mask_words(fs: PortFileset, va: int, count: int) -> list[int]:
    words, pages = [], set()
    for i in range(count):
        ins = fs.word(va + 4 * i)
        mask = 0xffffffff
        if ins & 0x7c000000 == 0x14000000:
            mask = 0xfc000000
        elif ins & 0xff000010 == 0x54000000 or ins & 0x7e000000 == 0x34000000 or ins & 0x3b000000 == 0x18000000:
            mask = ~0x00ffffe0 & 0xffffffff
        elif ins & 0x7e000000 == 0x36000000:
            mask = ~0x0007ffe0 & 0xffffffff
        elif ins & 0x1f000000 == 0x10000000:
            mask = ~0x60ffffe0 & 0xffffffff
            pages.add(ins & 31)
        elif (ins & 0x7f800000 == 0x11000000 or ins & 0x3b000000 == 0x39000000) and (ins >> 5) & 31 in pages:
            mask = ~0x003ffc00 & 0xffffffff
        words.append(ins & mask)
    return words


def port_va(old: PortFileset, new: PortFileset, va: int, memo: dict) -> tuple[int, str]:
    if va in memo:
        return memo[va]
    ident, seg, delta = old.locate(va)
    if ident not in new.entries or seg not in new.entries[ident]:
        raise ValueError(f'{va:#x}: {ident} {seg} missing')
    start, size = new.entries[ident][seg]
    guess = start + delta
    memo[va] = (guess, 'offset')
    try:
        if 'TEXT_EXEC' in seg:
            avail = min(16, (old.entries[ident][seg][1] - delta) // 4)
            for win in (w for w in (16, 12, 8) if w <= avail):
                want = mask_words(old, va, win)
                if guess + 4 * win <= start + size and mask_words(new, guess, win) == want:
                    memo[va] = (guess, f'offset@{win}')
                    return memo[va]
                hits = [
                    start + o for o in range(0, size - 4 * win, 4)
                    if (new.word(start + o) & 0xffff) == (want[0] & 0xffff) and mask_words(new, start + o, win) == want
                ]
                if len(hits) == 1:
                    memo[va] = (hits[0], f'search@{win}')
                    return memo[va]
            raise ValueError(f'{va:#x}: {ident} {seg}+{delta:#x} no unique masked match')
        else:
            for i in range(0, min(64, size - delta), 8):
                a, b = old.chained(va + i), new.chained(guess + i)
                if (a is None) != (b is None) or (a is None and old.word(va + i, 8) != new.word(guess + i, 8)):
                    raise ValueError(f'{va:#x}: data differs at +{i:#x}')
                if a is None:
                    continue
                if a[1:] != b[1:]:
                    raise ValueError(f'{va:#x}: auth/div differs at +{i:#x}')
                if old.locate(a[0])[0] == 'com.apple.kernel':
                    if new.locate(b[0])[0] != 'com.apple.kernel':
                        raise ValueError(f'{va:#x}: kernel ptr left kernel')
                elif port_va(old, new, a[0], memo)[0] != b[0]:
                    raise ValueError(f'{va:#x}: ptr target differs at +{i:#x}')
    except ValueError:
        del memo[va]
        raise
    return memo[va]


def run_22h384_port(new_kc_path: Path, work_root: Path, out_dir: Path, ipsw_mod, kc_image_mod, prof: dict) -> dict:
    """Fetch 22H384 KernelCache + legacy-display-22H384.json and port all iOS 18 ABI fixtures to 22G100."""
    ref_board = {
        'ipsw': {
            'url': REF_22H384_URL,
            'product': 'iPhone11,8',
            'version': '18.7.11',
            'build': '22H384',
            'device_class': 'n841ap',
            'chip_id': 0x8020,
            'board_id': 12,
        },
        'kernel': {'prelink': {}},
    }
    ref_ctx = MiniCtx(ref_board, work_root)
    ref_src = ipsw_mod.Ipsw(ref_ctx)
    old_kc_path = ipsw_mod.kernelcache(ref_ctx, ref_src)
    old_fs = PortFileset(old_kc_path)
    new_fs = PortFileset(new_kc_path)
    new_top = kc_image_mod.Image(new_fs.data)
    new_fix = new_top.fixups()
    memo: dict = {}
    problems: list[str] = []

    def try_port(va_int: int, label: str) -> str | None:
        try:
            res, how = port_va(old_fs, new_fs, va_int, memo)
            log(f'port {label}: {va_int:#x} -> {res:#x} ({how})')
            return hex(res)
        except Exception as exc:
            msg = f'{label} ({va_int:#x}): {exc}'
            problems.append(msg)
            log(f'WARNING: port {msg}')
            return None

    # 1) AMFI early_security_init
    amfi_init = try_port(0xfffffff009083bcc, 'AMFI.early_security_init')

    # 2) IOAcceleratorES (22H384: vptr 0xfffffff007d22210, metaclass 0xfffffff00a50f280, C2 0xfffffff00998be18, D2 0xfffffff00998be88)
    accel_c2 = try_port(0xfffffff00998be18, 'IOAcceleratorES.C2')
    accel_d2 = try_port(0xfffffff00998be88, 'IOAcceleratorES.D2')
    accel_vptr = try_port(0xfffffff007d22210, 'IOAcceleratorES.vptr')
    accel_meta = try_port(0xfffffff00a50f280, 'IOAcceleratorES.gMetaClass')
    # Also derive gMetaClass & getMetaClass from ported vptr slot 7 if direct data match differs
    accel_gmc = None
    if accel_vptr:
        vp = int(accel_vptr, 16)
        fp0 = new_fix.get(vp)
        fp7 = new_fix.get(vp + 7 * 8)
        if fp0 and fp7:
            accel_gmc = hex(fp7[0])
            mc_cand = trace_get_metaclass_body(new_top, fp7[0])
            if mc_cand:
                accel_meta = hex(mc_cand)
            if not accel_d2:
                # D2 typically precedes or equals non-deleting destructor stub
                accel_d2 = hex(fp0[0])
    accel_report = {
        'kernelcache_sha256': new_fs.sha256,
        'collection_slide': '0x0',
        'metaclass': accel_meta,
        'instance_bytes': 136,
        'virtual_entries': 168,
        'operational_overrides': [],
        'metadata_overrides': [0, 1, 7],
        'protected_compatible_constructor_aliases': [accel_c2] if accel_c2 else [],
        'nondeleting_destructor': accel_d2,
        'get_meta_class': accel_gmc,
        'vptr': accel_vptr,
        'evidence': f'Ported from 22H384 (iPhone11,8) into {prof["build"]} ({prof["device_class"]}).',
    }
    (out_dir / f'ioaccelerator-base-abi-{prof["build"]}.json').write_text(json.dumps(accel_report, indent=2) + '\n')

    # 3) IOHIDDevice (22H384: vptr 0xfffffff007d37378, 207 slots, C2 0xfffffff0099de950, D2 0xfffffff0099de984)
    hid_c2 = try_port(0xfffffff0099de950, 'IOHIDDevice.C2')
    hid_d2 = try_port(0xfffffff0099de984, 'IOHIDDevice.D2')
    hid_vptr = try_port(0xfffffff007d37378, 'IOHIDDevice.vptr')
    hid_slots = []
    hid_meta = None
    if hid_vptr:
        hvp = int(hid_vptr, 16)
        for i in range(207):
            fp = new_fix.get(hvp + 8 * i)
            if fp:
                hid_slots.append([hex(fp[0]), hex(fp[3])])
        fp7 = new_fix.get(hvp + 7 * 8)
        if fp7:
            mc = trace_get_metaclass_body(new_top, fp7[0])
            if mc:
                hid_meta = hex(mc)
    hid_report = {
        'kernelcache_sha256': new_fs.sha256,
        'collection_slide': '0x0',
        'vtable': hid_vptr,
        'instance_size': '0xd0',
        'slots': hid_slots,
        'bindings': {
            '__ZN11IOHIDDeviceC2EPK11OSMetaClass': hid_c2,
            '__ZN11IOHIDDeviceD2Ev': hid_d2,
            '__ZN11IOHIDDevice10gMetaClassE': hid_meta,
            '__ZTV11IOHIDDevice': hex(int(hid_vptr, 16) - 16) if hid_vptr else None,
        },
    }
    (out_dir / f'hid-device-{prof["build"]}-{prof["device_class"]}.json').write_text(json.dumps(hid_report, indent=1) + '\n')

    # 4) IOMobileFramebufferLegacy + IOSurface from legacy-display-22H384.json
    legacy_raw = urllib.request.urlopen(REF_22H384_LEGACY_URL, timeout=30).read().decode()
    ref_legacy = json.loads(legacy_raw)
    old_vt = int(ref_legacy['vtable'], 16)
    new_vt = try_port(old_vt, 'IOMobileFramebufferLegacy.vtable')
    legacy_slots = []
    if new_vt:
        nvp = int(new_vt, 16)
        # If port landed on the 16-byte RTTI/offset-to-top header (__ZTV), advance to vptr (+0x10).
        if not new_fix.get(nvp) and new_fs.word(nvp, 8) == 0 and new_fix.get(nvp + 16):
            nvp += 16
            new_vt = hex(nvp)
            log(f'adjusted IOMFB vptr by +0x10 to {new_vt}')
        old_fix = kc_image_mod.Image(old_fs.data).fixups()
        for idx, (_t, div) in enumerate(ref_legacy['slots']):
            fp = new_fix.get(nvp + 8 * idx)
            ofp = old_fix.get(old_vt + 8 * idx)
            if not fp:
                problems.append(f'IOMFB slot {idx} missing fixup')
                legacy_slots.append(['0x0', div])
                continue
            if ofp and fp[3] != ofp[3]:
                problems.append(f'IOMFB slot {idx} div changed: {ofp[3]:#x} -> {fp[3]:#x}')
            legacy_slots.append([hex(fp[0]), div])
    new_bindings = {}
    for bname, bva in ref_legacy['bindings'].items():
        new_bindings[bname] = try_port(int(bva), f'IOMFB.{bname}')
    if new_vt:
        nvp = int(new_vt, 16)
        new_bindings['__ZTV25IOMobileFramebufferLegacy'] = hex(nvp - 16)
        fp7 = new_fix.get(nvp + 7 * 8)
        if fp7:
            mc = trace_get_metaclass_body(new_top, fp7[0])
            if mc:
                new_bindings['__ZN25IOMobileFramebufferLegacy10gMetaClassE'] = hex(mc)

    legacy_out = {
        'kernelcache_sha256': new_fs.sha256,
        'collection_slide': '0x0',
        'vtable': new_vt,
        'instance_size': hex(ref_legacy['instance_size']) if isinstance(ref_legacy['instance_size'], int) else ref_legacy['instance_size'],
        'slots': legacy_slots,
        'methods': ref_legacy['methods'],
        'leaves': ref_legacy['leaves'],
        'bindings': new_bindings,
        'display': ref_legacy['display'],
        'request': ref_legacy['request'],
        'names': ref_legacy['names'],
        'caller_diversity': ref_legacy.get('caller_diversity', {}),
    }
    (out_dir / f'legacy-display-{prof["build"]}-{prof["device_class"]}.json').write_text(json.dumps(legacy_out, indent=1) + '\n')

    return {
        'ok': len(problems) == 0,
        'problems': problems,
        'amfi_early_security_init': amfi_init,
        'ioaccelerator': {k: accel_report[k] for k in ('vptr', 'metaclass', 'protected_compatible_constructor_aliases', 'nondeleting_destructor', 'get_meta_class')},
        'iohid': hid_report['bindings'],
        'iomfb_vtable': new_vt,
        'iomfb_bindings': new_bindings,
    }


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
        outputs = {}
        cmds = {
            'CARenderServerStart': [ipsw_bin, 'dyld', 'symaddr', str(dsc), '_CARenderServerStart'],
            'ca_debug_options': [ipsw_bin, 'dyld', 'symaddr', str(dsc), '_ca_debug_options'],
            'QuartzCore_macho': [ipsw_bin, 'dyld', 'macho', str(dsc), 'QuartzCore'],
        }
        for key, cmd in cmds.items():
            proc = run_cmd(cmd, check=False)
            outputs[key] = {'rc': proc.returncode, 'stdout': proc.stdout[:16000], 'stderr': proc.stderr[:2000]}

        with tempfile.TemporaryDirectory(prefix='qc-ext-') as qtmp:
            qtmp_p = Path(qtmp)
            ext_proc = run_cmd([ipsw_bin, 'dyld', 'extract', str(dsc), 'QuartzCore', '-o', str(qtmp_p)], check=False)
            outputs['QuartzCore_extract'] = {'rc': ext_proc.returncode, 'stdout': ext_proc.stdout[:2000], 'stderr': ext_proc.stderr[:2000]}
            qc_files = [p for p in qtmp_p.rglob('*') if p.is_file() and 'QuartzCore' in p.name]
            if qc_files:
                qc_bin = qc_files[0]
                nm_proc = run_cmd(['nm', '-n', str(qc_bin)], check=False)
                interesting_syms = [
                    l for l in nm_proc.stdout.splitlines()
                    if any(k in l for k in ('CARenderServerStart', 'ca_debug_options', 'framebuffer_pixel_format',
                                            'IOMFBDisplay', 'virtualized', 'debug_values', 'debugValues'))
                ]
                outputs['nm_interesting'] = {'rc': nm_proc.returncode, 'stdout': '\n'.join(interesting_syms[:120]), 'stderr': nm_proc.stderr[:1000]}
                str_proc = run_cmd(['strings', '-t', 'x', str(qc_bin)], check=False)
                str_hits = [l for l in str_proc.stdout.splitlines() if 'virtualized' in l.lower() or 'CA_FP16' in l or 'CA_ALLOW_EDR' in l]
                outputs['strings_hits'] = {'rc': str_proc.returncode, 'stdout': '\n'.join(str_hits[:80]), 'stderr': str_proc.stderr[:1000]}
                # Find framebuffer_pixel_format symbol VA and disassemble 120 instructions from DSC
                fb_va = None
                for l in interesting_syms:
                    if 'framebuffer_pixel_format' in l:
                        m = re.match(r'^\s*([0-9a-fA-F]+)\s+', l)
                        if m:
                            fb_va = '0x' + m.group(1)
                            break
                if fb_va:
                    dis_proc = run_cmd([ipsw_bin, 'dyld', 'disass', '--cache', str(qtmp_p / 'dsc.a2s'),
                                        str(dsc), '--vaddr', fb_va, '--count', '120'], check=False)
                    outputs['disass_fb_pixel_format'] = {'rc': dis_proc.returncode, 'stdout': dis_proc.stdout[:16000], 'stderr': dis_proc.stderr[:2000]}
                ot_proc = run_cmd(['otool', '-tVj', str(qc_bin)], check=False)
                if ot_proc.returncode == 0:
                    ot_lines = ot_proc.stdout.splitlines()
                    slices = []
                    # Extract framebuffer_pixel_format, _CARenderServerStart, and any function referencing 1ed7c5a18 / 0x1847 / virtualized
                    fn_start = 0
                    cur_fn = ''
                    for idx_l, ln in enumerate(ot_lines):
                        if ln.endswith(':') and not ln.startswith((' ', '\t', '0')):
                            cur_fn = ln
                            fn_start = idx_l
                        if any(tag in cur_fn for tag in ('framebuffer_pixel_format', '_CARenderServerStart')):
                            if idx_l == fn_start:
                                end_l = next((j for j in range(idx_l + 1, min(len(ot_lines), idx_l + 220))
                                              if ot_lines[j].endswith(':') and not ot_lines[j].startswith((' ', '\t', '0'))),
                                             min(len(ot_lines), idx_l + 180))
                                slices.append(f'--- {cur_fn} ---\n' + '\n'.join(ot_lines[idx_l:end_l]))
                        elif 'ca_debug_options' in ln or '1ed7c' in ln or 'kServerDetachReasonCodeVirtualizedDevice' in ln:
                            ctx_lo = max(fn_start, idx_l - 8)
                            ctx_hi = min(len(ot_lines), idx_l + 18)
                            slices.append(f'--- ref in {cur_fn} @line {idx_l} ---\n' + '\n'.join(ot_lines[ctx_lo:ctx_hi]))
                    outputs['otool_slices'] = {'rc': 0, 'stdout': '\n'.join(slices)[:120000], 'stderr': ''}
                else:
                    outputs['otool_slices'] = {'rc': ot_proc.returncode, 'stdout': '', 'stderr': ot_proc.stderr[:2000]}

        result['ipsw_dyld'] = outputs
        (out_dir / 'quartzcore-disass.txt').write_text(
            '\n'.join(f'=== {k} (rc={v["rc"]}) ===\n{v["stdout"]}\n{v["stderr"]}' for k, v in outputs.items())
        )
    (out_dir / 'quartzcore-sites.json').write_text(json.dumps(result, indent=2) + '\n')
    return result


def read_macho_uuid(path: Path) -> str | None:
    data = path.open('rb').read(65536)
    if len(data) < 32 or struct.unpack_from('<I', data, 0)[0] != 0xfeedfacf:
        return None
    ncmds = struct.unpack_from('<I', data, 16)[0]
    at = 32
    for _ in range(ncmds):
        if at + 8 > len(data):
            break
        cmd, cmdsize = struct.unpack_from('<II', data, at)
        if cmd == 0x1b and cmdsize >= 24 and at + 24 <= len(data):
            return str(uuid.UUID(bytes=data[at + 8:at + 24])).upper()
        if cmdsize < 8:
            break
        at += cmdsize
    return None


def map_dsc_va_to_subcache(dsc_main: Path, va: int) -> dict | None:
    """Resolve a dyld_shared_cache VA to its subcache filename, file offset, and 32-bit word."""
    candidates = [dsc_main] + sorted(dsc_main.parent.glob(dsc_main.name + '.*'))
    for path in candidates:
        if path.suffix in ('.map', '.symbols'):
            continue
        try:
            with path.open('rb') as f:
                hdr = f.read(0x30)
                if len(hdr) < 0x30 or not hdr[:16].startswith(b'dyld_v1'):
                    continue
                map_off, map_cnt = struct.unpack_from('<II', hdr, 0x10)
                f.seek(map_off)
                for _ in range(map_cnt):
                    addr, size, file_off, _maxp, _initp = struct.unpack('<QQQII', f.read(32))
                    if addr <= va < addr + size:
                        rel_off = file_off + (va - addr)
                        f.seek(rel_off)
                        word = struct.unpack('<I', f.read(4))[0]
                        return {'file': path.name, 'file_offset': f'{rel_off:x}', 'word': f'{word:08x}'}
        except OSError:
            continue
    return None


def inspect_userspace_d93ap(mount_points: list[Path], out_dir: Path, primary_dsc: Path | None) -> dict:
    """Collect read-only D93AP userspace truths (bluetoothd, VirtualAudio, CMCapture, UIKitCore)."""
    report: dict = {}

    # 1. bluetoothd
    bt_paths = [mp / 'usr/sbin/bluetoothd' for mp in mount_points if (mp / 'usr/sbin/bluetoothd').is_file()]
    if bt_paths:
        bt = bt_paths[0]
        bt_info = {'path': str(bt), 'size': bt.stat().st_size, 'sha256': sha256_file(bt), 'uuid': read_macho_uuid(bt)}
        checker = Path(__file__).resolve().with_name('check-bluetooth-22G100-sites.py')
        if checker.is_file():
            proc = run_cmd([sys.executable, '-B', str(checker), str(bt)], check=False)
            bt_info['site_check_rc'] = proc.returncode
            bt_info['site_check_stdout'] = proc.stdout[:4000]
            bt_info['site_check_stderr'] = proc.stderr[:2000]
        report['bluetoothd'] = bt_info

    # 2. VirtualAudio
    va_hits = []
    for mp in mount_points:
        for rel in (
            'System/Library/Audio/Plug-Ins/HAL/VirtualAudio.driver/VirtualAudio',
            'System/Library/Audio/Plug-Ins/RemoteInput/VirtualAudio.driver/VirtualAudio',
        ):
            p = mp / rel
            if p.is_file():
                va_hits.append(p)
        if not va_hits:
            audio_dir = mp / 'System/Library/Audio'
            if audio_dir.is_dir():
                for p in audio_dir.rglob('VirtualAudio'):
                    if p.is_file():
                        va_hits.append(p)
    if va_hits:
        va_bin = va_hits[0]
        va_data = va_bin.read_bytes()
        d64_va_offsets = {
            '271340': '94120036', '274558': '88120036', '27479c': '000600b7',
            '270494': 'c0010036', '312884': '40120035', '3128c4': 'c8180034',
            '271700': '81bf0054', '21e0b0': 'fdee0994',
        }
        offset_words = {}
        for off_hex, d64_hex in d64_va_offsets.items():
            off = int(off_hex, 16)
            actual = va_data[off:off + 4].hex() if off + 4 <= len(va_data) else None
            offset_words[off_hex] = {'actual': actual, 'd64_expected': d64_hex, 'match': actual == d64_hex}
        report['virtualaudio'] = {
            'path': str(va_bin),
            'size': len(va_data),
            'sha256': hashlib.sha256(va_data).hexdigest(),
            'uuid': read_macho_uuid(va_bin),
            'd64_offset_probe': offset_words,
        }

    # 3. CMCapture & MediaCapture
    cm_dirs = {}
    for mp in mount_points:
        cm = mp / 'System/Library/PrivateFrameworks/CMCapture.framework'
        if cm.is_dir():
            cm_dirs[str(cm)] = sorted(p.name for p in cm.iterdir())[:80]
        mc = mp / 'System/Library/MediaCapture'
        if mc.is_dir():
            cm_dirs[str(mc)] = sorted(p.name for p in mc.iterdir())[:80]
    report['camera_dirs'] = cm_dirs

    # 4. UIKitCore dictation sites in dyld_shared_cache_arm64e
    ipsw_bin = shutil.which('ipsw')
    if primary_dsc and primary_dsc.is_file() and ipsw_bin:
        uikit_info: dict = {}
        with tempfile.TemporaryDirectory(prefix='uikit-ext-') as utmp:
            utmp_p = Path(utmp)
            ext = run_cmd([ipsw_bin, 'dyld', 'extract', str(primary_dsc), 'UIKitCore', '-o', str(utmp_p)], check=False)
            uikit_info['extract_rc'] = ext.returncode
            ui_files = [p for p in utmp_p.rglob('*') if p.is_file() and 'UIKitCore' in p.name]
            if ui_files:
                ui_bin = ui_files[0]
                uikit_info['uuid'] = read_macho_uuid(ui_bin)
                ot = run_cmd(['otool', '-tVj', str(ui_bin)], check=False)
                if ot.returncode == 0:
                    targets = (
                        'isDictationLanguageEnabled:',
                        '-[UIDictationController init]',
                        '-[UIDictationController postNotificationName:userInfo:]',
                    )
                    lines = ot.stdout.splitlines()
                    slices = []
                    hits = {}
                    for i, ln in enumerate(lines):
                        if any(t in ln for t in targets) and ln.endswith(':'):
                            end = next((j for j in range(i + 1, min(len(lines), i + 180))
                                        if lines[j].endswith(':') and not lines[j].startswith((' ', '\t', '0'))),
                                       min(len(lines), i + 120))
                            block = lines[i:end]
                            slices.append('\n'.join(block))
                            first_va = None
                            for bl in block[1:4]:
                                m = re.match(r'^([0-9a-fA-F]{9,16})\s+', bl.strip())
                                if m:
                                    first_va = int(m.group(1), 16)
                                    break
                            hits[ln[:-1]] = {
                                'va': hex(first_va) if first_va else None,
                                'subcache': map_dsc_va_to_subcache(primary_dsc, first_va) if first_va else None,
                            }
                    uikit_info['dictation_hits'] = hits
                    (out_dir / 'uikit-dictation-disass.txt').write_text('\n\n'.join(slices) + '\n', encoding='utf-8')
        report['uikitcore'] = uikit_info

    (out_dir / 'userspace-d93ap.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    return report


def inspect_island_d93ap(out_dir: Path, primary_dsc: Path | None) -> dict:
    """Locate the D93AP Dynamic Island geometry sites in the dyld shared cache."""
    import mmap

    report: dict = {'ok': False, 'patterns': {}}
    if not primary_dsc or not primary_dsc.is_file():
        report['error'] = 'missing dyld shared cache'
        return report
    dsc_dir = primary_dsc.parent
    candidates = [primary_dsc] + sorted(p for p in dsc_dir.glob(primary_dsc.name + '.*')
                                        if p.is_file() and p.suffix not in ('.map', '.symbols', '.atlas'))
    patterns = {
        # SpringBoard +[UISDisplaySingleRectShape sb_displayShapeForScreenType:] island cases:
        # mov x8, #0x4045000000000000 (42.0) ; fmov d10, x8
        'island_y_42': bytes.fromhex('a808e8d20a01679e'),
        # SpringBoardUIServices -[SBUISystemApertureLayoutMetrics _minimumScreenEdgeInset]:
        # cmp x0, #0xa3e (2622) ; mov w8, #0xb34 (2868)
        'device_subtype_2622_2868': bytes.fromhex('1ff828f188668152'),
    }
    for name, pat in patterns.items():
        hits = []
        for path in candidates:
            try:
                if path.stat().st_size < len(pat):
                    continue
                with path.open('rb') as fh, mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ) as mm:
                    start = 0
                    while True:
                        at = mm.find(pat, start)
                        if at < 0:
                            break
                        lo = max(0, at - 48)
                        hi = min(len(mm), at + len(pat) + 64)
                        hits.append({
                            'file': path.name,
                            'offset': f'{at:x}',
                            'page_offset': f'{at & 0x3fff:x}',
                            'context_start': f'{lo:x}',
                            'context': bytes(mm[lo:hi]).hex(),
                        })
                        start = at + 1
            except OSError:
                continue
        report['patterns'][name] = {'pattern': pat.hex(), 'count': len(hits), 'hits': hits}
    report['ok'] = all(v['count'] > 0 for v in report['patterns'].values())
    (out_dir / 'island-d93ap.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    return report


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--profile', choices=sorted(PROFILES), default=DEFAULT_PROFILE)
    parser.add_argument('--unixnu', type=Path, required=True, help='Path to checked-out UniXNU tree')
    parser.add_argument('--out', type=Path, required=True, help='Output directory for extracted metadata/policies')
    parser.add_argument('--fast-abi', action='store_true', help='Skip OS image/policies; inspect KernelCache and SystemOS only')
    args = parser.parse_args()

    unixnu = args.unixnu.resolve()
    ctx = extraction_context(args.profile, unixnu)
    prof = ctx.board['ipsw']
    work_root = ctx.out_root
    out_dir = args.out.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    sys.path.insert(0, str(unixnu / 'scripts'))
    sys.path.insert(0, str(unixnu / 'kits/XnuPrelink'))
    import unixnu.ipsw as ipsw_mod
    import unixnu.userdata as ud_mod
    import kc_image as kc_image_mod

    os_profile = PROFILES[args.profile]['os_profile']
    summary: dict = {'profile': args.profile, 'os_profile': os_profile, 'fast_abi': args.fast_abi, 'gates': {}}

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

        # Gate B: KernelCache MH_FILESET + 22H384 ABI Port
        kc_path = ipsw_mod.kernelcache(ctx, src)
        kc_sum = inspect_kernelcache(kc_path, out_dir, kc_image_mod, ctx.board['kernel']['prelink']['roots'])
        if args.profile == DEFAULT_PROFILE:
            port_summary = {'skipped': 'D93AP requires independent ABI qualification'}
            resolved_22g100 = {}
        else:
            port_sum = run_22h384_port(kc_path, work_root, out_dir, ipsw_mod, kc_image_mod, prof)
            port_summary = {k: port_sum[k] for k in ('ok', 'problems', 'amfi_early_security_init', 'ioaccelerator', 'iohid', 'iomfb_vtable')}
            resolved_22g100 = dump_22g100_target_ranges(kc_path, out_dir, kc_image_mod) if prof['build'] == '22G100' else {}
        summary['gates']['kernelcache'] = {
            'ok': not kc_sum['missing_roots'],
            'device_class': prof['device_class'],
            'root_count': len(kc_sum['roots_check']),
            'sha256': kc_sum['kernelcache_sha256'],
            'entry_count': kc_sum['entry_count'],
            'missing_roots': kc_sum['missing_roots'],
            'port_summary': port_summary,
            'resolved_22g100': resolved_22g100,
        }

        if args.profile == DEFAULT_PROFILE and kc_sum['missing_roots']:
            raise RuntimeError(f'D93AP missing fileset roots: {kc_sum["missing_roots"]}')

        # Gate A: AEA Decryption + APFS Volume UUIDs + VerifiedRoot Policies (skipped in --fast-abi once verified)
        raw_dir = work_root / 'raw-images'
        raw_dir.mkdir(parents=True, exist_ok=True)
        os_dmg = None
        if not args.fast_abi:
            os_dmg = src.disk_image('OS')
            for aea_f in src.cache.glob('*.aea'):
                log(f'Removing decrypted AEA archive {aea_f.name} to free disk space')
                aea_f.unlink(missing_ok=True)
        sysos_dmg = src.disk_image('Cryptex1,SystemOS')
        for aea_f in src.cache.glob('*.aea'):
            log(f'Removing decrypted AEA archive {aea_f.name} to free disk space')
            aea_f.unlink(missing_ok=True)

        if not args.fast_abi:
            os_info = inspect_apfs_image(os_dmg, raw_dir, 'OS', ud_mod)
            sysos_info = inspect_apfs_image(sysos_dmg, raw_dir, 'SystemOS', ud_mod)

            os_uuid = next((v['uuid'] for v in os_info['volumes'] if v.get('uuid')), None)
            sysos_uuid = next((v['uuid'] for v in sysos_info['volumes'] if v.get('uuid')), None)
            if not os_uuid or not sysos_uuid:
                raise RuntimeError(f'Missing APFS Volume UUID: OS={os_info["volumes"]} SystemOS={sysos_info["volumes"]}')

            root_check = None
            if args.profile == DEFAULT_PROFILE:
                root_check = capture_d93_root(raw_dir, out_dir, os_info, sysos_info, ud_mod)

            pol_dir = out_dir / 'policies' / os_profile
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
                'check_d93_root': root_check,
            }
        else:
            summary['gates']['aea_and_policies'] = {'skipped': 'fast-abi'}

        # Gate D: Mount SystemOS (and OS if present) read-only to locate dyld_shared_cache_arm64e and inspect QuartzCore/userspace (non-fatal)
        try:
            with tempfile.TemporaryDirectory(prefix='ios18-mnt-') as tmp:
                tmp_p = Path(tmp)
                mounts = []
                try:
                    if not args.fast_abi:
                        dmg_pairs = [('sysos', Path(sysos_info['raw_path'])), ('os', Path(os_info['raw_path']))]
                    else:
                        dmg_pairs = [('sysos', sysos_dmg)] + ([('os', os_dmg)] if os_dmg else [])
                    for tag, dmg in dmg_pairs:
                        mp = tmp_p / tag
                        mp.mkdir()
                        res = subprocess.run(['hdiutil', 'attach', '-readonly', '-nobrowse', '-noverify', '-mountpoint', str(mp), str(dmg)],
                                             capture_output=True, text=True)
                        if res.returncode != 0:
                            res = subprocess.run(['hdiutil', 'attach', '-readonly', '-nobrowse', '-noverify',
                                                  '-imagekey', 'diskimage-class=CRawDiskImage', '-mountpoint', str(mp), str(dmg)],
                                                 capture_output=True, text=True)
                        if res.returncode == 0:
                            mounts.append(mp)
                        else:
                            log(f'WARNING: mount failed for {tag} ({dmg}): {res.stderr.strip()[:200]}')
                    qc_res = inspect_quartzcore(mounts, out_dir)
                    summary['gates']['quartzcore'] = {'ok': bool(qc_res.get('primary_dsc')), 'uuid': qc_res.get('uuid_str')}
                    if args.profile == DEFAULT_PROFILE and mounts:
                        primary_dsc = Path(qc_res['primary_dsc']) if qc_res.get('primary_dsc') else None
                        us_res = inspect_userspace_d93ap(mounts, out_dir, primary_dsc)
                        summary['gates']['userspace_d93ap'] = {
                            'ok': True,
                            'bluetoothd_match': us_res.get('bluetoothd', {}).get('site_check_rc') == 0,
                            'virtualaudio_found': 'virtualaudio' in us_res,
                            'uikitcore_hits': list(us_res.get('uikitcore', {}).get('dictation_hits', {}).keys()),
                        }
                        isl_res = inspect_island_d93ap(out_dir, primary_dsc)
                        summary['gates']['island_d93ap'] = {
                            'ok': isl_res.get('ok'),
                            'counts': {k: v.get('count') for k, v in isl_res.get('patterns', {}).items()},
                        }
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
