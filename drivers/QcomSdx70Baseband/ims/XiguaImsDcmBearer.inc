/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "QcomModemWdsSession.h"

constexpr uint16_t kImsDcmActivate = 0x20;
constexpr uint16_t kImsDcmDeactivate = 0x21;
constexpr unsigned kImsDcmSlots = 2;
constexpr uint64_t kImsStopLeadMs = 95000;
constexpr uint64_t kImsSetupLeadMs = kImsStopLeadMs + 95000;
constexpr uint16_t kImsErrInternal = 3, kImsErrCallFailed = 14, kImsErrMissing = 17;
constexpr uint16_t kImsErrBusy = 23, kImsErrInvalid = 48, kImsErrUnsupported = 94;
constexpr uint16_t kImsErrNoNetwork = 13, kImsErrAborted = 97;
/* Dedicated muxes outside CommCenter's pdp_ip0..3 (mux 1..4) so dual-SIM IMS never collides. */
constexpr uint8_t kImsMuxBase = 5;
static_assert(kImsMuxBase > 4, "IMS bearers keep dedicated mux IDs outside pdp_ip0..3");

struct ImsDcmPdp {
    QmWdsSession wds;
    uint32_t requester_node, requester_port, dcm_port;
    uint32_t sequence, instance;
    uint64_t prepare_by;
    uint8_t ip_family, profile, slot_index;
    uint16_t failure;
    bool accepted, closing, completed, indicated;
    bool up, deactivated; /* the modem was given an address / the modem asked for the end */
};
static ImsDcmPdp imsdcm_pdp[kImsDcmSlots];

static uint64_t imsdcm_packet_epoch();
static bool imsdcm_bearer_enabled()
{
    static int selected = -1;
    if (selected < 0)
        selected = baseband_word("xigua-imsdcm-pdp") == 1;
    return selected != 0;
}

static void imsdcm_put16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = uint8_t(value);
    bytes[1] = uint8_t(value >> 8);
}

static void imsdcm_tlv(uint8_t *bytes, unsigned &used, uint8_t id, uint32_t value, unsigned width)
{
    bytes[used++] = id;
    imsdcm_put16(bytes + used, uint16_t(width));
    used += 2;
    for (unsigned i = 0; i < width; ++i)
        bytes[used++] = uint8_t(value >> (i * 8));
}

static unsigned imsdcm_result(uint8_t *bytes, uint8_t type, uint16_t transaction,
                              uint16_t message, uint16_t error)
{
    bytes[0] = type;
    imsdcm_put16(bytes + 1, transaction);
    imsdcm_put16(bytes + 3, message);
    unsigned used = QM_ROUTER_QMI_HEADER;
    imsdcm_tlv(bytes, used, 2, error ? 1u | (uint32_t(error) << 16) : 0, 4);
    return used;
}

static int imsdcm_reply(QmQrtr *q, uint32_t local, uint32_t node, uint32_t port,
                        const QmQrtrQmiMessage &m, uint16_t error,
                        uint8_t pdp_id = 0, uint32_t instance = 0,
                        const XiguaImsDcmActivation *activation = nullptr)
{
    uint8_t reply[32];
    unsigned used = imsdcm_result(reply, QM_ROUTER_QMI_RESPONSE, m.transaction, m.message, error);
    if (!error && activation) {
        imsdcm_tlv(reply, used, 0x10, pdp_id, 1);
        imsdcm_tlv(reply, used, 0x11, activation->sequence, 4);
        imsdcm_tlv(reply, used, 0x12, activation->instance, 4);
    } else if (!error && m.message == kImsDcmDeactivate) {
        imsdcm_tlv(reply, used, 0x10, pdp_id, 1);
        imsdcm_tlv(reply, used, 0x11, instance, 4);
    }
    imsdcm_put16(reply + 5, uint16_t(used - QM_ROUTER_QMI_HEADER));
    return qm_router_qrtr_send_data(q, local, node, port, reply, used);
}

