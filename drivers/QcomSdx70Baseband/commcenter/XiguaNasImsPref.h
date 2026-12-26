/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Apple AP-IMS QMI NAS preference/VoNR state helpers.
 * Wire facts verified against iOS 27 libCommCenterMCommandDrivers.dylib:
 *  - NAS 0x0003 (IndicationRegister) TLV 0x25 (u8): subscribe to 0x0074
 *  - NAS 0x0073 (GetImsPreferenceInfo) response TLV 0x10 (9B): IpPrefInfo
 *  - NAS 0x0074 (ImsPreferenceInfo::Indication) TLV 0x01 (9B): IpPrefInfo
 *    IpPrefInfo = { uint8_t radio_interface (0x08=LTE, 0x0c=NR5G), uint64_t ims_mask_le }
 *    ims_mask_le: 0=None, 1=Voice, 2=Sms, 3=Voice+Sms
 *  - NAS 0x010b (updateVoNRState) request TLV 0x01 (u32 <= 1)
 *  - NAS 0x004d/0x004e VoPS TLVs:
 *    LTE status 0x14 (byte 0 == 2 full service), LTE VoPS 0x21 (byte 0 != 0)
 *    NR5G status 0x4a(4d)/0x4c(4e) (byte 0 == 2 full service), NR5G VoPS 0x58(4d)/0x5a(4e) (byte 0 != 0)
 * Never invents IMS preference when out of service or VoPS is absent/false. */
#ifndef XIGUA_NAS_IMS_PREF_H
#define XIGUA_NAS_IMS_PREF_H

#include <stdint.h>
#include <string.h>
#include "coachz_bb_data.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    XIGUA_NAS_UPDATE_IMS_STATUS  = 0x0072u,
    XIGUA_NAS_GET_IMS_PREF       = 0x0073u,
    XIGUA_NAS_IMS_PREF_IND       = 0x0074u,
    XIGUA_NAS_IMS_SUB_CHANGE     = 0x0087u,
    XIGUA_NAS_IMS_CALL_STATE     = 0x00a1u,
    XIGUA_NAS_UAC_CALL_IND       = 0x00e4u,
    XIGUA_NAS_SET_IMS_PROC_TYPE  = 0x00e6u,
    XIGUA_NAS_UPDATE_VONR        = 0x010bu,
    XIGUA_NAS_START_IMS_REG_UAC  = 0x1007u,
    XIGUA_NAS_STOP_IMS_REG_UAC   = 0x1008u,

    XIGUA_NAS_CALL_STATUS_START  = 0u,
    XIGUA_NAS_TLV_UAC_STATUS     = 0x11u,
    XIGUA_NAS_UAC_STATUS_ALLOWED = 1u,
    XIGUA_NAS_UAC_STATUS_BARRED  = 2u,

    XIGUA_NAS_REG_IMS_PREF_TLV   = 0x25u,
    XIGUA_NAS_IMS_PREF_RESP_TLV  = 0x10u,
    XIGUA_NAS_IMS_PREF_IND_TLV   = 0x01u,

    XIGUA_NAS_RAT_NONE           = 0x00u,
    XIGUA_NAS_RAT_LTE            = 0x08u,
    XIGUA_NAS_RAT_NR5G           = 0x0cu,

    XIGUA_IMS_MASK_NONE          = 0u,
    XIGUA_IMS_MASK_VOICE         = 1u,
    XIGUA_IMS_MASK_SMS           = 2u,
    XIGUA_IMS_MASK_VOICE_SMS     = 3u,

    XIGUA_NAS_TLV_LTE_STATUS          = 0x14u,
    XIGUA_NAS_TLV_LTE_VOPS            = 0x21u,
    XIGUA_NAS_TLV_LTE_AGENT_RESP      = 0x29u,
    XIGUA_NAS_TLV_LTE_AGENT_IND       = 0x2au,
    XIGUA_NAS_TLV_NR_STATUS_RESP      = 0x4au,
    XIGUA_NAS_TLV_NR_STATUS_IND       = 0x4cu,
    XIGUA_NAS_TLV_NR_VOPS_RESP        = 0x58u,
    XIGUA_NAS_TLV_NR_VOPS_3GPP_RESP   = 0x59u,
    XIGUA_NAS_TLV_NR_VOPS_IND         = 0x5au,
    XIGUA_NAS_TLV_NR_VOPS_3GPP_IND    = 0x5bu,

    XIGUA_NAS_SET_SYS_SEL_PREF        = 0x0033u,
    XIGUA_NAS_GET_SYS_SEL_PREF        = 0x0034u,
    XIGUA_NAS_TLV_CHANGE_DURATION     = 0x17u,
    XIGUA_NAS_TLV_USAGE_PREF_SET      = 0x21u,
    XIGUA_NAS_CHANGE_POWER_CYCLE      = 0x00u,
    XIGUA_NAS_USAGE_DATA_CENTRIC      = 0x02u,
};

