// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of the battery manager codec, refresh cycle and power source mapping (package/ShengBattmgr.c) against a scripted firmware.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengBattmgr.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}

/* The scripted firmware: battery and USB property tables; a property marked failing answers with result 1. */
static int32_t battery[24], usb[8], board[256];
static uint32_t usb_set[8], usb_set_count, usb_set_result;
static uint32_t keyboard_set_count, keyboard_set_value, keyboard_set_result;
static uint32_t mtbf_set_count, mtbf_set_prop, mtbf_set_value, mtbf_set_result;
static uint32_t failing_usb = 0xffffffffu;
static int board_answers;  /* 0: the firmware refuses the board properties */
static uint32_t failing_battery = 0xffffffffu;
static unsigned asked_battery[24], asked_usb[8], asked_board[256];
enum { kFullFields = BmFields - 5, kFastFields = BmFields - 10 };
static uint32_t answer(const uint8_t *request, uint8_t *out)
{
    CHECK(le32(request) == SHENG_BATTMGR_OWNER && le32(request + 4) == SHENG_BATTMGR_TYPE_REQUEST && le32(request + 12) == 0);
    const uint32_t opcode = le32(request + 8), property = le32(request + 16);
    put32(out, SHENG_BATTMGR_OWNER); put32(out + 4, SHENG_BATTMGR_TYPE_REQUEST); put32(out + 8, opcode);
    put32(out + 12, property);
    if (opcode == SHENG_BATTMGR_OP_BATTERY_GET) {
        CHECK(property < 24);
        asked_battery[property]++;
        put32(out + 16, (uint32_t)battery[property]); put32(out + 20, property == failing_battery);
    } else if (opcode == SHENG_BATTMGR_OP_BOARD_GET) {
        CHECK(property < 256);
        asked_board[property]++;
        put32(out + 16, (uint32_t)board[property]); put32(out + 20, !board_answers);
    } else if (opcode == SHENG_BATTMGR_OP_BOARD_SET) {
        if (property == SHENG_BATTMGR_KEYBOARD_PLUGIN) {
            keyboard_set_value = le32(request + 20);
            keyboard_set_count++;
            put32(out + 16, keyboard_set_value); put32(out + 20, keyboard_set_result);
        } else {
            CHECK(property < 256);
            mtbf_set_prop = property;
            mtbf_set_value = le32(request + 20);
            mtbf_set_count++;
            if (!mtbf_set_result) board[property] = (int32_t)mtbf_set_value;
            put32(out + 16, mtbf_set_value); put32(out + 20, mtbf_set_result);
        }
    } else if (opcode == SHENG_BATTMGR_OP_USB_SET) {
        CHECK(property < 8);
        usb_set[property] = le32(request + 20);
        usb_set_count++;
        if (!usb_set_result) usb[property] = (int32_t)usb_set[property];
        put32(out + 16, usb_set[property]); put32(out + 20, usb_set_result);
    } else {
        CHECK(opcode == SHENG_BATTMGR_OP_USB_GET && property < 8);
        asked_usb[property]++;
        put32(out + 16, (uint32_t)usb[property]); put32(out + 20, property == failing_usb);
    }
    return 24;
}
/* Runs a cycle to its end; returns the number of requests. */
static unsigned run_cycle(ShengBattmgr *b)
{
    uint8_t request[SHENG_BATTMGR_REQUEST_BYTES], reply[24], spare[24];
    unsigned n = 0;
    for (;;) {
        const uint32_t length = sheng_battmgr_next(b, request);
        if (!length) break;
        CHECK(length == 24);
        CHECK(sheng_battmgr_next(b, spare) == 0);  /* one in flight */
        answer(request, reply);
        const int r = sheng_battmgr_receive(b, reply, 24);
        ++n;
        if (r == BmCycleDone) break;
        CHECK(r == BmAnswer);
    }
    return n;
}