static bool imsdcm_indicate(const ImsDcmPdp &p, uint16_t error)
{
    const uint8_t pdp_id = uint8_t(p.slot_index + 1);
    uint8_t packet[80];
    unsigned used = imsdcm_result(packet, QM_ROUTER_QMI_INDICATION, uint16_t(pdp_id), kImsDcmActivate, error);
    imsdcm_tlv(packet, used, 1, pdp_id, 1);
    imsdcm_tlv(packet, used, 0x10, p.sequence, 4);
    if (!error) {
        const auto &s = p.wds.settings;
        char address[40];
        int len;
        if (p.ip_family == 4) {
            len = snprintf(address, sizeof address, "%u.%u.%u.%u",
                           s.ipv4[0], s.ipv4[1], s.ipv4[2], s.ipv4[3]);
        } else {
            unsigned groups[8];
            for (unsigned i = 0; i < 8; ++i)
                groups[i] = unsigned(s.ipv6[i * 2]) << 8 | s.ipv6[i * 2 + 1];
            len = snprintf(address, sizeof address, "%x:%x:%x:%x:%x:%x:%x:%x",
                           groups[0], groups[1], groups[2], groups[3], groups[4], groups[5], groups[6], groups[7]);
        }
        if (len < 1 || unsigned(len) >= sizeof address)
            return false;
        packet[used++] = 0x11;
        imsdcm_put16(packet + used, uint16_t(5 + len));
        used += 2;
        const uint32_t family = p.ip_family == 6 ? 1 : 0;
        for (unsigned i = 0; i < 4; ++i)
            packet[used++] = uint8_t(family >> (8 * i));
        packet[used++] = uint8_t(len);
        memcpy(packet + used, address, unsigned(len));
        used += unsigned(len);
    }
    imsdcm_tlv(packet, used, 0x12, p.instance, 4);
    imsdcm_put16(packet + 5, uint16_t(used - QM_ROUTER_QMI_HEADER));
    if (qm_router_qrtr_send_data(&router, p.dcm_port, p.requester_node, p.requester_port, packet, used))
        return false;
    printf("XIGUA IMSDCM PDP: slot=%u activate indication error=%u family=%u\n",
           p.slot_index + 1u, error, p.ip_family);
    return true;
}

/* The modem's IMS stack learns about this PDN only from the DCM service. A PDN that ends without a
 * deactivate request is reported with the activate indication, QMI_ERR_NO_NETWORK and no address.
 * Until then the modem stays registered over the dead PDN, and an SMS waits for SIP timer F (128 s).
 * Returns false while the indication still has to be sent. */
static bool imsdcm_end_reported(ImsDcmPdp &p)
{
    if (p.up && !p.deactivated && p.wds.epoch == xiguaEpoch) {
        if (!imsdcm_indicate(p, kImsErrNoNetwork))
            return false;
        printf("XIGUA IMSDCM PDP: slot=%u end reported to the modem\n", p.slot_index + 1u);
    }
    p.up = false;
    return true;
}

static void imsdcm_wds_receive(void *ctx, QmQrtr *, uint32_t local, uint32_t node, uint32_t port,
                               const uint8_t *data, uint32_t bytes)
{
    auto *pp = static_cast<ImsDcmPdp *>(ctx);
    if (!pp)
        return;
    auto &p = *pp;
    auto &s = p.wds;
    if (p.completed || !s.epoch || local != s.local || node != s.node || port != s.port)
        return;
    if (bytes >= QM_ROUTER_QMI_HEADER && data[0] == QM_ROUTER_QMI_INDICATION) {
        QmWdsPacketStatus status{};
        if (s.ready && !p.closing && !qm_wds_packet_status_decode(0, data, bytes, &status) &&
            (status.state != 2 || status.reconfigure)) {
            const auto *end = mwds_field(data, bytes, 0x10, 2);
            const auto *verbose = mwds_field(data, bytes, 0x11, 4);
            printf("XIGUA IMSDCM WDS: slot=%u lost state=%u reconfigure=%u end=%u verbose=%u/%d\n",
                   p.slot_index + 1u, status.state, status.reconfigure, end ? cbd_rd16(end) : 0u,
                   verbose ? cbd_rd16(verbose) : 0u, verbose ? int(int16_t(cbd_rd16(verbose + 2))) : 0);
            p.closing = true;
        }
        return;
    }
    const uint64_t epoch = imsdcm_packet_epoch();
    if (epoch != s.epoch)
        return;
    const int rc = qm_wds_session_receive(&s, epoch, 1, local, node, port, data, bytes, ms());
    if (rc == QmUnrelated)
        return;
    printf("XIGUA IMSDCM WDS: slot=%u message=%x rc=%d modem=%u end=%u verbose=%u/%d ready=%u stopped=%u\n",
           p.slot_index + 1u, s.message, rc, s.last_reply.error, s.last_reply.call_end,
           s.last_reply.verbose_type, s.last_reply.verbose_reason, s.ready, s.stopped);
    if (rc && !p.indicated)
        p.failure = rc == QmRemoteError && s.last_reply.error ? s.last_reply.error : kImsErrCallFailed;
}

