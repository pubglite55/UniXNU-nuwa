#!/usr/bin/env python3
"""Host test for the nuwa SSC/ADSP sensor stack (no hardware, no vendor data).

Compiles package/tests/nuwa_sensors_host.c with the portable sensor sources (protobuf/QMI codec, manager, HID policy,
SSCPACK1 pack parser, FastRPC metadata/policy, QcomQrtr and ShengQrtr with a stub GLINK channel) and runs it.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'


def find_cc(name):
    if name:
        found = shutil.which(name)
        return found or name
    for candidate in ('clang', 'gcc', 'cc'):
        found = shutil.which(candidate)
        if found:
            return found
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=None, help='C compiler (default: clang, gcc or cc from PATH)')
    parser.add_argument('--no-sanitize', action='store_true')
    args = parser.parse_args()
    cc = find_cc(args.cc)
    if not cc:
        print('FAIL nuwa sensors host: no C compiler found', file=sys.stderr)
        return 1
    san = []
    if not args.no_sanitize and os.name != 'nt' and 'clang' in Path(cc).name:
        san = ['-fsanitize=address,undefined']
    suffix = '.exe' if os.name == 'nt' else ''
    sources = [
        PACKAGE / 'tests/nuwa_sensors_host.c',
        PACKAGE / 'NuwaSensorsProto.c',
        PACKAGE / 'NuwaSensorsCore.c',
        PACKAGE / 'NuwaSensorsHid.c',
        PACKAGE / 'NuwaSensorsPack.c',
        PACKAGE / 'NuwaSensorsRpc.c',
        PACKAGE / 'QcomQrtr.c',
        PACKAGE / 'ShengQrtr.c',
    ]
    with tempfile.TemporaryDirectory(prefix='nuwa-sensors-host-') as td:
        exe = Path(td) / ('nuwa_sensors_host' + suffix)
        cmd = [cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san, '-I', str(PACKAGE),
               *[str(s) for s in sources], '-o', str(exe)]
        result = subprocess.run(cmd, text=True, capture_output=True)
        if result.returncode != 0:
            print(result.stdout + result.stderr, file=sys.stderr)
            print('FAIL nuwa sensors host: compile failed', file=sys.stderr)
            return 1
        run = subprocess.run([str(exe)], text=True, capture_output=True)
        output = (run.stdout or '') + (run.stderr or '')
        lines = output.strip().splitlines()
        if run.returncode != 0:
            print(output, file=sys.stderr)
            print('FAIL nuwa sensors host: test failed', file=sys.stderr)
            return 1
        print(lines[-1] if lines else 'PASS nuwa sensors host')
        return 0


if __name__ == '__main__':
    raise SystemExit(main())
