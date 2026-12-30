#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host test for the nuwa SSC/ADSP sensor stack (no hardware, no vendor data).

Compiles package/tests/nuwa_sensors_host.c with the portable sensor sources (protobuf/QMI codec, manager, HID policy,
SSCPACK1 pack parser, FastRPC metadata/policy, QcomQrtr and ShengQrtr with a stub GLINK channel) plus the vendored
drivers/QcomQshSensors FastRPC file service and pack parser, and runs it. --pack feeds an optional SSCPACK1 file
through the parser (skipped when absent).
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


SENSOR_KIT_HEADERS = ('QcomQshPb.h', 'QcomQshAls.h', 'QcomAlsHidCore.h')


def find_soc_kits():
    """The SM8550 SoC kit headers (sensors/QcomQshPb.h, QcomQshAls.h and QcomAlsHidCore.h) are a second implementation of
    the same QMI 0x190/SSC codec used as an interop oracle. They are staged under kits/Sm8550Platform in the CI tree or
    sit in the sibling UniXNU-sm8550-common checkout; only a complete header set enables the interop checks, otherwise
    they are skipped (never a failure)."""
    for candidate in (ROOT / 'kits/Sm8550Platform', ROOT.parent / 'UniXNU-sm8550-common/kits/Sm8550Platform'):
        if all((candidate / 'sensors' / name).is_file() for name in SENSOR_KIT_HEADERS):
            return candidate
    return None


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
    parser.add_argument('--pack', default=None,
                        help='optional SSCPACK1 sensors pack (e.g. a built sensors-pack.bin); the pack-file checks '
                             'are skipped unless the given path exists')
    args = parser.parse_args()
    cc = find_cc(args.cc)
    if not cc:
        print('FAIL nuwa sensors host: no C compiler found', file=sys.stderr)
        return 1
    san = []
    if not args.no_sanitize and os.name != 'nt' and 'clang' in Path(cc).name:
        san = ['-fsanitize=address,undefined']
    soc = find_soc_kits()
    kit_flags = []
    if soc:
        kit_flags = ['-I', str(soc / 'sensors'), '-DNUWA_SENSORS_KIT_INTEROP=1']
    else:
        print('SKIP nuwa sensors kit interop: sm8550-common sensors kits not found')
    qsh = ROOT / 'drivers/QcomQshSensors'
    qsh_inputs = ('SensorsPack.c', 'SensorsRpc.c', 'SensorsPack.h', 'SensorsRpc.h', 'SensorsText.h')
    qsh_flags = []
    qsh_sources = []
    if all((qsh / name).is_file() for name in qsh_inputs):
        qsh_sources = [qsh / 'SensorsPack.c', qsh / 'SensorsRpc.c']
        qsh_flags = ['-I', str(qsh), '-DNUWA_SENSORS_QSH_RPC=1']
    else:
        print('SKIP nuwa sensors QSH RPC: drivers/QcomQshSensors sources not found')
    suffix = '.exe' if os.name == 'nt' else ''
    sources = [
        PACKAGE / 'tests/nuwa_sensors_host.c',
        PACKAGE / 'NuwaSensorsProto.c',
        PACKAGE / 'NuwaSensorsCore.c',
        PACKAGE / 'NuwaSensorsCompass.c',
        PACKAGE / 'NuwaSensorsHid.c',
        PACKAGE / 'NuwaSensorsPack.c',
        PACKAGE / 'NuwaSensorsRpc.c',
        PACKAGE / 'QcomQrtr.c',
        PACKAGE / 'ShengQrtr.c',
        *qsh_sources,
    ]
    with tempfile.TemporaryDirectory(prefix='nuwa-sensors-host-') as td:
        exe = Path(td) / ('nuwa_sensors_host' + suffix)
        cmd = [cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', *san, '-I', str(PACKAGE), *kit_flags,
               *qsh_flags, *[str(s) for s in sources], '-o', str(exe)]
        result = subprocess.run(cmd, text=True, capture_output=True)
        if result.returncode != 0:
            print(result.stdout + result.stderr, file=sys.stderr)
            print('FAIL nuwa sensors host: compile failed', file=sys.stderr)
            return 1
        run_args = [str(exe)]
        if args.pack:
            pack = Path(args.pack).expanduser()
            if pack.is_file():
                run_args += ['--pack', str(pack.resolve())]
            else:
                print(f'SKIP nuwa sensors qsh pack: file not found: {args.pack}')
        else:
            print('SKIP nuwa sensors qsh pack: no --pack given')
        run = subprocess.run(run_args, text=True, capture_output=True)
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
