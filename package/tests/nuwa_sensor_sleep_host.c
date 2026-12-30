// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host unit tests for NuwaSensorSleepPolicy.h and NuwaSensorsCore.c display sleep/resume.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "NuwaSensorSleepPolicy.h"
#include "NuwaSensorsCore.h"

static uint64_t g_now_ms = 1000u;
static unsigned g_sent_disable[NSK_COUNT];
static unsigned g_sent_enable[NSK_COUNT];
static unsigned g_total_sent = 0u;

static uint64_t fake_now(void *ctx) {
    (void)ctx;
    return g_now_ms;
}

static int fake_send_conn(void *ctx, unsigned conn, const uint8_t *data, uint32_t length) {
    NuwaSnsCore *core = (NuwaSnsCore *)ctx;
    assert(data && length >= 7u);
    g_total_sent++;
    const uint16_t txn = (uint16_t)data[1] | ((uint16_t)data[2] << 8);
    if (conn >= 1u && conn <= NSK_COUNT) {
        const unsigned kind = conn - 1u;
        const uint32_t msg = core->conn[conn].pending_msg;
        (void)msg;
        /* Decode sns_client_request_msg field 2 (fixed32 msg_id) inside QMI TLV 0x01 (2-byte length prefix + protobuf). */
        uint32_t pb_msg_id = 0u;
        NspQmi qmi;
        if (nsp_qmi_parse(data, length, &qmi) == 0) {
            uint32_t tlen = 0u;
            const uint8_t *tlv = nsp_qmi_tlv(&qmi, 0x01u, &tlen);
            if (tlv && tlen > 2u) {
                const uint32_t pb_len = (uint32_t)tlv[0] | ((uint32_t)tlv[1] << 8);
                if (2u + pb_len <= tlen) {
                    NspIn in;
                    uint32_t field = 0u, wire = 0u;
                    nsp_in_init(&in, tlv + 2u, pb_len);
                    while (nsp_next(&in, &field, &wire) > 0) {
                        if (field == 2u && wire == NSP_I32) {
                            (void)nsp_fixed32_value(&in, wire, &pb_msg_id);
                            break;
                        }
                        if (nsp_skip(&in, wire) != 0) break;
                    }
                }
            }
        }
        if (pb_msg_id == NSP_MSG_DISABLE_REQ) g_sent_disable[kind]++;
        else if (pb_msg_id == NSP_MSG_SENSOR_CONFIG || pb_msg_id == NSP_MSG_ON_CHANGE_CONFIG) g_sent_enable[kind]++;
    }
    (void)txn;
    return 0;
}

static void ack_pending_conn(NuwaSnsCore *c, unsigned conn) {
    assert(c->conn[conn].pending);
    const uint16_t txn = c->conn[conn].pending_txn;
    uint8_t resp[14] = {
        (uint8_t)NSP_QMI_RESPONSE,
        (uint8_t)(txn & 0xffu), (uint8_t)(txn >> 8),
        (uint8_t)(NSP_QMI_REQ & 0xffu), (uint8_t)(NSP_QMI_REQ >> 8),
        7u, 0u,
        /* Standard QMI result TLV 0x02 (len 4): result=0, error=0. */
        0x02u, 4u, 0u, 0u, 0u, 0u, 0u,
    };
    nuwa_sns_core_receive_conn(c, conn, resp, sizeof(resp));
}

static void test_sleep_policy_header(void) {
    NuwaSensorSleepState st;
    NuwaSensorSleepActions act;

    nuwa_sns_sleep_init(&st, 1);
    st.q190_up = 1;
    st.found_mask = NUWA_SNS_ALL_MASK;
    st.prox_wanted = 0;

    /* Awake without prox demand: accel/gyro/als enabled, prox off. */
    nuwa_sns_sleep_recompute(&st, &act);
    assert(act.desired_mask == NUWA_SNS_NON_WAKE_MASK);
    assert(act.enable_mask == NUWA_SNS_NON_WAKE_MASK);
    assert(act.disable_mask == 0u);
    assert(act.delivery[NUWA_SNS_PROX] == NUWA_SNS_DELIVERY_WAKEUP);
    assert(act.delivery[NUWA_SNS_ACCEL] == NUWA_SNS_DELIVERY_NO_WAKEUP);

    /* Display off without prox demand: all non-wakeup streams disabled, sleep busy until acked. */
    st.active_mask = NUWA_SNS_NON_WAKE_MASK;
    st.display_on = 0;
    nuwa_sns_sleep_recompute(&st, &act);
    assert(act.desired_mask == 0u);
    assert(act.disable_mask == NUWA_SNS_NON_WAKE_MASK);
    assert(nuwa_sns_sleep_is_busy(&st) == 1);
    st.active_mask = 0u;
    assert(nuwa_sns_sleep_is_busy(&st) == 0);

    /* Display off with prox wanted: prox kept enabled while accel/gyro/als stay off. */
    st.prox_wanted = 1;
    nuwa_sns_sleep_recompute(&st, &act);
    assert(act.desired_mask == NUWA_SNS_BIT(NUWA_SNS_PROX));
    assert(act.enable_mask == NUWA_SNS_BIT(NUWA_SNS_PROX));

    /* Q190 reset clears state cleanly. */
    nuwa_sns_sleep_on_q190_reset(&st);
    assert(st.q190_up == 0 && st.found_mask == 0u && st.active_mask == 0u);
    nuwa_sns_sleep_recompute(&st, &act);
    assert(act.desired_mask == 0u && act.enable_mask == 0u && act.disable_mask == 0u);
}