static void imsdcm_release_slot(ImsDcmPdp &p)
{
    if (p.wds.local)
        qm_qrtr_ports_close(&tftp.ports, p.wds.local);
    p = {};
}

static bool imsdcm_pdp_request(QmQrtr *q, uint32_t local, uint32_t node, uint32_t from,
                               const QmQrtrQmiMessage &m)
{
    if (!imsdcm_bearer_enabled())
        return false;
    if (m.message == kImsDcmDeactivate) {
        uint32_t bytes = 0;
        const uint8_t *id = qm_router_qmi_tlv(&m, 1, &bytes);
        if (!id || bytes != 1 || *id < 1 || *id > kImsDcmSlots) {
            imsdcm_reply(q, local, node, from, m, kImsErrInvalid);
            return true;
        }
        auto &p = imsdcm_pdp[*id - 1u];
        if (!p.accepted || node != p.requester_node || from != p.requester_port) {
            imsdcm_reply(q, local, node, from, m, kImsErrInvalid);
            return true;
        }
        uint32_t size = 0;
        if (const auto *instance = qm_router_qmi_tlv(&m, 0x10, &size)) {
            if (size != 4 || xigua_imsdcm_word(instance) != p.instance) {
                imsdcm_reply(q, local, node, from, m, kImsErrInvalid);
                return true;
            }
        }
        if (!imsdcm_reply(q, local, node, from, m, 0, *id, p.instance))
            p.closing = p.deactivated = true;
        return true;
    }
    if (m.message != kImsDcmActivate)
        return false;
    XiguaImsDcmActivation activation{};
    if (!xigua_imsdcm_activate(m, activation) || activation.optional_fields != 15) {
        imsdcm_reply(q, local, node, from, m, kImsErrMissing);
        return true;
    }
    const uint32_t profile = activation.profile & 0xffff;
    const uint32_t profile_type = activation.profile >> 16;
    const bool ims = activation.apn_bytes == 3 &&
        (activation.apn[0] | 0x20u) == 'i' &&
        (activation.apn[1] | 0x20u) == 'm' &&
        (activation.apn[2] | 0x20u) == 's';
    if (!ims || activation.apn_type != 0 || (activation.rat != 1 && activation.rat != 2) ||
        activation.ip_family > 1 || !profile || profile > 255 || (profile_type && profile_type != 0xffff) ||
        activation.subscription >= kImsDcmSlots || activation.sim_slot != activation.subscription + 1u ||
        (activation.instance != 1 && activation.instance != 2 && activation.instance != 3)) {
        printf("XIGUA IMSDCM PDP: unsupported ims=%u apn_bytes=%u apn_type=%u rat=%u fam=%u prof=%u/%x sub=%u slot=%u inst=%u\n",
               unsigned(ims), activation.apn_bytes, activation.apn_type, activation.rat, activation.ip_family,
               profile, profile_type, activation.subscription, activation.sim_slot, activation.instance);
        imsdcm_reply(q, local, node, from, m, kImsErrUnsupported);
        return true;
    }
    const unsigned slot = activation.subscription;
    const uint8_t pdp_id = uint8_t(slot + 1u);
    auto &p = imsdcm_pdp[slot];
    if (p.accepted && p.completed && p.indicated)
        imsdcm_release_slot(p);
    if (p.accepted) {
        const bool duplicate = !p.completed && !p.closing && node == p.requester_node && from == p.requester_port &&
                               activation.sequence == p.sequence && activation.instance == p.instance &&
                               profile == p.profile && (activation.ip_family ? 6 : 4) == p.ip_family;
        imsdcm_reply(q, local, node, from, m, duplicate ? 0 : kImsErrBusy,
                     duplicate ? pdp_id : 0, 0, duplicate ? &activation : nullptr);
        return true;
    }
    const uint64_t now = ms();
    if (deadline <= now || deadline - now <= kImsSetupLeadMs) {
        imsdcm_reply(q, local, node, from, m, kImsErrNoNetwork);
        return true;
    }
    if (imsdcm_reply(q, local, node, from, m, 0, pdp_id, 0, &activation))
        return true;
    p = {};
    p.accepted = true;
    p.slot_index = uint8_t(slot);
    p.dcm_port = local;
    p.requester_node = node;
    p.requester_port = from;
    p.sequence = activation.sequence;
    p.instance = activation.instance;
    p.ip_family = activation.ip_family ? 6 : 4;
    p.profile = uint8_t(profile);
    p.prepare_by = now + 15000;
    printf("XIGUA IMSDCM PDP: accepted slot=%u sub=%u profile=%u family=%u mux=%u\n",
           slot + 1u, slot + 1u, p.profile, p.ip_family, unsigned(kImsMuxBase + slot));
    return true;
}

