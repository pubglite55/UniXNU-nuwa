/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Dual-SIM IMS DCM bearer host (mux 5 = SIM 1 / sub 0, mux 6 = SIM 2 / sub 1).
 * Uses private, non-recycled QRTR ports (0x4311..0x43ff), epoch-gated quarantine,
 * and VerifyStop readback when WDS STOP_NETWORK returns NO_EFFECT (error 26).
 */
extern "C" {
volatile int32_t native_xigua_ims2[36];
volatile uint32_t native_xigua_dcm_slots[2][5];
}
namespace qcomIms {
constexpr unsigned firstPort = 0x4311, lastPort = 0x43ff;
static_assert(firstPort > kImsDcmPort, "IMS WDS client ports must not collide with IMS DCM host port");
constexpr uint64_t deadline = 2592000000ull;
static uint64_t ms() { return mft_ms(); }
static int baseband_word(const char *) { return native_xigua_ims[0]; }
struct QmQrtr { struct { uint32_t node, port; } remote[1]; };
static QmQrtr router;
using Receiver = void (*)(void *, QmQrtr *, uint32_t, uint32_t, uint32_t, const uint8_t *, uint32_t);
struct Ports { unsigned current; Receiver receiver; void *context; };
static struct { Ports ports, secondary; unsigned issued; } tftp;
static unsigned selected;
struct Dispatch {
    const unsigned saved;
    explicit Dispatch(unsigned sub) : saved(selected) { selected = sub; }
    ~Dispatch() { selected = saved; }
};
static Ports &client(unsigned sub) { return sub ? tftp.secondary : tftp.ports; }
static volatile int32_t *stats() { return selected ? native_xigua_ims2 : native_xigua_ims; }
static uint64_t sessionCookie[2];
static uint64_t quarantineEpoch[2];
static void rearmAfterNewEpoch();

static uint64_t liveSecondary() {
    const auto cookie = __atomic_load_n(native_xigua_socket_cookie + 1, __ATOMIC_ACQUIRE);
    return native_xigua_ims2[0] && uint32_t(cookie) == 0x202 && (cookie >> 32) &&
        __atomic_load_n(&native_xigua_nas_routes[1][0], __ATOMIC_ACQUIRE) == 0x202 &&
        native_xigua_uim[8] == 1 && native_xigua_uim[9] == 2 && native_xigua_uim[10] == 7 ? cookie : 0;
}

static int qm_router_qrtr_find_remote(QmQrtr *q, unsigned service) {
    const auto &w = radioPeers[3];
    if (service != 1 || !w.port || w.node != gRemoteNode) return -1;
    q->remote[0] = { w.node, w.port };
    return 0;
}

static const uint8_t *qm_router_qmi_tlv(const QmQrtrQmiMessage *m, unsigned id, uint32_t *size) {
    for (unsigned i = 0; i < m->length;) {
        const uint8_t *p = m->tlvs + i;
        const unsigned n = cbd_rd16(p + 1);
        if (*p == id) { *size = n; return p + 3; }
        i += 3 + n;
    }
    return nullptr;
}

static uint32_t qm_qrtr_ports_open(Ports *, Receiver cb, void *ctx) {
    auto *ports = &client(selected);
    rearmAfterNewEpoch();
    if (!cb || !ctx || ports->current || tftp.issued > lastPort - firstPort || stats()[26]) return 0;
    ports->receiver = cb;
    ports->context = ctx;
    return ports->current = firstPort + tftp.issued++;
}

static void qm_qrtr_ports_close(Ports *, uint32_t);

static int qm_router_qrtr_send_data(QmQrtr *, uint32_t local, uint32_t node, uint32_t port,
                                    const uint8_t *p, uint32_t n) {
    auto *v = stats();
    if (node != gRemoteNode || !port || port == QCOM_QRTR_PORT_CTRL || n < 7 ||
        !native_xigua_dcm[1] || (local != kImsDcmPort && (!local || local != client(selected).current)))
        return ENETDOWN;
    const unsigned msg = cbd_rd16(p + 3);
    if (local != kImsDcmPort && msg == QmWdsStart && v[26]) return EBUSY;
    const int rc = qrtrEmit(QCOM_QRTR_DATA, local, node, port, p, n);
    if (rc) { v[25] = v[25] + 1; return rc; }
    if (local == kImsDcmPort && n >= 14) {
        const unsigned err = cbd_rd16(p + 12);
        if (p[0] == QM_ROUTER_QMI_INDICATION) {
            v[3] = v[3] + 1; v[4] = err;
        } else {
            v[2] = err;
            if (!err && msg == 0x20) v[1] = v[1] + 1;
            if (!err && msg == 0x21) v[27] = v[27] + 1;
            if (err) {
                native_xigua_dcm[3] = native_xigua_dcm[3] + 1;
                if (msg == 0x20) {
                    auto *r = native_xigua_dcm_slots[selected];
                    const unsigned reason = err == 94 ? 1 : err == 23 ? 2 : err == 13 ? 3 : 4;
                    r[reason] = r[reason] + 1;
                }
            }
        }
    } else if (msg == QmWdsStart) {
        v[28] = v[28] + 1;
    }
    return 0;
}

#ifndef printf
static void printf(const char *, ...) {}
#endif
#include "XiguaImsDcmBearer.inc"

static uint64_t transportEpoch() {
    return xiguaAdmitted && native_xigua_wds[1] && native_xigua_dcm[1] == 1 &&
        !native_xigua_wan[2] && !(gSlave & kFatal) ? xiguaEpoch : 0;
}

static uint64_t socketCookie(unsigned sub) {
    return __atomic_load_n(native_xigua_socket_cookie + sub, __ATOMIC_ACQUIRE);
}

static bool currentLine(unsigned sub) {
    if (sub) return sessionCookie[1] && liveSecondary() == sessionCookie[1];
    return sessionCookie[0] == socketCookie(0) && native_xigua_uim[3] &&
        native_xigua_uim[5] == 1 && native_xigua_uim[6] == 2 && native_xigua_uim[7] == 7;
}

static uint64_t imsdcm_packet_epoch() {
    const auto &p = imsdcm_pdp[selected];
    const auto &s = p.wds;
    const auto epoch = transportEpoch();
    if (!epoch) return 0;
    if (p.closing && s.epoch == epoch && s.local && client(selected).current == s.local &&
        s.node == gRemoteNode && radioPeers[3].node == s.node && radioPeers[3].port == s.port)
        return epoch;
    return currentLine(selected) ? epoch : 0;
}

static void retireRemovedLine(unsigned sub) {
    auto &p = imsdcm_pdp[sub];
    auto &s = p.wds;
    if (!p.accepted || p.completed || currentLine(sub)) return;
    if (!s.epoch && !sub && !sessionCookie[0]) return;
    p.closing = true;
    if (!p.indicated) p.failure = kImsErrAborted;
    if (!s.handle && !(s.pending && s.message == QmWdsStart)) p.completed = true;
}

static void rearmAfterNewEpoch() {
    auto *v = stats();
    if (!v[26] || !quarantineEpoch[selected]) return;
    const auto &p = imsdcm_pdp[selected];
    const auto &s = p.wds;
    if (p.accepted && (!p.completed || !p.indicated || s.handle || s.pending || s.uncertain)) return;
    const uint64_t epoch = transportEpoch();
    if (epoch && epoch != quarantineEpoch[selected]) {
        v[26] = 0;
        quarantineEpoch[selected] = 0;
    }
}

static void record() {
    auto *v = stats();
    const auto &p = imsdcm_pdp[selected];
    const auto &s = p.wds;
    v[5] = p.accepted; v[6] = p.closing; v[7] = p.indicated; v[8] = p.failure; v[9] = p.ip_family;
    v[10] = s.phase; v[11] = s.message; v[12] = s.pending; v[13] = s.requests; v[14] = s.replies;
    v[15] = s.bound; v[16] = s.connection; v[17] = !!s.handle; v[18] = s.last_reply.error;
    v[19] = s.last_reply.call_end; v[20] = s.last_reply.verbose_type; v[21] = s.last_reply.verbose_reason;
    v[22] = s.settings.present; v[23] = s.ready && !p.closing && !p.completed; v[24] = s.result;
    v[29] = s.config.mux_id; v[30] = s.settings.prefix; v[31] = s.settings.mtu; v[32] = s.stopped;
    v[33] = s.stop_attempted; v[34] = s.uncertain; v[35] = s.failed;
}

struct RetiredPdp {
    uint64_t epoch, at;
    uint32_t node, port, instance;
};
static RetiredPdp retired[2];

static void qm_qrtr_ports_close(Ports *, uint32_t local) {
    auto *ports = &client(selected);
    if (!local || ports->current != local) return;
    const auto &p = imsdcm_pdp[selected];
    const auto &s = p.wds;
    retired[selected] = {};
    if (p.accepted && p.indicated && p.completed && p.closing && !p.failure &&
        s.stop_attempted && s.stopped && !s.handle && !s.pending && !s.uncertain && !s.failed &&
        s.epoch && s.epoch == transportEpoch() && sessionCookie[selected] &&
        sessionCookie[selected] != socketCookie(selected))
        retired[selected] = { s.epoch, ms(), p.requester_node, p.requester_port, p.instance };
    record();
    if (s.uncertain || s.handle) {
        stats()[26] = 1;
        quarantineEpoch[selected] = s.epoch;
    }
    ports->current = 0; ports->receiver = nullptr; ports->context = nullptr;
    if (gRemoteNode != QCOM_QRTR_NODE_BROADCAST) basebandQrtrDelClient(local);
}

static bool request(unsigned node, unsigned from, const QmQrtrQmiMessage &m) {
    if (!native_xigua_ims[0]) return false;
    unsigned sub = 0;
    XiguaImsDcmActivation a = {};
    const bool activation = xigua_imsdcm_activate(m, a) && a.optional_fields == 15 &&
        a.subscription < kImsDcmSlots && a.sim_slot == a.subscription + 1;
    if (activation) {
        sub = a.subscription;
        auto *r = native_xigua_dcm_slots[sub];
        r[0] = r[0] + 1;
    } else if (m.message == kImsDcmDeactivate) {
        uint32_t size = 0;
        const auto *id = qm_router_qmi_tlv(&m, 1, &size);
        if (id && size == 1 && *id == 2) sub = 1;
    }
    Dispatch scope(sub);
    auto &prior = retired[sub];
    if (prior.epoch && (prior.epoch != xiguaEpoch || ms() - prior.at >= 30000 ||
                        imsdcm_pdp[sub].accepted))
        prior = {};
    if (m.message == kImsDcmDeactivate && prior.epoch && prior.epoch == transportEpoch() &&
        prior.node == node && prior.port == from && !stats()[26]) {
        uint32_t bytes = 0;
        const auto *id = qm_router_qmi_tlv(&m, 1, &bytes);
        const bool same = id && bytes == 1 && *id == sub + 1;
        const auto *instance = qm_router_qmi_tlv(&m, 0x10, &bytes);
        if (same && ((!instance && m.length == 4) || (instance && bytes == 4 && m.length == 11 &&
                     xigua_imsdcm_word(instance) == prior.instance))) {
            imsdcm_reply(&router, kImsDcmPort, node, from, m, 0, *id, prior.instance);
            return true;
        }
    }
    if (activation) {
        auto &p = imsdcm_pdp[sub];
        rearmAfterNewEpoch();
        retireRemovedLine(sub);
        const auto cookie = sub ? liveSecondary() : socketCookie(0);
        const bool replacing = !p.accepted || (p.completed && p.indicated);
        unsigned error = 0;
        if (stats()[26]) error = kImsErrBusy;
        else if ((a.profile & 0xffff) == 255 || (sub && !native_xigua_ims2[0])) error = kImsErrUnsupported;
        else if (sub && (!cookie || (!replacing && cookie != sessionCookie[sub]))) error = kImsErrNoNetwork;
        if (error) {
            imsdcm_reply(&router, kImsDcmPort, node, from, m, error);
            return true;
        }
        const bool handled = imsdcm_pdp_request(&router, kImsDcmPort, node, from, m);
        if (replacing && p.accepted) { sessionCookie[sub] = cookie; prior = {}; }
        return handled;
    }
    return imsdcm_pdp_request(&router, kImsDcmPort, node, from, m);
}

static void receive(unsigned local, unsigned node, unsigned from, const uint8_t *p, unsigned n) {
    for (unsigned sub = 0; sub < kImsDcmSlots; ++sub) {
        auto &ports = client(sub);
        if (!ports.receiver || ports.current != local) continue;
        Dispatch scope(sub);
        retireRemovedLine(sub);
        ports.receiver(ports.context, &router, local, node, from, p, n);
        return;
    }
}

static void pollOne(unsigned sub) {
    auto &pdp = imsdcm_pdp[sub];
    if (!pdp.accepted) return;
    Dispatch scope(sub);
    auto &s = pdp.wds;
    if (!sub && !s.epoch && !sessionCookie[0] && native_xigua_uim[3])
        sessionCookie[0] = socketCookie(0);
    retireRemovedLine(sub);
    if (s.phase == QmWdsSessionVerifyStop) {
        const int peer = qm_router_qrtr_find_remote(&router, 1);
        const bool valid = peer >= 0 && router.remote[peer].node == s.node &&
            router.remote[peer].port == s.port && client(sub).current == s.local;
        mwds_verify_stop(s, imsdcm_packet_epoch(), valid, ms(), [&](const uint8_t *p, unsigned n) {
            return qm_router_qrtr_send_data(&router, s.local, s.node, s.port, p, n);
        });
    }
    imsdcm_pdp_poll_one(sub);
    if (imsdcm_pdp[selected].accepted) record();
    else { stats()[5] = 0; stats()[23] = 0; }
}

static void poll() {
    (void)&imsdcm_pdp_poll;
    for (unsigned sub = 0; sub < kImsDcmSlots; ++sub) pollOne(sub);
}
} // namespace qcomIms