static void test_core_sleep_resume(void) {
    NuwaSnsCore c;
    NuwaSnsConfig cfg;
    NuwaSnsOps ops;
    memset(&ops, 0, sizeof(ops));
    memset(g_sent_disable, 0, sizeof(g_sent_disable));
    memset(g_sent_enable, 0, sizeof(g_sent_enable));
    g_total_sent = 0u;

    nuwa_sns_config_defaults(&cfg);
    cfg.mode = NSC_MODE_STREAM;
    cfg.hid_mask = NSH_BIT_ACCEL | NSH_BIT_GYRO | NSH_BIT_MAG | NSH_BIT_LIGHT | NSH_BIT_PROX;
    cfg.orient = 1u;
    cfg.prox_always = 1u;
    cfg.compass = 1u;
    cfg.motion_hz = 25u;

    ops.context = &c;
    ops.now_ms = fake_now;
    ops.send_conn = fake_send_conn;

    nuwa_sns_core_init(&c, &ops, &cfg);
    nuwa_sns_core_server(&c, 1, 1u, 1u, 1u, 1u);

    /* Simulate all configured sensors discovered & described. */
    const unsigned kinds[] = {NSK_ACCEL, NSK_GYRO, NSK_MAG, NSK_LIGHT, NSK_PROX, NSK_ROTV, NSK_MAGCAL};
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        const unsigned k = kinds[i];
        c.sensor[k].found = 1;
        c.sensor[k].suid.low = 100u + k;
        c.sensor[k].suid.high = 200u + k;
        c.sensor[k].attr_state = 3; /* defaults ready */
    }
    c.lookup_sent = (1u << NSK_COUNT) - 1u;
    c.discovery_done = 1;

    /* Tick until every awake stream is enabled. */
    for (unsigned iter = 0; iter < 32u; ++iter) {
        nuwa_sns_core_tick(&c);
        for (unsigned conn = 1u; conn < NSC_CONNS; ++conn) {
            if (c.conn[conn].pending) ack_pending_conn(&c, conn);
        }
    }
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        const unsigned k = kinds[i];
        assert(c.sensor[k].active != NSC_OFF);
        assert(g_sent_enable[k] == 1u);
    }

    /* Display OFF with no explicit iOS prox demand: ALL streams (including prox_always) pause! */
    nuwa_sns_core_display_power(&c, 0);
    for (unsigned iter = 0; iter < 32u; ++iter) {
        nuwa_sns_core_tick(&c);
        for (unsigned conn = 1u; conn < NSC_CONNS; ++conn) {
            if (c.conn[conn].pending) ack_pending_conn(&c, conn);
        }
    }
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        const unsigned k = kinds[i];
        assert(c.sensor[k].active == NSC_OFF);
        assert(g_sent_disable[k] == 1u);
    }

    /* Explicit iOS proximity demand while display is OFF re-enables ONLY proximity. */
    nuwa_sns_core_demand(&c, NSK_PROX, 1u);
    for (unsigned iter = 0; iter < 16u; ++iter) {
        nuwa_sns_core_tick(&c);
        for (unsigned conn = 1u; conn < NSC_CONNS; ++conn) {
            if (c.conn[conn].pending) ack_pending_conn(&c, conn);
        }
    }
    assert(c.sensor[NSK_PROX].active == NSC_ON_CHANGE);
    assert(c.sensor[NSK_ACCEL].active == NSC_OFF);
    assert(c.sensor[NSK_LIGHT].active == NSC_OFF);
    assert(c.sensor[NSK_ROTV].active == NSC_OFF);

    /* Display ON resumes all non-wakeup streams cleanly with no duplicate enable on already-active prox. */
    const unsigned proxEnablesBeforeWake = g_sent_enable[NSK_PROX];
    nuwa_sns_core_display_power(&c, 1);
    for (unsigned iter = 0; iter < 32u; ++iter) {
        nuwa_sns_core_tick(&c);
        for (unsigned conn = 1u; conn < NSC_CONNS; ++conn) {
            if (c.conn[conn].pending) ack_pending_conn(&c, conn);
        }
    }
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        const unsigned k = kinds[i];
        assert(c.sensor[k].active != NSC_OFF);
    }
    assert(g_sent_enable[NSK_PROX] == proxEnablesBeforeWake);
    assert(g_sent_enable[NSK_ACCEL] == 2u);
    assert(g_sent_enable[NSK_GYRO] == 2u);
    assert(g_sent_enable[NSK_LIGHT] == 2u);
    assert(g_sent_enable[NSK_ROTV] == 2u);
    assert(g_sent_enable[NSK_MAGCAL] == 2u);
}

int main(void) {
    test_sleep_policy_header();
    test_core_sleep_resume();
    puts("nuwa_sensor_sleep_host: PASS (policy state machine + core pause/resume + prox demand)");
    return 0;
}
