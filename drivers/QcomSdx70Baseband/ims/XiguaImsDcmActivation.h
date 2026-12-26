/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_IMS_DCM_ACTIVATION_H
#define XIGUA_IMS_DCM_ACTIVATION_H

#include "../commcenter/QcomModemQrtr.h"

struct XiguaImsDcmActivation {
    const uint8_t *apn;
    unsigned apn_bytes;
    uint32_t apn_type, rat, ip_family, profile;
    uint32_t sequence, subscription, sim_slot, instance;
    unsigned optional_fields;
};

static inline uint32_t xigua_imsdcm_word(const uint8_t *p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

static inline bool xigua_imsdcm_activate(const QmQrtrQmiMessage &message, XiguaImsDcmActivation &activation)
{
    if (message.type != QM_ROUTER_QMI_REQUEST || message.message != 0x20 || !message.tlvs)
        return false;
    XiguaImsDcmActivation parsed{};
    uint32_t *const words[] = {&parsed.sequence, &parsed.subscription, &parsed.sim_slot, &parsed.instance};
    unsigned at = 0, present = 0;
    while (at < message.length) {
        if (message.length - at < 3)
            return false;
        const uint8_t *field = message.tlvs + at;
        const unsigned type = field[0], bytes = unsigned(field[1]) | (unsigned(field[2]) << 8);
        const uint8_t *value = field + 3;
        at += 3;
        if (bytes > message.length - at)
            return false;
        at += bytes;
        if (type == 1) {
            if ((present & 1) || bytes < 17 || value[0] > 100 || bytes != 17u + value[0])
                return false;
            parsed.apn = value + 1;
            parsed.apn_bytes = value[0];
            const uint8_t *fields = parsed.apn + parsed.apn_bytes;
            parsed.apn_type = xigua_imsdcm_word(fields);
            parsed.rat = xigua_imsdcm_word(fields + 4);
            parsed.ip_family = xigua_imsdcm_word(fields + 8);
            parsed.profile = xigua_imsdcm_word(fields + 12);
            present |= 1;
        } else if (type >= 0x10 && type <= 0x13) {
            const unsigned index = type - 0x10, bit = 2u << index;
            if ((present & bit) || bytes != 4)
                return false;
            *words[index] = xigua_imsdcm_word(value);
            present |= bit;
        }
    }
    if (!(present & 1))
        return false;
    parsed.optional_fields = present >> 1;
    activation = parsed;
    return true;
}
#endif
