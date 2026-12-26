/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Qualcomm QMI Service Registry Locator (service 0x40, v1 inst 1 -> 0x101).
 * Answers GET_DOMAIN_LIST (0x0021) for MPSS root_pd, GNSS, and ADSP domains.
 */
#ifndef QCOM_SERVREG_H
#define QCOM_SERVREG_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_SERVREG_SERVICE         0x40u
#define QCOM_SERVREG_VERSION         1u
#define QCOM_SERVREG_INSTANCE        1u
#define QCOM_SERVREG_QRTR_INSTANCE   0x0101u
#define QCOM_SERVREG_GET_DOMAIN_LIST 0x0021u

struct qcom_servreg_entry {
    const char *service;
    const char *domain;
    uint32_t instance;
};

static const struct qcom_servreg_entry qcom_servreg_table[] = {
    { "tms/servreg",     "msm/modem/root_pd", 180u },
    { "gps/gps_service", "msm/modem/root_pd", 180u },
    { "avtimer/avtimer", "msm/adsp/audio_pd",  74u },
};

static inline const uint8_t *qcom_servreg_tlv(const uint8_t *m, uint32_t length,
                                              uint8_t type, uint32_t *size)
{
    if (!m || length < 7u) return NULL;
    for (uint32_t at = 7u; at + 3u <= length;) {
        const uint32_t n = (uint32_t)m[at + 1] | ((uint32_t)m[at + 2] << 8);
        if (n > length - at - 3u) return NULL;
        if (m[at] == type) {
            if (size) *size = n;
            return m + at + 3u;
        }
        at += 3u + n;
    }
    return NULL;
}

static inline int qcom_servreg_tlv_put(uint8_t *out, uint32_t cap, uint32_t *at,
                                       uint8_t type, const void *value, uint32_t size)
{
    if (!out || !at || size > 0xffffu || *at > cap || cap - *at < 3u + size) return -1;
    out[(*at)++] = type;
    out[(*at)++] = (uint8_t)size;
    out[(*at)++] = (uint8_t)(size >> 8);
    if (size) memcpy(out + *at, value, size);
    *at += size;
    return 0;
}

static inline int qcom_servreg_serve(const uint8_t *req, uint32_t req_length,
                                     uint8_t *out, uint32_t cap, uint32_t *length,
                                     uint32_t *found_out)
{
    if (!req || !out || !length || req_length < 7u || cap < 16u || req[0] != 0x00u)
        return 0;
    const uint32_t msg = (uint32_t)req[3] | ((uint32_t)req[4] << 8);
    if (found_out) *found_out = 0;
    memcpy(out, req, 7u);
    out[0] = 0x02u;
    uint32_t at = 7u;

    if (msg != QCOM_SERVREG_GET_DOMAIN_LIST) {
        const uint8_t err[4] = { 1u, 0u, 57u, 0u };
        if (qcom_servreg_tlv_put(out, cap, &at, 0x02u, err, 4u)) return 0;
        out[5] = (uint8_t)(at - 7u); out[6] = (uint8_t)((at - 7u) >> 8);
        *length = at;
        return 1;
    }

    uint32_t name_len = 0;
    const uint8_t *name = qcom_servreg_tlv(req, req_length, 0x01u, &name_len);
    uint8_t list_buf[256];
    uint32_t list_at = 1u;
    uint8_t count = 0;

    if (name && name_len > 0 && name_len < 128u) {
        for (size_t i = 0; i < sizeof(qcom_servreg_table) / sizeof(qcom_servreg_table[0]); ++i) {
            const char *svc = qcom_servreg_table[i].service;
            const size_t slen = strlen(svc);
            const int match = (name_len == slen && memcmp(name, svc, slen) == 0) ||
                              (name_len == slen + 1u && name[slen] == 0 && memcmp(name, svc, slen) == 0);
            if (!match) continue;
            const char *dom = qcom_servreg_table[i].domain;
            const uint32_t dlen = (uint32_t)strlen(dom);
            if (list_at + 1u + dlen + 4u + 1u + 4u > sizeof(list_buf)) break;
            list_buf[list_at++] = (uint8_t)dlen;
            memcpy(list_buf + list_at, dom, dlen);
            list_at += dlen;
            const uint32_t inst = qcom_servreg_table[i].instance;
            list_buf[list_at++] = (uint8_t)inst;
            list_buf[list_at++] = (uint8_t)(inst >> 8);
            list_buf[list_at++] = (uint8_t)(inst >> 16);
            list_buf[list_at++] = (uint8_t)(inst >> 24);
            list_buf[list_at++] = 0u; /* service_data_valid */
            list_buf[list_at++] = 0u; list_buf[list_at++] = 0u;
            list_buf[list_at++] = 0u; list_buf[list_at++] = 0u;
            count++;
        }
    }
    list_buf[0] = count;
    if (found_out) *found_out = count;

    const uint8_t ok[4] = { 0u, 0u, 0u, 0u };
    const uint8_t total[2] = { count, 0u };
    const uint8_t rev[2] = { 1u, 0u };
    if (qcom_servreg_tlv_put(out, cap, &at, 0x02u, ok, 4u) ||
        qcom_servreg_tlv_put(out, cap, &at, 0x10u, total, 2u) ||
        qcom_servreg_tlv_put(out, cap, &at, 0x11u, rev, 2u) ||
        (count && qcom_servreg_tlv_put(out, cap, &at, 0x12u, list_buf, list_at)))
        return 0;

    out[5] = (uint8_t)(at - 7u);
    out[6] = (uint8_t)((at - 7u) >> 8);
    *length = at;
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* QCOM_SERVREG_H */
