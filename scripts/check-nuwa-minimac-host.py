#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host gate for the nuwa MiniMAC policy header.

Compiles package/tests/nuwa_minimac_host.c with gcc -std=c11 -Wall -Wextra -Werror
and runs it. If patches/xnu-11417/added/bsd/kern/MiniSandboxPolicyCore.h is
missing, the C gate uses its in-file contract oracle and prints
`PASS N checks header-absent` (do not treat that as kernel-header coverage).
When the header exists it is included directly and must match that contract.

Also checks LF / BOM / trailing whitespace and donor-token leaks on MiniMAC
header, kern_minimac.c, and minimac patch payloads, and byte-parity between a
series `new file` hunk and the added/ copy.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / 'package' / 'tests' / 'nuwa_minimac_host.c'
PATCH_DIR = ROOT / 'patches' / 'xnu-11417'
SERIES = PATCH_DIR / 'series'
HEADER_REL = 'bsd/kern/MiniSandboxPolicyCore.h'
SOURCE_REL = 'bsd/kern/kern_minimac.c'
ADDED_HEADER = PATCH_DIR / 'added' / HEADER_REL
ADDED_SOURCE = PATCH_DIR / 'added' / SOURCE_REL

BANNED = (
    b'xnu-' + b'12377',
    b'XNU-' + b'12377',
    b'25.6' + b'.0',
    b'T81' + b'50',
    b'0x81' + b'50',
    b'/red' + b'wood',
)


def compiler():
    for name in ('gcc', 'clang', 'cc'):
        found = shutil.which(name)
        if found:
            return found
    return None


def series_names():
    if not SERIES.is_file():
        raise SystemExit(f'FAIL: missing {SERIES}')
    names = []
    for raw in SERIES.read_text(encoding='utf-8').splitlines():
        name = raw.split('#', 1)[0].strip()
        if name:
            names.append(name)
    return names


def extract_new_file(patch: bytes, rel: str):
    marker = f'diff --git a/{rel} b/{rel}'.encode('ascii')
    start = patch.find(marker)
    if start < 0:
        return None
    nxt = patch.find(b'\ndiff --git ', start + len(marker))
    block = patch[start:] if nxt < 0 else patch[start:nxt]
    header = block.split(b'\n@@', 1)[0]
    if b'\nnew file mode ' not in header and not header.startswith(b'new file mode '):
        return False
    in_hunk = False
    parts = []
    for line in block.split(b'\n'):
        if line.startswith(b'@@'):
            in_hunk = True
            continue
        if not in_hunk:
            continue
        if line.startswith(b'\\'):
            if parts and parts[-1].endswith(b'\n'):
                parts[-1] = parts[-1][:-1]
            continue
        if line.startswith(b'+'):
            parts.append(line[1:] + b'\n')
            continue
        if line.startswith(b'-') or line.startswith(b' '):
            raise SystemExit(f'FAIL: {rel} patch hunk is not a pure new file')
    return b''.join(parts)


def hygiene(path: Path, label: str, tokens: bool):
    data = path.read_bytes()
    if data.startswith(b'\xef\xbb\xbf'):
        raise SystemExit(f'FAIL: {label} has a UTF-8 BOM')
    if b'\r' in data:
        raise SystemExit(f'FAIL: {label} contains CR')
    for i, line in enumerate(data.split(b'\n'), 1):
        if line.endswith(b' ') or line.endswith(b'\t'):
            raise SystemExit(f'FAIL: {label} trailing whitespace on line {i}')
    if tokens:
        for token in BANNED:
            if token in data:
                shown = token.decode('ascii')
                raise SystemExit(f'FAIL: {label} contains donor token {shown}')
    return data


def check_new_file_parity(rel: str, added: Path):
    found = []
    for name in series_names():
        path = PATCH_DIR / name
        if not path.is_file():
            raise SystemExit(f'FAIL: series entry missing: {name}')
        payload = extract_new_file(path.read_bytes(), rel)
        if payload is False:
            raise SystemExit(f'FAIL: {path.name} changes {rel} without a new-file hunk')
        if payload is not None:
            found.append((path, payload))
    if not found:
        return
    if len(found) != 1:
        names = ', '.join(path.name for path, _payload in found)
        raise SystemExit(f'FAIL: {rel} is added by multiple series patches: {names}')
    path, payload = found[0]
    if not added.is_file():
        raise SystemExit(f'FAIL: patch {path.name} adds {rel} but {added} is missing')
    on_disk = added.read_bytes()
    if on_disk != payload:
        raise SystemExit(
            f'FAIL: {added.name} differs from the {path.name} payload '
            f'({len(on_disk)} vs {len(payload)} bytes)')
    for token in BANNED:
        if token in payload:
            shown = token.decode('ascii')
            raise SystemExit(f'FAIL: {path.name} payload {rel} contains donor token {shown}')


def minimac_patch_paths():
    paths = []
    if not PATCH_DIR.is_dir():
        return paths
    for path in sorted(PATCH_DIR.glob('*minimac*')):
        if path.is_file():
            paths.append(path)
    return paths


def check_sources():
    hygiene(HOST, HOST.name, tokens=True)
    hygiene(Path(__file__).resolve(), Path(__file__).name, tokens=True)
    if ADDED_HEADER.is_file():
        hygiene(ADDED_HEADER, ADDED_HEADER.name, tokens=True)
    if ADDED_SOURCE.is_file():
        hygiene(ADDED_SOURCE, ADDED_SOURCE.name, tokens=True)
    for path in minimac_patch_paths():
        hygiene(path, path.name, tokens=True)
    check_new_file_parity(HEADER_REL, ADDED_HEADER)
    check_new_file_parity(SOURCE_REL, ADDED_SOURCE)


def main():
    cc = compiler()
    if cc is None:
        raise SystemExit('FAIL: host C compiler not found (gcc/clang/cc)')
    if not HOST.is_file():
        raise SystemExit(f'FAIL: missing {HOST}')
    check_sources()
    cmd = [cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2']
    header_present = ADDED_HEADER.is_file()
    if header_present:
        cmd.append('-I' + str(ADDED_HEADER.parent))
    else:
        cmd.append('-DNUWA_MINIMAC_HEADER_MISSING=1')
    with tempfile.TemporaryDirectory(prefix='nuwa-minimac-host-') as td:
        exe = Path(td) / 'nuwa_minimac_host.exe'
        cmd.extend([str(HOST), '-o', str(exe)])
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            sys.stderr.write(build.stdout)
            sys.stderr.write(build.stderr)
            raise SystemExit(build.returncode or 1)
        run = subprocess.run([str(exe), str(ROOT)], capture_output=True, text=True)
        sys.stdout.write(run.stdout)
        sys.stderr.write(run.stderr)
        if run.returncode != 0 or not run.stdout.startswith('PASS '):
            raise SystemExit(run.returncode or 1)
        if header_present and 'header-absent' in run.stdout:
            raise SystemExit('FAIL: header is present but the gate used the absent oracle')
        if not header_present and 'header-absent' not in run.stdout:
            raise SystemExit('FAIL: header is absent but the gate did not say header-absent')


if __name__ == '__main__':
    main()