struct XiguaNasImsPrefState {
    uint8_t valid;
    uint8_t radio_if;
    uint8_t nr_service;
    uint8_t nr_vops;
    uint8_t lte_service;
    uint8_t lte_vops;
    uint64_t mask;
};

static inline int xigua_nas_ims_pref_observe_sysinfo(struct XiguaNasImsPrefState *st,
                                                     const uint8_t *sdu, uint32_t bytes)
{
    if (!st || !sdu || !cbd_sdu_ok(sdu, bytes)) return 0;
    const uint16_t msg = cbd_rd16(sdu + 3);
    const uint8_t type = sdu[0];
    uint8_t nr_st_tlv = 0, nr_vops_tlv = 0, nr_vops3gpp_tlv = 0, lte_agent_tlv = 0;
    if (type == 2u && msg == 0x004du) {
        if (cbd_error(sdu, bytes)) return 0;
        nr_st_tlv = XIGUA_NAS_TLV_NR_STATUS_RESP;
        nr_vops_tlv = XIGUA_NAS_TLV_NR_VOPS_RESP;
        nr_vops3gpp_tlv = XIGUA_NAS_TLV_NR_VOPS_3GPP_RESP;
        lte_agent_tlv = XIGUA_NAS_TLV_LTE_AGENT_RESP;
    } else if (type == 4u && msg == 0x004eu) {
        nr_st_tlv = XIGUA_NAS_TLV_NR_STATUS_IND;
        nr_vops_tlv = XIGUA_NAS_TLV_NR_VOPS_IND;
        nr_vops3gpp_tlv = XIGUA_NAS_TLV_NR_VOPS_3GPP_IND;
        lte_agent_tlv = XIGUA_NAS_TLV_LTE_AGENT_IND;
    } else {
        return 0;
    }

    int saw_any = 0;
    uint32_t len = 0;
    const uint8_t *v = cbd_find(sdu, bytes, nr_st_tlv, &len);
    if (v && len >= 1u) {
        saw_any = 1;
        st->nr_service = (v[0] == 2u) ? 1u : 0u;
        if (!st->nr_service) st->nr_vops = 0u;
    }
    const uint8_t *v_nr_ims = cbd_find(sdu, bytes, nr_vops_tlv, &len);
    const int have_nr_ims = (v_nr_ims && len >= 1u) ? 1 : 0;
    uint32_t len3 = 0;
    const uint8_t *v_nr_3gpp = cbd_find(sdu, bytes, nr_vops3gpp_tlv, &len3);
    const int have_nr_3gpp = (v_nr_3gpp && len3 >= 1u) ? 1 : 0;
    if (have_nr_ims || have_nr_3gpp) {
        saw_any = 1;
        st->nr_vops = ((have_nr_ims && v_nr_ims[0] == 1u) ||
                       (have_nr_3gpp && v_nr_3gpp[0] != 0u)) ? 1u : 0u;
    }
    v = cbd_find(sdu, bytes, XIGUA_NAS_TLV_LTE_STATUS, &len);
    if (v && len >= 1u) {
        saw_any = 1;
        st->lte_service = (v[0] == 2u) ? 1u : 0u;
        if (!st->lte_service) st->lte_vops = 0u;
    }
    const uint8_t *v_lte_vops = cbd_find(sdu, bytes, XIGUA_NAS_TLV_LTE_VOPS, &len);
    const int have_lte_vops = (v_lte_vops && len >= 1u) ? 1 : 0;
    uint32_t len_ag = 0;
    const uint8_t *v_lte_ag = cbd_find(sdu, bytes, lte_agent_tlv, &len_ag);
    const int have_lte_ag = (v_lte_ag && len_ag >= 1u) ? 1 : 0;
    if (have_lte_vops || have_lte_ag) {
        saw_any = 1;
        st->lte_vops = ((have_lte_vops && v_lte_vops[0] != 0u) ||
                        (have_lte_ag && v_lte_ag[0] != 0u)) ? 1u : 0u;
    }
    if (!saw_any) return 0;

    uint8_t next_rat = XIGUA_NAS_RAT_NONE;
    uint64_t next_mask = XIGUA_IMS_MASK_NONE;
    if (st->nr_service && st->nr_vops) {
        next_rat = XIGUA_NAS_RAT_NR5G;
        next_mask = XIGUA_IMS_MASK_VOICE_SMS;
    } else if (st->lte_service && st->lte_vops) {
        next_rat = XIGUA_NAS_RAT_LTE;
        next_mask = XIGUA_IMS_MASK_VOICE_SMS;
    } else if (st->nr_service) {
        next_rat = XIGUA_NAS_RAT_NR5G;
        next_mask = XIGUA_IMS_MASK_NONE;
    } else if (st->lte_service) {
        next_rat = XIGUA_NAS_RAT_LTE;
        next_mask = XIGUA_IMS_MASK_NONE;
    }

    const int changed = !st->valid || st->radio_if != next_rat || st->mask != next_mask;
    st->valid = 1u;
    st->radio_if = next_rat;
    st->mask = next_mask;
    return changed;
}

