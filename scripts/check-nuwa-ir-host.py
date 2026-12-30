#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host tests of the nuwa IR blaster core (package/NuwaIrCore.h) and GENI SPI FIFO integration
(package/tests/nuwa_ir_host.c + drivers/QcomGeniSpi/GeniSpi.c). Model tests only."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'package'
DRIVER = ROOT / 'drivers/QcomGeniSpi'


def find_cc():
    for name in (os.environ.get('CC'), 'cc', 'clang', 'gcc'):
        if name:
            path = shutil.which(name)
            if path:
                return path
    return None


def main():
    cc = find_cc()
    if not cc:
        print('FAIL: no C compiler found (set CC or install cc/clang/gcc)', file=sys.stderr)
        return 1
    sources = [str(PACKAGE / 'tests/nuwa_ir_host.c'), str(DRIVER / 'GeniSpi.c')]
    base = [cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
            '-I', str(PACKAGE), '-I', str(DRIVER), *sources]
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / 'nuwa-ir-host'
        result = None
        for extra in (['-fsanitize=address,undefined'], []):
            build = subprocess.run([*base, *extra, '-o', str(exe)], capture_output=True, text=True)
            if build.returncode == 0:
                result = build
                break
        if result is None or result.returncode != 0:
            sys.stderr.write((result.stderr if result else '') + '\n')
            return 1
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stderr.write(run.stderr)
        print(run.stdout.strip())
        return 0 if run.returncode == 0 and run.stdout.startswith('PASS') else 1


if __name__ == '__main__':
    sys.exit(main())
