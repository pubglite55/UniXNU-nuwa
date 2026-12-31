# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Offline 22G100 D93AP evidence checks. Only BuildManifest.plist and four flat IM4Ps are inputs."""
from __future__ import annotations

import hashlib
import plistlib
import runpy
import struct
import sys
from pathlib import Path
from types import SimpleNamespace

MANIFEST_SHA256 = 'f757c62b79b1440bdbccfbe2f2af616638b3b9e9483320da1baf2cc4324994f8'
ADT_SHA256 = '1a98852b58367a294ab6c39a2e6a4f8901926f8cce833caa1e43834aae56cc46'
TRUST_COUNTS = {'StaticTrustCache': 3276, 'Cryptex1,SystemTrustCache': 95}
SAMPLE_SIZES = {'KernelCache': 20416624, 'DeviceTree': 64712,
                'StaticTrustCache': 78673, 'Cryptex1,SystemTrustCache': 2327}
COMPONENTS = tuple(SAMPLE_SIZES)
EXCLUSIONS = {'!com.apple.driver.AppleOnboardSerial', '!com.apple.driver.AppleSMC'}


def _require(ok, detail):
    if not ok:
        raise ValueError(f'D93AP samples: {detail}')


def _sample(directory, name, expected_size):
    path = directory / name
    _require(path.is_file() and not path.is_symlink() and path.stat().st_size == expected_size,
             f'{name}: wrong sample type or size')
    return path.read_bytes()


def _fileset(kc, roots):
    magic, cpu, subtype, kind, ncmds, size = struct.unpack_from('<6I', kc)
    _require((magic, cpu, subtype, kind) == (0xfeedfacf, 0x0100000c, 2, 12), 'expected arm64e MH_FILESET')
    entries = set()
    at, end = 32, 32 + size
    for _ in range(ncmds):
        cmd, length = struct.unpack_from('<II', kc, at)
        _require(length >= 8 and at + length <= end <= len(kc), 'invalid load command')
        if cmd == 0x80000035:  # LC_FILESET_ENTRY
            offset, = struct.unpack_from('<I', kc, at + 24)
            _require(32 <= offset < length, 'invalid fileset ID offset')
            raw, nul, _ = kc[at + offset:at + length].partition(b'\0')
            _require(raw and nul, 'invalid fileset ID')
            entries.add(raw.decode('ascii'))
        at += length
    _require(at == end and len(entries) == 295, 'expected 295 distinct fileset entries')
    positive = {key for key in roots if not key.startswith('!')}
    excluded = set(roots) - positive
    _require(len(roots) == 43 and len(positive) == 41 and excluded == EXCLUSIONS, 'expected 41 roots and two exclusions')
    _require(not (positive & {key[1:] for key in excluded}), 'contradictory prelink roots')
    _require(not positive - entries, f'missing fileset roots: {sorted(positive - entries)}')
    return {'fileset_entries': len(entries), 'positive_roots': len(positive), 'excluded_roots': len(excluded)}


