#!/usr/bin/env python3
"""Static checks for the nuwa GopFramebuffer@53f49cd and Adreno740@9bf91609 patch series.

UniXNU@6a8a363 upstreamed the prior GopFramebuffer 0001-0009/0011-0015 and Adreno740 0001-0010
correctness backports into GopFramebuffer@53f49cd and Adreno740@0bd6c5e, and nuwa advances
Adreno740 to 9bf91609 (upstream IFPC/preempt/SMMU OOB hooks + UBWQ companion). This gate verifies:
  - nuwa's remaining deduplicated patches are present, LF-only, and carry required nuwa markers
    (iOS display attributes, DPU9 QSEED3.2 aspect-fit scaler + extern native_legacy_last_display_wait,
    120fps HW VBlank latch pacing, unmatched-surface global fence fallback, and Adreno740
    importRwCoherentEnabled default OFF for Batch20 Photos/UI magenta rollback);
  - when upstream GopFramebuffer / Adreno740 checkouts are available, all upstreamed markers
    still exist and the nuwa patch stacks apply cleanly in sequence;
  - strong standby fence hooks exist in package/NuwaPanelProbe.cpp, CI applies the patch loops
    with empty-glob guards, display manifests track NativeDpuBackend.h and NATIVE_LEGACY_PROTECTION_BITS,
    and board.toml keeps forbidden GPU scheduling args out.
"""
import argparse
import io
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parents[1]

GOP_PATCHES = (
    '0010-ios-display-attributes.patch',
    '0016-nuwa-dpu9-aspect-fit-geometry.patch',
    '0017-120fps-vblank-latch-pacing.patch',
    '0018-surface-fence-unmatched-global-fallback.patch',
    '0019-nuwa-dual-vig-scaler-continuity.patch',
    '0020-nuwa-dpu-slot-quarantine.patch',
)
GOP_PATCH_MARKERS = (
    'publishDisplayAttributesIOS',
    'colorRemapMode=0;',
    '__DATA_CONST,__const',
    'NativeDpuGeometry.h',
    'computeScaleGeometry',
    'dpuAspectFit',
    'native_legacy_direct[32]',
    'extern "C" volatile uint64_t native_legacy_last_display_wait;',
    'fb-logical-w',
    'Hardware VBlank is an exact latch reference',
    'latchCoarseWake=false;',
    'lastHwVblankTs',
    'const uint64_t effInt=measuredPeriod?measuredPeriod:vsyncInterval;',
    'if(latchRequest || bootFlushPending)',
    'gop-fence-missed-global',
    'gopFenceMissedGlobal',
    'NATIVE_DPU_GEOMETRY_SEAM',
    'pipeFetchW',
    'phaseInitX',
    'phaseStepX',
    'seamPhaseErrorX',
    'gDpuSlotMapClaim',
    'gDpuSlotLatched',
    'dpuSlotLatchFailure',
    'dpuSlotUsable',
    'dpuQuarantine',
)
GOP_UPSTREAM_MARKERS = (
    'NATIVE_LEGACY_PROTECTION_BITS',
    'NATIVE_LEGACY_MACOS',
    'native_legacy_panel_off=0',
    'sheng_display_standby_notify',
    'sheng_display_standby_wait_awake',
    'PeriodEstimator',
    'measuredPeriod',
    'legacyRelbufInfoEnabled',
    'SupportRelbufInfoCb',
    'native_adreno_ring_done_lockfree',
    'lockFreeOnly',
    'NativeDpuBackend.h',
    'LatchupBroken',
    'native_adreno_both_rings_fences',
    'native_adreno_scanout_busy',
    'native_adreno_scanout_released',
    'native_dpu_register_backend',
    'native_dpu_scanout_busy',
    'native_legacy_relbuf_notify',
)

EXPECTED_ADRENO_REV = '9bf9160945029173f2c64a688f8caed8d74927c5'
ADRENO_PATCHES = (
    '0001-default-import-rw-coherent-off.patch',
)
ADRENO_PATCH_MARKERS = (
    'importRwCoherentEnabled',
    'gpu-import-rw-coherent',
    'uint32_t on=0;',
)
ADRENO_UPSTREAM_MARKERS = (
    'NativeAdrenoCleanInvalidate',
    'NativeAdrenoPhysPageIndex.h',
    'NativeAdrenoPhysPageIndex::findPage',
    'NativeAdrenoGlSelBrokerQuery',
    'NativeAdrenoGlSelBrokerRegPorts',
    'IOAccelSurface',
    'IOSurfaceSendRight',
    'NativeAdrenoParamsImportRwCoherent',
    'gpu-import-rw-coherent',
    'RetireBatch',
    'beginRetireCompleted',
    'finishRetireCompleted',
    'defer_submit_acquire_',
    'hasAnyRetiring',
    'hasRetiringFenceAtOrBefore',
    'hasPinnedConflict',
    'retire_in_flight',
    'NativeAdrenoMapFlagRequireUncached',
    'NativeAdrenoParamsImportUncachedProbe',
    'ownerUncached',
    'ArmSmmu4KStateMismatch',
    'ttbr0_switched',
    'observeStreamsChecked',
    'native_adreno_smmu_observe_diag',
    'hwRingDoneLockFree',
    'bothRingsFencesLockFree',
    'native_adreno_ring_done_lockfree',
    'native_adreno_both_rings_fences',
    'native_adreno_scanout_released',
    'native_adreno_scanout_waits',
    'NativeAdrenoGpuContextSetOobHooks',
    'NativeAdrenoParamsScanoutCancelReturn',
    'NativeAdrenoParamsUbwcCompanionState',
    'preempt_dead_',
    'ring(0)->idle(clock, 2000000)',
    'UBWQ',
)


