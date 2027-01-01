/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The battery manager the audio DSP runs (PMIC GLINK, channel "PMIC_RTR_ADSP_APPS"): messages start with a 12-byte header (owner, type,
 * opcode); a property read is a request {battery 0, property, 0} answered by {property, value, result}; the DSP also sends notifications
 * when something changed. This is the message codec, the refresh cycle (one request in flight, the next one only when it is answered
 * or the owner's timer gives up on it) and the mapping to what iOS reads from a power source. No I/O, no waits: the owner sends the
 * bytes and feeds back what arrives. Charging itself stays with the DSP firmware; settings written here are keyboard attachment and the USB input current
 * limit on a computer's port, which the firmware keeps low until the host side asks for more (as a USB device stack does once the
 * port configured it). */
#ifndef SHENG_BATTMGR_H
#define SHENG_BATTMGR_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_BATTMGR_OWNER 32778u  /* the battery manager; 32779 is the USB-C port manager on the same channel */
#define SHENG_BATTMGR_TYPE_REQUEST 1u
#define SHENG_BATTMGR_TYPE_NOTIFY 2u
#define SHENG_BATTMGR_OP_REQUEST_NOTIFICATION 0x04u
#define SHENG_BATTMGR_OP_NOTIFICATION 0x07u
#define SHENG_BATTMGR_OP_BATTERY_GET 0x30u
#define SHENG_BATTMGR_OP_BATTERY_SET 0x31u
#define SHENG_BATTMGR_PROP_THERMAL_LEVEL 10u
#define SHENG_BATTMGR_PROP_THERMAL_LEVEL_MAX 11u
#define SHENG_BATTMGR_PROP_CHARGE_CURRENT 12u
#define SHENG_BATTMGR_FCC_MIN_UA 300000u
#define SHENG_BATTMGR_FCC_DEFAULT_UA 22000000u
#define SHENG_BATTMGR_THERMAL_MAX_DEFAULT 15u
#define SHENG_BATTMGR_OP_USB_GET 0x32u
#define SHENG_BATTMGR_OP_USB_SET 0x33u
#define SHENG_BATTMGR_OP_BOARD_GET 0x50u  /* the board's own properties, same request and answer shape: fuel gauges, charger state */
#define SHENG_BATTMGR_OP_BOARD_SET 0x51u
#define SHENG_BATTMGR_KEYBOARD_PLUGIN 0xe4u
#define SHENG_BATTMGR_REQUEST_BYTES 24u
#define SHENG_BATTMGR_ENABLE_BYTES 28u
/* USB BC1.2 SDP/MTBF current keepalive through the board's own properties (op=0x51).
 * wh1stl3/UniXNU-nuwa used property 0x55 on real hardware (op=0x50 readback 55=1500,
 * SDP icl 100->500 mA) while a later HEAD commit switched the constant to 0x5D and
 * its own test still expected 0x55. Keep the property configurable; the default is
 * the hardware-observed 0x55. Before the first write the code probes op=0x50 and
 * only writes when the property answers success and a plausible 0..5000 mA value. */
#define SHENG_BATTMGR_MTBF_DEFAULT_MA 1500u
#define SHENG_BATTMGR_MTBF_DEFAULT_PROP 0x55u
#define SHENG_BATTMGR_MTBF_PROP_5D 0x5Du
#define SHENG_BATTMGR_MTBF_PROP_61 0x61u
#define SHENG_BATTMGR_MTBF_MAX_MA 3000u
#define SHENG_BATTMGR_MTBF_MIN_UV 4600000
#define SHENG_BATTMGR_MTBF_PLAUSIBLE_MAX 5000u

/* The fields one refresh reads, in order (at most 64: valid has a bit per field). */
enum {
    BmStatus, BmPresent, BmCapacity, BmVoltage, BmCurrent, BmTemperature, BmCharge, BmUsbOnline, BmUsbType, BmUsbVoltage,
    BmUsbCurrent, BmTimeToEmpty, BmTimeToFull, BmGauge1Remaining, BmGauge1Full, BmGauge2Remaining, BmGauge2Full, BmFull, BmDesign,
    BmCycles,
    /* the charger's state: port type as charger detection saw it, input current limit and the most the port offers (uA), charge type,
     * thermal level, the charge current the charger runs, the board's view of the adapter (type, watts, PD authenticated), battery
     * authentication of both cells, input suspended */
    BmUsbAdapter, BmUsbLimit, BmUsbMax, BmChargeType, BmThermalLevel, BmChargeCurrent, BmRealType, BmPowerMax, BmPdVerified,
    BmAuthentic, BmSlaveAuthentic, BmInputSuspend, BmThermalLevelMax, BmFields
};

#define SHENG_BATTMGR_STATUS_HEARTBEAT_MS 30000u

/* Power-source changes that warrant an immediate broadcast, not instantaneous ADC readings. */
typedef struct {
    int present, percent, critical, external_known, external, status_known, charging, fully_charged;
    uint32_t adapter_family;
    int adapter_mv, rated_ma, rated_watts;
} ShengBatteryStatusKey;