def _adt(data, board, identity, device, devicetree):
    _require(hashlib.sha256(data).hexdigest() == ADT_SHA256, 'decoded DeviceTree SHA-256 mismatch')
    helpers = runpy.run_path(str(device / 'scripts/extract-ios18-abi.py'))
    tree, end = helpers['parse_adt'](data)
    _require(end == len(data), 'trailing or truncated DeviceTree')
    adt = board['adt']
    # The stock /chosen contains zero-filled boot slots. These values come from the manifest, not those slots.
    chosen = adt['chosen']['u32']
    _require(int(str(board['payload']['adt']['chip_id']), 16) == int(identity['ApChipID'], 16), 'chip_id mismatch')
    _require(chosen['board-id'] == int(identity['ApBoardID'], 16), 'board-id mismatch')
    _require(chosen['security-domain'] == int(identity['ApSecurityDomain'], 16), 'security-domain mismatch')
    # The three Format-2 product aliases are derived from the identity, not literal stock DT properties.
    product = adt['product']['string']
    _require(product['unique-model'] == identity['Ap,Target'], 'unique-model mismatch')
    _require(product['sub-product-type'] == product['fdr-product-type'] == identity['Ap,ProductType'], 'product alias mismatch')
    # Check only stock-backed fields. In particular, the nuwa panel owns its radius and color gamut.
    fields = {
        'root': {'string': 'model target-type target-sub-type compatible'},
        'chosen': {'string': 'crypto-hash-method'},
        'product': {
            'string': ('product-name product-description compatible-device-fallback app-macho-architecture '
                       'partition-style artwork-device-idiom artwork-dynamic-displaymode chrome-identifier '
                       'graphics-featureset-class graphics-featureset-fallbacks baseband-chipset'),
            'u32': ('artwork-device-subtype artwork-scale-factor island-notch-location oled-display '
                    'thin-bezel large-format-phone ui-reachability'),
            'bytes': 'product-id',
        },
        'product/audio': {'u32': 'acoustic-id'},
        'product/haptics': {'u32': 'closed-loop supports-3rd-party-haptics power-control-features'},
        'baseband': {'string': 'device_type compatible', 'u32': 'class default-options', 'bytes': 'config'},
        'defaults': {'u32': 'aod-max-mem'},
    }
    count = 0
    for path, groups in fields.items():
        node = tree if path == 'root' else helpers['adt_node_by_path'](tree, path.split('/'))
        _require(node is not None, f'missing DT node {path}')
        table = adt
        for part in path.split('/'):
            table = table[part]
        selected = {kind: {k: table[kind][k] for k in keys.split()} for kind, keys in groups.items()}
        for key, expected in devicetree.typed_properties(selected):
            actual = node['props'][key]
            if path == 'root' and key == 'compatible':  # UniXNU appends its hardware DTS compatible list.
                actual = actual.split(b'\0', 1)[0] + b'\0'
            _require(actual == expected, f'DT mismatch: {path}/{key}')
            count += 1
    return count


def verify_handoff(dtb, board, device):
    """Round-trip a test-only ADT in memory. No production seed or output file."""
    from unixnu import devicetree
    _require(dtb.is_file() and not dtb.is_symlink() and 40 <= dtb.stat().st_size < 2**20, 'invalid hardware DTB')
    # A nonzero test value exercises the serializer. Never read or emit a real chip identifier.
    try:
        data = devicetree.generate(dtb, board, unique_chip_id='1')
    except (devicetree.Error, struct.error) as exc:
        raise ValueError(f'D93AP: cannot serialize hardware tree: {exc}') from exc
    tools = runpy.run_path(str(device / 'scripts/extract-ios18-abi.py'))
    tree, end = tools['parse_adt'](data)
    _require(end == len(data), 'truncated generated ADT')
    root = tree['props']
    _require(root['model'] == b'iPhone17,1\0' and root['compatible'] == b'D93AP\0xiaomi,nuwa\0qcom,sm8550\0',
             'wrong generated hardware or donor')
    for name in ('serial-number', 'mlb-serial-number'):
        _require(root[name] == board['adt']['root']['string'][name].encode() + b'\0', f'{name}: handoff mismatch')
    chosen = tools['adt_node_by_path'](tree, ['chosen'])['props']
    _require('root-matching' not in chosen and 'text-fixups' not in chosen, 'old donor handoff data')
    checks = [('chosen', 'dram-base', 0x8c0004000), ('chosen', 'dram-size', 8 << 30),
              ('chosen', 'darwinboot-memory-size', 8 << 30), ('chosen', 'chip-id', 0x8140),
              ('chosen', 'board-id', 12), ('defaults', 'aod-max-mem', 300),
              ('product', 'artwork-device-subtype', 2622), ('product/audio', 'acoustic-id', 8016)]
    for path, field, expected in checks:
        raw = tools['adt_node_by_path'](tree, path.split('/'))['props'][field]
        _require(int.from_bytes(raw, 'little') == expected, f'{path}/{field}: handoff mismatch')
    cpus = tools['adt_node_by_path'](tree, ['cpus'])['children']
    clusters = ''.join(chr(int.from_bytes(n['props']['cluster-type'], 'little')) for n in cpus)
    _require(clusters == 'EEEPPPPP', 'expected three E and five P CPUs')
    return {'bytes': len(data), 'cpu_clusters': clusters, 'memory_bytes': 8 << 30, 'test_only': True}


