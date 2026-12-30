/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host-only USB-C analog headset / FSA4480 / MBHC / HPH state machine scaffold.
 *
 * Hardware declarations (nuwa.dts / xiaomi-sm8550-common.dtsi):
 *   FSA4480 @ i2c@988000 (0x00988000), 7-bit 0x42, DT node fsa4480@42;
 *   SBU UART/audio select GPIO7 (sbu_uart_en, active high, idle low);
 *   qcom,msm-mbhc-usbc-audio-supported = <1>;
 *   WCD938x HPHL/HPHR/AUX and headset-mic AMIC2/ADC2 paths;
 *   no 3.5 mm jack; RX SoundWire is shared with PM8550B haptics.
 *
 * Safety default: opts = 0. No production path includes or calls this header.
 * Every hardware capability is a separate opt-in bit (FSA probe, GPIO7,
 * RX macro). Until all four bits are set, nuwa_headset_step() emits no actions
 * at all: no I2C probe, no GPIO7 level change, no RX macro switch.
 *
 * Register offsets and values below are an explicit scaffold contract to be
 * verified against the FSA4480 datasheet and on hardware before enabling;
 * they are not claimed as silicon-verified.
 */
#ifndef NUWA_HEADSET_CORE_H
#define NUWA_HEADSET_CORE_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NUWA_HEADSET_FSA_I2C_BASE 0x00988000u
#define NUWA_HEADSET_FSA_I2C_ADDR 0x42u
#define NUWA_HEADSET_FSA_I2C_WRITE_ADDR 0x84u
#define NUWA_HEADSET_FSA_I2C_READ_ADDR 0x85u
#define NUWA_HEADSET_GPIO_SBU_UART_EN 7u
#define NUWA_HEADSET_GPIO_ACTIVE 1u
#define NUWA_HEADSET_GPIO_IDLE 0u
#define NUWA_HEADSET_WCD_RESET_GPIO 108u

/* Placeholder FSA4480 register contract (verify before hardware use). */
#define NUWA_HEADSET_FSA_REG_DEVICE_ID 0x00u
#define NUWA_HEADSET_FSA_DEVICE_ID 0x01u
#define NUWA_HEADSET_FSA_REG_SWITCH 0x05u
#define NUWA_HEADSET_FSA_REG_ENABLE 0x06u
#define NUWA_HEADSET_FSA_SWITCH_OFF 0x00u
#define NUWA_HEADSET_FSA_SWITCH_HEADPHONE 0x01u
#define NUWA_HEADSET_FSA_SWITCH_HEADSET 0x03u
#define NUWA_HEADSET_FSA_ENABLE_OFF 0x00u
#define NUWA_HEADSET_FSA_ENABLE_ON 0x01u

/* Timing contract (milliseconds). */
#define NUWA_HEADSET_DEBOUNCE_INSERT_MS 150u
#define NUWA_HEADSET_DEBOUNCE_REMOVE_MS 200u
#define NUWA_HEADSET_FSA_PROBE_MS 20u
#define NUWA_HEADSET_FSA_SETTLE_MS 10u
#define NUWA_HEADSET_RX_POWER_DOWN_MS 20u
#define NUWA_HEADSET_MBHC_POLL_MS 100u
#define NUWA_HEADSET_ERROR_RETRY_MS 500u

/* Coexistence contract flags. */
#define NUWA_HEADSET_HAS_3P5MM_JACK 0u
#define NUWA_HEADSET_GPIO7_SHARED_WITH_SBU_UART 1u
#define NUWA_HEADSET_RX_SWR_SHARED_WITH_HAPTICS 1u
#define NUWA_HEADSET_USB_C_ANALOG_HW_VERIFIED 0u

/* Opt-in capability bits; zero is the default and must emit no actions. */
#define NUWA_HEADSET_OPT_ENABLED 0x01u
#define NUWA_HEADSET_OPT_FSA_PROBE 0x02u
#define NUWA_HEADSET_OPT_GPIO7 0x04u
#define NUWA_HEADSET_OPT_RX_MACRO 0x08u
#define NUWA_HEADSET_OPT_ALL 0x0fu

