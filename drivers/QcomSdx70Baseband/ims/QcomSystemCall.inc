/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Dual-confirmation native voice call lease (board QMI VOICE + host CommCenter
 * QMI VOICE), local ringback, early media, connected duplex VSID
 * (0x11c05000 SIM 1 / 0x11dc5000 SIM 2), and audio callback dispatch.
 */
#include "QcomNativeCall.h"
#include "../include/QcomSdx70Baseband.h"

extern "C" {
volatile uint32_t native_xigua_call_ui[16];
volatile uint32_t native_xigua_end_reason[2][6];
volatile uint32_t native_xigua_progress[2][12];
volatile uint32_t native_xigua_dial_setup[6];
}

static struct qcom_sdx70_voice_callbacks gVoiceCallbacks = {};
static marble_call::NativeCall mvCall;
static uint64_t mvGrant, mvEarly, mvLocal;
static uint32_t mvFresh[2];
static bool mvBoardSingle[2], mvHostSingle[2];
static constexpr unsigned mvLeaseMs = 11000;

extern "C" void qcom_sdx70_set_voice_callbacks(const struct qcom_sdx70_voice_callbacks *cb) {
    if (cb) gVoiceCallbacks = *cb;
    else gVoiceCallbacks = {};
}

extern "C" bool qcom_sdx70_voice_local_active(uint64_t value) {
    return value && __atomic_load_n(&mvLocal, __ATOMIC_ACQUIRE) == value;
}
extern "C" bool marble_voice_local_active(uint64_t value) {
    return qcom_sdx70_voice_local_active(value);
}

extern "C" bool qcom_sdx70_voice_native_active(uint64_t value) {
    const unsigned sub = xigua_voice_unpack(value).sub;
    return sub < 2 && value && __atomic_load_n(&mvGrant, __ATOMIC_ACQUIRE) == value &&
        bb_now_ms() - __atomic_load_n(mvFresh + sub, __ATOMIC_ACQUIRE) < mvLeaseMs;
}
extern "C" bool marble_voice_native_active(uint64_t value) {
    return qcom_sdx70_voice_native_active(value);
}

extern "C" bool qcom_sdx70_voice_early_active(uint64_t value) {
    const auto c = xigua_voice_unpack(value);
    return c.sub < 2 && c.epoch && c.direction == 1 && c.state == 5 &&
        __atomic_load_n(&mvEarly, __ATOMIC_ACQUIRE) == value &&
        bb_now_ms() - __atomic_load_n(mvFresh + c.sub, __ATOMIC_ACQUIRE) < mvLeaseMs;
}
extern "C" bool marble_voice_early_active(uint64_t value) {
    return qcom_sdx70_voice_early_active(value);
}

static void mvWithdraw() {
    const auto prevLocal = __atomic_exchange_n(&mvLocal, 0ULL, __ATOMIC_ACQ_REL);
    const auto early = __atomic_exchange_n(&mvEarly, 0ULL, __ATOMIC_ACQ_REL);
    const unsigned prevSub = mvCall.sub;
    mvCall.clear();
    native_xigua_call_ui[11] = native_xigua_call_ui[12] = 0;
    const auto prevGrant = __atomic_exchange_n(&mvGrant, 0ULL, __ATOMIC_ACQ_REL);
    if (prevLocal && gVoiceCallbacks.on_local_ringback)
        gVoiceCallbacks.on_local_ringback(gVoiceCallbacks.context, 0ULL, prevSub, false);
    if (early && gVoiceCallbacks.on_early_media)
        gVoiceCallbacks.on_early_media(gVoiceCallbacks.context, 0ULL, prevSub,
                                       qcom_sdx70_vsid_for_sub(prevSub), false);
    if (prevGrant || early) {
        ++native_xigua_call_ui[10];
        if (gVoiceCallbacks.on_call_end)
            gVoiceCallbacks.on_call_end(gVoiceCallbacks.context);
        if (marble_voice_demand) marble_voice_demand(0);
    }
}

static void mvWithdrawLine(unsigned sub) {
    if (mvCall.operation && mvCall.sub == sub) mvWithdraw();
}

static bool mvSingle(const uint8_t *p, unsigned n) {
    const auto *a = mwds_field(p, n, p[0] == 4 ? 1 : 0x10, 8);
    return a && a[0] == 1 && a[3] == 2 && (a[5] == 4 || a[5] == 8) && !a[6];
}

static bool mvDialSetup(const uint8_t *p, unsigned n, unsigned side) {
    if (!p || mvCall.operation != 0x20 || mvCall.connected) return false;
    const auto *a = mwds_field(p, n, p[0] == 4 ? 1 : 0x10, 8);
    if (!a || a[0] != 1 || !a[1] || a[4] != 1 || a[6] ||
        (a[2] != 1 && a[2] != 4 && a[2] != 5) || (a[3] != 0 && a[3] != 2) || a[5] > 8 ||
        (mvCall.id && mvCall.id != a[1])) {
        ++native_xigua_dial_setup[2 + side];
        return false;
    }
    mvCall.id = a[1];
    ++native_xigua_dial_setup[side];
    return true;
}

