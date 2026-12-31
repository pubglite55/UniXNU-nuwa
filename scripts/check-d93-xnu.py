#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Check D93AP's bring-up subset against pristine XNU blobs and compile its actual stack macros."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

from d93_profile import DEVICE, PROFILE, read_toml, require


def apply_series(xnu, work):
    revision = read_toml(PROFILE / 'profile.toml')['os']['xnu_revision']
    git = ['git', '-C', str(xnu)]
    require(subprocess.check_output([*git, 'rev-parse', 'HEAD'], text=True).strip() == revision,
            f'expected XNU at {revision}')
    series = PROFILE / 'patches/xnu/series'
    entries = [line.strip() for line in series.read_text(encoding='utf-8').splitlines()
               if line.strip() and not line.lstrip().startswith('#')]
    require(len(entries) == len(set(entries)) and entries, 'empty or duplicate patch series')
    loaded = set()
    for entry in entries:
        require(re.fullmatch(r'device:patches/xnu-11417/[a-z0-9.-]+\.patch', entry), f'bad patch: {entry}')
        patch = DEVICE / entry.removeprefix('device:')
        # Only read original blobs; git apply operates in the temporary tree, never in the XNU checkout.
        for rel in re.findall(r'^--- a/([^\s]+)', patch.read_text(encoding='utf-8'), re.M):
            path = work / rel
            require(path.resolve().is_relative_to(work), f'invalid source path: {rel}')
            if rel in loaded:
                continue
            loaded.add(rel)
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open('xb') as stream:
                subprocess.run([*git, 'show', f'{revision}:{rel}'], stdout=stream, check=True)
            if rel.endswith('.sh'):
                path.chmod(0o755)
        subprocess.run(['git', 'apply', str(patch)], cwd=work, check=True)
    print(f'PASS: applied {len(entries)} patches to XNU {revision}; no kernel build')


def check_stacks(header, cc):
    text = header.read_text(encoding='utf-8')
    begin = text.index('#if KASAN\n/* Increase the stack sizes')
    macros = text[begin:text.index('#define INTSTACK_SIZE', begin)]
    modes = [('RELEASE', 0, 0, 0, 16384), ('DEVELOPMENT', 1, 0, 0, 32768),
             ('DEBUG', 0, 1, 0, 32768), ('KASAN', 1, 1, 1, 65536)]
    for name, dev, debug, kasan, size in modes:
        for page in (4096, 16384):
            code = (f'#define DEVELOPMENT {dev}\n#define DEBUG {debug}\n#define KASAN {kasan}\n'
                    f'#define __ARM_16K_PG__ {int(page == 16384)}\n{macros}\n'
                    f'_Static_assert(KERNEL_STACK_SIZE == {size}, "{name} page={page}");\n')
            subprocess.run([cc, '-std=c11', '-Wall', '-Werror', '-x', 'c', '-fsyntax-only', '-'],
                           input=code.encode(), check=True)
        print(f'PASS: {name} stack = {size} B, 4 KiB and 16 KiB page modes')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--xnu', type=Path, required=True, help='local XNU checkout at the pinned revision')
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='nuwa-d93-xnu-') as td:
        work = Path(td).resolve()
        apply_series(args.xnu.resolve(), work)
        check_stacks(work / 'osfmk/mach/arm/vm_param.h', args.cc)


if __name__ == '__main__':
    main()