typedef enum {
    NuwaHeadsetStateBlocked = 0,
    NuwaHeadsetStateDetached,
    NuwaHeadsetStateProbing,
    NuwaHeadsetStateDebounceInsert,
    NuwaHeadsetStateDebounceRemove,
    NuwaHeadsetStateSwitching,
    NuwaHeadsetStatePresentHeadphone,
    NuwaHeadsetStatePresentHeadset,
    NuwaHeadsetStateError
} NuwaHeadsetState;

typedef enum {
    NuwaHeadsetAccessoryNone = 0,
    NuwaHeadsetAccessoryHeadphone = 1,
    NuwaHeadsetAccessoryHeadset = 2
} NuwaHeadsetAccessory;

typedef enum {
    NuwaHeadsetEventNone = 0,
    NuwaHeadsetEventInsertHeadphone,
    NuwaHeadsetEventInsertHeadset,
    NuwaHeadsetEventRemove,
    NuwaHeadsetEventFsaReady,
    NuwaHeadsetEventFsaError,
    NuwaHeadsetEventTimeout,
    NuwaHeadsetEventRxSettled,
    NuwaHeadsetEventRxError
} NuwaHeadsetEvent;

typedef struct {
    uint32_t opts;
    NuwaHeadsetState state;
    NuwaHeadsetAccessory accessory;
    uint32_t timer_ms;
    uint32_t probe_attempts;
    uint32_t error_count;
    uint32_t fsa_present;
    uint32_t gpio7_level;
    uint32_t rx_macro_on;
    uint32_t hph_on;
    uint32_t headset_mic_on;
    uint32_t mbhc_on;
} NuwaHeadsetStateMachine;

typedef struct {
    uint8_t probe_fsa;
    uint8_t fsa_write_count;
    struct {
        uint8_t reg;
        uint8_t value;
    } fsa_writes[4];
    int8_t gpio7_level;       /* -1 unchanged, 0 idle low, 1 active high */
    uint8_t mbhc_enable;
    uint8_t hph_enable;
    uint8_t rx_macro_enable;
    uint8_t headset_mic_enable;
    uint32_t delay_ms;
} NuwaHeadsetActions;

static inline const char *nuwa_headset_state_name(unsigned state)
{
    switch (state) {
    case NuwaHeadsetStateBlocked: return "blocked";
    case NuwaHeadsetStateDetached: return "detached";
    case NuwaHeadsetStateProbing: return "probing";
    case NuwaHeadsetStateDebounceInsert: return "debounce-insert";
    case NuwaHeadsetStateDebounceRemove: return "debounce-remove";
    case NuwaHeadsetStateSwitching: return "switching";
    case NuwaHeadsetStatePresentHeadphone: return "present-headphone";
    case NuwaHeadsetStatePresentHeadset: return "present-headset";
    case NuwaHeadsetStateError: return "error";
    default: return "unknown";
    }
}

static inline void nh_clear_actions(NuwaHeadsetActions *a)
{
    a->probe_fsa = 0;
    a->fsa_write_count = 0;
    a->gpio7_level = -1;
    a->mbhc_enable = 0;
    a->hph_enable = 0;
    a->rx_macro_enable = 0;
    a->headset_mic_enable = 0;
    a->delay_ms = 0;
}

static inline void nh_fsa_write(NuwaHeadsetActions *a, uint8_t reg, uint8_t value)
{
    if (a->fsa_write_count < 4) {
        a->fsa_writes[a->fsa_write_count].reg = reg;
        a->fsa_writes[a->fsa_write_count].value = value;
        ++a->fsa_write_count;
    }
}

