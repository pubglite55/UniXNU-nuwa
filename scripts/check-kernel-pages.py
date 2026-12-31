#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Check CPU page evidence in an unstripped 22G100 kernel.macho, optionally also in the FAT images.

--kernel accepts the standalone fileset or one already extracted from a FAT.
--boot and --cust are a pair. --payload also compares the complete v3 ramdisk.
requested_cpu_page records --expect, not a recovered build setting. This never
infers compile-time or runtime pages, signature chunks, or I/O units.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys

from kernel_fat import read_kernel
from kernel_pages import inspect_kernel


def verify(paths, expect, require_split=False):
    images, errors = {}, []
    result = dict(ok=False, requested_cpu_page=expect, require_split=require_split, compiled_cpu_page=None,
                  binary_cpu_page=None, runtime_cpu_page=None, runtime_user_page=None, images=images, errors=errors)
    for kind, path in paths.items():
        item = images[kind] = {'binary_cpu_page': None}
        try:
            data, payload_hash = read_kernel(path, kind)
            if payload_hash:
                item['payload_sha256'] = payload_hash
            item['kernel_sha256'] = hashlib.sha256(data).hexdigest()
            item.update(inspect_kernel(data))
            if require_split and not item['split_16k']:
                errors.append(f'{kind}: missing BCM2837 split 16K selectors')
            if item['binary_cpu_page'] != expect:
                errors.append(f"{kind}: observed {item['binary_cpu_page']} bytes, expected {expect}")
        except (OSError, ValueError, OverflowError) as exc:
            errors.append(f'{kind}: {exc}')
        finally:
            data = None
    pages = {item['binary_cpu_page'] for item in images.values()}
    if None not in pages:
        if len(pages) != 1:
            errors.append('conflicting CPU pages across kernels')
        else:
            result['binary_cpu_page'] = pages.pop()
        # Packaging can change standalone bytes. Check the inner build UUID
        # and selectors, not the outer donor UUID; FAT copies must be identical.
        if len({item['kernel_uuid'] for item in images.values()}) != 1:
            errors.append('different com.apple.kernel UUIDs')
        for role in ('native', 'user', 'kernel', 'boot_tcr'):
            if any(item.get(role) != images['kernel'].get(role) for item in images.values()):
                errors.append(f'different {role} evidence across kernels')
        if len({item['kernel_sha256'] for k, item in images.items() if k != 'kernel'}) > 1:
            errors.append('different embedded kernel bytes')
        if 'payload' in images and images['payload']['payload_sha256'] != images['boot']['payload_sha256']:
            errors.append('payload differs from boot ramdisk')
    result['ok'] = not errors
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument('--kernel', required=True, type=Path)
    parser.add_argument('--expect', required=True, type=int, choices=(4096, 16384))
    parser.add_argument('--require-split', action='store_true',
                        help='require BCM2837 16K native/TTBR0 and independent short TTBR1 tables')
    parser.add_argument('--boot', type=Path)
    parser.add_argument('--cust', type=Path)
    parser.add_argument('--payload', type=Path)
    parser.add_argument('--report', type=Path, help='also create this new JSON file (no overwrite)')
    args = parser.parse_args()
    if bool(args.boot) != bool(args.cust) or (args.payload and not args.boot):
        parser.error('--boot and --cust must be supplied together; --payload requires both')
    paths = {k: v for k, v in vars(args).items() if k in ('kernel', 'boot', 'cust', 'payload') and v}
    if args.require_split and args.expect != 16384:
        parser.error('--require-split requires --expect 16384')
    result = verify(paths, args.expect, args.require_split)
    if args.report:
        try:
            if any(args.report.resolve() == path.resolve() for path in paths.values()):
                raise ValueError('report path must differ from all inputs')
            with args.report.open('x', encoding='utf-8') as out:
                json.dump(result, out, indent=2)
                out.write('\n')
        except (OSError, ValueError) as exc:
            result['errors'].append(f'report: {exc}')
            result['ok'] = False
    print(json.dumps(result, indent=2))
    for message in result['errors']:
        print(f'kernel pages: {message}', file=sys.stderr)
    return 0 if result['ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
