/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_NAS_PLMN_NAME_H
#define XIGUA_NAS_PLMN_NAME_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline uint16_t xigua_plmn_rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((unsigned)p[1] << 8));
}

static inline void xigua_plmn_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)(v >> 8);
}

static inline int xigua_plmn_parse_net_id(const uint8_t net[6], uint16_t *mcc_out,
                                          uint16_t *mnc_out, uint8_t *pcs_out)
{
    for (unsigned i = 0; i < 3u; ++i)
        if (net[i] < '0' || net[i] > '9') return 0;
    if (net[3] < '0' || net[3] > '9' || net[4] < '0' || net[4] > '9') return 0;
    const uint16_t mcc = (uint16_t)((net[0] - '0') * 100 +
                                    (net[1] - '0') * 10 +
                                    (net[2] - '0'));
    if (!mcc) return 0;
    uint16_t mnc = (uint16_t)((net[3] - '0') * 10 + (net[4] - '0'));
    uint8_t pcs = 0;
    if (net[5] != 0xffu) {
        if (net[5] < '0' || net[5] > '9') return 0;
        mnc = (uint16_t)(mnc * 10 + (net[5] - '0'));
        pcs = 1;
    }
    *mcc_out = mcc;
    *mnc_out = mnc;
    *pcs_out = pcs;
    return 1;
}

/* Extract serving PLMN (MCC/MNC) from QMI_NAS_GET_SYS_INFO (0x4d) response or
 * QMI_NAS_SYS_INFO_IND (0x4e) indication. Prefers NR5G over LTE when available. */
static inline int xigua_nas_extract_plmn(const uint8_t *sdu, unsigned bytes,
                                         uint16_t *mcc_out, uint16_t *mnc_out,
                                         uint8_t *pcs_out)
{
    if (!sdu || bytes < 7u || xigua_plmn_rd16(sdu + 5) != bytes - 7u) return 0;
    const unsigned msg = xigua_plmn_rd16(sdu + 3);
    if (msg != 0x4du && msg != 0x4eu) return 0;
    const unsigned nr_status_tlv = msg == 0x4du ? 0x4au : 0x4cu;
    const unsigned nr_info_tlv = msg == 0x4du ? 0x4bu : 0x4du;
    const uint8_t *nr_info = NULL, *lte_info = NULL;
    unsigned nr_info_len = 0, lte_info_len = 0;
    int nr_srv_seen = 0, nr_srv_ok = 0;
    int lte_srv_seen = 0, lte_srv_ok = 0;

    for (unsigned at = 7u; at + 3u <= bytes;) {
        const unsigned t = sdu[at], z = xigua_plmn_rd16(sdu + at + 1);
        at += 3u;
        if (z > bytes - at) return 0;
        const uint8_t *v = sdu + at;
        if (t == nr_status_tlv && z == 3u) {
            nr_srv_seen = 1;
            nr_srv_ok = v[0] == 2u;
        } else if (t == 0x14u && z == 3u) {
            lte_srv_seen = 1;
            lte_srv_ok = v[0] == 2u;
        } else if (t == nr_info_tlv && z >= 26u) {
            nr_info = v;
            nr_info_len = z;
        } else if (t == 0x19u && z >= 26u) {
            lte_info = v;
            lte_info_len = z;
        }
        at += z;
    }

    if (nr_info && nr_info_len >= 26u && nr_info[19] == 1u && (!nr_srv_seen || nr_srv_ok) &&
        xigua_plmn_parse_net_id(nr_info + 20, mcc_out, mnc_out, pcs_out))
        return 1;
    if (lte_info && lte_info_len >= 26u && lte_info[19] == 1u && (!lte_srv_seen || lte_srv_ok) &&
        xigua_plmn_parse_net_id(lte_info + 20, mcc_out, mnc_out, pcs_out))
        return 1;
    return 0;
}

/* Build 26-byte QMI_NAS_GET_PLMN_NAME_REQ (0x0044) matching stock CommCenter layout. */
static inline unsigned xigua_nas_build_plmn_name_req(uint16_t txn, uint16_t mcc,
                                                     uint16_t mnc, uint8_t pcs,
                                                     uint8_t *out, unsigned cap)
{
    if (!out || cap < 26u) return 0;
    out[0] = 0;
    xigua_plmn_wr16(out + 1, txn);
    xigua_plmn_wr16(out + 3, 0x0044u);
    xigua_plmn_wr16(out + 5, 19u);
    /* TLV 0x01: PLMN (uint16 mcc, uint16 mnc) */
    out[7] = 0x01u;
    xigua_plmn_wr16(out + 8, 4u);
    xigua_plmn_wr16(out + 10, mcc);
    xigua_plmn_wr16(out + 12, mnc);
    /* TLV 0x10: send_all_information = 1 */
    out[14] = 0x10u;
    xigua_plmn_wr16(out + 15, 1u);
    out[17] = 1u;
    /* TLV 0x11: mnc_includes_pcs_digit */
    out[18] = 0x11u;
    xigua_plmn_wr16(out + 19, 1u);
    out[21] = pcs ? 1u : 0u;
    /* TLV 0x12: suppress_sim_error = 1 */
    out[22] = 0x12u;
    xigua_plmn_wr16(out + 23, 1u);
    out[25] = 1u;
    return 26u;
}