static XiguaVoiceCall mvOnly(const XiguaVoiceCallTable &, unsigned);

static void mvNoteBoard(unsigned sub, const uint8_t *p, unsigned n, int count) {
    mvBoardSingle[sub] = count == 1 && p && mvSingle(p, n);
    if (mvBoardSingle[sub]) {
        const bool ind = p[0] == 4;
        const auto *a = mwds_field(p, n, ind ? 1 : 0x10, 8);
        const auto *reason = mwds_field(p, n, ind ? 0x14 : 0x18, 4);
        if (a[4] == 1 && reason && reason[0] == 1 && reason[1] == a[1]) {
            const unsigned code = cbd_rd16(reason + 2);
            ++native_xigua_end_reason[sub][(a[2] == 5 ? 0 : 3) + (code == 146 ? 0 : code == 149 ? 1 : 2)];
        }
        if (mvCall.operation == 0x20 && mvCall.sub == sub) {
            const auto c = mvOnly(mtCallsFor(sub), sub);
            const auto *kind = mwds_field(p, n, ind ? 0x12 : 0x13, 3);
            const bool local = c.epoch && c.id == a[1] && c.state == 5 && c.direction == 1 &&
                a[2] == 5 && a[4] == 1 && kind && kind[0] == 1 && kind[1] == a[1] && kind[2] == 1 &&
                (!reason || reason[0] != 1 || reason[1] != a[1]);
            const uint64_t nextLocal = local ? xigua_voice_pack(c) : 0ULL;
            const uint64_t prevLocal = __atomic_exchange_n(&mvLocal, nextLocal, __ATOMIC_ACQ_REL);
            if (prevLocal != nextLocal && gVoiceCallbacks.on_local_ringback)
                gVoiceCallbacks.on_local_ringback(gVoiceCallbacks.context, nextLocal, sub, nextLocal != 0ULL);
        }
    }
    if (mvCall.operation && sub != mvCall.sub) {
        if (mtLineBusy(mtCallsFor(sub))) mvWithdraw();
        return;
    }
    if (!mvBoardSingle[sub] || !mtLineBusy(mtCallsFor(sub))) {
        if (count != 1 || !mvDialSetup(p, n, 0)) mvWithdrawLine(sub);
        return;
    }
    __atomic_store_n(mvFresh + sub, bb_now_ms(), __ATOMIC_RELEASE);
    if (mvCall.connected) ++native_xigua_call_ui[13];
}

static XiguaVoiceCall mvOnly(const XiguaVoiceCallTable &table, unsigned sub) {
    XiguaVoiceCall result = {};
    for (const auto &word : table.calls) {
        if (!word) continue;
        const auto c = xigua_voice_unpack(word);
        if (xigua_voice_terminal(c.state)) continue;
        if (result.epoch || c.sub != sub) return {};
        result = c;
    }
    return result;
}

static bool mvLive(unsigned now) {
    if (!mvCall.operation) return false;
    const unsigned slot = mvCall.slot, sub = mvCall.sub;
    return slot < CBQ_MAX_CLIENTS && bb_voice_bindings[slot].state == VoiceBindingState::Confirmed &&
        bb_voice_bindings[slot].sub == sub && mvCurrent(slot) && !bb_voice_bindings[slot].suspended &&
        mvCall.current(bb_native_control.epoch, mtRoute(sub), bb_qmux.generation[slot], now) &&
        mtLive(mt[sub][2], sub).signalling() && !mtLineBusy(mtCallsFor(1 - sub)) &&
        (!mvCall.connected || now - __atomic_load_n(mvFresh + sub, __ATOMIC_ACQUIRE) < mvLeaseMs);
}

static void mvSystemPoll() {
    if (mvCall.operation && !mvLive(bb_now_ms())) {
        ++native_xigua_call_ui[8];
        mvWithdraw();
    }
}

