#!/usr/bin/env python3
"""Static checks for the batch7 GopFramebuffer/Adreno740 P1 correctness backport.

Verifies the GopFramebuffer 0011-0015/0017-0018 and Adreno740 0001-0010 patch series are
present with their required feature markers, that the strong standby fence
hooks exist in package/NuwaPanelProbe.cpp, that CI applies patches/adreno740,
that the display build manifests track NativeDpuBackend.h, and that board.toml
keeps the forbidden GPU scheduling args out.
"""
from pathlib import Path
import tomllib

ROOT = Path(__file__).resolve().parents[1]

GOP_PATCHES = (
    '0011-panel-off-and-standby-wake-fence.patch',
    '0012-120hz-latchup-and-period-estimator.patch',
    '0013-lockfree-ring-fence-fallback.patch',
    '0014-dpu-backend-dual-ring-fences-and-relbuf-notify.patch',
    '0015-adreno-scanout-busy-released-bridge.patch',
    '0017-120fps-vblank-latch-pacing.patch',
    '0018-surface-fence-unmatched-global-fallback.patch',
)
GOP_MARKERS = (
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
    '__DATA_CONST,__const',
    'Hardware VBlank is an exact latch reference',
    'latchCoarseWake=false;',
    'gop-fence-missed-global',
    'gopFenceMissedGlobal',
)

ADRENO_PATCHES = (
    '0001-batch-cache-maintenance-and-fallback-fence-retire.patch',
    '0002-physical-page-index-import-alias-preflight.patch',
    '0003-gl-drawable-broker.patch',
    '0004-wb-is-coherence-and-two-phase-retire.patch',
    '0005-per-ring-retire-order-dma-exclusion-bounded-wait.patch',
    '0006-exclude-cross-vm-bos-during-retire.patch',
    '0007-block-submit-during-unlocked-retire.patch',
    '0008-uncached-bomap-probe.patch',
    '0009-smmu-state-mismatch-retry.patch',
    '0010-export-lockfree-dual-ring-fences-and-scanout-release.patch',
)
ADRENO_MARKERS = (
    'NativeAdrenoCleanInvalidate',
    'NativeAdrenoPhysPageIndex.h',
    'NativeAdrenoPhysPageIndex::findPage',
    'NativeAdrenoGlSelBrokerQuery',
    'NativeAdrenoGlSelBrokerRegPorts',
    'IOAccelSurface',
    'IOSurfaceSendRight',
    'NativeAdrenoParamsImportRwCoherent',
    'gpu-import-rw-coherent',
    'uint32_t on=0;',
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
)


def require(condition, message):
    if not condition:
        raise SystemExit(f'check-gop-adreno-backport: FAILED: {message}')


def patch_text(directory, names):
    parts = []
    for name in names:
        path = ROOT / 'patches' / directory / name
        require(path.is_file(), f'missing patch {path.relative_to(ROOT)}')
        parts.append(path.read_text(encoding='utf-8', errors='replace'))
    return '\n'.join(parts)


def main():
    gop = patch_text('gopframebuffer', GOP_PATCHES)
    for marker in GOP_MARKERS:
        require(marker in gop, f'GopFramebuffer series missing marker {marker!r}')
    require('NATIVE_LEGACY_PROTECTION_BITS' in (ROOT / 'patches/gopframebuffer/0008-color-remap-hw-color-and-protection-bits.patch').read_text(encoding='utf-8'),
            'GopFramebuffer 0008 protectionBits=0 guard missing')
    require('NATIVE_LEGACY_MACOS' in gop, 'macOS-only relbuf/period guards missing')

    adreno = patch_text('adreno740', ADRENO_PATCHES)
    for marker in ADRENO_MARKERS:
        require(marker in adreno, f'Adreno740 series missing marker {marker!r}')
    require('PreemptMinSliceDefaultUs' not in adreno,
            'Adreno740 series must not include 1b48524 PreemptMinSliceDefaultUs dependency')
    require('uint32_t on=1;' not in adreno,
            'Adreno740 importRwCoherentEnabled default must stay OFF (uint32_t on=0) for Batch20 Photos/UI magenta rollback')

    panel = (ROOT / 'package/NuwaPanelProbe.cpp').read_text(encoding='utf-8')
    for symbol in ('sheng_display_standby_notify', 'sheng_display_standby_wait_awake'):
        needle = f'extern "C" void {symbol}('
        require(needle in panel, f'NuwaPanelProbe.cpp missing strong definition {symbol}')
        line = next(line for line in panel.splitlines() if needle in line)
        require('weak' not in line, f'NuwaPanelProbe.cpp {symbol} must be a strong definition')
    require('gDisplayStandbyWakeWait' in panel and 'gPanelSleeping' in panel,
            'NuwaPanelProbe.cpp standby wake wait state missing')

    workflow = (ROOT / '.github/workflows/package.yml').read_text(encoding='utf-8')
    require('patches/adreno740/*.patch' in workflow and 'drivers/Adreno740 apply' in workflow,
            '.github/workflows/package.yml missing patches/adreno740 apply loop')
    require('patches/gopframebuffer/*.patch' in workflow,
            '.github/workflows/package.yml missing patches/gopframebuffer apply loop')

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
        args = override.get('payload', {}).get('kernel_args', [])
        require('gpu-preempt=1' not in args and 'gpu-dcvs-min=8' not in args,
                f'{name} override must not pin gpu-preempt=1 or gpu-dcvs-min=8')

    print('PASS: GopFramebuffer 0011-0015/0017-0018 and Adreno740 0001-0010 backport static checks')


if __name__ == '__main__':
    main()