typedef struct {
    int32_t value[BmFields];
    uint64_t valid;               /* bit per field in the latest refresh */
    uint64_t charge_known;        /* last successful status/USB-online readings survive transient errors */
    uint8_t cursor, in_flight, enabled, slow_due;
    uint32_t cycles_done, responses, notifications, errors, timeouts, ignored;
    uint32_t refresh_wanted;      /* a notification asked for a new cycle while one ran */
    int last_timeout;             /* the field the last timeout skipped, -1 none */
    /* the input current limit on a computer's port: what a standard port (SDP) gets, 0 to leave the firmware's; the port type the
     * tries count for; the value due to be sent, the one in flight, tries for this port type, sets the firmware took, the last result
     * (the firmware's, or -60 timed out) */
    uint32_t sdp_limit_ua;
    int32_t limit_port;
    uint32_t limit_due, limit_in_flight, limit_tries, limit_sets;
    int32_t limit_result;
    /* USB BC1.2 SDP MTBF current keepalive (1500 mA): target in mA (0 off), board property ID,
     * phase (0 idle, 1 op=0x50 probe read, 2 op=0x51 write, 3 op=0x50 readback) and the stage
     * in flight (0 none, 1 probe, 2 write, 3 readback). The probe must succeed with a plausible
     * value before the first write; a refused/implausible probe marks the property rejected. */
    uint32_t mtbf_target_ma, mtbf_prop;
    uint8_t mtbf_phase, mtbf_in_flight, mtbf_confirmed, mtbf_rejected, mtbf_write_failures;
    int32_t mtbf_port;
    uint32_t mtbf_reads, mtbf_writes, mtbf_sets, mtbf_readbacks, mtbf_errors;
    int32_t mtbf_value, mtbf_read_result, mtbf_write_result;
    int8_t keyboard_wanted, keyboard_acked, keyboard_in_flight; /* -1 unknown/none, 0 detached, 1 attached */
    uint8_t keyboard_tries;
    uint32_t keyboard_sets;
    int32_t keyboard_result;
    /* OP_BATTERY_SET support. No writes unless explicitly queued. */
    int8_t thermal_wanted, thermal_acked, thermal_in_flight;
    uint8_t thermal_tries, fcc_tries;
    uint32_t thermal_sets, fcc_sets;
    int32_t thermal_result, fcc_result;
    uint32_t fcc_wanted, fcc_acked, fcc_in_flight;
    ShengBatteryStatusKey last_status;
    uint64_t last_notify_ms;
    uint8_t status_notified;
} ShengBattmgr;

/* What a power source shows. Temperatures are hundredths of a degree Celsius, as the firmware reports them. The charge comes from the
 * board's two fuel gauges (remaining over full, both summed) when they answer, else from the battery's capacity property; the board
 * reports the current with discharge positive, the power source with charge positive. */
typedef struct {
    int present, external, charging, fully_charged, critical;
    int percent;                  /* 0..100 */
    int charge_known;             /* percent comes from a reading, not a default */
    int external_known, status_known; /* unknown charger state must not publish a disconnect */
    int voltage_mv, current_ma;   /* current: positive while the battery takes charge */
    int temperature, temperature_valid;  /* valid: a reading in the range a battery can have */
    int raw_mah, full_mah, design_mah, cycles;
    int time_to_empty_min, time_to_full_min;  /* -1 unknown */
    uint32_t adapter_family;      /* kIOPSFamilyCode value, 0 when no adapter */
    int adapter_mv, adapter_ma, adapter_watts;
} ShengBatterySnapshot;

enum {BmIgnored = 0, BmAnswer = 1, BmCycleDone = 2, BmNotified = 3, BmEnabled = 4};

void sheng_battmgr_init(ShengBattmgr *b);
int sheng_battmgr_busy(const ShengBattmgr *b);
uint32_t sheng_battmgr_thermal_level_max(const ShengBattmgr *b);
void sheng_battmgr_set_thermal_level(ShengBattmgr *b, int level);
void sheng_battmgr_set_fcc_ua(ShengBattmgr *b, uint32_t fcc_ua);
/* Queue the latest cover state. Calls are serialized by the battery work loop. */
void sheng_battmgr_keyboard(ShengBattmgr *b, int attached);
/* Arm the periodic MTBF current keepalive (SDP only, USB voltage >= 4600 mV). */
void sheng_battmgr_keepalive(ShengBattmgr *b);
/* The notification enable request (sent once the channel is up). */
uint32_t sheng_battmgr_enable_request(uint8_t out[SHENG_BATTMGR_ENABLE_BYTES]);
/* Starts a refresh cycle (no effect while one runs: it is remembered and runs after). slow: also the fields that hardly change. */
void sheng_battmgr_refresh(ShengBattmgr *b, int slow);
/* The next request: the latest keyboard state, a due input current limit, or the running cycle's next field; 0 when nothing is to be
 * sent now (one in flight, or nothing due). */
uint32_t sheng_battmgr_next(ShengBattmgr *b, uint8_t out[SHENG_BATTMGR_REQUEST_BYTES]);
/* The owner's request timer ran out: the field is skipped (a limit set counts as tried). */
void sheng_battmgr_timeout(ShengBattmgr *b);
/* A message from the channel; returns one of the Bm* results. */
int sheng_battmgr_receive(ShengBattmgr *b, const uint8_t *data, uint32_t length);
/* The power source values from the fields read so far. */
void sheng_battmgr_snapshot(const ShengBattmgr *b, ShengBatterySnapshot *s);
/* Call once per publishable snapshot. Records the last broadcast, not the last sample. */
int sheng_battmgr_should_notify_status(ShengBattmgr *b, const ShengBatterySnapshot *s, uint64_t now_ms);

#ifdef __cplusplus
}
#endif
#endif