/* Load one full refresh cycle with a scripted USB port (1 SDP, 2 DCP, 3 CDP) and voltage. */
static void load_port_cycle(ShengBattmgr *b, int32_t port, int32_t voltage_uv, uint32_t mtbf_ma, uint32_t mtbf_prop)
{
    sheng_battmgr_init(b);
    b->mtbf_target_ma = mtbf_ma;
    b->mtbf_prop = mtbf_prop;
    memset(board, 0, sizeof board);
    memset(asked_board, 0, sizeof asked_board);
    board_answers = 1;
    battery[0] = 1; battery[4] = 5000; battery[7] = 4200000; battery[9] = 0; battery[13] = 3000;
    usb[0] = 1; usb[1] = voltage_uv;
    usb[3] = 0; usb[4] = port == 3 ? 1500000 : port == 1 ? 900000 : 0;
    usb[5] = port == 3 ? 1500000 : port == 1 ? 900000 : 0;
    usb[6] = (int32_t)port; usb[7] = (int32_t)port;
    usb_set_count = 0; usb_set_result = 0;
    mtbf_set_count = mtbf_set_prop = mtbf_set_value = mtbf_set_result = 0;
    failing_battery = failing_usb = 0xffffffffu;
    sheng_battmgr_refresh(b, 1);
    run_cycle(b);
}

static void test_status_heartbeat(void)
{
    ShengBattmgr b;
    ShengBatterySnapshot s;
    load_port_cycle(&b, 6, 8931000, 0, 0);
    b.value[BmUsbMax] = 3000000;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_mv == 9000 && b.value[BmUsbVoltage] == 8931000 && s.adapter_watts == 27);
    CHECK(sheng_battmgr_should_notify_status(&b, &s, 0));
    for (unsigned ms = 2070; ms < 30000; ms += 2070) {
        b.value[BmUsbVoltage] = 8870000 + (int32_t)ms * 10;
        b.value[BmCurrent] -= 19000;
        b.value[BmTemperature]++;
        sheng_battmgr_snapshot(&b, &s);
        CHECK(!sheng_battmgr_should_notify_status(&b, &s, ms));
    }
    CHECK(!sheng_battmgr_should_notify_status(&b, &s, 29999));
    CHECK(sheng_battmgr_should_notify_status(&b, &s, 30000));
    CHECK(!sheng_battmgr_should_notify_status(&b, &s, 30001));
    b.value[BmUsbVoltage] = 12003000;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_mv == 12000 && sheng_battmgr_should_notify_status(&b, &s, 30002));
    b.value[BmUsbMax] = 0;
    b.value[BmUsbCurrent] = 1700000;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(sheng_battmgr_should_notify_status(&b, &s, 30003));
    b.value[BmUsbCurrent] = 1000000;  /* measured draw, not a new contract */
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!sheng_battmgr_should_notify_status(&b, &s, 30004));
    b.value[BmPowerMax] = 120;
    b.value[BmPdVerified] = 1;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_watts == 120 && sheng_battmgr_should_notify_status(&b, &s, 30005));
    b.value[BmCapacity] = 10000;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.charging && s.fully_charged && sheng_battmgr_should_notify_status(&b, &s, 30005));
    b.value[BmStatus] = 4;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.charging && s.fully_charged && sheng_battmgr_should_notify_status(&b, &s, 30006));
    b.value[BmUsbOnline] = 0;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.external && sheng_battmgr_should_notify_status(&b, &s, 30007));
    CHECK(!sheng_battmgr_should_notify_status(&b, &s, 60006));
    CHECK(sheng_battmgr_should_notify_status(&b, &s, 60007));

    static const int pd[][2] = {{-1, 0}, {4400, 5000}, {5600, 5000}, {7249, 7000}, {7250, 7500},
                                {8200, 9000}, {9800, 9000}, {11200, 12000}, {12800, 12000},
                                {14200, 15000}, {15800, 15000}, {19000, 20000}, {21000, 20000}};
    b.value[BmUsbOnline] = 1;
    b.value[BmUsbAdapter] = 8;
    for (unsigned i = 0; i < sizeof pd / sizeof pd[0]; ++i) {
        b.value[BmUsbVoltage] = pd[i][0] * 1000;
        sheng_battmgr_snapshot(&b, &s);
        CHECK(s.adapter_mv == pd[i][1]);
    }
    b.value[BmUsbAdapter] = 1;
    b.value[BmUsbVoltage] = 4599000;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_mv == 4599);  /* an SDP's sag is not a PD contract */
    b.value[BmUsbMax] = 900000;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(sheng_battmgr_should_notify_status(&b, &s, 60008));
    b.value[BmUsbVoltage] = 5001000;  /* 4 W -> 5 W by ADC rounding alone */
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_watts == 5 && !sheng_battmgr_should_notify_status(&b, &s, 60009));
}