static inline uint32_t xigua_nas_ims_pref_encode_tlv(uint8_t tlv_type, uint8_t radio_if,
                                                     uint64_t mask, uint8_t *out, uint32_t cap)
{
    uint8_t val[9];
    val[0] = radio_if;
    for (unsigned i = 0; i < 8u; ++i)
        val[1u + i] = (uint8_t)((mask >> (8u * i)) & 0xffu);
    return cbd_tlv(out, cap, tlv_type, val, sizeof(val));
}

static inline uint32_t xigua_nas_ims_pref_build_ind(uint8_t radio_if, uint64_t mask,
                                                    uint8_t *sdu, uint32_t cap)
{
    if (!sdu || cap < 7u + 12u) return 0;
    sdu[0] = 4u; /* QMI indication */
    cbd_wr16(sdu + 1, 0u);
    cbd_wr16(sdu + 3, XIGUA_NAS_IMS_PREF_IND);
    const uint32_t n = xigua_nas_ims_pref_encode_tlv(XIGUA_NAS_IMS_PREF_IND_TLV, radio_if, mask,
                                                     sdu + 7u, cap - 7u);
    if (!n) return 0;
    cbd_wr16(sdu + 5, n);
    return 7u + n;
}

static inline int xigua_nas_ims_pref_promote_nr_vops(uint8_t *sdu, uint32_t bytes)
{
    if (!sdu || !cbd_sdu_ok(sdu, bytes)) return 0;
    const uint16_t msg = cbd_rd16(sdu + 3);
    const uint8_t type = sdu[0];
    uint8_t nr_st_tlv = 0, nr_vops_tlv = 0, nr_vops3gpp_tlv = 0;
    if (type == 2u && msg == 0x004du) {
        if (cbd_error(sdu, bytes)) return 0;
        nr_st_tlv = XIGUA_NAS_TLV_NR_STATUS_RESP;
        nr_vops_tlv = XIGUA_NAS_TLV_NR_VOPS_RESP;
        nr_vops3gpp_tlv = XIGUA_NAS_TLV_NR_VOPS_3GPP_RESP;
    } else if (type == 4u && msg == 0x004eu) {
        nr_st_tlv = XIGUA_NAS_TLV_NR_STATUS_IND;
        nr_vops_tlv = XIGUA_NAS_TLV_NR_VOPS_IND;
        nr_vops3gpp_tlv = XIGUA_NAS_TLV_NR_VOPS_3GPP_IND;
    } else {
        return 0;
    }
    int nr_full = 0, vops3gpp = 0;
    uint8_t *nr_vops_val = NULL;
    for (uint32_t at = 7u; at + 3u <= bytes;) {
        const uint8_t t = sdu[at];
        const uint32_t z = cbd_rd16(sdu + at + 1u);
        at += 3u;
        if (z > bytes - at) return 0;
        if (t == nr_st_tlv && z >= 1u && sdu[at] == 2u) nr_full = 1;
        else if (t == nr_vops3gpp_tlv && z >= 1u && sdu[at] != 0u) vops3gpp = 1;
        else if (t == nr_vops_tlv && z >= 1u) nr_vops_val = sdu + at;
        at += z;
    }
    if (!nr_full || !vops3gpp || !nr_vops_val || *nr_vops_val != 0u) return 0;
    *nr_vops_val = 1u;
    return 1;
}

