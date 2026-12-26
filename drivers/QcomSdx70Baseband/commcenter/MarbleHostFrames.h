// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Serialized under bb_lock. Do not enqueue a partial SDU or the stale tail
// of another reply. QMUX control has a one-byte transaction, QMI has two.
static inline bool marbleHostFrame(const uint8_t *p,unsigned n) {
    if (!p || n<CBQ_HDR+CBQ_CTL_HDR || p[0]!=CBQ_IF_TYPE || p[3]!=CBQ_FLAG_SERVICE ||
        cbq_rd16(p+1)+1u!=n) return false;
    const unsigned h=p[4]?CBQ_SDU_HDR:CBQ_CTL_HDR;
    return n>=CBQ_HDR+h && cbq_rd16(p+CBQ_HDR+h-2)==n-CBQ_HDR-h;
}
