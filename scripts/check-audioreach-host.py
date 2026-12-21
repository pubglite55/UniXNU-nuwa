#!/usr/bin/env python3
"""Host tests of the graph manager commands (package/tests/audioreach_host.c). Model tests only."""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--work-dir', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    package = root / 'kits/sheng' if (root / 'kits/sheng').is_dir() else root / 'package'
    flags = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']
    with tempfile.TemporaryDirectory() as td:
        work = args.work_dir if args.work_dir is not None else Path(td)
        work.mkdir(parents=True, exist_ok=True)
        exe = work / ('audioreach-host' + ('.exe' if sys.platform == 'win32' else ''))
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g', *flags,
                        str(package / 'tests/audioreach_host.c'), str(package / 'ShengGpr.c'),
                        str(package / 'ShengAudioReach.c'), '-o', str(exe)], check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stderr.write(result.stderr)
    print(result.stdout.strip())
    sys.exit(0 if result.returncode == 0 and result.stdout.startswith('PASS') else 1)


if __name__ == '__main__':
    main()
