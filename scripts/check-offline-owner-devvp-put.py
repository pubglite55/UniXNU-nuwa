#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Guard against vnode_put() being called on a vfs_devvp() result.

vfs_devvp(mount_t mp) in stock XNU is a plain accessor (`return
mp->mnt_devvp;`) and does not take an iocount reference on the mount's
device vnode, so its result must never be released with vnode_put().

Batch23 fixed six such extra vnode_put() calls that had been introduced by
the "offline owner" boot-time authorization patches (native_owner_cache_prepare
/ native_owner_data_prepare / the bsd_init root-binding audit / the shared
cache carrier check). Each extra put over-released the root/cache/data
mount's device vnode iocount on every boot, which could prematurely reclaim
that vnode and surface much later -- at shutdown/unmount -- as a
`vnode_rele_ext` usecount underflow panic (see board #699/#704).

This script statically re-checks the three patches involved so the mistake
cannot silently come back: for every `<var> = vfs_devvp(...)` assignment in
an added patch line, it fails if `vnode_put(<var>)` appears later (within
the same hunk, before <var> is reassigned from something else) without an
intervening vnode_get()/vnode_ref()/vnode_ref_ext() call on that variable.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
PATCHES = [
    ROOT / 'patches/xnu-11417/offline-owner-systemos-mount.patch',
    ROOT / 'patches/xnu-11417/offline-owner-root-binding-audit.patch',
    ROOT / 'patches/xnu-11417/offline-owner-cache-carrier.patch',
]

ASSIGN_RE = re.compile(r'\b(\w+)\s*=\s*vfs_devvp\s*\(')
SCAN_WINDOW = 40


def ref_re(name):
    return re.compile(r'\b(?:vnode_get|vnode_ref|vnode_ref_ext)\s*\(\s*' + re.escape(name) + r'\b')


def put_re(name):
    return re.compile(r'\bvnode_put\s*\(\s*' + re.escape(name) + r'\b')


def reassign_re(name):
    return re.compile(r'\b' + re.escape(name) + r'\s*=\s*(?!vfs_devvp\s*\()')


def added_lines(text):
    out = []
    for raw in text.splitlines():
        if raw.startswith('+++') or raw.startswith('---'):
            continue
        if raw.startswith('+'):
            out.append(raw[1:])
    return out


def check_file(path):
    lines = added_lines(path.read_text(encoding='utf-8'))
    violations = []
    for i, line in enumerate(lines):
        m = ASSIGN_RE.search(line)
        if not m:
            continue
        name = m.group(1)
        has_ref = ref_re(name)
        has_put = put_re(name)
        has_reassign = reassign_re(name)
        got_ref = False
        for j in range(i + 1, min(i + SCAN_WINDOW, len(lines))):
            nxt = lines[j]
            if has_ref.search(nxt):
                got_ref = True
            if has_put.search(nxt) and not got_ref:
                violations.append(
                    f'{path.name}: vnode_put({name}) follows `{name} = vfs_devvp(...)` '
                    f'(line {i + 1}) with no intervening vnode_get/vnode_ref/vnode_ref_ext'
                )
                break
            if has_reassign.search(nxt):
                break
    return violations


def main():
    all_violations = []
    checked = 0
    for p in PATCHES:
        if not p.is_file():
            raise SystemExit(f'Missing patch: {p}')
        checked += 1
        all_violations.extend(check_file(p))
    if all_violations:
        raise SystemExit(
            'offline-owner vfs_devvp()/vnode_put() regression:\n' + '\n'.join(all_violations)
        )
    print(
        f'PASS: check-offline-owner-devvp-put ({checked} patches, no vfs_devvp() '
        f'result released via vnode_put() without an intervening ref)'
    )
    return 0


if __name__ == '__main__':
    sys.exit(main())