static inline void nh_fsa_off(NuwaHeadsetActions *a)
{
    nh_fsa_write(a, NUWA_HEADSET_FSA_REG_ENABLE, NUWA_HEADSET_FSA_ENABLE_OFF);
    nh_fsa_write(a, NUWA_HEADSET_FSA_REG_SWITCH, NUWA_HEADSET_FSA_SWITCH_OFF);
}

static inline void nh_emit_off(NuwaHeadsetStateMachine *sm, NuwaHeadsetActions *a, uint32_t delay_ms)
{
    a->mbhc_enable = 0;
    a->hph_enable = 0;
    a->rx_macro_enable = 0;
    a->headset_mic_enable = 0;
    nh_fsa_off(a);
    a->gpio7_level = (int8_t)NUWA_HEADSET_GPIO_IDLE;
    a->delay_ms = delay_ms;
    sm->gpio7_level = NUWA_HEADSET_GPIO_IDLE;
    sm->rx_macro_on = 0;
    sm->hph_on = 0;
    sm->headset_mic_on = 0;
    sm->mbhc_on = 0;
}

static inline int nuwa_headset_ready(const NuwaHeadsetStateMachine *sm)
{
    return sm && (sm->opts & NUWA_HEADSET_OPT_ALL) == NUWA_HEADSET_OPT_ALL;
}

/* Default opts = 0 (blocked, emits no hardware action). */
static inline void nuwa_headset_init(NuwaHeadsetStateMachine *sm, uint32_t opts)
{
    if (!sm) return;
    sm->opts = opts;
    sm->state = (opts & NUWA_HEADSET_OPT_ALL) == NUWA_HEADSET_OPT_ALL ? NuwaHeadsetStateDetached
                                                                       : NuwaHeadsetStateBlocked;
    sm->accessory = NuwaHeadsetAccessoryNone;
    sm->timer_ms = 0;
    sm->probe_attempts = 0;
    sm->error_count = 0;
    sm->fsa_present = 0;
    sm->gpio7_level = NUWA_HEADSET_GPIO_IDLE;
    sm->rx_macro_on = 0;
    sm->hph_on = 0;
    sm->headset_mic_on = 0;
    sm->mbhc_on = 0;
}

/* Advance one step. Returns 1 when hardware actions are requested, 0 otherwise.
 * Caller must perform any requested actions and wait delay_ms (then call again,
 * typically with NuwaHeadsetEventTimeout) before using the next transition. */