def require(condition, message):
    if not condition:
        raise SystemExit(f'check-gop-adreno-backport: FAILED: {message}')


def patch_text(directory, expected):
    pdir = ROOT / 'patches' / directory
    found = tuple(p.name for p in sorted(pdir.glob('*.patch')))
    require(found == expected, f'patches/{directory} set mismatch: {found} != {expected}')
    parts = []
    for name in expected:
        path = pdir / name
        raw = path.read_bytes()
        require(b'\r\n' not in raw, f'{path.relative_to(ROOT)} contains CRLF')
        parts.append(raw.decode('utf-8', errors='replace'))
    return '\n'.join(parts)


def git_head(repo):
    res = subprocess.run(['git', '-C', str(repo), 'rev-parse', 'HEAD'],
                         text=True, capture_output=True)
    return res.stdout.strip() if res.returncode == 0 else ''


def find_repo(explicit, candidates, expected_rev=None):
    if explicit:
        resolved = Path(explicit).resolve()
        if expected_rev:
            head = git_head(resolved)
            require(head == expected_rev,
                    f'{resolved} HEAD is {head or "<unknown>"}, expected {expected_rev}')
        return resolved
    for cand in candidates:
        if (cand / '.git').exists():
            resolved = cand.resolve()
            if expected_rev and git_head(resolved) != expected_rev:
                continue
            return resolved
    return None


def run_geometry_host(patched_root):
    """Compile and run the real NativeDpuGeometry.h host test on the patched tree."""
    requested = os.environ.get('CXX')
    cxx = shutil.which(requested) if requested else None
    if not cxx:
        for candidate in ('g++', 'clang++'):
            cxx = shutil.which(candidate)
            if cxx:
                break
    if not cxx:
        return False
    source = ROOT / 'drivers/Sm8550Dpu9/tests/test_nuwa_dpu9_geometry.cpp'
    exe = Path(patched_root) / 'nuwa_dpu9_geometry_host'
    subprocess.run([cxx, '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-I', str(patched_root), str(source), '-o', str(exe)],
                   check=True, text=True)
    subprocess.run([str(exe)], check=True, text=True)
    return True


