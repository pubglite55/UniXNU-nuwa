// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// xigua cba129f, coachz_baseband.cpp::bb_private_answer. The Apple-side
// filesystem is not the board's RMTFS. Report no sync data, never a completed
// transfer. No file access, NV transaction or call into the MPSS is needed.
static inline uint32_t marbleMfse(const cbq_result &r,const uint8_t *sdu,
                                  uint8_t *out,uint32_t room) {
    if (!sdu || !out || r.service!=0x2cu || r.kind!=CBQ_PRIVATE ||
        r.channel>=CBQ_CHANNELS || !r.cid || r.len<7 || sdu[0]!=CBQ_QMI_REQUEST ||
        cbd_rd16(sdu+5)!=r.len-7 || !cbd_sdu_ok(sdu,r.len)) return 0;
    const uint32_t message=cbd_rd16(sdu+3);
    const bool mfse_sync=message==0x0020u;
    if (!mfse_sync && message!=0x0800u) return 0;
    static const uint8_t kNoSync[7] = { 0x11, 4, 0, 0x1f, 0, 0, 0 };
    return cbq_private_answer(sdu,r.service,r.cid,mfse_sync?0x1fu:0u,
                              mfse_sync?kNoSync:nullptr,mfse_sync?7u:0u,out,room);
}
