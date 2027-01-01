/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure policy and QMI UIM 0x0038 (CHANGE_PROVISIONING_SESSION) codec helpers. */
#ifndef MARBLE_REINSERT_POLICY_H
#define MARBLE_REINSERT_POLICY_H

#include <stdint.h>
#include <string.h>
#include "MarbleRadioStatus.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MR_UIM_CHANGE_PROVISIONING  0x38u
#define MR_SETTLE_MS                2500u
#define MR_REINSERT_WINDOW_MS       30000u
#define MR_REPLY_TIMEOUT_MS         4000u
#define MR_REQ_HEADER_LEN           17u
#define MR_REQ_MAX_LEN              49u

/* 0=unknown/not applicable, 2=enabled_verified, 3=disabled.
 * Reject 1=enabled_not_verified (PIN required), 4=blocked (PUK), 5=permanently_blocked. */
static inline int mr_pin_safe(unsigned pin)
{
    return pin == 0u || pin == 2u || pin == 3u;
}

/* Per QMI UIM v01, CHANGE_PROVISIONING_SESSION (0x0038) is independent of RF operating
 * mode and may be issued in DMS ONLINE (0) or OFFLINE (3) when there is no explicit
 * offline reason or hardware restriction. Refuse LPM (1), shutdown/persistent LPM (5),
 * missing/errored DMS status, or any explicit offline/hw-restriction flag. */
static inline int mr_dms_allows_provisioning(const volatile int32_t dms[8])
{
    if (!dms || dms[1] <= 0 || dms[2]) return 0;
    if (dms[3] == 0) return dms[5] <= 0;
    if (dms[3] == 3) return (dms[4] == -1 || !dms[4]) && (dms[5] == -1 || !dms[5]);
    return 0;
}

/* Eligible for one bounded 0x0038 attempt:
 * - Never when already healthy or already attempted in this slot lifecycle.
 * - Hot-swap reinsert (removed != 0): must remain within the 30 s window.
 * - Cold boot (healthy == 0 && removed == 0 && attempted == 0): one bounded attempt. */
static inline int mr_slot_eligible(int healthy, int removed, int attempted,
                                   uint32_t now, uint32_t until)
{
    if (healthy || attempted) return 0;
    if (removed) return until != 0u && (int32_t)(now - until) < 0;
    return 1;
}

/* Encode QMI UIM CHANGE_PROVISIONING_SESSION (0x0038) request to activate GW session
 * (session_type 0 = primary GW for slot_index 0, 2 = secondary GW for slot_index 1).
 * Returns encoded frame length (17 + aid_len), or 0 on invalid arguments. */
static inline unsigned mr_encode_change_provisioning(uint16_t txn, unsigned slot_index,
                                                     const uint8_t *aid, uint8_t aid_len,
                                                     uint8_t out[MR_REQ_MAX_LEN])
{
    if (slot_index > 1u || !aid || aid_len < 5u || aid_len > 32u || !out) return 0u;
    const uint8_t header[MR_REQ_HEADER_LEN] = {
        0u, (uint8_t)txn, (uint8_t)(txn >> 8),
        (uint8_t)MR_UIM_CHANGE_PROVISIONING, 0u,
        (uint8_t)(10u + aid_len), 0u,
        0x01u, 0x02u, 0x00u, (uint8_t)(2u * slot_index), 0x01u,
        0x10u, (uint8_t)(2u + aid_len), 0x00u, (uint8_t)(slot_index + 1u), aid_len
    };
    memcpy(out, header, sizeof(header));
    memcpy(out + sizeof(header), aid, aid_len);
    return MR_REQ_HEADER_LEN + aid_len;
}

/* Decode QMI UIM CHANGE_PROVISIONING_SESSION (0x0038) response.
 * Returns -2 if unmatched (wrong type/txn/msg), -1 if malformed, 0 on success,
 * or positive QMI error code from TLV 0x02. Allows optional trailing TLVs. */
static inline int mr_decode_change_provisioning_reply(uint16_t expected_txn,
                                                      const uint8_t *p, unsigned n)
{
    if (!p || n < 7u || p[0] != 2u || marble_radio_u16(p + 1) != expected_txn ||
        marble_radio_u16(p + 3) != MR_UIM_CHANGE_PROVISIONING) {
        return -2;
    }
    if (marble_radio_u16(p + 5) != n - 7u) return -1;
    int rc = -1;
    for (unsigned at = 7u; at < n;) {
        if (n - at < 3u) return -1;
        const unsigned tag = p[at];
        const unsigned len = marble_radio_u16(p + at + 1);
        at += 3u;
        if (len > n - at) return -1;
        if (tag == 2u) {
            if (rc != -1 || len != 4u || marble_radio_u16(p + at) > 1u ||
                !!marble_radio_u16(p + at) != !!marble_radio_u16(p + at + 2)) {
                return -1;
            }
            rc = (int)marble_radio_u16(p + at + 2);
        }
        at += len;
    }
    return rc;
}

#ifdef __cplusplus
}
#endif

#endif /* MARBLE_REINSERT_POLICY_H */
