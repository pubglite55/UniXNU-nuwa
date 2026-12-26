/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_DATA_PROFILE_H
#define XIGUA_BASEBAND_DATA_PROFILE_H
/* The existing XiguaModemDataPort/QcomModemDataPort wire contract. These
 * settings do not authorize DMA or aggregation: the board must retain its
 * independent GET/CSR checks and exclusive IPA/GSI/radio owner. Host only
 * until the CommCenter handover and actual packet hooks are qualified. */
#define QCOM_BASEBAND_MODEM_RX_ENDPOINT 2u
#define QCOM_BASEBAND_MODEM_TX_ENDPOINT 24u
#define QCOM_BASEBAND_DL_MAX_DATAGRAMS 1u
#define QCOM_BASEBAND_DL_MAX_BYTES 2048u
#define QCOM_BASEBAND_UL_MAX_DATAGRAMS 1u
#define QCOM_BASEBAND_UL_MAX_BYTES 2048u
#define QCOM_BASEBAND_QOS_HEADER 0
#define QCOM_BASEBAND_DAP_FIRST 5u
#define QCOM_BASEBAND_DAP_SECOND 0u
#define QCOM_BASEBAND_PDP_MTU 1500u

/* Gate DPM_OPEN_PORT + WDA_SET_DATA_FORMAT on IPA INIT_DRIVER completion when
 * IPA QMI init is active, and trigger automatic re-negotiation once
 * native_ipa_init[17] transitions 0 -> 1 if an earlier setup ran before IPA
 * init completed (safe fallback on non-IPA boards where ipa_enabled == 0).
 * Returns:
 *   0 = wait / already up to date
 *   1 = start DPM/WDA setup now
 *   2 = retire pre-IPA setup and re-run DPM/WDA now */
static inline unsigned xigua_baseband_data_ipa_action(
    unsigned ipa_enabled, int ipa_init_stage, unsigned ipa_init_ok,
    unsigned has_setup, unsigned setup_done, unsigned ran_with_ipa)
{
    if (ipa_enabled) {
        if (ipa_init_ok) {
            if (has_setup && !ran_with_ipa && setup_done) return 2u;
            return has_setup ? 0u : 1u;
        }
        if (ipa_init_stage >= 1 && ipa_init_stage <= 4) return 0u;
    }
    return has_setup ? 0u : 1u;
}
#endif
