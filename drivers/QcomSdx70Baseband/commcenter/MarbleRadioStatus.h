/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MARBLE_RADIO_STATUS_H
#define MARBLE_RADIO_STATUS_H
#include <stdint.h>

/* QMI v1 Get Operating Mode, Get Card Status, Get Serving System, Get Packet
 * Service Status. Keep only state bytes, never retain subscriber information. */
struct MarbleRadioQuery { uint8_t service, message, tlv; };
static const struct MarbleRadioQuery marble_radio_queries[] = {
    {2, 0x2d, 1}, {11, 0x2f, 0x10}, {3, 0x24, 1}, {1, 0x22, 1}
};
static inline unsigned marble_radio_u16(const uint8_t *b) {
    return b[0] | ((unsigned)b[1] << 8);
}
/* -1 malformed, -2 unmatched, positive QMI error, zero success. */
static inline int marble_radio_decode(unsigned i, unsigned txn, const uint8_t *p, unsigned n, uint32_t out[5]) {
    if (i >= 4 || n < 7 || p[0] != 2 || marble_radio_u16(p+1) != txn ||
        marble_radio_u16(p+3) != marble_radio_queries[i].message) return -2;
    if (marble_radio_u16(p+5) != n-7) return -1;
    const uint8_t *value = 0;
    unsigned len = 0;
    int result = -1;
    unsigned reason = 0xffffffffu, restricted = 0xffffffffu;
    for (unsigned off = 7; off < n;) {
        if (n-off < 3) return -1;
        unsigned type = p[off], size = marble_radio_u16(p+off+1);
        off += 3;
        if (size > n-off) return -1;
        if (type == 2) {
            if (size != 4 || result != -1) return -1;
            result = (int)marble_radio_u16(p+off+2);
            if (marble_radio_u16(p+off) > 1 || !!marble_radio_u16(p+off) != !!result) return -1;
        } else if (i == 0 && type == 0x10) {
            if (size != 2 || reason != 0xffffffffu) return -1;
            reason = marble_radio_u16(p+off);
        } else if (i == 0 && type == 0x11) {
            if (size != 1 || restricted != 0xffffffffu) return -1;
            restricted = p[off];
        } else if (type == marble_radio_queries[i].tlv) {
            if (value) return -1;
            value = p+off;
            len = size;
        }
        off += size;
    }
    if (result) return result;
    if (!value || !len) return -1;
    if (i == 0) {
        if (len != 1) return -1;
        out[0] = value[0];
        out[1] = reason;
        out[2] = restricted;
    } else if (i == 1) {
        /* Four 16-bit provisioning indices, card count, then first card. */
        if (len < 9 || (value[8] && len < 15)) return -1;
        out[0] = value[8];
        out[1] = value[8] ? value[9] : 0xff;
        out[2] = value[8] ? value[13] : 0xff;
        out[3] = value[8] ? value[14] : 0;
        out[4] = marble_radio_u16(value);
    } else if (i == 2) {
        if (len < 5 || value[4] > len-5) return -1;
        for (unsigned j = 0; j < 4; ++j) out[j] = value[j];
        out[4] = value[4] ? value[5] : 0;
    } else out[0] = value[0];
    return 0;
}
/* One diagnostic transition from OFFLINE only. Do not override low power,
 * a hardware restriction, an explicit offline reason or an unprovisioned SIM.
 * secondary_ready is non-zero only when msSecondaryOnly() has verified a ready
 * physical slot-2 USIM while slot 1 is physically absent. */
static inline int marble_radio_can_online_uim(const volatile int32_t dms[8],
                                              const volatile int32_t uim[8],
                                              unsigned secondary_ready) {
    return dms[1] > 0 && !dms[2] && dms[3] == 3 &&
           (dms[4] == -1 || !dms[4]) && (dms[5] == -1 || !dms[5]) &&
           uim[1] > 0 && !uim[2] && uim[3] > 0 &&
           ((uim[4] == 1 && uim[5] == 0 && uim[7] >= 0 && uim[7] < uim[6]) ||
            secondary_ready != 0u);
}
static inline int marble_radio_can_online(const volatile int32_t dms[8], const volatile int32_t uim[8]) {
    return marble_radio_can_online_uim(dms, uim, 0u);
}
static inline int marble_online_due(unsigned seconds, unsigned attempts, int response) {
    if (!attempts) return seconds >= 30;
    if (response != 52) return 0;
    return (attempts == 1 && seconds >= 80) || (attempts == 2 && seconds >= 150);
}
static inline int marble_online_result(const uint8_t *p, unsigned n, unsigned txn) {
    if (n < 7 || p[0] != 2 || marble_radio_u16(p+1) != txn || marble_radio_u16(p+3) != 0x2e) return -2;
    if (marble_radio_u16(p+5) != n-7) return -1;
    int result = -1;
    for (unsigned off = 7; off < n;) {
        if (n-off < 3) return -1;
        unsigned len = marble_radio_u16(p+off+1);
        if (len > n-off-3) return -1;
        if (p[off] == 2) {
            if (len != 4 || result != -1) return -1;
            result = (int)marble_radio_u16(p+off+5);
            if (marble_radio_u16(p+off+3) > 1 || !!marble_radio_u16(p+off+3) != !!result) return -1;
        }
        off += 3 + len;
    }
    return result;
}
#endif
