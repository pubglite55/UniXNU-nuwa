/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host unit test for package/NuwaVcpCfgReady.h: absence must never be latched,
 * positive readiness is latched, and repeated polls keep re-probing until ready. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "NuwaVcpCfgReady.h"

static int g_probe_calls = 0;
static int g_fail_until = 0;
static char g_seen_path[128];

static bool fake_probe(const char *path) {
    g_probe_calls++;
    if (path) {
        strncpy(g_seen_path, path, sizeof(g_seen_path) - 1u);
        g_seen_path[sizeof(g_seen_path) - 1u] = '\0';
    }
    return g_probe_calls > g_fail_until;
}

int main(void) {
    int state = 0;

    /* First two probes fail: absence must not be latched, so later polls retry. */
    g_probe_calls = 0;
    g_fail_until = 2;
    g_seen_path[0] = '\0';
    assert(!nuwa_vcp_cfg_ready_poll(&state, fake_probe, "/System/Library/MediaCapture/vcp_hevc.cfg"));
    assert(state == 0 && g_probe_calls == 1);
    assert(!nuwa_vcp_cfg_ready_poll(&state, fake_probe, "/System/Library/MediaCapture/vcp_hevc.cfg"));
    assert(state == 0 && g_probe_calls == 2);
    assert(&state != NULL && strcmp(g_seen_path, "/System/Library/MediaCapture/vcp_hevc.cfg") == 0);

    /* Third probe succeeds: readiness is latched and later probes are skipped. */
    assert(nuwa_vcp_cfg_ready_poll(&state, fake_probe, "/System/Library/MediaCapture/vcp_hevc.cfg"));
    assert(state == 1 && g_probe_calls == 3);
    g_fail_until = 1000000;
    assert(nuwa_vcp_cfg_ready_poll(&state, fake_probe, "/System/Library/MediaCapture/vcp_hevc.cfg"));
    assert(state == 1 && g_probe_calls == 3);

    /* Defensive NULL arguments do not crash and return false. */
    assert(!nuwa_vcp_cfg_ready_poll(NULL, fake_probe, "/x"));
    assert(!nuwa_vcp_cfg_ready_poll(&state, NULL, "/x"));
    assert(!nuwa_vcp_cfg_ready_poll(&state, fake_probe, NULL));

    /* Hook install latch guard: partial hook sets must not latch. */
    int hooks = 0;
    assert(!nuwa_vcp_hooks_latch_if_installed(&hooks, 0u));
    assert(hooks == 0);
    assert(!nuwa_vcp_hooks_latch_if_installed(&hooks, 0u));
    assert(hooks == 0);
    assert(!nuwa_vcp_hooks_latch_if_installed(NULL, 1u));
    /* First successful install (hooked > 0) latches permanently. */
    assert(nuwa_vcp_hooks_latch_if_installed(&hooks, 2u));
    assert(hooks == 1);
    assert(nuwa_vcp_hooks_latch_if_installed(&hooks, 0u));
    assert(nuwa_vcp_hooks_latch_if_installed(&hooks, 5u));
    assert(hooks == 1);

    /* Complete-latch guard: latch only after all expected hook targets exist. */
    int hooks2 = 0;
    assert(!nuwa_vcp_hooks_latch_if_complete(&hooks2, 0u, 8u));
    assert(hooks2 == 0);
    assert(!nuwa_vcp_hooks_latch_if_complete(&hooks2, 3u, 8u));
    assert(hooks2 == 0);
    assert(!nuwa_vcp_hooks_latch_if_complete(&hooks2, 7u, 8u));
    assert(hooks2 == 0);
    assert(!nuwa_vcp_hooks_latch_if_complete(&hooks2, 0u, 0u));
    assert(hooks2 == 0);
    assert(!nuwa_vcp_hooks_latch_if_complete(NULL, 8u, 8u));
    assert(nuwa_vcp_hooks_latch_if_complete(&hooks2, 8u, 8u));
    assert(hooks2 == 1);
    assert(nuwa_vcp_hooks_latch_if_complete(&hooks2, 1u, 8u));

    printf("PASS: nuwa_vcp_cfg_host\n");
    return 0;
}