int main(void)
{
    ShengBattmgr b;
    ShengBatterySnapshot s;
    uint8_t enable[SHENG_BATTMGR_ENABLE_BYTES], reply[24], request[24];
    CHECK(sheng_battmgr_enable_request(enable) == 28);
    CHECK(le32(enable) == 32778 && le32(enable + 4) == 1 && le32(enable + 8) == 4 && le32(enable + 20) == 1 && le32(enable + 24) == 100);

    /* On battery: 87.5 %, 3.95 V, -812 mA, 29.5 C, 3200 of 8600 mAh, design 8800, 37 cycles, 6 h left. */
    battery[0] = 2; battery[2] = 1; battery[4] = 8750; battery[7] = 3950000; battery[9] = 812000; battery[13] = 2950;
    battery[15] = 3200000; battery[18] = 8600000; battery[17] = 8800000; battery[16] = 37; battery[21] = 6 * 3600; battery[20] = -1;
    usb[0] = 0;
    sheng_battmgr_init(&b);
    CHECK(sheng_battmgr_next(&b, request) == 0);  /* no cycle yet */
    sheng_battmgr_refresh(&b, 0);                  /* the first cycle reads the slow fields anyway (minus 5 dual-cell fields) */
    CHECK(run_cycle(&b) == kFullFields && b.cycles_done == 1);
    CHECK(asked_battery[11] && (b.valid & (UINT64_C(1) << BmThermalLevelMax)));
    CHECK(!asked_board[0x8a] && !asked_board[0x8b] && !asked_board[0xa6] && !asked_board[0xa7] && !asked_board[0xa5]);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.present && !s.external && !s.charging && !s.fully_charged && !s.critical);
    CHECK(s.percent == 88 && s.charge_known && s.voltage_mv == 3950 && s.current_ma == -812 && s.temperature == 2950 && s.temperature_valid);
    CHECK(s.raw_mah == 3200 && s.full_mah == 8600 && s.design_mah == 8800 && s.cycles == 37);
    CHECK(s.time_to_empty_min == 360 && s.time_to_full_min == -1 && s.adapter_family == 0 && s.adapter_watts == 0);

    /* A plain refresh skips full, design, cycles, authentic and the 5 single-cell skipped fields. */
    memset(asked_battery, 0, sizeof asked_battery);
    sheng_battmgr_refresh(&b, 0);
    CHECK(run_cycle(&b) == kFastFields && !asked_battery[11] && !asked_battery[16] && !asked_battery[17] && !asked_battery[18]);
    CHECK(asked_battery[13] && asked_battery[15] && asked_battery[20] && asked_battery[21] && !asked_battery[19] && !asked_battery[14]);
    sheng_battmgr_refresh(&b, 1);
    CHECK(run_cycle(&b) == kFullFields);

    /* On a PD charger, charging: 9 V at 2.6 A in, 23 W; then full. */
    battery[0] = 1; usb[0] = 1; usb[6] = 6; usb[1] = 9000000; usb[3] = -2600000; battery[9] = -2400000; battery[20] = 1800;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.external && s.charging && !s.fully_charged && s.current_ma == 2400 && s.time_to_full_min == 30);
    CHECK(s.adapter_family == 0xe000400au && s.adapter_mv == 9000 && s.adapter_ma == 2600 && s.adapter_watts == 23);
    battery[0] = 4; battery[4] = 10000;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.fully_charged && !s.charging && s.percent == 100);
    usb[6] = 2;  /* a dedicated charging port */
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_family == 0xe0004004u);

    /* Critical on battery at 2 %. */
    usb[0] = 0; battery[0] = 2; battery[4] = 180;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 2 && s.critical);

    /* A failing property is an error and stays invalid; the cycle goes on. */
    failing_battery = 13;
    const uint32_t errors_before = b.errors;  /* the four active fast board properties this firmware refuses count too */
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(b.errors == errors_before + 5 && s.temperature == 0 && !((b.valid >> BmTemperature) & 1));
    failing_battery = 0xffffffffu;

    /* The fixed out-of-range temperature the firmware answers without a reading is no temperature. */
    battery[13] = 2000000;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.temperature_valid && s.temperature == 0);
    battery[13] = -4500;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.temperature_valid);
    battery[13] = 2950;

    /* On single-cell nuwa, BmCapacity is always primary and dual-gauge board queries are skipped; verify BmRealType PD
     * fallback and BmPdVerified adapter watts gating, plus snapshot fallback when gauge bits are already populated. */
    board_answers = 1;
    battery[4] = 2300;
    usb[0] = 1; usb[6] = 5; usb[7] = 5; usb[1] = 9000000; usb[3] = -2000000;
    board[0x07] = 6; board[0x33] = 120; board[0x18] = 0;  /* unverified PD: prefer measured 18 W over board max 120 W */
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 23 && s.charge_known && !s.critical);
    CHECK(s.adapter_family == 0xe000400au && s.adapter_watts == 18);
    board[0x18] = 1;  /* verified PD: use firmware adapter watts (120 W) */
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.adapter_family == 0xe000400au && s.adapter_watts == 120);
    /* Snapshot gauge fallback still works if BmCapacity is absent and gauge bits are populated. */
    usb[0] = 0; battery[0] = 2;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    b.valid |= UINT64_C(1) << BmThermalLevelMax;
    b.valid &= ~(UINT64_C(1) << BmCapacity);
    CHECK(b.valid & (UINT64_C(1) << BmThermalLevelMax));
    b.charge_known &= ~(UINT64_C(1) << BmCapacity);
    b.valid |= (UINT64_C(1) << BmGauge1Remaining) | (UINT64_C(1) << BmGauge1Full) | (UINT64_C(1) << BmGauge2Remaining) | (UINT64_C(1) << BmGauge2Full);
    b.value[BmGauge1Remaining] = 1000; b.value[BmGauge1Full] = 5000;
    b.value[BmGauge2Remaining] = 1000; b.value[BmGauge2Full] = 4800;
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 20 && s.charge_known && !s.critical);
    b.value[BmGauge2Remaining] = 4800;  /* rounds: 5800 * 100 / 9800 = 59.18 */
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 59);
    b.value[BmGauge1Remaining] = 5000; b.value[BmGauge2Remaining] = 4900;  /* more than full reads 100 */
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 100);
    b.valid &= ~((UINT64_C(1) << BmGauge1Remaining) | (UINT64_C(1) << BmGauge1Full) | (UINT64_C(1) << BmGauge2Remaining) | (UINT64_C(1) << BmGauge2Full));
    board_answers = 0;
    board[0x07] = 0; board[0x33] = 0; board[0x18] = 0;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(s.percent == 23 && s.charge_known && !s.critical);
    battery[4] = 180;

    /* A timeout skips the field in flight. */
    sheng_battmgr_refresh(&b, 0);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 16) == 0);
    sheng_battmgr_timeout(&b);
    CHECK(b.timeouts == 1 && !((b.valid >> BmStatus) & 1));
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 16) == 2);
    /* An answer to something else, a short one and another owner's are ignored and leave the request in flight. */
    const uint32_t ignored = b.ignored;
    answer(request, reply);
    put32(reply + 12, 9);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored);
    CHECK(sheng_battmgr_receive(&b, reply, 11) == BmIgnored);
    put32(reply, 32779);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored && b.ignored == ignored + 3);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    /* A notification during the cycle runs another cycle right after it. */
    uint8_t note[16];
    put32(note, SHENG_BATTMGR_OWNER); put32(note + 4, SHENG_BATTMGR_TYPE_NOTIFY); put32(note + 8, SHENG_BATTMGR_OP_NOTIFICATION);
    put32(note + 12, 0x80);
    CHECK(sheng_battmgr_receive(&b, note, 16) == BmNotified && b.refresh_wanted);
    const uint32_t done = b.cycles_done;
    run_cycle(&b);
    CHECK(b.cycles_done == done + 1 && !b.refresh_wanted && b.cursor == 0 && !b.in_flight);
    run_cycle(&b);
    CHECK(b.cycles_done == done + 2 && sheng_battmgr_next(&b, request) == 0);
    /* With no cycle running, a notification starts one at once; the enable answer is recognized. */
    CHECK(sheng_battmgr_receive(&b, note, 16) == BmNotified && sheng_battmgr_next(&b, request) == 24);
    uint8_t enabled[24];
    memcpy(enabled, enable, 12);
    CHECK(sheng_battmgr_receive(&b, enabled, 24) == BmEnabled && b.enabled);
    /* A timeout on the last field ends the cycle. */
    sheng_battmgr_init(&b);
    sheng_battmgr_refresh(&b, 1);
    for (unsigned i = 0; i < kFullFields; ++i) {CHECK(sheng_battmgr_next(&b, request) == 24); sheng_battmgr_timeout(&b);}
    CHECK(b.cycles_done == 1 && b.timeouts == kFullFields && sheng_battmgr_next(&b, request) == 0);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.present && !s.external && s.percent == 0 && s.time_to_empty_min == -1);

    /* Keyboard attachment precedes reads, coalesces changes and survives an in-flight older state. */
    sheng_battmgr_init(&b);
    CHECK(b.keyboard_wanted == -1 && b.keyboard_acked == -1 && b.keyboard_in_flight == -1);
    sheng_battmgr_keyboard(&b, 1);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == 0x51 && le32(request + 16) == 0xe4 && le32(request + 20) == 1);
    CHECK(sheng_battmgr_next(&b, reply) == 0);
    sheng_battmgr_keyboard(&b, 0);  /* detach before the attach reply */
    answer(request, reply);
    put32(reply + 12, 0xe3);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored && b.keyboard_in_flight == 1);
    put32(reply + 12, 0xe4);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.keyboard_acked == 1);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 20) == 0);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.keyboard_acked == 0);
    run_cycle(&b); run_cycle(&b);
    CHECK(b.keyboard_sets == 2 && keyboard_set_count == 2 && !keyboard_set_value);
    sheng_battmgr_keyboard(&b, 1); sheng_battmgr_keyboard(&b, 0);  /* latest state already acknowledged */
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) != 0x51);
    sheng_battmgr_timeout(&b); run_cycle(&b); run_cycle(&b);

    /* A timed-out write may have taken effect: reverting to the previous state still needs an explicit write. */
    sheng_battmgr_init(&b); sheng_battmgr_keyboard(&b, 0);
    CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    run_cycle(&b); run_cycle(&b);
    sheng_battmgr_keyboard(&b, 1); CHECK(sheng_battmgr_next(&b, request) == 24);
    sheng_battmgr_keyboard(&b, 0); sheng_battmgr_timeout(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == 0x51 && !le32(request + 20));
    answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    run_cycle(&b); run_cycle(&b);

    /* Timeout/error retries are bounded; reads continue and the periodic refresh retries later. */
    sheng_battmgr_init(&b); sheng_battmgr_keyboard(&b, 1);
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == 0x51);
        sheng_battmgr_timeout(&b);
    }
    CHECK(b.keyboard_tries == 3 && b.keyboard_result == -60);
    CHECK(run_cycle(&b) == kFullFields && b.keyboard_acked == -1);
    keyboard_set_result = 1;
    sheng_battmgr_refresh(&b, 0);
    CHECK(run_cycle(&b) == kFastFields + 3 && b.keyboard_tries == 3 && b.keyboard_result == 1);
    keyboard_set_result = 0;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b); run_cycle(&b);
    CHECK(b.keyboard_acked == 1 && b.keyboard_sets == 1);
    /* Reconnection creates a fresh queue and replays the last observed physical state. */
    sheng_battmgr_init(&b); sheng_battmgr_keyboard(&b, 1);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == 0x51);
    answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    run_cycle(&b); run_cycle(&b);

    /* Missing readings stay unknown; a transient failure preserves the last confirmed charger state. */
    sheng_battmgr_init(&b); sheng_battmgr_snapshot(&b, &s);
    CHECK(!s.external_known && !s.status_known && !s.charging);
    usb[0] = 1; usb[6] = 6; usb[7] = 6; battery[0] = 1;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s); CHECK(s.external_known && s.status_known && s.external && s.charging);
    failing_battery = 0; failing_usb = 0;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s);
    CHECK(!(b.valid & (UINT64_C(1) << BmStatus)) && !(b.valid & (UINT64_C(1) << BmUsbOnline)));
    CHECK(s.external_known && s.status_known && s.external && s.charging);
    failing_battery = failing_usb = 0xffffffffu;
    usb[0] = 0; battery[0] = 2;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s); CHECK(s.external_known && !s.external && !s.charging);
    usb[0] = 1; battery[0] = 1;
    sheng_battmgr_refresh(&b, 0); run_cycle(&b);
    sheng_battmgr_refresh(&b, 0);
    CHECK(sheng_battmgr_next(&b, request) == 24); sheng_battmgr_timeout(&b);
    while (b.cursor != BmUsbOnline) {
        CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply);
        CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    }
    CHECK(sheng_battmgr_next(&b, request) == 24); sheng_battmgr_timeout(&b); run_cycle(&b);
    sheng_battmgr_snapshot(&b, &s); CHECK(s.external && s.charging);

    /* A computer's standard port (SDP) at 100 mA: after the cycle the limit goes up to 900 mA, once; the next cycle reads it back. */
    sheng_battmgr_init(&b);
    usb[0] = 1; usb[6] = 1; usb[7] = 1; usb[5] = 100000; usb_set_count = 0; usb_set_result = 0;
    sheng_battmgr_refresh(&b, 1);
    CHECK(run_cycle(&b) == kFullFields && b.limit_due == 900000);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_USB_SET && le32(request + 16) == 5);
    CHECK(le32(request + 20) == 900000 && sheng_battmgr_next(&b, reply) == 0);  /* one in flight */
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.limit_sets == 1 && !b.limit_result && b.cursor == 0);
    run_cycle(&b);
    CHECK(usb_set_count == 1 && b.value[BmUsbLimit] == 900000 && !b.limit_due);
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    CHECK(usb_set_count == 1);
    /* A firmware that keeps a lower limit (its own current limiting) is asked three times per port type, no more. */
    usb[5] = 500000; usb_set_result = 0;
    for (unsigned i = 0; i < 6; ++i) {
        sheng_battmgr_refresh(&b, 0);
        run_cycle(&b);
        usb[5] = 500000;
        if (b.limit_due) {CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply); usb[5] = 500000; sheng_battmgr_receive(&b, reply, 24);}
    }
    CHECK(usb_set_count == 3 && b.limit_tries == 3);
    /* A charging downstream port (CDP) asks for 1.5 A, tries counted afresh; a dedicated charger and an unset value ask for nothing. */
    usb[7] = 3; usb[6] = 3;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    CHECK(b.limit_due == 1500000 && b.limit_tries == 0);
    /* a refused set and a timed-out one count as tries */
    usb_set_result = 7;
    CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.limit_result == 7 && b.limit_sets == 3);
    run_cycle(&b);
    CHECK(b.limit_due == 1500000 && sheng_battmgr_next(&b, request) == 24);
    sheng_battmgr_timeout(&b);
    CHECK(b.limit_result == -60 && !b.limit_in_flight && b.limit_tries == 2);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored);  /* an answer to a set nobody waits for */
    usb[7] = 2; usb[6] = 2;
    sheng_battmgr_refresh(&b, 0);
    run_cycle(&b);
    CHECK(!b.limit_due);
    sheng_battmgr_init(&b);
    b.sdp_limit_ua = 0;
    usb[7] = 1; usb[6] = 1; usb[5] = 100000;
    sheng_battmgr_refresh(&b, 1);
    run_cycle(&b);
    CHECK(!b.limit_due && sheng_battmgr_next(&b, request) == 0);
    /* USB BC1.2 SDP MTBF keepalive: op=0x50 probe -> op=0x51 write 1500 mA -> op=0x50 readback. */
    sheng_battmgr_init(&b);
    CHECK(b.mtbf_target_ma == 0 && b.mtbf_prop == SHENG_BATTMGR_MTBF_DEFAULT_PROP);
    CHECK(b.mtbf_value == -1 && b.mtbf_read_result == -1 && b.mtbf_write_result == -1);
    load_port_cycle(&b, 1, 4850000, 1500, 0x55);
    CHECK(!b.limit_due && b.mtbf_target_ma == 1500 && b.mtbf_prop == 0x55 && !b.mtbf_confirmed && b.mtbf_in_flight == 0);
    sheng_battmgr_keepalive(&b);
    CHECK(b.mtbf_phase == 1);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET && le32(request + 16) == 0x55 && le32(request + 20) == 0);
    CHECK(sheng_battmgr_next(&b, reply) == 0 && b.mtbf_in_flight == 1 && b.mtbf_reads == 1);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.mtbf_confirmed && b.mtbf_value == 0 && b.mtbf_read_result == 0 && b.mtbf_phase == 2 && !b.mtbf_in_flight && b.mtbf_writes == 0);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET && le32(request + 16) == 0x55 && le32(request + 20) == 1500);
    CHECK(sheng_battmgr_next(&b, reply) == 0 && b.mtbf_in_flight == 2 && b.mtbf_writes == 1);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.mtbf_write_result == 0 && b.mtbf_sets == 1 && b.mtbf_write_failures == 0 && b.mtbf_phase == 3 && !b.mtbf_in_flight);
    CHECK(board[0x55] == 1500 && mtbf_set_count == 1 && mtbf_set_prop == 0x55 && mtbf_set_value == 1500);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET && le32(request + 16) == 0x55);
    CHECK(b.mtbf_in_flight == 3 && b.mtbf_reads == 2);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.mtbf_readbacks == 1 && b.mtbf_value == 1500 && b.mtbf_phase == 0 && !b.mtbf_in_flight);
    /* Once confirmed, the periodic keepalive goes straight to the write and readback. */
    sheng_battmgr_keepalive(&b);
    CHECK(b.mtbf_phase == 2);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET && le32(request + 16) == 0x55 && le32(request + 20) == 1500);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.mtbf_sets == 2 && b.mtbf_phase == 3);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET && le32(request + 16) == 0x55);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.mtbf_readbacks == 2 && b.mtbf_reads == 3 && b.mtbf_value == 1500 && mtbf_set_count == 2);

    /* The contradictory wh1stl3 0x5D constant and the target are configurable. */
    load_port_cycle(&b, 1, 5000000, 1800, SHENG_BATTMGR_MTBF_PROP_5D);
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET && le32(request + 16) == 0x5d);
    answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET && le32(request + 16) == 0x5d && le32(request + 20) == 1800);
    answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    CHECK(mtbf_set_count == 1 && mtbf_set_prop == 0x5d && mtbf_set_value == 1800 && board[0x5d] == 1800);

    /* Keepalive is SDP-only, USB-voltage-gated (>=4600 mV), online-gated and opt-out (target 0). */
    load_port_cycle(&b, 1, 5000000, 0, 0x55);
    sheng_battmgr_keepalive(&b);
    CHECK(b.mtbf_phase == 0 && sheng_battmgr_next(&b, request) == 0 && b.mtbf_reads == 0 && b.mtbf_writes == 0);
    load_port_cycle(&b, 3, 5000000, 1500, 0x55);
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 0 && b.mtbf_phase == 0 && b.mtbf_reads == 0 && b.mtbf_writes == 0);
    load_port_cycle(&b, 2, 5000000, 1500, 0x55);
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 0 && b.mtbf_phase == 0 && b.mtbf_reads == 0 && b.mtbf_writes == 0);
    load_port_cycle(&b, 1, 4590000, 1500, 0x55);
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 0 && b.mtbf_phase == 0 && b.mtbf_reads == 0 && b.mtbf_writes == 0);
    load_port_cycle(&b, 1, 4600000, 1500, 0x55);
    b.value[BmUsbOnline] = 0; b.valid |= UINT64_C(1) << BmUsbOnline;
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 0 && b.mtbf_phase == 0 && b.mtbf_reads == 0);

    /* Prop5 SDP fallback still works when the board adapter type is 0 while the USB type is SDP. */
    load_port_cycle(&b, 1, 5000000, 0, 0x55);
    usb[7] = 0; usb[6] = 1; usb[5] = 100000;
    sheng_battmgr_refresh(&b, 1); run_cycle(&b);
    CHECK(b.limit_due == 900000);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_USB_SET && le32(request + 16) == 5 && le32(request + 20) == 900000);
    answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);

    /* The read probe prevents a blind write: refused or implausible properties are never written. */
    load_port_cycle(&b, 1, 5000000, 1500, 0x55);
    board_answers = 0;
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET && le32(request + 16) == 0x55);
    answer(request, reply);
    const uint32_t errors_before_probe = b.errors, mtbf_errors_before = b.mtbf_errors;
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.mtbf_rejected && !b.mtbf_confirmed && b.mtbf_read_result != 0 && b.mtbf_phase == 0 && b.errors == errors_before_probe + 1 && b.mtbf_errors == mtbf_errors_before + 1);
    sheng_battmgr_keepalive(&b);
    CHECK(b.mtbf_phase == 0 && sheng_battmgr_next(&b, request) == 0 && mtbf_set_count == 0);
    load_port_cycle(&b, 1, 5000000, 1500, 0x55);
    board[0x55] = (int32_t)0xdeadbeefu;
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.mtbf_rejected && !b.mtbf_confirmed && b.mtbf_phase == 0 && b.mtbf_errors == 1 && mtbf_set_count == 0);
    sheng_battmgr_keepalive(&b);
    CHECK(b.mtbf_phase == 0 && sheng_battmgr_next(&b, request) == 0);

    /* Wrong-property reply is ignored; probe and write timeouts are counted and bounded. */
    load_port_cycle(&b, 1, 5000000, 1500, 0x55);
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_GET);
    answer(request, reply);
    put32(reply + 12, 0x56);
    const uint32_t ignored_before = b.ignored;
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmIgnored && b.ignored == ignored_before + 1 && b.mtbf_in_flight == 1);
    const uint32_t timeouts_before = b.timeouts, mtbf_errors_before_timeout = b.mtbf_errors;
    sheng_battmgr_timeout(&b);
    CHECK(b.timeouts == timeouts_before + 1 && b.mtbf_errors == mtbf_errors_before_timeout + 1 && b.mtbf_read_result == -60 && b.mtbf_phase == 0 && !b.mtbf_in_flight);
    CHECK(sheng_battmgr_next(&b, request) == 0);

    /* Write refusal and write timeout stop at three failures per port type; a port-type change resets them. */
    load_port_cycle(&b, 1, 5000000, 1500, 0x55);
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    mtbf_set_result = 7;
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET);
    answer(request, reply);
    CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer && b.mtbf_write_result == 7 && b.mtbf_write_failures == 1 && b.mtbf_sets == 0 && b.mtbf_phase == 0 && b.mtbf_errors == 1);
    for (unsigned i = 0; i < 2; ++i) {
        sheng_battmgr_keepalive(&b);
        CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET);
        answer(request, reply);
        CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    }
    CHECK(b.mtbf_write_failures == 3 && mtbf_set_count == 3);
    mtbf_set_result = 0;
    sheng_battmgr_keepalive(&b);
    CHECK(b.mtbf_phase == 0 && sheng_battmgr_next(&b, request) == 0);
    usb[7] = 2; usb[6] = 2; usb[5] = 0;
    sheng_battmgr_refresh(&b, 1); run_cycle(&b);
    CHECK(b.mtbf_port == 2 && b.mtbf_write_failures == 0 && !b.mtbf_rejected);
    /* Write timeout */
    load_port_cycle(&b, 1, 5000000, 1500, 0x55);
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24); answer(request, reply); CHECK(sheng_battmgr_receive(&b, reply, 24) == BmAnswer);
    sheng_battmgr_keepalive(&b);
    CHECK(sheng_battmgr_next(&b, request) == 24 && le32(request + 8) == SHENG_BATTMGR_OP_BOARD_SET);
    const uint32_t mtbf_errors_before_write_timeout = b.mtbf_errors;
    sheng_battmgr_timeout(&b);
    CHECK(b.mtbf_write_result == -60 && b.mtbf_write_failures == 1 && b.mtbf_errors == mtbf_errors_before_write_timeout + 1 && b.mtbf_phase == 0 && !b.mtbf_in_flight);

    test_status_heartbeat();
    printf("PASS battery manager: %u checks\n", checks);
    return 0;
}
