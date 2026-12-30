#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host ABI and source-hygiene gate for nuwa redwood FairPlay userland sources.

Compiles package/tests/nuwa_redwood_fp_host.c with the host C compiler
(-Wall -Wextra -Werror) and runs it against this repo. It does not compile
redwood_fpdec.c, redwood_fp_enroll.cpp, or redwood_fpd.mm, and it does not
produce a device binary.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / 'package' / 'tests' / 'nuwa_redwood_fp_host.c'
PATCH_DIR = ROOT / 'patches' / 'xnu-11417'
SERIES = PATCH_DIR / 'series'
HEADER_REL = 'bsd/dev/HakiosFairPlayCore.h'
ADDED_HEADER = PATCH_DIR / 'added' / HEADER_REL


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
    if b'\nnew file mode ' not in header:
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
            raise SystemExit(f'FAIL: {HEADER_REL} patch hunk is not a pure new file')
    return b''.join(parts)


def check_patch_payload():
    found = []
    for name in series_names():
        path = PATCH_DIR / name
        if not path.is_file():
            raise SystemExit(f'FAIL: series entry missing: {name}')
        payload = extract_new_file(path.read_bytes(), HEADER_REL)
        if payload is False:
            raise SystemExit(f'FAIL: {path.name} changes {HEADER_REL} without a new-file hunk')
        if payload is not None:
            found.append((path, payload))
    if not found:
        return
    if len(found) != 1:
        names = ', '.join(path.name for path, _payload in found)
        raise SystemExit(f'FAIL: {HEADER_REL} is added by multiple series patches: {names}')
    path, payload = found[0]
    if not ADDED_HEADER.is_file():
        raise SystemExit(f'FAIL: patch {path.name} adds {HEADER_REL} but {ADDED_HEADER} is missing')
    added = ADDED_HEADER.read_bytes()
    if added != payload:
        raise SystemExit(
            f'FAIL: {ADDED_HEADER.name} differs from the {path.name} payload '
            f'({len(added)} vs {len(payload)} bytes)')


def main():
    cc = compiler()
    if cc is None:
        raise SystemExit('FAIL: host C compiler not found (gcc/clang/cc)')
    if not HOST.is_file():
        raise SystemExit(f'FAIL: missing {HOST}')
    with tempfile.TemporaryDirectory(prefix='nuwa-redwood-fp-host-') as td:
        exe = Path(td) / 'nuwa_redwood_fp_host.exe'
        build = subprocess.run(
            [cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', str(HOST), '-o', str(exe)],
            capture_output=True, text=True,
        )
        if build.returncode != 0:
            sys.stderr.write(build.stdout)
            sys.stderr.write(build.stderr)
            raise SystemExit(build.returncode or 1)
        run = subprocess.run([str(exe), str(ROOT)], capture_output=True, text=True)
        sys.stdout.write(run.stdout)
        sys.stderr.write(run.stderr)
        if run.returncode != 0 or not run.stdout.startswith('PASS '):
            raise SystemExit(run.returncode or 1)
    check_patch_payload()


if __name__ == '__main__':
    main()
