/* SPDX-License-Identifier: BSD-2-Clause-Patent */
namespace {
// 24A446 Mav30QMIAttachApnCommandDriver uses SetAttachProfileInfo3GPP.
#ifndef QCOM_WDS_SET_ATTACH_PROFILE_DEFINED
#define QCOM_WDS_SET_ATTACH_PROFILE_DEFINED 1
constexpr uint16_t kWdsSetAttachProfile = 0x00c8;
#endif
constexpr unsigned kAttachTlvBytes = 256;
constexpr unsigned kAttachReplyBytes = 64;

struct AttachProfile {
    uint64_t epoch;
    uint32_t node, peer;
    uint8_t digest[32];
};

struct AttachPending {
    AttachProfile profile;
    uint32_t local, started, generation;
    uint16_t transaction;
    bool overlapped;
};

AttachPending bb_attach_pending[8];
AttachProfile bb_attach_applied;
unsigned bb_attach_reply_bytes;
uint8_t bb_attach_reply[kAttachReplyBytes];
uint64_t bb_attach_permitted_epoch;
uint32_t bb_attach_permitted_since;
constexpr uint32_t kAttachRequestTimeoutMs = 3000;
constexpr uint32_t kCarrierStartupGraceMs = 5000;

inline uint32_t bb_sha256_rotr(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

void bb_sha256_compress(uint32_t h[8], const uint8_t block[64])
{
    static constexpr uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    uint32_t w[64];
    for (unsigned i = 0; i < 16u; ++i) {
        w[i] = (uint32_t(block[i * 4u]) << 24) | (uint32_t(block[i * 4u + 1u]) << 16) |
               (uint32_t(block[i * 4u + 2u]) << 8) | uint32_t(block[i * 4u + 3u]);
    }
    for (unsigned i = 16u; i < 64u; ++i) {
        const uint32_t s0 = bb_sha256_rotr(w[i - 15u], 7u) ^ bb_sha256_rotr(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        const uint32_t s1 = bb_sha256_rotr(w[i - 2u], 17u) ^ bb_sha256_rotr(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (unsigned i = 0; i < 64u; ++i) {
        const uint32_t S1 = bb_sha256_rotr(e, 6u) ^ bb_sha256_rotr(e, 11u) ^ bb_sha256_rotr(e, 25u);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
        const uint32_t S0 = bb_sha256_rotr(a, 2u) ^ bb_sha256_rotr(a, 13u) ^ bb_sha256_rotr(a, 22u);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

// FIPS 180-4 SHA-256 over the attach TLV bytes (zero-PII digest, integer-only).
void bb_carrier_sha256(const uint8_t *data, unsigned bytes, uint8_t out[32])
{
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    unsigned pos = 0;
    while (bytes - pos >= 64u) {
        bb_sha256_compress(h, data + pos);
        pos += 64u;
    }
    uint8_t tail[64];
    memset(tail, 0, sizeof tail);
    const unsigned rem = bytes - pos;
    if (rem) memcpy(tail, data + pos, rem);
    tail[rem] = 0x80u;
    if (rem >= 56u) {
        bb_sha256_compress(h, tail);
        memset(tail, 0, sizeof tail);
    }
    const uint64_t bitlen = uint64_t(bytes) * 8ull;
    for (unsigned i = 0; i < 8u; ++i)
        tail[56u + i] = uint8_t(bitlen >> (56u - i * 8u));
    bb_sha256_compress(h, tail);
    for (unsigned i = 0; i < 8u; ++i) {
        out[i * 4u + 0u] = uint8_t(h[i] >> 24);
        out[i * 4u + 1u] = uint8_t(h[i] >> 16);
        out[i * 4u + 2u] = uint8_t(h[i] >> 8);
        out[i * 4u + 3u] = uint8_t(h[i]);
    }
}

uint64_t bb_attach_epoch()
{
    return bb_embedded.epoch ? bb_embedded.epoch : bb_native_control.epoch;
}

bool bb_attach_client_alive(uint32_t local, uint32_t generation)
{
    if (local < CBQ_PORT_BASE) return false;
    const unsigned slot = local - CBQ_PORT_BASE;
    return slot < CBQ_MAX_CLIENTS && bb_qmux.client[slot].used != 0 &&
        bb_qmux.generation[slot] == generation && bb_qmux.client[slot].service == CBD_SVC_WDS;
}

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
    const uint64_t epoch = bb_attach_epoch();
    const uint32_t now = bb_now_ms();
    const uint16_t transaction = cbd_rd16(sdu + 1);
    AttachPending *pending = nullptr;
    bool overlapped = false;
    bool duplicate = false;
    for (auto &entry : bb_attach_pending) {
        if (entry.profile.epoch && (entry.profile.epoch != epoch ||
            !bb_attach_client_alive(entry.local, entry.generation) ||
            now - entry.started >= kAttachRequestTimeoutMs)) entry.profile.epoch = 0;
        if (entry.profile.epoch) {
            entry.overlapped = overlapped = true;
            duplicate |= entry.local == r.local_port && entry.transaction == transaction;
        } else if (!pending) {
            pending = &entry;
        }
    }
    const unsigned bytes = r.len - CBQ_SDU_HDR;
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    if (!pending || !epoch || duplicate || slot >= CBQ_MAX_CLIENTS) return;
    *pending = {{epoch, r.node, r.port, {}}, r.local_port, now, bb_qmux.generation[slot], transaction,
                overlapped || !bytes || bytes > kAttachTlvBytes};
    if (pending->overlapped) return;
    bb_carrier_sha256(sdu + CBQ_SDU_HDR, bytes, pending->profile.digest);
}

void bb_attach_observe(const cbq_result &r, uint32_t peer, const uint8_t *sdu, unsigned bytes)
{
    if (r.service != CBD_SVC_WDS || !bb_attach_message(sdu, bytes, CBQ_QMI_RESPONSE)) return;
    AttachProfile profile = {};
    const uint64_t epoch = bb_attach_epoch();
    const uint32_t now = bb_now_ms();
    for (auto &entry : bb_attach_pending) {
        if (!entry.profile.epoch) continue;
        if (entry.profile.epoch != epoch || !bb_attach_client_alive(entry.local, entry.generation) ||
            now - entry.started >= kAttachRequestTimeoutMs) {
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
    uint32_t result_bytes = 0;
    const uint8_t *result = cbd_find(sdu, bytes, 0x02, &result_bytes);
    if (!result || result_bytes != 4 || cbd_rd32(result)) return;
    bb_attach_applied = profile;
    memcpy(bb_attach_reply, sdu, bytes);
    bb_attach_reply_bytes = bytes;
}

bool bb_attach_answer(const cbq_result &r, const uint8_t *sdu)
{
    const uint64_t epoch = bb_attach_epoch();
    if (r.service != CBD_SVC_WDS || !bb_embedded.session.epoch || !bb_attach_reply_bytes ||
        bb_embedded.session.epoch != epoch || bb_native_control.epoch != epoch ||
        !bb_embedded.admitted || bb_embedded.closed || bb_embedded.closing ||
        !xigua_baseband_control_context_ready(bb_native_control, bb_now_ms64()) ||
        bb_attach_applied.epoch != epoch || bb_attach_applied.node != r.node ||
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
    const uint64_t epoch = bb_attach_epoch();
    if (!epoch) return false;
    if (bb_attach_permitted_epoch != epoch) {
        bb_attach_permitted_epoch = epoch;
        bb_attach_permitted_since = now;
    }
    for (const auto &entry : bb_attach_pending)
        if (entry.profile.epoch == epoch && bb_attach_client_alive(entry.local, entry.generation) &&
            now - entry.started < kAttachRequestTimeoutMs)
            return false;
    if ((bb_attach_reply_bytes && bb_attach_applied.epoch == epoch) || native_xigua_refresh[5] ||
        now - bb_attach_permitted_since >= kCarrierStartupGraceMs) return true;
    return false;
}
}
