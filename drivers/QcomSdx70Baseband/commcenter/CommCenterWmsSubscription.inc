/* SPDX-License-Identifier: BSD-2-Clause-Patent */
namespace {
constexpr unsigned kWmsService = 5;
constexpr unsigned kWmsBind = 0x4c;
constexpr unsigned kWmsGetSubscription = 0x58;

struct WmsAliasBinding {
    uint32_t modem_node;
    uint32_t modem_port;
    uint32_t deadline_ms;
    uint16_t transaction;
    uint8_t physical;
    uint8_t requested_physical;
    bool pending;
    bool confirmed;
};
WmsAliasBinding bb_wms_bindings[XIGUA_BB_QRTR_LIFETIME_PORTS];
uint8_t bb_wms_client_sub[XIGUA_BB_QRTR_LIFETIME_PORTS];

// CommCenter has a separate WMS client for each of its logical slots.
// Always record the bound subscription (0 or 1) for per-slot SMS-over-IMS.
// Translate only when legacy single-SIM alias mode is active.
bool bb_wms_route_bind(const cbq_result &r, const uint8_t *sdu)
{
    if (r.service != kWmsService || r.len != 11 || sdu[0] != CBQ_QMI_REQUEST ||
        cbd_rd16(sdu + 3) != kWmsBind || cbd_rd16(sdu + 5) != 4 ||
        sdu[7] != 1 || cbd_rd16(sdu + 8) != 1 || sdu[10] > 1) return false;
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    if (slot >= XIGUA_BB_QRTR_LIFETIME_PORTS) return false;

    bb_wms_client_sub[slot] = sdu[10];
    auto &binding = bb_wms_bindings[slot];
    if (binding.modem_node != r.node || binding.modem_port != r.port) binding = {};
    const unsigned now = bb_now_ms();
    const uint16_t txn = cbd_rd16(sdu + 1);
    if (binding.pending && int32_t(now - binding.deadline_ms) < 0) {
        if (txn == binding.transaction) return true;
        const auto bytes = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_DEVICE_IN_USE,
                                               nullptr, 0, bb_out, sizeof bb_out);
        if (bytes) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, bytes);
        return true;
    }
    if (!bb_xigua_alias_allowed()) {
        binding = {};
        return false;
    }

    uint8_t request[11];
    memcpy(request, sdu, sizeof request);
    request[10] = 1u - sdu[10];
    if (!bb_queue_tx(r.local_port, r.node, r.port, request, sizeof request)) {
        const auto bytes = cbq_private_answer(sdu, r.service, r.cid, CBE_ERR_DEVICE_IN_USE,
                                               nullptr, 0, bb_out, sizeof bb_out);
        if (bytes) bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, bytes);
        return true;
    }
    binding.modem_node = r.node;
    binding.modem_port = r.port;
    binding.deadline_ms = now + 2000;
    binding.transaction = txn;
    binding.requested_physical = request[10];
    binding.pending = true;
    printf("XIGUA WMS bind: cid=%u logical=%u physical=%u txn=%u\n", r.cid, sdu[10], request[10], txn);
    return true;
}

// The normal QRTR receive path has already verified the current WMS server
// and client. Project only the documented Get Subscription result.
void bb_wms_binding_reply(const cbq_result &r, uint32_t modem_port, uint8_t *sdu, uint32_t size)
{
    if (r.service != kWmsService || size < 14 || sdu[0] != CBQ_QMI_RESPONSE ||
        cbd_rd16(sdu + 5) != size - 7 || !cbd_sdu_ok(sdu, size)) return;
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    if (slot >= XIGUA_BB_QRTR_LIFETIME_PORTS) return;
    auto &binding = bb_wms_bindings[slot];
    if (binding.modem_node != r.node || binding.modem_port != modem_port) return;

    const unsigned msg = cbd_rd16(sdu + 3);
    if (msg == kWmsBind && binding.pending && cbd_rd16(sdu + 1) == binding.transaction) {
        binding.pending = false;
        const unsigned error = cbd_error(sdu, size);
        if (!error) {
            binding.confirmed = true;
            binding.physical = binding.requested_physical;
        }
        printf("XIGUA WMS bind: cid=%u physical=%u error=%u\n",
               r.cid, binding.requested_physical, error);
    } else if (msg == kWmsGetSubscription && binding.confirmed && cbd_error(sdu, size) == 0) {
        uint32_t length = 0;
        auto *value = const_cast<uint8_t *>(cbd_find(sdu, size, 0x10, &length));
        if (value && length == 1 && *value == binding.physical) *value = 1u - binding.physical;
    }
}
}
