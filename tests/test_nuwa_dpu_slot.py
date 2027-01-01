#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host-only fault injection for GopFramebuffer patch 0020 (DPU slot quarantine).

python -B tests/test_nuwa_dpu_slot.py [--gop-source PATH] [--cxx g++]

The checker applies the gopframebuffer patch series (0010..0020) to a
disposable copy of GopFramebuffer@53f49cd, extracts the real
DirectSlot/directSlot/dpuSlotUsable code from NativeLegacyDisplay.cpp, and
compiles tests/nuwa_dpu_slot.cpp with C++17 and gnu++2b, at -O0 and -O2, for
both 4 KiB and 16 KiB CPU page sizes. The fake SMMU models NativeUfs
native_ufs_dpu_map() writing the L3 entries and slot page count before the TLB
sync can fail. No Apple SDK, network, device or real memory is used.
"""
import argparse
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
PATCH_DIR = ROOT / 'patches/gopframebuffer'
PATCH_0020 = PATCH_DIR / '0020-nuwa-dpu-slot-quarantine.patch'

HELPERS_ANCHOR = '// Direct-scanout slot safety:'
CLASS_FORWARD = 'class NativeLegacyDisplay;'
STRUCT_START = '    struct DirectSlot {'
STRUCT_END = '    };'
VALID_START = '    static bool validUbwcCoverage('
USABLE_START = '    bool dpuSlotUsable(int slot) const {'
USABLE_END = '    // The slot that holds this surface'
DIRECT_START = '    int directSlot(OSObject *surface,IOMemoryDescriptor *memory) {'
DIRECT_END = "    // A provider's failed query is not completion"

GOP_CANDIDATES = (
    ROOT / 'drivers/GopFramebuffer',
    ROOT.parent / 'UniXNU/drivers/GopFramebuffer',
    ROOT.parents[1] / '.tmp/pc-GopFramebuffer',
    ROOT.parents[1] / '.tmp/GopFramebuffer-upstream',
)


def require(ok, message):
    if not ok:
        raise SystemExit('test_nuwa_dpu_slot: FAILED: ' + message)


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def git_archive(repo, target):
    data = subprocess.check_output(['git', '-C', str(repo), 'archive', 'HEAD'])
    with tarfile.open(fileobj=io.BytesIO(data)) as tf:
        tf.extractall(target)


def patched_source(gop_source, tmp):
    """Return NativeLegacyDisplay.cpp after applying 0010..0020 to the base."""
    candidates = [Path(gop_source).resolve()] if gop_source else list(GOP_CANDIDATES)
    repo = None
    for cand in candidates:
        if (cand / '.git').exists() and (cand / 'NativeLegacyDisplay.cpp').is_file():
            repo = cand
            break
    require(repo is not None,
            'no GopFramebuffer@53f49cd checkout found; pass --gop-source PATH')
    tree = tmp / 'gop'
    tree.mkdir()
    git_archive(repo, tree)
    for patch in sorted(PATCH_DIR.glob('*.patch')):
        require(b'\r\n' not in patch.read_bytes(), f'{patch.name} contains CRLF')
        res = subprocess.run(['git', 'apply', str(patch)], cwd=tree,
                             capture_output=True, text=True)
        require(res.returncode == 0, f'{patch.name} failed to apply: {res.stderr.strip()}')
    return tree / 'NativeLegacyDisplay.cpp'


def extract_between(text, start, end, what):
    pos = text.find(start)
    require(pos >= 0, f'missing {what} start anchor')
    stop = text.find(end, pos + len(start))
    require(stop > pos, f'missing {what} end anchor')
    return text[pos:stop]


def extract_actual(source):
    helpers = extract_between(source, HELPERS_ANCHOR, CLASS_FORWARD, 'slot helpers')
    pos = source.index(STRUCT_START)
    end = source.index(STRUCT_END, pos) + len(STRUCT_END) + 1
    struct = source[pos:end]
    valid = extract_between(source, VALID_START, USABLE_START, 'validUbwcCoverage')
    usable = extract_between(source, USABLE_START, USABLE_END, 'dpuSlotUsable')
    direct = extract_between(source, DIRECT_START, DIRECT_END, 'directSlot')
    return helpers, struct + valid, usable + direct


def static_checks(source, patch_text):
    code = strip_comments(source)
    for marker in ('gDpuSlotLatched', 'gDpuSlotMapClaim', '__atomic_compare_exchange_n',
                   'dpuSlotUsable', 'dpuQuarantine', 'dpuSlotLatchFailure', 'dpuSlotLatchedNow'):
        require(marker in source, f'patched source missing marker {marker!r}')
    # One definition plus one call from the map failure path.
    require(code.count('dpuSlotLatchFailure()') == 2,
            'dpuSlotLatchFailure must be defined once and called from exactly the map failure path')
    failure = extract_between(code, 'const uint32_t iova=native_ufs_dpu_map', 'const uint64_t firstPa=', 'map failure block')
    require('dpuSlotLatchFailure()' in failure, 'latch must be set when native_ufs_dpu_map returns 0')
    require('dpuQuarantine=' in failure and 'surface->retain()' in failure and 'memory->retain()' in failure,
            'failed candidate must stay pinned in quarantine')
    require('memory->complete()' not in failure and 'compMem->complete()' not in failure,
            'failed candidate must not complete its memory descriptor')
    require(code.count('native_ufs_dpu_map(') == 2,
            'native_ufs_dpu_map must have one declaration and one call site (no rollback map call)')
    require(code.count('native_ufs_dpu_map(unsigned(pick),directPages,count)') == 1,
            'unexpected native_ufs_dpu_map arguments')
    require('dpuSlotClaimMap()' in code and 'dpuSlotReleaseMap()' in code,
            'global map CAS claim/release missing')
    require('__atomic_compare_exchange_n(&gDpuSlotMapClaim' in code,
            'global map claim must use an atomic CAS')
    direct = strip_comments(extract_between(source, DIRECT_START, DIRECT_END, 'directSlot body'))
    require(direct.count('dpuSlotReleaseMap()') >= 6, 'every directSlot return path must release the claim')
    for anchor in ('void tryStageNext() {', 'void flipStagedNow() {',
                   'void advanceStagedFence() {',
                   'const int slot=dpuSlotLatchedNow()?-1:directSlot(surface,memory)'):
        require(anchor in code, f'missing guard anchor {anchor!r}')
    flip = extract_between(code, 'void flipStagedNow() {', 'void advanceStagedFence()', 'flipStagedNow')
    require('if(!dpuSlotUsable(stagedSlot))' in flip and
            flip.index('dpuSlotUsable(stagedSlot)') < flip.index('flipScaled('),
            'staged flip guard must precede the flip')
    advance = extract_between(code, 'void advanceStagedFence() {', 'void tryStageNext() {', 'advanceStagedFence')
    require('if(!dpuSlotUsable(stagedSlot))' in advance and
            advance.index('dpuSlotUsable(stagedSlot)') < advance.index('gpuWrote(stagedRequest'),
            'staged fence guard must precede gpuWrote')
    try_stage = extract_between(code, 'void tryStageNext() {', 'void armLatchTimer(', 'tryStageNext')
    first_line = try_stage.split('{', 1)[1].lstrip('\n').split('\n', 1)[0]
    require('dpuSlotLatchedNow()' in first_line,
            'pre-staging must check the latch first')
    boot = extract_between(code, 'if(bootFlushPending) {', 'if(!latchRequest)return;', 'boot flush branch')
    require('dpuSlotLatchFailure' not in boot and 'dpuSlotLatched' not in boot and 'directFault' not in boot,
            'boot flush timeout must not latch a permanent failure')
    require('bootFlushPending=false' in boot and 'kickSwapQueue()' in boot,
            'boot flush timeout recovery must stay intact')
    cancel = extract_between(code, 'bool cancelSwapsAfterTimeout() override {', 'return false;', 'cancelSwapsAfterTimeout')
    require('dpuSlotLatchFailure' not in cancel and 'dpuSlotLatched' not in cancel,
            'normal swap cancellation must not latch a permanent failure')
    power = extract_between(code, 'IOReturn setPowerState(', 'void registerService(', 'setPowerState')
    require('dpuSlotLatchFailure' not in power and 'dpuSlotLatched' not in power,
            'normal power transitions must not latch a permanent failure')
    added = '\n'.join(line[1:] for line in patch_text.splitlines()
                      if line.startswith('+') and not line.startswith('+++'))
    added_code = strip_comments(added)
    for forbidden in ('kVig', 'bootMapping', '0x4000', '0x6000', '0xae01000', '0xb8000000',
                      '0x10000000', 'protectionBits', 'thermal', 'PMstop'):
        require(forbidden not in added_code, f'patch 0020 must not add address/thermal/PM change {forbidden!r}')
    require('nullptr,0' not in added_code, 'patch 0020 must not call map(slot,nullptr,0)')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gop-source', type=Path, help='GopFramebuffer@53f49cd checkout')
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
    args = parser.parse_args()
    cxx = shutil.which(args.cxx) or args.cxx
    require(PATCH_0020.is_file(), 'missing 0020 patch')
    patch_text = PATCH_0020.read_text(encoding='utf-8')
    require(b'\r\n' not in PATCH_0020.read_bytes(), '0020 patch contains CRLF')

    with tempfile.TemporaryDirectory(prefix='nuwa-dpu-slot-') as name:
        tmp = Path(name)
        source = patched_source(args.gop_source, tmp).read_text(encoding='utf-8')
        static_checks(source, patch_text)
        helpers, defs, methods = extract_actual(source)
        (tmp / 'slot_helpers.inc').write_text(helpers, encoding='utf-8', newline='\n')
        (tmp / 'slot_defs.inc').write_text(defs, encoding='utf-8', newline='\n')
        (tmp / 'slot_methods.inc').write_text(methods, encoding='utf-8', newline='\n')

        suffix = '.exe' if os.name == 'nt' else ''
        env = dict(os.environ)
        for std in ('c++17', 'gnu++2b'):
            for opt in ('-O0', '-O2'):
                for page in (4096, 16384):
                    exe = tmp / f'host-{std}-{opt}-{page}{suffix}'
                    cmd = [cxx, '-std=' + std, opt, '-Wall', '-Wextra', '-Werror',
                           f'-DNUWA_TEST_PAGE_SIZE={page}',
                           '-I', str(tmp), str(HERE / 'nuwa_dpu_slot.cpp'), '-o', str(exe)]
                    subprocess.run(cmd, check=True, cwd=tmp, env=env)
                    out = subprocess.run([str(exe)], check=True, cwd=tmp, env=env,
                                         capture_output=True, text=True)
                    require(f'{page}-byte CPU pages' in out.stdout,
                            f'unexpected harness output for {std} {opt} {page}')
                    print(f'PASS: {std} {opt} page={page} {out.stdout.strip()}', flush=True)
    print('PASS: nuwa DPU slot quarantine host checks (c++17/gnu++2b, -O0/-O2, 4K/16K)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
