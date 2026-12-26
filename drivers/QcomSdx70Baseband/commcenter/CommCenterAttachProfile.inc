/* SPDX-License-Identifier: BSD-2-Clause-Patent */
namespace {
// 24A446 Mav30QMIAttachApnCommandDriver uses SetAttachProfileInfo3GPP.
constexpr uint16_t kWdsSetAttachProfile = 0x00c8;
constexpr unsigned kAttachTlvBytes = 256;
constexpr unsigned kAttachReplyBytes = 64;

struct AttachProfile {
    uint64_t epoch;
    uint32_t node, peer;
    uint8_t digest[32];
};

struct AttachPending {
    AttachProfile profile;
    uint32_t local, started;
    uint16_t transaction;
    bool overlapped;
};

AttachPending bb_attach_pending[8];
AttachProfile bb_attach_applied;
unsigned bb_attach_reply_bytes;
uint8_t bb_attach_reply[kAttachReplyBytes];
constexpr uint32_t kAttachRequestTimeoutMs = 3000;
constexpr uint32_t kCarrierStartupGraceMs = 5000;

bool bb_attach_message(const uint8_t *sdu, unsigned bytes, unsigned type)
{
    return bytes >= CBQ_SDU_HDR && sdu[0] == type &&
        cbd_rd16(sdu + 3) == kWdsSetAttachProfile &&
        cbd_rd16(sdu + 5) == bytes - CBQ_SDU_HDR && cbd_sdu_ok(sdu, bytes);
}

void bb_attach_record_request(const cbq_result &r, const uint8_t *sdu)
{
    if (r.service != CBD_SVC_WDS || !bb_embedded_selected() ||
        !bb_attach_message(sdu, r.len, CBQ_QMI_REQUEST)) return;

    // Each write supersedes the proof for the previous request. Only an
    // unambiguous success from MPSS can establish the new proof.
    bb_attach_reply_bytes = 0;
    const uint32_t now = bb_now_ms();
    const uint16_t transaction = cbd_rd16(sdu + 1);
    AttachPending *pending = nullptr;
    bool overlapped = false;
    bool duplicate = false;
    for (auto &entry : bb_attach_pending) {
        if (entry.profile.epoch && (entry.profile.epoch != bb_embedded.epoch ||
            now - entry.started >= kAttachRequestTimeoutMs)) entry.profile.epoch = 0;
        if (entry.profile.epoch) {
            entry.overlapped = overlapped = true;
            duplicate |= entry.local == r.local_port && entry.transaction == transaction;
        } else if (!pending) {
            pending = &entry;
        }
    }
    const unsigned bytes = r.len - CBQ_SDU_HDR;
    if (!pending || !bb_embedded.epoch || duplicate) return;
    *pending = {{bb_embedded.epoch, r.node, r.port, {}}, r.local_port, now, transaction,
                overlapped || !bytes || bytes > kAttachTlvBytes};
    if (pending->overlapped) return;
    bb_carrier_sha256(sdu + CBQ_SDU_HDR, bytes, pending->profile.digest);
}

void bb_attach_observe(const cbq_result &r, uint32_t peer, const uint8_t *sdu, unsigned bytes)
{
    if (r.service != CBD_SVC_WDS || !bb_attach_message(sdu, bytes, CBQ_QMI_RESPONSE)) return;
    AttachProfile profile = {};
    const uint32_t now = bb_now_ms();
    for (auto &entry : bb_attach_pending) {
        if (!entry.profile.epoch) continue;
        if (entry.profile.epoch != bb_embedded.epoch || now - entry.started >= kAttachRequestTimeoutMs) {
            entry.profile.epoch = 0;
            continue;
        }
        if (entry.local == r.local_port && entry.profile.node == r.node &&
            entry.profile.peer == peer && entry.transaction == cbd_rd16(sdu + 1)) {
            if (!entry.overlapped) profile = entry.profile;
            entry.profile.epoch = 0;
            break;
        }
    }
    if (!profile.epoch || bytes > sizeof bb_attach_reply) return;
    unsigned result_bytes = 0;
    const uint8_t *result = cbd_find(sdu, bytes, 0x02, &result_bytes);
    if (!result || result_bytes != 4 || cbd_rd32(result)) return;
    bb_attach_applied = profile;
    memcpy(bb_attach_reply, sdu, bytes);
    bb_attach_reply_bytes = bytes;
}

bool bb_attach_answer(const cbq_result &r, const uint8_t *sdu)
{
    if (r.service != CBD_SVC_WDS || !bb_embedded.session.epoch || !bb_attach_reply_bytes ||
        !bb_embedded.admitted || bb_embedded.closed || !bb_xigua_alias_allowed() ||
        bb_attach_applied.epoch != bb_embedded.epoch || bb_attach_applied.node != r.node ||
        bb_attach_applied.peer != r.port || !bb_attach_message(sdu, r.len, CBQ_QMI_REQUEST)) return false;
    const unsigned bytes = r.len - CBQ_SDU_HDR;
    if (!bytes || bytes > kAttachTlvBytes) return false;
    uint8_t digest[32];
    bb_carrier_sha256(sdu + CBQ_SDU_HDR, bytes, digest);
    if (memcmp(digest, bb_attach_applied.digest, sizeof digest)) return false;

    // A virtual Apple reset leaves the physical modem and attach profile up.
    // Return its exact confirmed reply under the new Apple transaction.
    uint32_t header = cbq_frame_header(bb_out, bb_attach_reply_bytes, r.service, r.cid);
    memcpy(bb_out + header, bb_attach_reply, bb_attach_reply_bytes);
    cbq_wr16(bb_out + header + 1, cbd_rd16(sdu + 1));
    bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1, bb_out, header + bb_attach_reply_bytes);
    static unsigned reports;
    if (reports++ < 8) printf("XIGUA baseband: stock WDS attach profile already applied\n");
    return true;
}

void bb_attach_peer_removed(uint32_t node, uint32_t peer)
{
    if (bb_attach_applied.node == node && bb_attach_applied.peer == peer) bb_attach_reply_bytes = 0;
    for (auto &entry : bb_attach_pending)
        if (entry.profile.node == node && entry.profile.peer == peer) entry.profile.epoch = 0;
}

bool bb_attach_before_bearer(uint32_t now)
{
    // CommCenter may send several attach requests during file transfer.
    // Let those physical transactions finish before WDS can dial. The
    // grace interval caps delay for carriers that do not send a refresh.
    static uint32_t permitted_since;
    if (!permitted_since) permitted_since = now;
    for (const auto &entry : bb_attach_pending)
        if (entry.profile.epoch == bb_embedded.epoch && now - entry.started < kAttachRequestTimeoutMs)
            return false;
    if (bb_carrier_refresh_applied || now - permitted_since >= kCarrierStartupGraceMs) return true;
    return false;
}
}