static uint64_t mvSystemDemand(int count) {
    if (!mvCall.operation) return 0;
    const unsigned sub = mvCall.sub;
    if (sub) count = mtStats(sub)[24];
    const auto now = bb_now_ms();
    if (!mvLive(now)) { mvWithdraw(); return 0; }
    const auto board = mvOnly(mtCallsFor(sub), sub), host = mvOnly(mvHostTable, sub);
    const bool single = count == 1 && mvBoardSingle[sub] && mvHostSingle[sub] && !mtCallsFor(sub).overflow &&
        !mvHostTable.overflow && now - __atomic_load_n(mvFresh + sub, __ATOMIC_ACQUIRE) < mvLeaseMs;
    const uint32_t vsid = qcom_sdx70_vsid_for_sub(sub);
    if (mvCall.downlink(board, host, single)) {
        const auto word = xigua_voice_pack(board);
        if (__atomic_exchange_n(&mvEarly, word, __ATOMIC_ACQ_REL) != word) {
            ++native_xigua_progress[sub][0];
            if (gVoiceCallbacks.on_early_media)
                gVoiceCallbacks.on_early_media(gVoiceCallbacks.context, word, sub, vsid, true);
        }
        return word;
    }
    if (__atomic_exchange_n(&mvEarly, 0ULL, __ATOMIC_ACQ_REL) && gVoiceCallbacks.on_early_media)
        gVoiceCallbacks.on_early_media(gVoiceCallbacks.context, 0ULL, sub, vsid, false);
    const bool was = mvCall.connected;
    if (!mvCall.select(board, host, single)) {
        if (!mvCall.operation) mvWithdraw();
        return 0;
    }
    if (!was) ++native_xigua_call_ui[9];
    native_xigua_call_ui[11] = 1;
    native_xigua_call_ui[12] = 0;
    const auto packed = xigua_voice_pack(board);
    const auto prev = __atomic_exchange_n(&mvGrant, packed, __ATOMIC_ACQ_REL);
    if (prev != packed && gVoiceCallbacks.on_call_grant)
        gVoiceCallbacks.on_call_grant(gVoiceCallbacks.context, packed, sub, vsid);
    return packed;
}

static void mvSent(unsigned slot, const cbq_result &r, const uint8_t *p) {
    if (!p || r.len < 7 || p[0] != 0) return;
    const unsigned op = cbd_rd16(p + 3);
    if (op != 0x20 && op != 0x21 && op != 0x22) return;
    auto *v = native_xigua_call_ui;
    ++v[op == 0x20 ? 2 : (op == 0x22 ? 3 : 4)];
    const auto &b = bb_voice_bindings[slot];
    const unsigned sub = b.sub;
    if (sub > 1) { mvWithdraw(); return; }
    if (op == 0x21) { mvWithdrawLine(sub); return; }
    const bool busy = mvCall.operation || mtLineBusy(mtCallsFor(1 - sub));
    mvWithdraw();
    if (busy || b.state != VoiceBindingState::Confirmed || !mvCurrent(slot) ||
        b.suspended || !b.route || b.node != r.node || b.port != r.port || !mtLive(mt[sub][2], sub).signalling() ||
        !mvCall.request(b.epoch, b.route, slot, b.generation, p, r.len, bb_now_ms(), sub)) {
        ++v[14]; return;
    }
    if (op == 0x22) {
        const auto board = mvOnly(mtCallsFor(sub), sub), host = mvOnly(mvHostTable, sub);
        if (!mvHostSingle[sub] || !mvBoardSingle[sub] || !board.epoch || !host.epoch ||
            board.id != mvCall.id || host.id != mvCall.id || board.direction != 2 || host.direction != 2 ||
            board.state != 2 || host.state != 2) {
            ++v[14]; mvWithdraw(); return;
        }
        mvCall.boardEpoch = board.epoch; mvCall.hostEpoch = host.epoch;
    } else if (mtLineBusy(mtCallsFor(sub)) || mtLineBusy(mvHostTable)) {
        ++v[14]; mvWithdraw(); return;
    }
    ++v[5]; v[12] = 1;
}

static void mvResponse(unsigned slot, const uint8_t *p, unsigned n) {
    if (!mvCall.operation || slot != mvCall.slot || mvCall.acknowledged ||
        cbd_rd16(p + 3) != mvCall.operation || cbd_rd16(p + 1) != mvCall.txn)
        return;
    if (mvCall.operation == 0x20) ++native_xigua_dial_setup[4];
    if (!mvCall.response(slot, bb_qmux.generation[slot], p, n, bb_now_ms())) {
        ++native_xigua_call_ui[7]; mvWithdraw(); return;
    }
    if (mvCall.operation == 0x20) ++native_xigua_dial_setup[5];
    ++native_xigua_call_ui[6];
    mtPublishVoice(-1);
}

static void mvNoteHost(unsigned sub, const uint8_t *p, unsigned n, unsigned count) {
    mvHostSingle[sub] = count == 1 && mvSingle(p, n);
    if (const auto *a = mwds_field(p, n, 1, 8); a && a[0] == 1 && a[4] == 1) {
        if (a[2] == 5) ++native_xigua_progress[sub][8];
        if (a[2] == 8 || a[2] == 9) ++native_xigua_progress[sub][9];
    }
    if (!mvCall.operation) return;
    if (sub == mvCall.sub) {
        if ((!mvHostSingle[sub] || !mvOnly(mvHostTable, sub).epoch) &&
            (count != 1 || !mvDialSetup(p, n, 1)))
            mvWithdraw();
    } else if (count && !mvOnly(mvHostTable, mvCall.sub).epoch) {
        if (mtLineBusy(mvHostTable)) mvWithdraw();
    }
    if (mvCall.operation) mtPublishVoice(-1);
}