static void imsdcm_pdp_poll_one(unsigned slot)
{
    auto &p = imsdcm_pdp[slot];
    auto &s = p.wds;
    if (!p.accepted)
        return;
    if (p.completed && p.indicated) {
        if (imsdcm_end_reported(p))
            imsdcm_release_slot(p);
        return;
    }
    const uint64_t now = ms(), epoch = imsdcm_packet_epoch();
    const int wds_index = qm_router_qrtr_find_remote(&router, 1);
    if (!s.epoch && !p.completed && !p.closing) {
        if (now >= p.prepare_by || deadline <= now || deadline - now <= kImsSetupLeadMs) {
            p.failure = kImsErrNoNetwork;
            p.completed = true;
        } else if (epoch && wds_index >= 0 && router.remote[wds_index].node == p.requester_node) {
            auto &server = router.remote[wds_index];
            const uint32_t local = qm_qrtr_ports_open(&tftp.ports, imsdcm_wds_receive, &p);
            QmWdsConfig config{};
            config.subscription = slot + 1u;
            config.endpoint_type = 4;
            config.interface_number = 1;
            config.mux_id = uint8_t(kImsMuxBase + slot);
            config.ip_family = p.ip_family;
            config.technology_preference = 1;
            config.call_type_present = 1;
            config.call_type = 1;
            config.profile_index = p.profile;
            if (!local || qm_wds_session_begin(&s, &config, epoch, local, server.node, server.port,
                                               uint16_t(0x8300 + slot * 0x100), now) ||
                qm_wds_session_require_connected(&s)) {
                if (local)
                    qm_qrtr_ports_close(&tftp.ports, local);
                p.failure = kImsErrInternal;
                p.completed = true;
            }
        }
    }
    if (s.epoch && !p.completed) {
        if (s.epoch != epoch || wds_index < 0 || router.remote[wds_index].node != s.node ||
            router.remote[wds_index].port != s.port) {
            qm_wds_session_peer_lost(&s);
            p.failure = kImsErrAborted;
            p.completed = true;
        } else {
            qm_wds_session_tick(&s, epoch, 1, now);
            if (s.failed && !p.failure)
                p.failure = kImsErrCallFailed;
            if (s.failed || deadline <= now || deadline - now <= kImsStopLeadMs)
                p.closing = true;
            if (p.closing && !s.pending) {
                // A STOP response with NO_EFFECT enters VerifyStop.  Do not
                // release the port here. MarbleImsBearer will issue the
                // status readback and only a confirmed disconnected state
                // may retire the handle.  Releasing at this point was the
                // reason a SIM reinsert could strand IMS after a tray event.
                if (!s.handle)
                    p.completed = true;
                else if (s.uncertain || (s.failed && s.phase != QmWdsSessionVerifyStop))
                    p.completed = true;
                else if (!s.stop_attempted)
                    p.completed = qm_wds_session_stop(&s, epoch, 1, now) != 0;
            }
            if (!p.completed) {
                uint8_t request[160];
                const size_t bytes = qm_wds_session_next(&s, epoch, 1, now, request, sizeof request);
                if (bytes) {
                    const int rc = qm_router_qrtr_send_data(&router, s.local, s.node, s.port, request, uint32_t(bytes));
                    qm_wds_session_sent(&s, epoch, 1, rc, now);
                }
            }
        }
    } else if (p.closing && !s.epoch) {
        p.completed = true;
    }
    if (!p.indicated && (s.ready || p.failure || p.completed)) {
        if (!s.ready && !p.failure)
            p.failure = kImsErrAborted;
        p.indicated = imsdcm_indicate(p, p.failure);
        p.up = p.indicated && !p.failure;
    }
    if (p.completed && p.indicated && imsdcm_end_reported(p))
        imsdcm_release_slot(p);
}

static void imsdcm_pdp_poll()
{
    for (unsigned slot = 0; slot < kImsDcmSlots; ++slot)
        imsdcm_pdp_poll_one(slot);
}
