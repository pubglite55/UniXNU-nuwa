// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Retryable VCPHEVC config presence check shared by camera/NuwaIspCapture.m and
// package/FuxiAppleID.mm.
//
// Phase 1 cached the first access("/System/Library/MediaCapture/vcp_hevc.cfg", R_OK)
// result in a global int. If the bindfs camera mount or the file appeared slightly
// after the first check, -1 was latched forever and VCPHEVC stayed on slow encoder
// defaults. This helper only latches *positive* readiness; absence is re-probed on
// every call so later hook install / encoder registration attempts succeed.
#ifndef NUWA_VCP_CFG_READY_H
#define NUWA_VCP_CFG_READY_H

#include <stdbool.h>

typedef bool (*NuwaVcpCfgProbeFn)(const char *path);

/* state: 0 = not ready yet, 1 = ready (latched). Never latches absence. */
static inline bool nuwa_vcp_cfg_ready_poll(int *state, NuwaVcpCfgProbeFn probe, const char *path) {
    if (!state || !probe || !path) return false;
    if (__atomic_load_n(state, __ATOMIC_ACQUIRE) > 0) {
        return true;
    }
    if (probe(path)) {
        __atomic_store_n(state, 1, __ATOMIC_RELEASE);
        return true;
    }
    return false;
}

/* sHooksInstalled latch guard: latch only after every expected hook target is
 * installed (hooked >= expected), otherwise keep installed==0 so later retries
 * can install the remaining classes/methods without missing any hook. */
static inline bool nuwa_vcp_hooks_latch_if_complete(int *installed, unsigned hooked, unsigned expected) {
    if (!installed) return false;
    if (__atomic_load_n(installed, __ATOMIC_ACQUIRE) > 0) return true;
    if (expected == 0u || hooked < expected) return false;
    __atomic_store_n(installed, 1, __ATOMIC_RELEASE);
    return true;
}

/* Legacy single-hook helper retained for compatibility. */
static inline bool nuwa_vcp_hooks_latch_if_installed(int *installed, unsigned hooked) {
    return nuwa_vcp_hooks_latch_if_complete(installed, hooked, 1u);
}

#endif /* NUWA_VCP_CFG_READY_H */
