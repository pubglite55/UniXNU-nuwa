// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "QcomModem.h"
static inline int qm_radio_trial_allowed_prior5(const QmStatus *mode) {
    return mode && mode->operating_mode==5 && !mode->hardware_restricted && !mode->offline_reason;
}
static inline int qm_radio_retry_allowed_prior5(int result, unsigned error, unsigned sets, const QmStatus *mode) {
    return result==QmRemoteError && error==52 && sets>0 && sets<3 && qm_radio_trial_allowed_prior5(mode);
}
static inline int qm_radio_mode_reply(uint16_t txn, const uint8_t *p, unsigned n, uint16_t *error) {
    if (!p || !error) return QmMalformed;
    int rc=marble_online_result(p,n,txn);
    *error=rc>0?(uint16_t)rc:0;
    return rc>0?QmRemoteError:rc;
}