static inline int nuwa_headset_step(NuwaHeadsetStateMachine *sm, NuwaHeadsetEvent ev,
                                    uint32_t elapsed_ms, NuwaHeadsetActions *out)
{
    if (!out) return 0;
    nh_clear_actions(out);
    if (!sm) return 0;
    if (!nuwa_headset_ready(sm)) {
        sm->state = NuwaHeadsetStateBlocked;
        return 0;
    }

    const int insert_ev = ev == NuwaHeadsetEventInsertHeadphone || ev == NuwaHeadsetEventInsertHeadset;
    const NuwaHeadsetAccessory insert_acc = ev == NuwaHeadsetEventInsertHeadset
                                                ? NuwaHeadsetAccessoryHeadset
                                                : NuwaHeadsetAccessoryHeadphone;

    switch (sm->state) {
    case NuwaHeadsetStateBlocked:
        return 0;

    case NuwaHeadsetStateDetached:
        if (ev == NuwaHeadsetEventFsaReady) {
            sm->fsa_present = 1;
            return 0;
        }
        if (sm->fsa_present == 0) {
            if (ev == NuwaHeadsetEventNone || ev == NuwaHeadsetEventTimeout) {
                out->probe_fsa = 1;
                out->delay_ms = NUWA_HEADSET_FSA_PROBE_MS;
                sm->probe_attempts++;
                sm->state = NuwaHeadsetStateProbing;
                return 1;
            }
            return 0;
        }
        if (insert_ev) {
            sm->accessory = insert_acc;
            sm->state = NuwaHeadsetStateDebounceInsert;
            sm->timer_ms = NUWA_HEADSET_DEBOUNCE_INSERT_MS;
            out->delay_ms = NUWA_HEADSET_DEBOUNCE_INSERT_MS;
            return 0;
        }
        return 0;

    case NuwaHeadsetStateProbing:
        if (ev == NuwaHeadsetEventFsaReady) {
            sm->fsa_present = 1;
            sm->state = NuwaHeadsetStateDetached;
            return 0;
        }
        if (ev == NuwaHeadsetEventFsaError || ev == NuwaHeadsetEventTimeout ||
            elapsed_ms >= NUWA_HEADSET_FSA_PROBE_MS) {
            sm->error_count++;
            sm->state = NuwaHeadsetStateError;
            out->delay_ms = NUWA_HEADSET_ERROR_RETRY_MS;
            return 0;
        }
        return 0;

    case NuwaHeadsetStateDebounceInsert:
        if (ev == NuwaHeadsetEventRemove) {
            sm->state = NuwaHeadsetStateDebounceRemove;
            sm->timer_ms = NUWA_HEADSET_DEBOUNCE_REMOVE_MS;
            out->delay_ms = NUWA_HEADSET_DEBOUNCE_REMOVE_MS;
            return 0;
        }
        if (insert_ev) {
            sm->accessory = insert_acc;
            return 0;
        }
        if (ev == NuwaHeadsetEventFsaError) {
            sm->error_count++;
            sm->state = NuwaHeadsetStateError;
            out->delay_ms = NUWA_HEADSET_ERROR_RETRY_MS;
            return 0;
        }
        if (ev == NuwaHeadsetEventTimeout || elapsed_ms >= sm->timer_ms) {
            out->gpio7_level = (int8_t)NUWA_HEADSET_GPIO_ACTIVE;
            out->delay_ms = NUWA_HEADSET_FSA_SETTLE_MS;
            nh_fsa_write(out, NUWA_HEADSET_FSA_REG_SWITCH,
                         sm->accessory == NuwaHeadsetAccessoryHeadset ? NUWA_HEADSET_FSA_SWITCH_HEADSET
                                                                      : NUWA_HEADSET_FSA_SWITCH_HEADPHONE);
            nh_fsa_write(out, NUWA_HEADSET_FSA_REG_ENABLE, NUWA_HEADSET_FSA_ENABLE_ON);
            sm->gpio7_level = NUWA_HEADSET_GPIO_ACTIVE;
            sm->state = NuwaHeadsetStateSwitching;
            return 1;
        }
        return 0;

    case NuwaHeadsetStateSwitching:
        if (ev == NuwaHeadsetEventRemove) {
            nh_emit_off(sm, out, NUWA_HEADSET_DEBOUNCE_REMOVE_MS);
            sm->state = NuwaHeadsetStateDebounceRemove;
            sm->timer_ms = NUWA_HEADSET_DEBOUNCE_REMOVE_MS;
            return 1;
        }
        if (ev == NuwaHeadsetEventFsaError || ev == NuwaHeadsetEventRxError) {
            nh_emit_off(sm, out, NUWA_HEADSET_RX_POWER_DOWN_MS);
            sm->error_count++;
            sm->state = NuwaHeadsetStateError;
            return 1;
        }
        if (ev == NuwaHeadsetEventRxSettled || ev == NuwaHeadsetEventTimeout ||
            elapsed_ms >= NUWA_HEADSET_FSA_SETTLE_MS) {
            out->rx_macro_enable = 1;
            out->hph_enable = 1;
            out->headset_mic_enable = sm->accessory == NuwaHeadsetAccessoryHeadset ? 1 : 0;
            out->mbhc_enable = sm->accessory == NuwaHeadsetAccessoryHeadset ? 1 : 0;
            out->delay_ms = NUWA_HEADSET_MBHC_POLL_MS;
            sm->rx_macro_on = 1;
            sm->hph_on = 1;
            sm->headset_mic_on = out->headset_mic_enable;
            sm->mbhc_on = out->mbhc_enable;
            sm->state = sm->accessory == NuwaHeadsetAccessoryHeadset ? NuwaHeadsetStatePresentHeadset
                                                                     : NuwaHeadsetStatePresentHeadphone;
            return 1;
        }
        return 0;

    case NuwaHeadsetStatePresentHeadphone:
    case NuwaHeadsetStatePresentHeadset:
        if (ev == NuwaHeadsetEventRemove) {
            sm->state = NuwaHeadsetStateDebounceRemove;
            sm->timer_ms = NUWA_HEADSET_DEBOUNCE_REMOVE_MS;
            out->delay_ms = NUWA_HEADSET_DEBOUNCE_REMOVE_MS;
            return 0;
        }
        if (ev == NuwaHeadsetEventFsaError || ev == NuwaHeadsetEventRxError) {
            nh_emit_off(sm, out, NUWA_HEADSET_RX_POWER_DOWN_MS);
            sm->error_count++;
            sm->state = NuwaHeadsetStateError;
            return 1;
        }
        if (insert_ev && insert_acc != sm->accessory) {
            sm->accessory = insert_acc;
            out->gpio7_level = (int8_t)NUWA_HEADSET_GPIO_ACTIVE;
            out->rx_macro_enable = 0;
            out->hph_enable = 0;
            out->headset_mic_enable = 0;
            out->mbhc_enable = 0;
            out->delay_ms = NUWA_HEADSET_FSA_SETTLE_MS;
            nh_fsa_write(out, NUWA_HEADSET_FSA_REG_SWITCH,
                         insert_acc == NuwaHeadsetAccessoryHeadset ? NUWA_HEADSET_FSA_SWITCH_HEADSET
                                                                   : NUWA_HEADSET_FSA_SWITCH_HEADPHONE);
            nh_fsa_write(out, NUWA_HEADSET_FSA_REG_ENABLE, NUWA_HEADSET_FSA_ENABLE_ON);
            sm->rx_macro_on = 0;
            sm->hph_on = 0;
            sm->headset_mic_on = 0;
            sm->mbhc_on = 0;
            sm->state = NuwaHeadsetStateSwitching;
            return 1;
        }
        return 0;

    case NuwaHeadsetStateDebounceRemove:
        if (ev == NuwaHeadsetEventFsaError) {
            nh_emit_off(sm, out, NUWA_HEADSET_RX_POWER_DOWN_MS);
            sm->error_count++;
            sm->state = NuwaHeadsetStateError;
            return 1;
        }
        if (insert_ev) {
            sm->accessory = insert_acc;
            sm->state = NuwaHeadsetStateDebounceInsert;
            sm->timer_ms = NUWA_HEADSET_DEBOUNCE_INSERT_MS;
            out->delay_ms = NUWA_HEADSET_DEBOUNCE_INSERT_MS;
            return 0;
        }
        if (ev == NuwaHeadsetEventTimeout || elapsed_ms >= sm->timer_ms) {
            nh_emit_off(sm, out, NUWA_HEADSET_RX_POWER_DOWN_MS);
            sm->accessory = NuwaHeadsetAccessoryNone;
            sm->state = NuwaHeadsetStateDetached;
            return 1;
        }
        return 0;

    case NuwaHeadsetStateError:
        if (ev == NuwaHeadsetEventFsaReady) {
            sm->fsa_present = 1;
            sm->state = NuwaHeadsetStateDetached;
            return 0;
        }
        if (ev == NuwaHeadsetEventTimeout || elapsed_ms >= NUWA_HEADSET_ERROR_RETRY_MS) {
            out->probe_fsa = 1;
            out->delay_ms = NUWA_HEADSET_FSA_PROBE_MS;
            sm->probe_attempts++;
            sm->state = NuwaHeadsetStateProbing;
            return 1;
        }
        return 0;

    default:
        sm->state = NuwaHeadsetStateError;
        return 0;
    }
}

#ifdef __cplusplus
}
#endif
#endif
