/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_BOOT_STATE_H
#define XIGUA_BASEBAND_BOOT_STATE_H
#include <stdint.h>
/* A running firmware/control plane is independent of its RF operating mode.
 * Resetting/shutting-down/unknown modes do not authorize an alive report. */
static inline unsigned xigua_baseband_firmware_bootstage(unsigned owner_ready,
    uint64_t owner_epoch, uint64_t observed_epoch, uint32_t now,
    uint32_t fresh_until, unsigned known, unsigned mode)
{
    if (owner_ready != 1 || !owner_epoch || owner_epoch != observed_epoch ||
        known != 1 || now >= fresh_until) return 0;
    return mode <= 3 || mode == 6 || mode == 7 ? 3 : 0;
}

/* Synchronized "bootstage" publication across all 4 baseband control services:
 *   0: AppleBasebandPCIControl
 *   1: AppleConvergedIPCBBControl
 *   2: IOAppleConvergedIPCControl
 *   3: AppleBasebandPCIMAVControl
 * All services start at stage 0 and transition together (0 -> 3 -> 0) once a
 * verified DMS operating-mode reply is observed. */
enum {
    XIGUA_CTRL_PCI = 0,
    XIGUA_CTRL_ACIPC_BB = 1,
    XIGUA_CTRL_ACIPC = 2,
    XIGUA_CTRL_PCI_MAV = 3,
    XIGUA_CTRL_COUNT = 4
};

/* Update bootstate power gate on AppleBaseband CBC_POWER / reset selectors.
 * Do NOT permanently retire bb_native_boot on an early CBC_POWER before DMS
 * exits err 0x4a / mode=5 unless an active ABP reset is in flight.
 * Returns 1 when bb_native_boot should retire/reset, 0 when it should keep
 * observing DMS and advancing bootstage. */
static inline unsigned xigua_baseband_boot_power_gate_update(
    unsigned is_reset, unsigned is_power_call, unsigned powered,
    unsigned ready_seen, unsigned abp_reset_pending, unsigned *power_gated)
{
    unsigned gate = power_gated ? *power_gated : 0u;
    if (is_reset) {
        gate = 0u;
        if (power_gated) *power_gated = gate;
        return 1u;
    }
    if (is_power_call) {
        if (powered) {
            gate = 0u;
        } else if (ready_seen || abp_reset_pending) {
            gate = 1u;
        }
        if (power_gated) *power_gated = gate;
        return (abp_reset_pending || gate) ? 1u : 0u;
    }
    if (power_gated) *power_gated = gate;
    return 0u;
}

struct XiguaBootstageSync {
    void *services[XIGUA_CTRL_COUNT];
    unsigned published;
};

typedef int (*xigua_bootstage_apply_fn)(void *service, unsigned stage);

static inline unsigned xigua_bootstage_sync_register(struct XiguaBootstageSync *s,
    unsigned slot, void *service, xigua_bootstage_apply_fn apply)
{
    if (!s || slot >= XIGUA_CTRL_COUNT) return 0u;
    s->services[slot] = service;
    if (service && apply) return apply(service, s->published) ? 1u : 0u;
    return 0u;
}

static inline unsigned xigua_bootstage_sync_publish(struct XiguaBootstageSync *s,
    unsigned stage, xigua_bootstage_apply_fn apply)
{
    if (!s || !apply || stage == s->published) return 0u;
    unsigned updated = 0u, present = 0u;
    for (unsigned i = 0u; i < XIGUA_CTRL_COUNT; ++i) {
        if (!s->services[i]) continue;
        ++present;
        if (apply(s->services[i], stage)) ++updated;
    }
    if (present && updated == present) s->published = stage;
    return updated;
}
#endif
