#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host-verify the incremental SM8550 DPU 9.0 nuwa adaptation.

Runs:
  1. drivers/Sm8550Dpu9/tests/test_sm8550_dpu9.cpp (ported upstream kit test)
  2. drivers/Sm8550Dpu9/tests/test_nuwa_dpu9.cpp (nuwa 1440x3200 / P3 / VFP DCS cases)
  3. drivers/Sm8550Dpu9/tests/test_nuwa_dpu9_geometry.cpp against NativeDpuGeometry.h
     extracted from patches/gopframebuffer/0016-nuwa-dpu9-aspect-fit-geometry.patch
     when a patched GopFramebuffer checkout is not present.
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / 'patches/gopframebuffer/0016-nuwa-dpu9-aspect-fit-geometry.patch'


def extract_geometry_header(patch: Path, out_dir: Path) -> Path:
    lines = patch.read_text(encoding='utf-8', errors='replace').splitlines()
    marker = '+++ b/NativeDpuGeometry.h'
    start = None
    for i, line in enumerate(lines):
        if line == marker:
            start = i + 1
            break
    if start is None:
        raise SystemExit(f'{patch}: missing {marker}')
    body = []
    for line in lines[start:]:
        if line.startswith('diff --git '):
            break
        if line.startswith('@@'):
            continue
        if line.startswith('+'):
            body.append(line[1:])
    if not body:
        raise SystemExit(f'{patch}: empty NativeDpuGeometry.h body')
    header = out_dir / 'NativeDpuGeometry.h'
    header.write_text('\n'.join(body) + '\n', encoding='utf-8', newline='\n')
    return header


def find_geometry_dir(arg):
    candidates = []
    if arg:
        candidates.append(Path(arg).resolve())
    candidates += [
        ROOT / 'drivers/GopFramebuffer',
        ROOT.parent / 'drivers/GopFramebuffer',
        ROOT.parents[1] / '.tmp/GopFramebuffer-upstream',
    ]
    for cand in candidates:
        if (cand / 'NativeDpuGeometry.h').is_file():
            return cand, None
    return None, None


def run(cmd):
    subprocess.run(cmd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gop-source', help='Directory with patched NativeDpuGeometry.h')
    parser.add_argument('--source', help='Explicit NativeDpuGeometry.h path')
    args = parser.parse_args()
    cxx = os.environ.get('CXX', 'g++')
    base = ['-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror']

    # Static checks that the Gop geometry patch is present and wired.
    patch_text = PATCH.read_text(encoding='utf-8', errors='replace')
    for marker in ('NativeDpuGeometry.h', 'computeScaleGeometry', 'dpuAspectFit', 'dpu-aspect',
                   'srcY', 'pipeSrcX[k]'):
        if marker not in patch_text:
            raise SystemExit(f'{PATCH.name}: missing required marker {marker!r}')

    with tempfile.TemporaryDirectory(prefix='nuwa-dpu9-') as td:
        td_path = Path(td)
        if args.source:
            geom_dir = Path(args.source).resolve().parent
        else:
            geom_dir, _ = find_geometry_dir(args.gop_source)
            if geom_dir is None:
                geom_dir = td_path
                extract_geometry_header(PATCH, geom_dir)

        kit_dir = ROOT / 'drivers/Sm8550Dpu9'
        exe = td_path / ('host.exe' if os.name == 'nt' else 'host')
        for test, include in (
            (kit_dir / 'tests/test_sm8550_dpu9.cpp', kit_dir / 'dpu'),
            (kit_dir / 'tests/test_nuwa_dpu9.cpp', kit_dir),
            (kit_dir / 'tests/test_nuwa_dpu9_geometry.cpp', geom_dir),
        ):
            run([cxx, *base, '-I', str(include), str(test), '-o', str(exe)])
            run([str(exe)])
    print('PASS: nuwa DPU9 host checks (kit + nuwa 1440x3200 + aspect geometry)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