static inline uint32_t xigua_nas_build_syspref_get(uint16_t txn, uint8_t *sdu, uint32_t cap)
{
    if (!sdu || cap < 7u) return 0;
    sdu[0] = 0u;
    cbd_wr16(sdu + 1u, txn);
    cbd_wr16(sdu + 3u, XIGUA_NAS_GET_SYS_SEL_PREF);
    cbd_wr16(sdu + 5u, 0u);
    return 7u;
}

static inline uint32_t xigua_nas_build_syspref_data_centric(uint16_t txn, uint8_t *sdu, uint32_t cap)
{
    /* Volatile RAM-only Set System Selection Preference (0x0033):
     *   TLV 0x17 (Change Duration, u8) = 0x00 (POWER_CYCLE, never writes NV)
     *   TLV 0x21 (Usage Preference, u32 LE) = 0x02 (DATA_CENTRIC) */
    if (!sdu || cap < 7u + 4u + 7u) return 0;
    sdu[0] = 0u;
    cbd_wr16(sdu + 1, txn);
    cbd_wr16(sdu + 3, XIGUA_NAS_SET_SYS_SEL_PREF);
    uint32_t used = 7u;
    const uint8_t dur = XIGUA_NAS_CHANGE_POWER_CYCLE;
    const uint32_t n1 = cbd_tlv(sdu + used, cap - used, XIGUA_NAS_TLV_CHANGE_DURATION, &dur, 1u);
    if (!n1) return 0;
    used += n1;
    uint8_t usage[4];
    cbd_wr32(usage, XIGUA_NAS_USAGE_DATA_CENTRIC);
    const uint32_t n2 = cbd_tlv(sdu + used, cap - used, XIGUA_NAS_TLV_USAGE_PREF_SET, usage, 4u);
    if (!n2) return 0;
    used += n2;
    cbd_wr16(sdu + 5, used - 7u);
    return used;
}

static inline int xigua_nas_vonr_request_valid(const uint8_t *sdu, uint32_t bytes, uint32_t *out_state)
{
    if (!sdu || !cbd_sdu_ok(sdu, bytes) || sdu[0] != 0u ||
        cbd_rd16(sdu + 3) != XIGUA_NAS_UPDATE_VONR)
        return 0;
    uint32_t len = 0;
    const uint8_t *v = cbd_find(sdu, bytes, 0x01u, &len);
    if (!v || len != 4u) return 0;
    const uint32_t val = cbd_rd32(v);
    if (val > 1u) return 0;
    if (out_state) *out_state = val;
    return 1;
}

/* Host-bound UIM 0x2f/0x32 helper: on modern 5G-only iOS (no CDMA 1x), strip
 * RUIM/CSIM (app_type 3/4) apps and clear 1x provisioning indices ONLY on slots
 * that already have a READY GW/USIM (app_type 2, app_state 7) app, re-indexing
 * GW indices for kept apps. Prevents CommCenter from either stalling on an
 * unbound CSIM (1x=kUnknown) or classifying China Telecom USIM+CSIM as CDMA-core
 * (Phone number location=kLocationUnknown). Returns new SDU length, or 0 if unchanged. */
