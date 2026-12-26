/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Dual-slot UIM GW provisioning recovery after CommCenter's UIM 0x6e transition request. */
namespace {
constexpr unsigned kUimTransitionRequest = 0x6e;
constexpr unsigned kUimChangeProvisioning = 0x38;
constexpr uint32_t kUimRecoveryWindowMs = 8000;
constexpr uint32_t kUimRecoverySettleMs = 400;
constexpr uint32_t kUimRecoveryReplyMs = 4000;

struct UsimSlotBinding {
    const uint8_t *aid;
    unsigned aid_bytes;
    uint8_t card_state;
    bool present, ready, unbound;
};

/* Parse extended card status (TLV 0x13 in 0x2f reply, TLV 0x12 in 0x32 ind) for up to 2 slots.
 * If expected_aid[s] is provided, prefer matching that exact USIM AID when gw[s] == 0xffff
 * (handles multi-application cards where app 0 is not the GW-provisioned USIM, e.g. gw=0001). */
static bool bb_uim_decode_dual(const uint8_t *p, unsigned n, UsimSlotBinding out[2],
                               const uint8_t expected_aid[2][32] = nullptr,
                               const uint8_t expected_len[2] = nullptr)
{
    out[0] = {};
    out[1] = {};
    if (!p || !n) return false;
    unsigned at = 0;
    uint16_t gw[2] = {0xffff, 0xffff};
    for (unsigned family = 0; family < 2; ++family) {
        if (at >= n) return false;
        const unsigned count = p[at++];
        if (count > 5 || n - at < 2u * count) return false;
        for (unsigned i = 0; i < count; ++i, at += 2) {
            const uint16_t index = (uint16_t)xbs_u16(p + at);
            if (family == 0 && i < 2) gw[i] = index;
        }
    }
    if (at >= n) return false;
    const unsigned slots = p[at++];
    if (!slots || slots > 5) return false;
    for (unsigned s = 0; s < slots; ++s) {
        if (n - at < 6) return false;
        const uint8_t state = p[at];
        const unsigned apps = p[at + 5];
        at += 6;
        if (apps > 20) return false;
        if (s < 2) {
            out[s].card_state = state;
            out[s].present = state == 1;
        }
        for (unsigned app = 0; app < apps; ++app) {
            if (n - at < 14) return false;
            const uint8_t app_type = p[at];
            const uint8_t app_state = p[at + 1];
            const unsigned aid_bytes = p[at + 6];
            if (aid_bytes > 32 || n - at < 14u + aid_bytes) return false;
            if (s < 2 && state == 1 && app_type == 2 && aid_bytes > 0) {
                const bool bound_here = gw[s] == ((s << 8) | app);
                if (bound_here && app_state == 7) {
                    out[s].aid = p + at + 7;
                    out[s].aid_bytes = aid_bytes;
                    out[s].ready = true;
                    out[s].unbound = false;
                } else if (gw[s] == 0xffff && app_state == 1 && !out[s].ready) {
                    const bool exact = expected_aid && expected_len &&
                        expected_len[s] == aid_bytes &&
                        memcmp(expected_aid[s], p + at + 7, aid_bytes) == 0;
                    if (exact || !out[s].aid) {
                        out[s].aid = p + at + 7;
                        out[s].aid_bytes = aid_bytes;
                        out[s].unbound = true;
                    }
                }
            }
            at += 14u + aid_bytes;
        }
    }
    return true;
}

/* Fallback card_state parser for legacy TLV 0x10 when extended TLV is absent. */
static bool bb_uim_extract_card_states(const uint8_t *sdu, unsigned n, uint8_t states[2], unsigned *count_out)
{
    states[0] = states[1] = 0;
    if (count_out) *count_out = 0;
    if (!sdu || n < 7 || !cbd_sdu_ok(sdu, n)) return false;
    unsigned bytes = 0;
    const auto *ext = cbd_find(sdu, n, sdu[0] == 2 ? 0x13 : 0x12, &bytes);
    if (ext) {
        UsimSlotBinding parsed[2];
        if (bb_uim_decode_dual(ext, bytes, parsed)) {
            states[0] = parsed[0].card_state;
            states[1] = parsed[1].card_state;
            if (count_out) *count_out = 2;
            return true;
        }
    }
    const auto *leg = cbd_find(sdu, n, 0x10, &bytes);
    if (!leg || bytes < 9) return false;
    const unsigned slots = leg[8];
    if (!slots || slots > 2) return false;
    unsigned at = 9;
    for (unsigned s = 0; s < slots; ++s) {
        if (bytes - at < 6) return false;
        states[s] = leg[at];
        const unsigned apps = leg[at + 5];
        at += 6;
        if (apps > 8) return false;
        for (unsigned a = 0; a < apps; ++a) {
            if (bytes - at < 14) return false;
            const unsigned aid_bytes = leg[at + 6];
            if (aid_bytes > 32 || bytes - at < 14u + aid_bytes) return false;
            at += 14u + aid_bytes;
        }
    }
    if (count_out) *count_out = slots;
    return true;
}

struct UimSlotRecovery {
    uint8_t aid[32], aid_bytes;
    uint32_t unbound_at;
    bool attempted, recovered;
};

struct UimRecovery {
    UimSlotRecovery sim[2];
    uint32_t reset_at, reset_local, node, port, deadline;
    uint16_t reset_transaction;
    int client_slot = -1;
    uint8_t inflight_sim;
    bool reset_accepted;
};
static UimRecovery bb_uim_recovery;

static bool bb_uim_recovery_enabled()
{
    static int selected = -1;
    if (selected >= 0) return selected != 0;
    DTEntry chosen;
    const void *property = nullptr;
    unsigned size = 0;
    uint32_t flag = 0;
    if (SecureDTLookupEntry(nullptr, "/chosen", &chosen) == kSuccess &&
        SecureDTGetProperty(chosen, "xigua-uim-reprovision", &property, &size) == kSuccess &&
        property && size == sizeof flag)
        memcpy(&flag, property, sizeof flag);
    selected = flag == 1;
    return selected != 0;
}

static void bb_uim_recovery_card(const uint8_t *sdu, unsigned n)
{
    if (!bb_uim_recovery_enabled()) return;
    auto &r = bb_uim_recovery;
    unsigned bytes = 0;
    const auto *extended = cbd_find(sdu, n, sdu[0] == 2 ? 0x13 : 0x12, &bytes);
    uint8_t exp_aid[2][32];
    uint8_t exp_len[2] = {r.sim[0].aid_bytes, r.sim[1].aid_bytes};
    memcpy(exp_aid[0], r.sim[0].aid, sizeof exp_aid[0]);
    memcpy(exp_aid[1], r.sim[1].aid, sizeof exp_aid[1]);
    UsimSlotBinding cards[2];
    if (!bb_uim_decode_dual(extended, bytes, cards, exp_aid, exp_len)) return;
    const uint32_t now = bb_now_ms();
    for (unsigned s = 0; s < 2; ++s) {
        auto &st = r.sim[s];
        const auto &card = cards[s];
        if (!card.present) {
            /* Physical SIM absent: clear cached AID so removed SIM is never reprovisioned. */
            st = {};
            continue;
        }
        if (card.ready) {
            if (st.unbound_at && card.aid_bytes == st.aid_bytes && !memcmp(st.aid, card.aid, card.aid_bytes)) {
                if (!st.recovered)
                    printf("XIGUA UIM: slot=%u GW binding observed ready after transition\n", s + 1u);
                st.recovered = true;
            }
            if (!r.reset_at || now - r.reset_at > kUimRecoveryWindowMs) {
                memcpy(st.aid, card.aid, card.aid_bytes);
                st.aid_bytes = (uint8_t)card.aid_bytes;
            }
        } else if (card.unbound && r.reset_at && now - r.reset_at <= kUimRecoveryWindowMs &&
                   !st.unbound_at && !st.recovered &&
                   st.aid_bytes && card.aid_bytes == st.aid_bytes &&
                   !memcmp(st.aid, card.aid, card.aid_bytes)) {
            st.unbound_at = now;
            printf("XIGUA UIM: slot=%u USIM lost GW binding during transition\n", s + 1u);
        }
    }
}

static void bb_uim_recovery_request(const cbq_result &wire, const uint8_t *sdu)
{
    auto &r = bb_uim_recovery;
    if (wire.service != CBE_SVC_UIM || wire.len < 7 || sdu[0] != 0 ||
        cbd_rd16(sdu + 3) != kUimTransitionRequest || !cbd_sdu_ok(sdu, wire.len)) return;
    if (!r.sim[0].aid_bytes && !r.sim[1].aid_bytes) return;
    const uint32_t now = bb_now_ms();
    if (r.reset_at && now - r.reset_at <= kUimRecoveryWindowMs) return;
    r.reset_at = now;
    r.reset_local = wire.local_port;
    r.reset_transaction = cbd_rd16(sdu + 1);
    r.node = wire.node;
    r.port = wire.port;
    r.reset_accepted = false;
    for (unsigned s = 0; s < 2; ++s) {
        r.sim[s].unbound_at = 0;
        r.sim[s].attempted = false;
        r.sim[s].recovered = false;
    }
}

static void bb_uim_recovery_observe(const cbq_result &wire, unsigned source_node, unsigned source_port,
                                    const uint8_t *sdu, unsigned n)
{
    auto &r = bb_uim_recovery;
    if (!r.reset_at || r.reset_accepted || wire.service != CBE_SVC_UIM || wire.local_port != r.reset_local ||
        source_node != r.node || source_port != r.port ||
        n < 14 || sdu[0] != 2 || cbd_rd16(sdu + 3) != kUimTransitionRequest ||
        cbd_rd16(sdu + 1) != r.reset_transaction || !cbd_sdu_ok(sdu, n))
        return;
    r.reset_accepted = cbd_error(sdu, n) == 0;
}

static unsigned bb_uim_recovery_encode(unsigned sim_index, const UimSlotRecovery &st, uint8_t *request)
{
    const uint8_t session_type = sim_index == 0 ? 0u : 2u; /* 0 = Primary GW, 2 = Secondary GW */
    const uint8_t slot_id = uint8_t(sim_index + 1u);       /* 1-based physical slot */
    const uint8_t txn_lo = uint8_t(sim_index);
    const uint8_t header[] = {
        0, txn_lo, 0x8f, uint8_t(kUimChangeProvisioning), 0, uint8_t(10 + st.aid_bytes), 0,
        1, 2, 0, session_type, 1, 0x10, uint8_t(2 + st.aid_bytes), 0, slot_id, st.aid_bytes,
    };
    memcpy(request, header, sizeof header);
    memcpy(request + sizeof header, st.aid, st.aid_bytes);
    return sizeof header + st.aid_bytes;
}

static void bb_uim_recovery_poll()
{
    auto &r = bb_uim_recovery;
    if (!r.reset_at) return;
    const uint32_t now = bb_now_ms();
    if (r.client_slot >= 0) {
        if (int32_t(now - r.deadline) >= 0) {
            cbq_client_free(&bb_qmux, unsigned(r.client_slot));
            r.client_slot = -1;
            printf("XIGUA UIM: slot=%u GW provisioning response timed out\n", r.inflight_sim + 1u);
        }
        return;
    }
    if (!r.reset_accepted || now - r.reset_at > kUimRecoveryWindowMs) return;
    const auto *peer = cbq_server_find(&bb_qmux, CBE_SVC_UIM);
    if (!peer || peer->node != r.node || peer->port != r.port) return;
    for (unsigned s = 0; s < 2; ++s) {
        auto &st = r.sim[s];
        if (!st.aid_bytes || st.attempted || st.recovered || !st.unbound_at ||
            now - st.unbound_at < kUimRecoverySettleMs)
            continue;
        const int client = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, CBE_SVC_UIM);
        if (client < 0) return;
        uint8_t request[49];
        const unsigned bytes = bb_uim_recovery_encode(s, st, request);
        st.attempted = true;
        if (!bb_queue_tx(CBQ_PORT_BASE + unsigned(client), r.node, r.port, request, bytes)) {
            cbq_client_free(&bb_qmux, unsigned(client));
            printf("XIGUA UIM: slot=%u GW reprovisioning queue refused\n", s + 1u);
            return;
        }
        r.client_slot = client;
        r.inflight_sim = uint8_t(s);
        r.deadline = now + kUimRecoveryReplyMs;
        printf("XIGUA UIM: slot=%u requested restoration of verified GW binding\n", s + 1u);
        return;
    }
}

static bool bb_uim_recovery_reply(const cbq_result &wire, unsigned source_node, unsigned source_port,
                                  const uint8_t *sdu, unsigned n)
{
    auto &r = bb_uim_recovery;
    if (r.client_slot < 0 || wire.local_port != CBQ_PORT_BASE + unsigned(r.client_slot)) return false;
    const uint16_t expected_txn = uint16_t(0x8f00u + r.inflight_sim);
    if (wire.service != CBE_SVC_UIM || source_node != r.node || source_port != r.port ||
        n != 14 || sdu[0] != 2 || cbd_rd16(sdu + 3) != kUimChangeProvisioning ||
        cbd_rd16(sdu + 1) != expected_txn || !cbd_sdu_ok(sdu, n))
        return true;
    const unsigned error = cbd_error(sdu, n);
    cbq_client_free(&bb_qmux, unsigned(r.client_slot));
    r.client_slot = -1;
    printf("XIGUA UIM: slot=%u GW provisioning response error=%u\n", r.inflight_sim + 1u, error);
    return true;
}
}