def verify_samples(samples: Path, board: dict, unixnu: Path, device: Path) -> dict:
    """Verify a merged board against local donor bytes; do not open an IPSW, cache or disk image."""
    scripts = (unixnu / 'scripts').resolve()
    old_bytecode = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(scripts))
    try:
        import lzfse
        from unixnu import devicetree, ipsw
    except ImportError as exc:
        raise ValueError(f'D93AP samples: missing lzfse or pinned UniXNU scripts: {exc}') from exc
    finally:
        sys.path.pop(0)
        sys.dont_write_bytecode = old_bytecode
    for module in (devicetree, ipsw):
        _require(Path(module.__file__).resolve().parent == scripts / 'unixnu', 'unexpected UniXNU module location')
    try:
        raw = _sample(samples, 'BuildManifest.plist', 471671)
        donor = board['donor']
        _require(hashlib.sha256(raw).hexdigest() == MANIFEST_SHA256 == donor['manifest_sha256'],
                 'BuildManifest.plist SHA-256 mismatch')
        manifest = plistlib.loads(raw)
        config = board['ipsw']
        identity = ipsw.Ipsw._identity(SimpleNamespace(config=config, manifest=manifest))
        _require(identity is manifest['BuildIdentities'][0] and identity['Info']['Variant'] == 'Customer Erase Install (IPSW)',
                 'expected the D93AP Customer Erase identity')
        # Compare archive metadata only. These digests are not raw volume hashes.
        windows = [identity['Manifest'][key] for key in ('OS', 'Cryptex1,SystemOS')]
        archive = {item['Info']['Path']: item['Digest'].hex() for item in windows}
        _require(archive == donor['manifest_digests'], 'OS/SystemOS manifest metadata mismatch')
        _require(tuple(config['fetch']) == COMPONENTS, 'unexpected IPSW component list')
        payload = {}
        for key in COMPONENTS:
            item = identity['Manifest'][key]
            name = Path(item['Info']['Path']).name
            raw = _sample(samples, name, SAMPLE_SIZES[key])
            _require(hashlib.sha384(raw).digest() == item['Digest'], f'{name}: manifest SHA-384 mismatch')
            _require(hashlib.sha256(raw).hexdigest() == config['sha256'][name], f'{name}: ipsw.sha256 mismatch')
            payload[key] = ipsw.im4p_payload(raw)
        counts = {}
        for key, expected in TRUST_COUNTS.items():
            data = payload[key]
            version, count = struct.unpack_from('<I16xI', data)
            _require(version == 2 and count == expected and len(data) == 24 + 24 * count, f'invalid {key} v2 module')
            counts[key] = count
        prelink = board['kernel']['prelink']
        kc = lzfse.decompress(payload['KernelCache'])
        digest = hashlib.sha256(kc).hexdigest()
        _require(digest == prelink['kernelcache_sha256'], 'decoded KernelCache SHA-256 mismatch')
        stats = _fileset(kc, prelink['roots'])
        checked = _adt(lzfse.decompress(payload['DeviceTree']), board, identity, device, devicetree)
        return {'manifest_sha256': MANIFEST_SHA256, 'verified_im4ps': len(payload), 'kernelcache_sha256': digest,
                **stats, 'adt_sha256': ADT_SHA256, 'adt_properties': checked, 'trustcache_entries': counts}
    except (OSError, KeyError, IndexError, TypeError, AttributeError, struct.error, ipsw.Error, lzfse.error) as exc:
        raise ValueError(f'D93AP samples: {exc}') from exc