def verify_sequential_apply(repo, directory, expected, markers):
    archive = subprocess.run(['git', '-C', str(repo), 'archive', 'HEAD'],
                             check=True, stdout=subprocess.PIPE)
    with tempfile.TemporaryDirectory(prefix=f'check-{directory}-') as td:
        with tarfile.open(fileobj=io.BytesIO(archive.stdout)) as tf:
            tf.extractall(td)
        for name in expected:
            patch = (ROOT / 'patches' / directory / name).resolve()
            res = subprocess.run(['git', 'apply', str(patch)], cwd=td, text=True, capture_output=True)
            require(res.returncode == 0, f'{directory}/{name} failed apply on {repo}:\n{res.stdout}{res.stderr}')
        combined = '\n'.join(
            p.read_text(encoding='utf-8', errors='replace')
            for p in Path(td).rglob('*')
            if p.is_file() and p.suffix in ('.h', '.cpp', '.c')
        )
        for marker in markers:
            require(marker in combined, f'{directory} patched tree missing marker {marker!r}')
        if directory == 'gopframebuffer':
            run_geometry_host(td)
        if directory == 'adreno740':
            uc = (Path(td) / 'NativeAdrenoUserClient.cpp').read_text(encoding='utf-8')
            fn = uc[uc.index('importRwCoherentEnabled()'):uc.index('importRwCoherentEnabled()') + 320]
            require('uint32_t on=0;' in fn and 'uint32_t on=1;' not in fn,
                    'patched Adreno740 importRwCoherentEnabled must default to uint32_t on=0')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--gop', type=Path, default=None, help='Optional GopFramebuffer@53f49cd checkout')
    parser.add_argument('--adreno', type=Path, default=None, help='Optional Adreno740@9bf91609 checkout')
    args = parser.parse_args()

    gop = patch_text('gopframebuffer', GOP_PATCHES)
    for marker in GOP_PATCH_MARKERS:
        require(marker in gop, f'GopFramebuffer series missing marker {marker!r}')
    require('NATIVE_LEGACY_MACOS' in gop, 'macOS/iOS conditional guards missing in GopFramebuffer series')

    adreno = patch_text('adreno740', ADRENO_PATCHES)
    for marker in ADRENO_PATCH_MARKERS:
        require(marker in adreno, f'Adreno740 series missing marker {marker!r}')
    adreno_added = '\n'.join(
        ln for ln in adreno.splitlines()
        if ln.startswith('+') and not ln.startswith('+++')
    )
    require('uint32_t on=1;' not in adreno_added,
            'Adreno740 importRwCoherentEnabled default must stay OFF (uint32_t on=0) for Batch20 Photos/UI magenta rollback')

    gop_repo = find_repo(args.gop, (
        ROOT.parent / 'UniXNU/drivers/GopFramebuffer',
        ROOT.parents[1] / '.tmp/pc-GopFramebuffer',
    ))
    if gop_repo:
        verify_sequential_apply(gop_repo, 'gopframebuffer', GOP_PATCHES,
                                GOP_PATCH_MARKERS + GOP_UPSTREAM_MARKERS)

    adreno_repo = find_repo(args.adreno, (
        ROOT.parent / 'UniXNU/drivers/Adreno740',
        ROOT.parents[1] / '.tmp/pc-Adreno740',
    ), expected_rev=EXPECTED_ADRENO_REV)
    if adreno_repo:
        verify_sequential_apply(adreno_repo, 'adreno740', ADRENO_PATCHES,
                                ADRENO_PATCH_MARKERS + ADRENO_UPSTREAM_MARKERS)

    panel = (ROOT / 'package/NuwaPanelProbe.cpp').read_text(encoding='utf-8')
    for symbol in ('sheng_display_standby_notify', 'sheng_display_standby_wait_awake'):
        needle = f'extern "C" void {symbol}('
        require(needle in panel, f'NuwaPanelProbe.cpp missing strong definition {symbol}')
        line = next(line for line in panel.splitlines() if needle in line)
        require('weak' not in line, f'NuwaPanelProbe.cpp {symbol} must be a strong definition')
    require('gDisplayStandbyWakeWait' in panel and 'gPanelSleeping' in panel,
            'NuwaPanelProbe.cpp standby wake wait state missing')

    workflow = (ROOT / '.github/workflows/package.yml').read_text(encoding='utf-8')
    require('repository: UniXNU/Adreno740' in workflow and f'ref: {EXPECTED_ADRENO_REV}' in workflow,
            f'.github/workflows/package.yml must pin UniXNU/Adreno740 at {EXPECTED_ADRENO_REV}')
    require('patches/adreno740/*.patch' in workflow and 'drivers/Adreno740 apply' in workflow,
            '.github/workflows/package.yml missing patches/adreno740 apply loop')
    bitrise = (ROOT / 'bitrise.yml').read_text(encoding='utf-8')
    require(f'ADRENO740_REV="{EXPECTED_ADRENO_REV}"' in bitrise,
            f'bitrise.yml must pin ADRENO740_REV={EXPECTED_ADRENO_REV}')
    require('patches/gopframebuffer/*.patch' in workflow,
            '.github/workflows/package.yml missing patches/gopframebuffer apply loop')
    require('[ -e "$p" ] || continue' in workflow,
            '.github/workflows/package.yml missing empty-glob guard in patch loops')

    nuwa_build = (ROOT / 'scripts/build-nuwa-legacy-display-27.py').read_text(encoding='utf-8')
    gop_build = (ROOT / 'scripts/build-gop-legacy-display-27.py').read_text(encoding='utf-8')
    require('NativeDpuBackend.h' in nuwa_build, 'build-nuwa-legacy-display-27.py missing NativeDpuBackend.h')
    require('NativeDpuBackend.h' in gop_build, 'build-gop-legacy-display-27.py missing NativeDpuBackend.h')
    require('NATIVE_LEGACY_PROTECTION_BITS' in nuwa_build,
            'build-nuwa-legacy-display-27.py protectionBits build define missing')

    board = tomllib.loads((ROOT / 'board.toml').read_text(encoding='utf-8'))
    base_args = board['payload']['kernel_args']
    require('gpu-preempt=1' not in base_args and 'gpu-dcvs-min=8' not in base_args,
            '22G100 board.toml must not pin gpu-preempt=1 or gpu-dcvs-min=8')
    for name, override in board.get('os_overrides', {}).items():
        args_list = override.get('payload', {}).get('kernel_args', [])
        require('gpu-preempt=1' not in args_list and 'gpu-dcvs-min=8' not in args_list,
                f'{name} override must not pin gpu-preempt=1 or gpu-dcvs-min=8')

    extra = []
    if gop_repo:
        extra.append('gop-apply')
    if adreno_repo:
        extra.append('adreno-apply')
    suffix = f' (+ {", ".join(extra)})' if extra else ''
    print(f'PASS: GopFramebuffer ({len(GOP_PATCHES)} patches) and Adreno740 ({len(ADRENO_PATCHES)} patch) checks{suffix}')


if __name__ == '__main__':
    main()
