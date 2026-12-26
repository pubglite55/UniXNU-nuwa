// SPDX-License-Identifier: BSD-2-Clause-Patent
// Local, versioned configd handoff. IPv4 words are in host byte order.
#pragma once
#include <stdint.h>
#define MARBLE_NET_CONFIG "kern.marble_cellular"
#define MARBLE_NET_REPORT "kern.marble_cellular_report"
#define MARBLE_NET_VERSION 2u
#define MARBLE_NET_REPORT_BASE_WORDS 32u
#define MARBLE_NET_REPORT_BBFW_WORDS 8u
#define MARBLE_NET_REPORT_TOTAL_WORDS (MARBLE_NET_REPORT_BASE_WORDS + MARBLE_NET_REPORT_BBFW_WORDS)
struct MarbleCellConfig {
    uint32_t version,generation,active,index,mtu,address,mask,gateway,dns1,dns2;
    uint32_t rx,tx,wake,rat,checks;
};
struct MarbleCellReport {
    int32_t version,reads,config_error,active,generation,interface_ok,store,posted;
    int32_t post_error,readback,primary,service_primary,dns_match,withdrawals,attempts,probe;
    int32_t resolved,source_matches,http_ok,tx_delta,rx_delta,verified,system_error,last_wake;
    int32_t ct_samples,ct_status,ct_services,ct_selected,ct_rat,ct_wake,ct_generation,ct_at_read;
    /* Backward-compatible BBFW Preboot staging telemetry tail (words 32..39 -> native_xigua_bbfw[0..7]):
     * [0] reported, [1] rc, [2] total, [3] present, [4] extracted, [5] ticket, [6] chosen, [7] active_written. */
    int32_t bbfw_reported,bbfw_rc,bbfw_total,bbfw_present,bbfw_extracted,bbfw_ticket,bbfw_chosen,bbfw_active_written;
};
#ifdef KERNEL
#ifdef __cplusplus
extern "C" {
#endif
extern volatile int32_t native_xigua_bbfw[8];
void marble_cell_config_set(const struct MarbleCellConfig *);
#ifdef __cplusplus
}
#endif
#endif
