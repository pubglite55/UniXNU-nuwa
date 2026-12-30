/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host ASan+UBSan unit test for package/NuwaMmRails.h shared MMCX/MXC/MM1 refcount state machine. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../NuwaMmRails.h"

int main(void) {
    /* 1. BCM command encoding and retained display rail mask constants. */
    assert(NUWA_MM_RAIL_DISPLAY_RETAINED == (NUWA_MM_RAIL_MMCX | NUWA_MM_RAIL_MXC));
    assert(NUWA_MM_RAIL_DISPLAY_RETAINED == 0x3u);
    assert(NUWA_MM_RAIL_ALL == 0x7u);
    assert(nuwa_mm_rail_bcm_cmd(1u) == 0x60000001u);
    assert(nuwa_mm_rail_bcm_cmd(2u) == 0x60000002u);
    assert(nuwa_mm_rail_bcm_cmd(0u) == 0x40000000u);

    /* 2. Client bit validation rejects 0, multi-bit masks, and unknown client bits. */
    NuwaMmRailState st = {0};
    assert(nuwa_mm_rail_plan_get(&st, 0u) == -1);
    assert(nuwa_mm_rail_plan_get(&st, NUWA_MM_CLIENT_MASK) == -1);
    assert(nuwa_mm_rail_plan_get(&st, 1u << 2) == -1);
    assert(nuwa_mm_rail_plan_put(&st, 0u) == -1);
    assert(nuwa_mm_rail_plan_put(&st, NUWA_MM_CLIENT_MASK) == -1);
    assert(nuwa_mm_rail_plan_put(NULL, NUWA_MM_CLIENT_VIDEO) == -1);

    /* 3. HW failure on 0 -> 1 leaves clients_mask == 0 so next get retries cleanly. */
    assert(nuwa_mm_rail_plan_get(&st, NUWA_MM_CLIENT_VIDEO) == 1);
    nuwa_mm_rail_commit_get(&st, NUWA_MM_CLIENT_VIDEO, 0);
    assert(st.clients_mask == 0u && st.active_mask == 0u && st.on_count == 0u && st.errors == 1u);

    /* 4. Video get (0 -> 1) raises all 3 MM rails (0x7); duplicate get is idempotent. */
    assert(nuwa_mm_rail_plan_get(&st, NUWA_MM_CLIENT_VIDEO) == 1);
    nuwa_mm_rail_commit_get(&st, NUWA_MM_CLIENT_VIDEO, 1);
    assert(st.clients_mask == NUWA_MM_CLIENT_VIDEO && st.active_mask == NUWA_MM_RAIL_ALL && st.on_count == 1u);
    assert(nuwa_mm_rail_plan_get(&st, NUWA_MM_CLIENT_VIDEO) == 0);
    assert(st.clients_mask == NUWA_MM_CLIENT_VIDEO && st.on_count == 1u);

    /* 5. Camera joins while Video holds rails -> no redundant HW send; both bits recorded. */
    assert(nuwa_mm_rail_plan_get(&st, NUWA_MM_CLIENT_CAMERA) == 0);
    assert(st.clients_mask == (NUWA_MM_CLIENT_CAMERA | NUWA_MM_CLIENT_VIDEO));
    assert(st.active_mask == NUWA_MM_RAIL_ALL && st.on_count == 1u);

    /* 6. Video autosuspends while Camera still active -> rails STAY ON (active_mask == 0x7). */
    assert(nuwa_mm_rail_plan_put(&st, NUWA_MM_CLIENT_VIDEO) == 0);
    assert(st.clients_mask == NUWA_MM_CLIENT_CAMERA && st.active_mask == NUWA_MM_RAIL_ALL && st.off_count == 0u);
    /* Duplicate Video put is a safe no-op. */
    assert(nuwa_mm_rail_plan_put(&st, NUWA_MM_CLIENT_VIDEO) == 0);

    /* 7. Camera goes idle (last client 1 -> 0) -> drops only MM1; MMCX/MXC stay retained (0x3). */
    assert(nuwa_mm_rail_plan_put(&st, NUWA_MM_CLIENT_CAMERA) == 1);
    nuwa_mm_rail_commit_put(&st, NUWA_MM_CLIENT_CAMERA, 1);
    assert(st.clients_mask == 0u && st.active_mask == NUWA_MM_RAIL_DISPLAY_RETAINED && st.off_count == 1u);
    assert(nuwa_mm_rail_plan_put(&st, NUWA_MM_CLIENT_CAMERA) == 0);

    /* 8. Subsequent 0 -> 1 re-plans HW ON and restores active_mask == 0x7; failed put leaves
     *    active_mask unchanged and increments errors; successful put retains 0x3. */
    assert(nuwa_mm_rail_plan_get(&st, NUWA_MM_CLIENT_VIDEO) == 1);
    nuwa_mm_rail_commit_get(&st, NUWA_MM_CLIENT_VIDEO, 1);
    assert(st.clients_mask == NUWA_MM_CLIENT_VIDEO && st.active_mask == NUWA_MM_RAIL_ALL && st.on_count == 2u);
    assert(nuwa_mm_rail_plan_put(&st, NUWA_MM_CLIENT_VIDEO) == 1);
    nuwa_mm_rail_commit_put(&st, NUWA_MM_CLIENT_VIDEO, 0);
    assert(st.clients_mask == 0u && st.active_mask == NUWA_MM_RAIL_ALL &&
           st.off_count == 1u && st.errors == 2u);

    /* 9. Video-only lifecycle after failed put: get -> put drops only MM1 back to 0x3. */
    assert(nuwa_mm_rail_plan_get(&st, NUWA_MM_CLIENT_VIDEO) == 1);
    nuwa_mm_rail_commit_get(&st, NUWA_MM_CLIENT_VIDEO, 1);
    assert(st.clients_mask == NUWA_MM_CLIENT_VIDEO && st.active_mask == NUWA_MM_RAIL_ALL && st.on_count == 3u);
    assert(nuwa_mm_rail_plan_put(&st, NUWA_MM_CLIENT_VIDEO) == 1);
    nuwa_mm_rail_commit_put(&st, NUWA_MM_CLIENT_VIDEO, 1);
    assert(st.clients_mask == 0u && st.active_mask == NUWA_MM_RAIL_DISPLAY_RETAINED && st.off_count == 2u);

    printf("PASS: nuwa_mm_rails_host (BCM encoding, refcount 0->1->2->1->0, display-retained 0x3, idempotency, error retry)\n");
    return 0;
}