typedef struct {
    uint8_t spn_enc, spn_len;
    uint8_t short_enc, short_ci, short_spare, short_len;
    uint8_t long_enc, long_ci, long_spare, long_len;
    const uint8_t *spn, *short_name, *long_name;
} XiguaNasPlmnNameParts;

static inline int xigua_nas_parse_plmn_name_tlv(const uint8_t *v, unsigned len,
                                                XiguaNasPlmnNameParts *parts)
{
    if (!v || !parts || len < 10u) return 0;
    memset(parts, 0, sizeof(*parts));
    unsigned at = 0;
    if (at + 2u > len) return 0;
    parts->spn_enc = v[at++];
    parts->spn_len = v[at++];
    if (at + parts->spn_len > len) return 0;
    parts->spn = parts->spn_len ? v + at : NULL;
    at += parts->spn_len;

    if (at + 4u > len) return 0;
    parts->short_enc = v[at++];
    parts->short_ci = v[at++];
    parts->short_spare = v[at++];
    parts->short_len = v[at++];
    if (at + parts->short_len > len) return 0;
    parts->short_name = parts->short_len ? v + at : NULL;
    at += parts->short_len;

    if (at + 4u > len) return 0;
    parts->long_enc = v[at++];
    parts->long_ci = v[at++];
    parts->long_spare = v[at++];
    parts->long_len = v[at++];
    if (at + parts->long_len > len) return 0;
    parts->long_name = parts->long_len ? v + at : NULL;
    return 1;
}

/* Synthesize QMI_NAS_OPERATOR_NAME_DATA_IND (0x0040) containing real modem-reported
 * TLV 0x10 (SPN) and TLV 0x14 (NITZ long/short names) from QMI_NAS_GET_PLMN_NAME_RESP (0x0044). */
static inline unsigned xigua_nas_build_opname_ind_from_plmn_resp(const uint8_t *resp,
                                                                 unsigned resp_bytes,
                                                                 uint8_t *out, unsigned cap,
                                                                 XiguaNasPlmnNameParts *parts_out)
{
    if (!resp || !out || resp_bytes < 7u || cap < 32u ||
        xigua_plmn_rd16(resp + 5) != resp_bytes - 7u)
        return 0;
    const uint8_t *plmn_v = NULL;
    unsigned plmn_len = 0;
    for (unsigned at = 7u; at + 3u <= resp_bytes;) {
        const unsigned t = resp[at], z = xigua_plmn_rd16(resp + at + 1);
        at += 3u;
        if (z > resp_bytes - at) return 0;
        if (t == 0x02u && z == 4u && (resp[at] || resp[at + 1] || resp[at + 2] || resp[at + 3]))
            return 0;
        if (t == 0x10u || (t == 0x01u && !plmn_v)) {
            plmn_v = resp + at;
            plmn_len = z;
        }
        at += z;
    }
    XiguaNasPlmnNameParts p;
    memset(&p, 0, sizeof(p));
    if (!plmn_v || !xigua_nas_parse_plmn_name_tlv(plmn_v, plmn_len, &p)) return 0;
    if (parts_out) *parts_out = p;

    unsigned used = 7u;
    if (p.spn_len > 0) {
        const unsigned sz = 2u + p.spn_len;
        if (used + 3u + sz > cap) return 0;
        out[used] = 0x10u;
        xigua_plmn_wr16(out + used + 1, (uint16_t)sz);
        out[used + 3] = 0u; /* display_condition = 0 (display SPN on home PLMN) */
        out[used + 4] = p.spn_len;
        memcpy(out + used + 5, p.spn, p.spn_len);
        used += 3u + sz;
    }
    if ((p.long_len > 0 || p.short_len > 0) &&
        (!p.long_len || p.long_enc <= 1u) && (!p.short_len || p.short_enc <= 1u)) {
        const uint8_t enc = p.long_len ? p.long_enc : p.short_enc;
        const uint8_t use_short_len = (p.short_len > 0 && (!p.long_len || p.short_enc == enc))
            ? p.short_len : 0u;
        const unsigned sz = 6u + p.long_len + use_short_len;
        if (used + 3u + sz > cap) return 0;
        out[used] = 0x14u; /* TLV 0x14: NITZ Information (long_name + short_name) */
        xigua_plmn_wr16(out + used + 1, (uint16_t)sz);
        unsigned k = used + 3u;
        out[k++] = enc;
        out[k++] = p.short_ci;
        out[k++] = p.long_spare;
        out[k++] = p.short_spare;
        out[k++] = p.long_len;
        if (p.long_len) {
            memcpy(out + k, p.long_name, p.long_len);
            k += p.long_len;
        }
        out[k++] = use_short_len;
        if (use_short_len) {
            memcpy(out + k, p.short_name, use_short_len);
            k += use_short_len;
        }
        used = k;
    }
    if (used == 7u) return 0;
    out[0] = 4u; /* QMI Indication */
    xigua_plmn_wr16(out + 1, 1u);
    xigua_plmn_wr16(out + 3, 0x0040u); /* QMI_NAS_OPERATOR_NAME_DATA_IND */
    xigua_plmn_wr16(out + 5, (uint16_t)(used - 7u));
    return used;
}

#ifdef __cplusplus
}
#endif

#endif
