#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Run the D64AP/D93AP XNU source and host regressions, offline and in order.

python -B tests/run_xnu_host.py --xnu XNU --unixnu UniXNU --armcpu ArmCpu --dtb hardware.dtb

Use trusted local inputs. The probes import devicetree from --unixnu, compile
and execute host fragments from XNU and the --device sources/patches, and read
the nuwa hardware DTB and ArmCpu source. They do not execute test scripts from
--device or build an XNU image.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
TOPOLOGY = ('unixnu', 'armcpu', 'dtb')
HELPERS = ('scripts/xnu_pages.py', 'scripts/extract-ios18-abi.py', 'tests/xnu_cluster_harness.cpp')
CHECKS = (
    ('scripts/check-xnu-pages.py', ()),
    ('scripts/check-16k-memory.py', ()),
    ('tests/test_xnu_mpidr.py', TOPOLOGY),
    ('tests/test_xnu_idle.py', ('cxx', 'nm')),
    ('tests/test_xnu_block_split.py', ()),
    ('tests/test_xnu_clusters.py', (*TOPOLOGY, 'cxx')),
    ('tests/test_xnu_counters.py', ()),
)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                     allow_abbrev=False)
    for name in ('xnu', *TOPOLOGY):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--device', type=Path, default=ROOT, help='nuwa board sources (default: this checkout)')
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'g++' if os.name == 'nt' else 'c++'))
    parser.add_argument('--nm', default='nm')
    options = vars(parser.parse_args())

    # Resolve caller-relative inputs before switching to the trusted test tree.
    for name in ('xnu', 'device', *TOPOLOGY):
        options[name] = options[name].expanduser().resolve()
    if not (options['xnu'] / '.git').exists():
        parser.error('--xnu requires a local XNU git checkout')
    for name, rel in (('device', 'board.toml'), ('unixnu', 'scripts/unixnu/devicetree.py'),
                      ('armcpu', 'ArmCpu.cpp'), ('dtb', '')):
        path = options[name] / rel
        if not path.is_file() or not path.stat().st_size:
            parser.error(f'--{name}: missing or empty file: {path}')
    for name in ('cc', 'cxx', 'nm'):
        executable = shutil.which(options[name])
        if not executable:
            parser.error(f'--{name}: executable not found: {options[name]}')
        # Keep bare aliases: xnu_pages recognizes Darwin 'cc' by name. Only
        # rebase caller-relative paths; resolving clang++ symlinks changes mode.
        if os.path.dirname(options[name]):
            options[name] = os.path.abspath(executable)
    for relative in [name for name, _ in CHECKS] + list(HELPERS):
        path = ROOT / relative
        if not path.is_file() or path.resolve() != path or not path.stat().st_size:
            parser.error(f'missing or redirected check in this checkout: {relative}')

    env = dict(os.environ, GIT_NO_LAZY_FETCH='1', GIT_NO_REPLACE_OBJECTS='1')
    python = [sys.executable, '-E', '-s', '-B', '-u', '-X', 'utf8']
    if sys.flags.optimize:
        python.append('-' + 'O' * sys.flags.optimize)
    print(f'Host regressions only; board inputs: {options["device"]}', flush=True)
    for index, (relative, extra) in enumerate(CHECKS, 1):
        command = [*python, str(ROOT / relative)]
        for name in ('xnu', 'device', 'cc', *extra):
            command.extend(('--' + name, str(options[name])))
        print(f'[{index}/{len(CHECKS)}] {relative}', flush=True)
        try:
            status = subprocess.run(command, cwd=ROOT, env=env).returncode
        except OSError as exc:
            print(f'FAIL: cannot start {relative}: {exc}', file=sys.stderr)
            return 1
        if status:
            print(f'FAIL: {relative} exited {status}; stopping', file=sys.stderr)
            return status if status > 0 else 128 - status
    print(f'PASS: {len(CHECKS)} host regressions; no target build, ABI, boot or device qualification.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
