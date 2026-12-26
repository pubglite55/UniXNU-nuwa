/* SPDX-License-Identifier: BSD-2-Clause-Patent */
namespace {
// 24A446 ResetDetection consumes these AppleBaseband IOGeneralInterest
// messages when its Apple-facing transport goes down and comes back up.
constexpr unsigned kAbpResetDetected = 0xe3ff8000;
constexpr unsigned kAbpAliveDetected = 0xe3ff8001;
constexpr uint32_t kAbpResetTimeout = 15000;
constexpr uint16_t kAbpDmsTransaction = 0x82a0;

struct AbpReset {
    bool pending;
    bool announced;
    bool online;
    uint32_t started_ms;
    uint32_t next_query_ms;
    uint16_t transaction = kAbpDmsTransaction;
    int dms_slot = -1;
};
AbpReset bb_abp_reset;

// The Linux modem's internal WDS, DDS and IPA owners retain their QRTR ports.
// Only the Apple-facing client generation is replaced by this reset.
void bb_abp_reset_begin(bool reload_sahara = true)
{
    auto &reset = bb_abp_reset;
    if (reset.pending) return;
    reset.pending = true;
    reset.started_ms = bb_now_ms();
    bb_xigua_publish_bootstage(0);
    bb_flush(CBH_QMUX1);
    bb_flush(CBH_QMUX2);
    bb_flush(CBH_SAHARA);
    bb_boot_image_sent = false;
    if (reload_sahara)
        cbs_init(&bb_sahara, bb_sahara_images, sizeof bb_sahara_images / sizeof bb_sahara_images[0], 0x10000);
    bb_act_known = 0;
    bb_carrier_reset();
    unsigned retired = 0;
    for (unsigned slot = 0; slot < CBQ_MAX_CLIENTS; ++slot) {
        const auto &client = bb_qmux.client[slot];
        if (client.used && client.channel < CBQ_CHANNELS) {
            cbq_client_free(&bb_qmux, slot);
            ++retired;
        }
    }
    printf("XIGUA ABP reset: transport down retired=%u time_ms=%u\n", retired, reset.started_ms);
}

bool bb_abp_dms_reset(const cbq_result &r, const uint8_t *sdu)
{
    if (r.service != 2 || r.channel >= CBQ_CHANNELS || r.len != 11 ||
        sdu[0] != 0 || cbd_rd16(sdu + 3) != 0x2e || cbd_rd16(sdu + 5) != 4 ||
        sdu[7] != 1 || cbd_rd16(sdu + 8) != 1 || sdu[10] != 4) return false;
    if (!bb_baseband_service || !bb_pci_control || !bb_embedded_selected() ||
        (!bb_abp_reset.pending && bb_sahara.state != CBS_FINISHED)) return false;
    for (unsigned slot = 0; slot < bb_qmux.modem_slots; ++slot) {
        const auto &pdp = bb_pdp_clients[slot];
        if (pdp.active || pdp.handle || pdp.start_pending || pdp.stop_pending) return false;
    }

    const unsigned channel = r.channel ? CBH_QMUX2 : CBH_QMUX1;
    const bool resetting = bb_abp_reset.pending;
    uint8_t answer[CBQ_HDR + CBQ_SDU_HDR + 7];
    const unsigned bytes = cbq_private_answer(sdu, r.service, r.cid, 0, nullptr, 0, answer, sizeof answer);
    if (!bytes || (resetting && bb_ch[channel].count == BB_QUEUE)) return false;
    auto *reply = static_cast<uint8_t *>(IOMallocData(bytes));
    if (!reply) return false;
    memcpy(reply, answer, bytes);

    // A silent reset retains the bootstrap image. ResetDetection owns the
    // down/alive handshake, including a new, modem-confirmed DMS readback.
    bb_abp_reset_begin(false);
    bb_trace_frame("to-host", r.channel + 1, reply, bytes);
    bb_enqueue_owned(channel, reply, bytes);
    printf("XIGUA ABP reset: DMS acknowledged time_ms=%u\n", bb_now_ms());
    return true;
}

bool bb_abp_reset_reply(const cbq_result &r, const uint8_t *sdu, unsigned size)
{
    auto &reset = bb_abp_reset;
    if (reset.dms_slot < 0 || r.service != 2 ||
        r.local_port != CBQ_PORT_BASE + unsigned(reset.dms_slot)) return false;
    // cbq_from_modem_peer has already checked the live client and server.
    QmStatus mode = {};
    if (qm_response(QmDmsMode, reset.transaction, sdu, size, &mode) == QmOk &&
        mode.operating_mode == 0 && (!mode.hardware_restricted_present || !mode.hardware_restricted)) {
        reset.online = true;
    }
    return true;
}

uint32_t bb_abp_reset_poll()
{
    auto &reset = bb_abp_reset;
    if (!reset.pending) return 0;
    if (!reset.announced) {
        reset.announced = true;
        return kAbpResetDetected;
    }
    if (reset.online || bb_now_ms() - reset.started_ms >= kAbpResetTimeout) {
        const bool online = reset.online;
        if (reset.dms_slot >= 0) cbq_client_free(&bb_qmux, unsigned(reset.dms_slot));
        reset = {};
        if (online) {
            bb_xigua_publish_bootstage(3);
            return kAbpAliveDetected;
        }
        printf("XIGUA ABP reset: recovery timed out time_ms=%u\n", bb_now_ms());
        return 0;
    }
    const uint32_t now = bb_now_ms();
    if (bb_sahara.state != CBS_FINISHED ||
        (reset.dms_slot >= 0 && int32_t(now - reset.next_query_ms) < 0)) return 0;
    const auto *server = cbq_server_find(&bb_qmux, 2);
    if (!server) return 0;
    if (reset.dms_slot < 0) {
        reset.dms_slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, 2);
        if (reset.dms_slot < 0) return 0;
    }
    // Retry on the same port, which is retired before the next reset.
    reset.next_query_ms = now + 1000;
    ++reset.transaction;
    uint8_t request[7];
    const unsigned bytes = unsigned(qm_request(QmDmsMode, reset.transaction, request, sizeof request));
    if (!bytes || !bb_queue_tx(CBQ_PORT_BASE + unsigned(reset.dms_slot), server->node, server->port, request, bytes)) {
        printf("XIGUA ABP reset: DMS verification enqueue failed time_ms=%u\n", bb_now_ms());
    }
    return 0;
}
}