static inline uint32_t xigua_uim_strip_csim_tlv(const uint8_t *p, uint32_t z, int is_ext,
                                                uint8_t *out, uint32_t cap, int *stripped_out)
{
    uint32_t pos = 0u;
    uint32_t gw_cnt = 0u, c1x_cnt = 0u;
    uint16_t gw[5] = {0xffffu, 0xffffu, 0xffffu, 0xffffu, 0xffffu};
    uint16_t c1x[5] = {0xffffu, 0xffffu, 0xffffu, 0xffffu, 0xffffu};
    if (is_ext) {
        if (z < 3u) return 0u;
        gw_cnt = p[pos++];
        if (gw_cnt > 5u || z - pos < 2u * gw_cnt + 2u) return 0u;
        for (uint32_t i = 0u; i < gw_cnt; ++i, pos += 2u) gw[i] = cbd_rd16(p + pos);
        c1x_cnt = p[pos++];
        if (c1x_cnt > 5u || z - pos < 2u * c1x_cnt + 1u) return 0u;
        for (uint32_t i = 0u; i < c1x_cnt; ++i, pos += 2u) c1x[i] = cbd_rd16(p + pos);
    } else {
        if (z < 9u) return 0u;
        gw_cnt = 2u; c1x_cnt = 2u;
        gw[0] = cbd_rd16(p + 0u); c1x[0] = cbd_rd16(p + 2u);
        gw[1] = cbd_rd16(p + 4u); c1x[1] = cbd_rd16(p + 6u);
        pos = 8u;
    }
    const uint32_t num_slots = p[pos++];
    if (!num_slots || num_slots > 5u) return 0u;

    /* Pass 1: validate slots/apps and decide which slots have READY USIM + RUIM/CSIM. */
    uint32_t slot_off[5] = {0};
    uint8_t strip_slot[5] = {0};
    uint8_t new_idx[5][20];
    uint8_t new_apps[5] = {0};
    int any_strip = 0;
    uint32_t scan = pos;
    for (uint32_t s = 0u; s < num_slots; ++s) {
        if (z - scan < 6u) return 0u;
        slot_off[s] = scan;
        const uint8_t card_state = p[scan];
        const uint32_t apps = p[scan + 5u];
        scan += 6u;
        if (apps > 20u) return 0u;
        int has_ready_usim = 0, has_1x_app = 0;
        for (uint32_t a = 0u; a < apps; ++a) {
            if (z - scan < 14u) return 0u;
            const uint8_t app_type = p[scan];
            const uint8_t app_state = p[scan + 1u];
            const uint32_t aid_len = p[scan + 6u];
            if (aid_len > 32u || z - scan < 14u + aid_len) return 0u;
            if (card_state == 1u && app_type == 2u && app_state == 7u) {
                for (uint32_t k = 0u; k < gw_cnt; ++k) {
                    if (gw[k] == ((s << 8u) | a)) has_ready_usim = 1;
                }
            }
            if (card_state == 1u && (app_type == 3u || app_type == 4u)) has_1x_app = 1;
            scan += 14u + aid_len;
        }
        if (has_ready_usim && has_1x_app) {
            strip_slot[s] = 1u;
            any_strip = 1;
        }
    }
    const uint32_t tail_off = scan;
    if (!any_strip) return 0u;

    /* Pass 2: build per-slot app index remap and compute new app counts. */
    int stripped = 0;
    for (uint32_t s = 0u; s < num_slots; ++s) {
        uint32_t at = slot_off[s];
        const uint32_t apps = p[at + 5u];
        at += 6u;
        uint8_t kept = 0u;
        for (uint32_t a = 0u; a < apps; ++a) {
            const uint8_t app_type = p[at];
            const uint32_t aid_len = p[at + 6u];
            if (strip_slot[s] && (app_type == 3u || app_type == 4u)) {
                new_idx[s][a] = 0xffu;
                ++stripped;
            } else {
                new_idx[s][a] = kept++;
            }
            at += 14u + aid_len;
        }
        new_apps[s] = kept;
    }
    for (uint32_t k = 0u; k < gw_cnt; ++k) {
        if (gw[k] == 0xffffu) continue;
        const uint32_t s = gw[k] >> 8u, a = gw[k] & 0xffu;
        if (s < num_slots && a < 20u && strip_slot[s])
            gw[k] = new_idx[s][a] == 0xffu ? 0xffffu : (uint16_t)((s << 8u) | new_idx[s][a]);
    }
    for (uint32_t k = 0u; k < c1x_cnt; ++k) {
        if (c1x[k] == 0xffffu) continue;
        const uint32_t s = c1x[k] >> 8u;
        if (s < num_slots && strip_slot[s]) c1x[k] = 0xffffu;
    }

    /* Pass 3: serialize updated TLV value into out[]. */
    if (cap < z) return 0u;
    uint32_t w = 0u;
    if (is_ext) {
        out[w++] = (uint8_t)gw_cnt;
        for (uint32_t i = 0u; i < gw_cnt; ++i, w += 2u) cbd_wr16(out + w, gw[i]);
        out[w++] = (uint8_t)c1x_cnt;
        for (uint32_t i = 0u; i < c1x_cnt; ++i, w += 2u) cbd_wr16(out + w, c1x[i]);
    } else {
        cbd_wr16(out + 0u, gw[0]); cbd_wr16(out + 2u, c1x[0]);
        cbd_wr16(out + 4u, gw[1]); cbd_wr16(out + 6u, c1x[1]);
        w = 8u;
    }
    out[w++] = (uint8_t)num_slots;
    for (uint32_t s = 0u; s < num_slots; ++s) {
        uint32_t at = slot_off[s];
        memcpy(out + w, p + at, 5u);
        out[w + 5u] = new_apps[s];
        const uint32_t apps = p[at + 5u];
        w += 6u; at += 6u;
        for (uint32_t a = 0u; a < apps; ++a) {
            const uint32_t alen = 14u + p[at + 6u];
            if (new_idx[s][a] != 0xffu) {
                memcpy(out + w, p + at, alen);
                w += alen;
            }
            at += alen;
        }
    }
    if (tail_off < z) {
        const uint32_t rem = z - tail_off;
        if (w + rem > cap) return 0u;
        memcpy(out + w, p + tail_off, rem);
        w += rem;
    }
    if (stripped_out) *stripped_out += stripped;
    return w;
}

static inline uint32_t xigua_uim_strip_csim_when_usim_ready(uint32_t service, const uint8_t *sdu, uint32_t bytes,
                                                            uint8_t *out, uint32_t cap, int *stripped_out)
{
    if (stripped_out) *stripped_out = 0;
    if (service != 0x0bu || !sdu || !out || bytes < 7u || cap < bytes || !cbd_sdu_ok(sdu, bytes)) return 0u;
    const uint16_t msg = cbd_rd16(sdu + 3u);
    const int is_get = (sdu[0] == 2u && msg == 0x002fu && !cbd_error(sdu, bytes));
    const int is_ind = (sdu[0] == 4u && msg == 0x0032u);
    if (!is_get && !is_ind) return 0u;

    const uint8_t ext_tlv = is_get ? 0x13u : 0x12u;
    int stripped = 0;
    uint32_t w = 7u;
    memcpy(out, sdu, 7u);
    for (uint32_t at = 7u; at + 3u <= bytes;) {
        const uint8_t t = sdu[at];
        const uint32_t z = cbd_rd16(sdu + at + 1u);
        at += 3u;
        if (z > bytes - at) return 0u;
        if ((t == 0x10u || t == ext_tlv) && w + 3u + z <= cap) {
            const uint32_t nz = xigua_uim_strip_csim_tlv(sdu + at, z, t == ext_tlv, out + w + 3u, cap - w - 3u, &stripped);
            if (nz) {
                out[w] = t;
                cbd_wr16(out + w + 1u, nz);
                w += 3u + nz;
                at += z;
                continue;
            }
        }
        const uint32_t n = cbd_tlv(out + w, cap - w, t, sdu + at, z);
        if (!n) return 0u;
        w += n;
        at += z;
    }
    if (!stripped) return 0u;
    cbd_wr16(out + 5u, w - 7u);
    if (stripped_out) *stripped_out = stripped;
    return w;
}

enum {
    XIGUA_WDS_DAD_COMPLETE_IND = 0x5561u,
};

/* Check whether a 16-byte IPv6 address is global/unicast (non-zero, non-loopback,
 * non-link-local fe80::/10, non-multicast ff00::/8). */
static inline int xigua_ipv6_is_global(const uint8_t addr[16])
{
    if (!addr) return 0;
    if (addr[0] == 0xffu) return 0; /* multicast */
    if (addr[0] == 0xfeu && (addr[1] & 0xc0u) == 0x80u) return 0; /* link-local fe80::/10 */
    int nonzero = 0;
    for (unsigned i = 0; i < 15u; ++i) nonzero |= addr[i];
    if (!nonzero && (addr[15] == 0u || addr[15] == 1u)) return 0; /* :: or ::1 */
    return 1;
}

/* Build Apple QMI_WDS 0x5561 (wds::DadComplete::Indication):
 *   TLV 0x01 (17 bytes): { uint8_t ipv6[16], uint8_t prefix_len }
 * Verified against iOS 27 libCommCenterMCommandDrivers.dylib. */
static inline uint32_t xigua_wds_build_dad_complete_ind(const uint8_t ipv6[16], uint8_t prefix_len,
                                                        uint8_t *sdu, uint32_t cap)
{
    if (!sdu || !ipv6 || cap < 7u + 3u + 17u || !prefix_len || prefix_len > 128u ||
        !xigua_ipv6_is_global(ipv6))
        return 0u;
    sdu[0] = 4u; /* QMI indication */
    cbd_wr16(sdu + 1u, 0u);
    cbd_wr16(sdu + 3u, XIGUA_WDS_DAD_COMPLETE_IND);
    uint8_t val[17];
    memcpy(val, ipv6, 16u);
    val[16] = prefix_len;
    const uint32_t n = cbd_tlv(sdu + 7u, cap - 7u, 0x01u, val, sizeof(val));
    if (!n) return 0u;
    cbd_wr16(sdu + 5u, n);
    return 7u + n;
}

/* Synthesize QMI_WDS 0x0022 (PktSrvcStatus::Indication Disconnected) when MPSS
 * rejects StartNetworkInterface (0x0020) with QMI_ERR_CALL_FAILED (0x0e) and a
 * 3GPP (type 6) or MobileIP (type 2) verbose call end reason (e.g. IPv6-only
 * allowed, verboseReason=51). CommCenter explicitly defers handling 3GPP/MIP
 * StartNetworkInterface failures until the matching 0x0022 indication arrives. */
static inline uint32_t xigua_wds_build_start_fail_status_ind(const uint8_t *resp_sdu, uint32_t resp_bytes,
                                                             uint8_t ip_family, uint8_t *ind_sdu, uint32_t ind_cap)
{
    if (!resp_sdu || !ind_sdu || ind_cap < 32u || !cbd_sdu_ok(resp_sdu, resp_bytes)) return 0u;
    if (resp_sdu[0] != 2u || cbd_rd16(resp_sdu + 3u) != 0x0020u || cbd_error(resp_sdu, resp_bytes) != 0x0eu)
        return 0u;
    uint32_t vlen = 0u;
    const uint8_t *v11 = cbd_find(resp_sdu, resp_bytes, 0x11u, &vlen);
    if (!v11 || vlen != 4u) return 0u;
    const uint16_t vtype = cbd_rd16(v11);
    if (vtype != 6u && vtype != 2u) return 0u; /* 6=3GPP, 2=MobileIP */

    ind_sdu[0] = 4u; /* QMI indication */
    cbd_wr16(ind_sdu + 1u, 0u);
    cbd_wr16(ind_sdu + 3u, 0x0022u);
    uint32_t w = 7u;
    const uint8_t status[2] = {1u, 0u}; /* 1=DISCONNECTED, reconfig=0 */
    uint32_t n = cbd_tlv(ind_sdu + w, ind_cap - w, 0x01u, status, sizeof(status));
    if (!n) return 0u;
    w += n;
    uint32_t rlen = 0u;
    const uint8_t *v10 = cbd_find(resp_sdu, resp_bytes, 0x10u, &rlen);
    if (v10 && rlen == 2u) {
        n = cbd_tlv(ind_sdu + w, ind_cap - w, 0x10u, v10, 2u);
        if (!n) return 0u;
        w += n;
    }
    n = cbd_tlv(ind_sdu + w, ind_cap - w, 0x11u, v11, 4u);
    if (!n) return 0u;
    w += n;
    if (ip_family == 4u || ip_family == 6u) {
        n = cbd_tlv(ind_sdu + w, ind_cap - w, 0x12u, &ip_family, 1u);
        if (!n) return 0u;
        w += n;
    }
    cbd_wr16(ind_sdu + 5u, w - 7u);
    return w;
}

/* Encode TLV 0x11 (nas::tlv::Status, 4-byte LE uint32_t) for NAS 0x1007
 * (StartImsRegistrationUacCheck::Response). Returns 7 on success, 0 on error. */
static inline uint32_t xigua_nas_uac_encode_status_tlv(uint32_t status, uint8_t *out, uint32_t cap)
{
    if (!out || cap < 7u)
        return 0u;
    return cbd_tlv_u32(out, cap, XIGUA_NAS_TLV_UAC_STATUS, status);
}

/* Parse Apple QMI_NAS 0x00a1 (nas::CallStateNotification::Request):
 *   TLV 0x01 (4B LE u32): CallStatusType (0=START, 1=CONNECT, 2=END, 4=CANCEL)
 *   TLV 0x10 (8B LE u64): CallType bitmask (1=voice, 2=video, 4=sms, 8=emergency)
 * Verified against iOS 27 libIPTelephony.dylib QMINasClient::applyCallStatusRequest. */
static inline int xigua_nas_call_state_parse(const uint8_t *sdu, uint32_t bytes,
                                             uint32_t *status_out, uint64_t *call_type_out)
{
    if (!sdu || !cbd_sdu_ok(sdu, bytes) || sdu[0] != 0u ||
        cbd_rd16(sdu + 3u) != XIGUA_NAS_IMS_CALL_STATE)
        return 0;
    uint32_t slen = 0u, clen = 0u;
    const uint8_t *vs = cbd_find(sdu, bytes, 0x01u, &slen);
    const uint8_t *vc = cbd_find(sdu, bytes, 0x10u, &clen);
    if (!vs || slen != 4u || !vc || clen != 8u)
        return 0;
    if (status_out)
        *status_out = cbd_rd32(vs);
    if (call_type_out) {
        uint64_t ct = 0u;
        for (unsigned i = 0; i < 8u; ++i)
            ct |= (uint64_t)vc[i] << (8u * i);
        *call_type_out = ct;
    }
    return 1;
}

/* Build Apple QMI_NAS 0x00e4 (UAC call access check indication):
 *   TLV 0x01 (4B LE u32): nas::tlv::Response (1=Allowed -> Success, 2=Barred)
 *   TLV 0x02 (8B LE u64): nas::tlv::CallType (echoed from 0x00a1 TLV 0x10)
 *   TLV 0x03 (1B u8):     nas::tlv::SystemMode (0x08=LTE, 0x0c=NR5G)
 *   TLV 0x04 (4B LE u32): nas::tlv::BarringTime (0 when allowed)
 * Verified against iOS 27 libIPTelephony.dylib QMINasClient::initialize($_3). */
static inline uint32_t xigua_nas_build_uac_call_ind(uint32_t response, uint64_t call_type,
                                                    uint8_t system_mode, uint32_t barring_time,
                                                    uint8_t *sdu, uint32_t cap)
{
    if (!sdu || cap < 7u + 7u + 11u + 4u + 7u)
        return 0u;
    sdu[0] = 4u; /* QMI indication */
    cbd_wr16(sdu + 1u, 0u);
    cbd_wr16(sdu + 3u, XIGUA_NAS_UAC_CALL_IND);
    uint32_t w = 7u;
    uint32_t n = cbd_tlv_u32(sdu + w, cap - w, 0x01u, response);
    if (!n) return 0u;
    w += n;
    uint8_t ct_le[8];
    for (unsigned i = 0; i < 8u; ++i)
        ct_le[i] = (uint8_t)((call_type >> (8u * i)) & 0xffu);
    n = cbd_tlv(sdu + w, cap - w, 0x02u, ct_le, sizeof(ct_le));
    if (!n) return 0u;
    w += n;
    n = cbd_tlv(sdu + w, cap - w, 0x03u, &system_mode, 1u);
    if (!n) return 0u;
    w += n;
    n = cbd_tlv_u32(sdu + w, cap - w, 0x04u, barring_time);
    if (!n) return 0u;
    w += n;
    cbd_wr16(sdu + 5u, w - 7u);
    return w;
}

#ifdef __cplusplus
}
#endif

#endif /* XIGUA_NAS_IMS_PREF_H */
