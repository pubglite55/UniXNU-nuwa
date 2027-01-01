/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "ShengBattmgr.h"

/* Battery properties as this board's firmware numbers them (one more after charge control limit max than the common list): status 0,
 * health 1, present 2, charge type 3, capacity 4 (hundredths of a percent), SOH 5, OCV 6, voltage now 7 (uV), voltage max 8, current
 * now 9 (uA), thermal level 10, its max 11, charge current 12 (uA), temperature 13 (hundredths of a degree), technology 14, charge
 * counter 15 (uAh), cycle count 16, full design 17 (uAh), full 18 (uAh), model 19 (a string), time to full 20 (s), time to empty 21 (s).
 * USB: online 0, voltage now 1 (uV), voltage max 2, current now 3 (uA), current max 4, input current limit 5, type 6, adapter type 7.
 * Board: battery authenticated 3, adapter type 7, PD adapter authenticated 0x18, input suspended 0x2a, adapter watts 0x33, the fuel
 * gauges 0x8a/0x8b and 0xa6/0xa7, second cell authenticated 0xa5. */
static const struct {uint8_t opcode, property, slow;} kFields[BmFields] = {
    [BmStatus] = {SHENG_BATTMGR_OP_BATTERY_GET, 0, 0},
    [BmPresent] = {SHENG_BATTMGR_OP_BATTERY_GET, 2, 0},
    [BmCapacity] = {SHENG_BATTMGR_OP_BATTERY_GET, 4, 0},
    [BmVoltage] = {SHENG_BATTMGR_OP_BATTERY_GET, 7, 0},
    [BmCurrent] = {SHENG_BATTMGR_OP_BATTERY_GET, 9, 0},
    [BmTemperature] = {SHENG_BATTMGR_OP_BATTERY_GET, 13, 0},
    [BmCharge] = {SHENG_BATTMGR_OP_BATTERY_GET, 15, 0},
    [BmUsbOnline] = {SHENG_BATTMGR_OP_USB_GET, 0, 0},
    [BmUsbType] = {SHENG_BATTMGR_OP_USB_GET, 6, 0},
    [BmUsbVoltage] = {SHENG_BATTMGR_OP_USB_GET, 1, 0},
    [BmUsbCurrent] = {SHENG_BATTMGR_OP_USB_GET, 3, 0},
    [BmTimeToEmpty] = {SHENG_BATTMGR_OP_BATTERY_GET, 21, 0},
    [BmTimeToFull] = {SHENG_BATTMGR_OP_BATTERY_GET, 20, 0},
    /* the fuel gauges: remaining and full charge of each (mAh) */
    [BmGauge1Remaining] = {SHENG_BATTMGR_OP_BOARD_GET, 0x8a, 0},
    [BmGauge1Full] = {SHENG_BATTMGR_OP_BOARD_GET, 0x8b, 0},
    [BmGauge2Remaining] = {SHENG_BATTMGR_OP_BOARD_GET, 0xa6, 0},
    [BmGauge2Full] = {SHENG_BATTMGR_OP_BOARD_GET, 0xa7, 0},
    [BmFull] = {SHENG_BATTMGR_OP_BATTERY_GET, 18, 1},
    [BmDesign] = {SHENG_BATTMGR_OP_BATTERY_GET, 17, 1},
    [BmCycles] = {SHENG_BATTMGR_OP_BATTERY_GET, 16, 1},
    [BmUsbAdapter] = {SHENG_BATTMGR_OP_USB_GET, 7, 0},
    [BmUsbLimit] = {SHENG_BATTMGR_OP_USB_GET, 5, 0},
    [BmUsbMax] = {SHENG_BATTMGR_OP_USB_GET, 4, 0},
    [BmChargeType] = {SHENG_BATTMGR_OP_BATTERY_GET, 3, 0},
    [BmThermalLevel] = {SHENG_BATTMGR_OP_BATTERY_GET, 10, 0},
    [BmChargeCurrent] = {SHENG_BATTMGR_OP_BATTERY_GET, 12, 0},
    [BmRealType] = {SHENG_BATTMGR_OP_BOARD_GET, 0x07, 0},
    [BmPowerMax] = {SHENG_BATTMGR_OP_BOARD_GET, 0x33, 0},
    [BmPdVerified] = {SHENG_BATTMGR_OP_BOARD_GET, 0x18, 0},
    [BmAuthentic] = {SHENG_BATTMGR_OP_BOARD_GET, 0x03, 1},
    [BmSlaveAuthentic] = {SHENG_BATTMGR_OP_BOARD_GET, 0xa5, 1},
    [BmInputSuspend] = {SHENG_BATTMGR_OP_BOARD_GET, 0x2a, 0},
    [BmThermalLevelMax] = {SHENG_BATTMGR_OP_BATTERY_GET, SHENG_BATTMGR_PROP_THERMAL_LEVEL_MAX, 1},
};
#define NO_CYCLE 0xff

static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void header(uint8_t *out, uint32_t opcode)
{
    put32(out, SHENG_BATTMGR_OWNER);
    put32(out + 4, SHENG_BATTMGR_TYPE_REQUEST);
    put32(out + 8, opcode);
}

void sheng_battmgr_init(ShengBattmgr *b)
{
    for (unsigned i = 0; i < sizeof *b; ++i) ((uint8_t *)b)[i] = 0;
    b->cursor = NO_CYCLE;
    b->thermal_wanted = b->thermal_acked = b->thermal_in_flight = -1;
    b->last_timeout = -1;
    b->sdp_limit_ua = 900000;  /* a configured USB 3 port's 900 mA; the firmware's current limiting backs off if the port sags */
    b->limit_port = -1;
    b->keyboard_wanted = b->keyboard_acked = b->keyboard_in_flight = -1;
    b->mtbf_prop = SHENG_BATTMGR_MTBF_DEFAULT_PROP;
    b->mtbf_port = -1;
    b->mtbf_value = b->mtbf_read_result = b->mtbf_write_result = -1;
}

void sheng_battmgr_keyboard(ShengBattmgr *b, int attached)
{
    attached = attached != 0;
    if (b->keyboard_wanted == attached) return;
    b->keyboard_wanted = (int8_t)attached;
    b->keyboard_tries = 0;
    sheng_battmgr_refresh(b, 0);
}

uint32_t sheng_battmgr_enable_request(uint8_t out[SHENG_BATTMGR_ENABLE_BYTES])
{
    header(out, SHENG_BATTMGR_OP_REQUEST_NOTIFICATION);
    put32(out + 12, 0);    /* battery 0 */
    put32(out + 16, 0);    /* power state */
    put32(out + 20, 1);    /* low capacity notification threshold, percent */
    put32(out + 24, 100);  /* high */
    return SHENG_BATTMGR_ENABLE_BYTES;
}

static int skip_field(unsigned cursor)
{
    /* Xiaomi 13 Pro (nuwa) is single-cell (no dual fuel gauges or tablet keyboard cover); skip sheng-tablet-only board fields
     * so unsupported properties do not stall refresh cycles with 2 s timeouts. */
    return cursor == BmGauge1Remaining || cursor == BmGauge1Full ||
           cursor == BmGauge2Remaining || cursor == BmGauge2Full ||
           cursor == BmSlaveAuthentic;
}

static void skip_to_wanted(ShengBattmgr *b)
{
    while (b->cursor < BmFields && (skip_field(b->cursor) || (kFields[b->cursor].slow && !b->slow_due))) b->cursor++;
}

static void advance(ShengBattmgr *b)
{
    b->in_flight = 0;
    b->cursor++;
    skip_to_wanted(b);
}

static int usb_port(const ShengBattmgr *b)
{
    const int adapter = ((b->valid >> BmUsbAdapter) & 1u) ? b->value[BmUsbAdapter] : 0;
    if (adapter > 0) return adapter;
    return ((b->valid >> BmUsbType) & 1u) ? b->value[BmUsbType] : 0;
}

/* Reset MTBF retry state when the USB port type changes (unplug/replug or SDP<->CDP). */
static void mtbf_port_sync(ShengBattmgr *b)
{
    const int port = usb_port(b);
    if (port != b->mtbf_port) {
        b->mtbf_port = port;
        b->mtbf_write_failures = 0;
        b->mtbf_rejected = 0;
        if (!b->mtbf_in_flight) b->mtbf_phase = 0;
    }
}

static int mtbf_applicable(const ShengBattmgr *b)
{
    if (!b->mtbf_target_ma || b->mtbf_rejected || b->mtbf_write_failures >= 3) return 0;
    if (!(((b->valid >> BmUsbOnline) & 1u) && b->value[BmUsbOnline] != 0)) return 0;
    if (usb_port(b) != 1) return 0;  /* SDP only; CDP/DCP/PD are left to prop5 and the firmware */
    return ((b->valid >> BmUsbVoltage) & 1u) && b->value[BmUsbVoltage] >= SHENG_BATTMGR_MTBF_MIN_UV;
}

void sheng_battmgr_keepalive(ShengBattmgr *b)
{
    if (!b) return;
    mtbf_port_sync(b);
    if (b->mtbf_in_flight) return;  /* the current exchange finishes; the next timer re-arms */
    if (!b->mtbf_target_ma || b->mtbf_rejected || b->mtbf_write_failures >= 3) return;
    b->mtbf_phase = b->mtbf_confirmed ? 2u : 1u;
}

uint32_t sheng_battmgr_thermal_level_max(const ShengBattmgr *b)
{
    if (!b) return SHENG_BATTMGR_THERMAL_MAX_DEFAULT;
    if (((b->valid >> BmThermalLevelMax) & 1u) != 0 &&
        b->value[BmThermalLevelMax] >= 1 && b->value[BmThermalLevelMax] <= 31) {
        const uint32_t reported = (uint32_t)b->value[BmThermalLevelMax];
        return reported < SHENG_BATTMGR_THERMAL_MAX_DEFAULT ? reported : SHENG_BATTMGR_THERMAL_MAX_DEFAULT;
    }
    return SHENG_BATTMGR_THERMAL_MAX_DEFAULT;
}

void sheng_battmgr_set_thermal_level(ShengBattmgr *b, int level)
{
    if (!b) return;
    if (level < 0) {
        b->thermal_wanted = -1;
        b->thermal_tries = 0;
        return;
    }
    const uint32_t max_lvl = sheng_battmgr_thermal_level_max(b);
    if ((uint32_t)level > max_lvl) level = (int)max_lvl;
    if (b->thermal_wanted == (int8_t)level) return;
    b->thermal_wanted = (int8_t)level;
    b->thermal_tries = 0;
}

void sheng_battmgr_set_fcc_ua(ShengBattmgr *b, uint32_t fcc_ua)
{
    if (!b) return;
    if (fcc_ua == 0u) {
        b->fcc_wanted = 0u;
        b->fcc_tries = 0;
        return;
    }
    if (fcc_ua < SHENG_BATTMGR_FCC_MIN_UA) fcc_ua = SHENG_BATTMGR_FCC_MIN_UA;
    if (fcc_ua > SHENG_BATTMGR_FCC_DEFAULT_UA) fcc_ua = SHENG_BATTMGR_FCC_DEFAULT_UA;
    if (b->fcc_wanted == fcc_ua) return;
    b->fcc_wanted = fcc_ua;
    b->fcc_tries = 0;
}

int sheng_battmgr_busy(const ShengBattmgr *b)
{
    return b && (b->in_flight || b->limit_in_flight || b->keyboard_in_flight >= 0 ||
                 b->mtbf_in_flight || b->thermal_in_flight >= 0 || b->fcc_in_flight);
}

void sheng_battmgr_refresh(ShengBattmgr *b, int slow)
{
    if (b->cursor != NO_CYCLE) {b->refresh_wanted = 1 + (slow != 0); return;}
    b->keyboard_tries = 0;  /* periodic cycles retry an unacknowledged state, at most three sends per cycle */
    b->thermal_tries = 0;
    b->fcc_tries = 0;
    b->slow_due = slow || !(b->valid & (UINT64_C(1) << BmFull));
    b->cursor = 0;
    b->in_flight = 0;
    skip_to_wanted(b);
}

uint32_t sheng_battmgr_next(ShengBattmgr *b, uint8_t out[SHENG_BATTMGR_REQUEST_BYTES])
{
    if (sheng_battmgr_busy(b)) return 0;
    if (b->keyboard_wanted >= 0 && b->keyboard_wanted != b->keyboard_acked && b->keyboard_tries < 3) {
        header(out, SHENG_BATTMGR_OP_BOARD_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_KEYBOARD_PLUGIN);
        put32(out + 20, (uint32_t)b->keyboard_wanted);
        b->keyboard_in_flight = b->keyboard_wanted;
        b->keyboard_acked = -1;  /* after a timeout the firmware may still have applied this write */
        b->keyboard_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->thermal_wanted >= 0 && b->thermal_wanted != b->thermal_acked && b->thermal_tries < 3) {
        header(out, SHENG_BATTMGR_OP_BATTERY_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_PROP_THERMAL_LEVEL);
        put32(out + 20, (uint32_t)b->thermal_wanted);
        b->thermal_in_flight = b->thermal_wanted;
        b->thermal_acked = -1;
        b->thermal_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->fcc_wanted != 0u && b->fcc_wanted != b->fcc_acked && b->fcc_tries < 3) {
        header(out, SHENG_BATTMGR_OP_BATTERY_SET);
        put32(out + 12, 0);
        put32(out + 16, SHENG_BATTMGR_PROP_CHARGE_CURRENT);
        put32(out + 20, b->fcc_wanted);
        b->fcc_in_flight = b->fcc_wanted;
        b->fcc_acked = 0u;
        b->fcc_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->limit_due) {
        header(out, SHENG_BATTMGR_OP_USB_SET);
        put32(out + 12, 0);
        put32(out + 16, 5);  /* input current limit */
        put32(out + 20, b->limit_due);
        b->limit_in_flight = b->limit_due;
        b->limit_due = 0;
        b->limit_tries++;
        return SHENG_BATTMGR_REQUEST_BYTES;
    }
    if (b->mtbf_phase) {
        mtbf_port_sync(b);
        if (!mtbf_applicable(b)) {
            b->mtbf_phase = 0;
        } else if (b->mtbf_phase == 1u || b->mtbf_phase == 3u) {
            header(out, SHENG_BATTMGR_OP_BOARD_GET);
            put32(out + 12, 0);
            put32(out + 16, b->mtbf_prop);
            put32(out + 20, 0);
            b->mtbf_in_flight = b->mtbf_phase;
            b->mtbf_phase = 0;
            b->mtbf_reads++;
            return SHENG_BATTMGR_REQUEST_BYTES;
        } else {
            header(out, SHENG_BATTMGR_OP_BOARD_SET);
            put32(out + 12, 0);
            put32(out + 16, b->mtbf_prop);
            put32(out + 20, b->mtbf_target_ma);
            b->mtbf_in_flight = 2u;
            b->mtbf_phase = 0;
            b->mtbf_writes++;
            return SHENG_BATTMGR_REQUEST_BYTES;
        }
    }
    if (b->cursor == NO_CYCLE || b->cursor >= BmFields) return 0;
    header(out, kFields[b->cursor].opcode);
    put32(out + 12, 0);
    put32(out + 16, kFields[b->cursor].property);
    put32(out + 20, 0);
    b->in_flight = 1;
    return SHENG_BATTMGR_REQUEST_BYTES;
}

/* The input current limit a port type gets from the host side: a standard port (SDP 1) the configured value, a charging downstream port
 * (CDP 3) its 1.5 A; others (dedicated chargers, Type-C current, PD contracts) are the firmware's own. */
static uint32_t wanted_limit(const ShengBattmgr *b, int port)
{
    return port == 1 ? b->sdp_limit_ua : port == 3 ? 1500000u : 0u;
}

/* After a cycle: a set is due when the port wants a higher limit than the firmware reports, at most three tries per port type. */
static void check_limit(ShengBattmgr *b)
{
    const int port = usb_port(b);
    if (port != b->limit_port) {b->limit_port = port; b->limit_tries = 0;}
    const uint32_t want = wanted_limit(b, port);
    if (!want || b->limit_tries >= 3) return;
    if ((b->valid >> BmUsbLimit) & 1 && b->value[BmUsbLimit] >= (int32_t)want - 100000) return;  /* 100 mA under it: input limiting */
    b->limit_due = want;
}

/* Ends the cycle when the cursor ran past the last field; starts the remembered one. Returns 1 when a cycle ended. */
static int finish(ShengBattmgr *b)
{
    if (b->cursor == NO_CYCLE || b->cursor < BmFields) return 0;
    b->cursor = NO_CYCLE;
    b->cycles_done++;
    check_limit(b);
    mtbf_port_sync(b);
    if (b->refresh_wanted) {
        const int slow = b->refresh_wanted == 2;
        b->refresh_wanted = 0;
        sheng_battmgr_refresh(b, slow);
    }
    return 1;
}

void sheng_battmgr_timeout(ShengBattmgr *b)
{
    if (b->thermal_in_flight >= 0) {b->thermal_in_flight = -1; b->thermal_result = -60; b->timeouts++; return;}
    if (b->fcc_in_flight != 0u) {b->fcc_in_flight = 0u; b->fcc_result = -60; b->timeouts++; return;}
    if (b->keyboard_in_flight >= 0) {b->keyboard_in_flight = -1; b->keyboard_result = -60; b->timeouts++; return;}
    if (b->limit_in_flight) {b->limit_in_flight = 0; b->limit_result = -60; b->timeouts++; return;}
    if (b->mtbf_in_flight) {
        if (b->mtbf_in_flight == 2u) {b->mtbf_write_failures++; b->mtbf_write_result = -60;}
        else b->mtbf_read_result = -60;
        b->mtbf_errors++;
        b->mtbf_in_flight = 0;
        b->mtbf_phase = 0;
        b->timeouts++;
        return;
    }
    if (b->cursor == NO_CYCLE || !b->in_flight) return;
    b->timeouts++;
    b->last_timeout = b->cursor;
    b->valid &= ~(UINT64_C(1) << b->cursor);
    advance(b);
    finish(b);
}

int sheng_battmgr_receive(ShengBattmgr *b, const uint8_t *data, uint32_t length)
{
    if (length < 12 || le32(data) != SHENG_BATTMGR_OWNER) {b->ignored++; return BmIgnored;}
    const uint32_t type = le32(data + 4), opcode = le32(data + 8);
    if (opcode == SHENG_BATTMGR_OP_NOTIFICATION) {
        b->notifications++;
        sheng_battmgr_refresh(b, 0);
        return BmNotified;
    }
    if (type != SHENG_BATTMGR_TYPE_REQUEST) {b->ignored++; return BmIgnored;}
    if (opcode == SHENG_BATTMGR_OP_REQUEST_NOTIFICATION) {b->enabled = 1; return BmEnabled;}
    if (opcode == SHENG_BATTMGR_OP_BOARD_SET) {
        if (b->mtbf_in_flight == 2u) {
            if (length < 24 || le32(data + 12) != b->mtbf_prop) {b->ignored++; return BmIgnored;}
            b->mtbf_write_result = (int32_t)le32(data + 20);
            b->mtbf_in_flight = 0;
            if (!b->mtbf_write_result) {
                b->mtbf_sets++;
                b->mtbf_write_failures = 0;
                b->mtbf_phase = 3u;  /* verify the value with op=0x50 */
            } else {
                b->errors++;
                b->mtbf_errors++;
                b->mtbf_write_failures++;
                b->mtbf_phase = 0;
            }
            return BmAnswer;
        }
        if (b->keyboard_in_flight < 0 || length < 24 || le32(data + 12) != SHENG_BATTMGR_KEYBOARD_PLUGIN) {
            b->ignored++; return BmIgnored;
        }
        b->keyboard_result = (int32_t)le32(data + 20);
        if (!b->keyboard_result) {
            b->keyboard_acked = b->keyboard_in_flight;
            b->keyboard_sets++;
            sheng_battmgr_refresh(b, 0);
        } else b->errors++;
        b->keyboard_in_flight = -1;
        return BmAnswer;
    }
    if (opcode == SHENG_BATTMGR_OP_BATTERY_SET) {
        if (length < 24) {b->ignored++; return BmIgnored;}
        const uint32_t prop = le32(data + 12);
        if (prop == SHENG_BATTMGR_PROP_THERMAL_LEVEL) {
            if (b->thermal_in_flight < 0 || (!le32(data + 20) && le32(data + 16) != (uint32_t)b->thermal_in_flight)) {b->ignored++; return BmIgnored;}
            b->thermal_result = (int32_t)le32(data + 20);
            if (!b->thermal_result) {
                b->thermal_acked = b->thermal_in_flight;
                b->thermal_sets++;
            } else {
                b->errors++;
            }
            b->thermal_in_flight = -1;
            return BmAnswer;
        }
        if (prop == SHENG_BATTMGR_PROP_CHARGE_CURRENT) {
            if (!b->fcc_in_flight || (!le32(data + 20) && le32(data + 16) != b->fcc_in_flight)) {b->ignored++; return BmIgnored;}
            b->fcc_result = (int32_t)le32(data + 20);
            if (!b->fcc_result) {
                b->fcc_acked = b->fcc_in_flight;
                b->fcc_sets++;
            } else {
                b->errors++;
            }
            b->fcc_in_flight = 0u;
            return BmAnswer;
        }
        b->ignored++;
        return BmIgnored;
    }
    if (opcode == SHENG_BATTMGR_OP_USB_SET) {
        if (!b->limit_in_flight || length < 24 || le32(data + 12) != 5) {b->ignored++; return BmIgnored;}
        b->limit_result = (int32_t)le32(data + 20);
        if (!b->limit_result) b->limit_sets++;
        b->limit_in_flight = 0;
        sheng_battmgr_refresh(b, 0);  /* read the limit back */
        return BmAnswer;
    }
    if (opcode == SHENG_BATTMGR_OP_BOARD_GET && (b->mtbf_in_flight == 1u || b->mtbf_in_flight == 3u)) {
        if (length < 24 || le32(data + 12) != b->mtbf_prop) {b->ignored++; return BmIgnored;}
        const uint32_t value = le32(data + 16), result = le32(data + 20);
        b->mtbf_read_result = (int32_t)result;
        if (b->mtbf_in_flight == 1u) {
            if (!result && value <= SHENG_BATTMGR_MTBF_PLAUSIBLE_MAX) {
                b->mtbf_value = (int32_t)value;
                b->mtbf_confirmed = 1u;
                b->mtbf_rejected = 0u;
                b->mtbf_phase = 2u;  /* write 1500 mA and then read it back */
            } else {
                b->mtbf_rejected = 1u;
                if (!result) {b->mtbf_errors++;}
                else {b->errors++; b->mtbf_errors++;}
                b->mtbf_value = result ? -1 : (int32_t)value;
                b->mtbf_phase = 0u;
            }
        } else {
            if (result) {b->errors++; b->mtbf_errors++; b->mtbf_value = -1;}
            else {b->mtbf_value = (int32_t)value; b->mtbf_readbacks++;}
            b->mtbf_phase = 0u;
        }
        b->mtbf_in_flight = 0u;
        return BmAnswer;
    }
    if (b->cursor == NO_CYCLE || b->cursor >= BmFields || !b->in_flight || length < 24) {b->ignored++; return BmIgnored;}
    const uint32_t property = le32(data + 12), value = le32(data + 16), result = le32(data + 20);
    if (opcode != kFields[b->cursor].opcode || property != kFields[b->cursor].property) {b->ignored++; return BmIgnored;}
    b->responses++;
    if (result) {
        b->errors++;
        b->valid &= ~(UINT64_C(1) << b->cursor);
    } else {
        b->value[b->cursor] = (int32_t)value;
        b->valid |= UINT64_C(1) << b->cursor;
        b->charge_known |= (UINT64_C(1) << b->cursor) & ((UINT64_C(1) << BmStatus) | (UINT64_C(1) << BmUsbOnline));
    }
    advance(b);
    return finish(b) ? BmCycleDone : BmAnswer;
}

/* POWER_SUPPLY_USB_TYPE (unknown 0, SDP 1, DCP 2, CDP 3, ACA 4, C 5, PD 6, PD_DRP 7, PD_PPS 8) to the kIOPSFamilyCode values (the
 * USB family's error space, 0xe0004000 + n: host 0, dedicated charging port 4, downstream charging port 5, unknown 7, Type-C 9, PD 10). */
static uint32_t family(int type)
{
    switch (type) {
    case 1: return 0xe0004000u;
    case 2: return 0xe0004004u;
    case 3: return 0xe0004005u;
    case 5: return 0xe0004009u;
    case 6: case 7: case 8: return 0xe000400au;
    default: return 0xe0004007u;
    }
}

/* Stable PD adapter details for powerd. Leave the actual USB voltage in BmUsbVoltage for diagnostics and limits. */
static int adapter_nominal_mv(int mv)
{
    if (mv <= 0) return 0;
    if (mv >= 4400 && mv <= 5600) return 5000;
    if (mv >= 8200 && mv <= 9800) return 9000;
    if (mv >= 11200 && mv <= 12800) return 12000;
    if (mv >= 14200 && mv <= 15800) return 15000;
    if (mv >= 19000 && mv <= 21000) return 20000;
    return ((mv + 250) / 500) * 500;  /* intermediate PPS voltages */
}

void sheng_battmgr_snapshot(const ShengBattmgr *b, ShengBatterySnapshot *s)
{
#define HAS(f) (((b->valid | b->charge_known) >> (f)) & 1u)
#define V(f) (b->value[(f)])
    const int status = HAS(BmStatus) ? V(BmStatus) : 0;  /* POWER_SUPPLY_STATUS: 1 charging, 2 discharging, 3 not charging, 4 full */
    s->present = HAS(BmPresent) ? V(BmPresent) != 0 : HAS(BmCapacity);
    s->external_known = HAS(BmUsbOnline);
    s->status_known = HAS(BmStatus);
    s->external = HAS(BmUsbOnline) && V(BmUsbOnline) != 0;
    const int gauges = HAS(BmGauge1Remaining) && HAS(BmGauge1Full) && HAS(BmGauge2Remaining) && HAS(BmGauge2Full);
    const int64_t remaining = gauges ? (int64_t)(uint32_t)V(BmGauge1Remaining) + (uint32_t)V(BmGauge2Remaining) : 0;
    const int64_t full = gauges ? (int64_t)(uint32_t)V(BmGauge1Full) + (uint32_t)V(BmGauge2Full) : 0;
    /* The capacity property (hundredths of a percent) is the state of charge whenever the firmware answers it: Android
     * shows exactly that number, and on nuwa the second fuel gauge reports an unused cell (0 mAh remaining of 1001 mAh)
     * whose full charge inflated the gauge sum's denominator (17 % against the firmware's 23 %). The gauges answer for
     * the property when a cycle could not read it. */
    const int capacityKnown = HAS(BmCapacity) && V(BmCapacity) > 0 && V(BmCapacity) <= 10000;
    int percent = capacityKnown ? (V(BmCapacity) + 50) / 100 : full > 0 ? (int)((remaining * 100 + full / 2) / full) : 0;
    s->percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    s->charge_known = capacityKnown || full > 0;
    s->charging = s->external && status == 1;
    s->fully_charged = s->external && (status == 4 || s->percent == 100);
    s->critical = s->present && s->external_known && !s->external && s->percent <= 2;
    s->voltage_mv = HAS(BmVoltage) ? V(BmVoltage) / 1000 : 0;
    s->current_ma = HAS(BmCurrent) ? -V(BmCurrent) / 1000 : 0;
    /* -40 to 90 C; the firmware answers a fixed out-of-range value when it has no reading */
    s->temperature_valid = HAS(BmTemperature) && V(BmTemperature) >= -4000 && V(BmTemperature) <= 9000;
    s->temperature = s->temperature_valid ? V(BmTemperature) : 0;
    s->raw_mah = HAS(BmCharge) ? V(BmCharge) / 1000 : 0;
    s->full_mah = HAS(BmFull) ? V(BmFull) / 1000 : 0;
    s->design_mah = HAS(BmDesign) ? V(BmDesign) / 1000 : 0;
    s->cycles = HAS(BmCycles) ? V(BmCycles) : 0;
    /* The gauge reports times in seconds, and a negative or huge value when it has none. */
    s->time_to_empty_min = HAS(BmTimeToEmpty) && V(BmTimeToEmpty) > 0 && V(BmTimeToEmpty) < 100 * 3600 ? V(BmTimeToEmpty) / 60 : -1;
    s->time_to_full_min = HAS(BmTimeToFull) && V(BmTimeToFull) > 0 && V(BmTimeToFull) < 100 * 3600 ? V(BmTimeToFull) / 60 : -1;
    if (s->external) {
        int adapter = HAS(BmUsbAdapter) && V(BmUsbAdapter) > 0 ? V(BmUsbAdapter) : HAS(BmUsbType) ? V(BmUsbType) : 0;
        if (adapter < 6 && HAS(BmRealType) && V(BmRealType) >= 6 && V(BmRealType) <= 8) adapter = V(BmRealType);
        s->adapter_family = family(adapter);
        s->adapter_mv = HAS(BmUsbVoltage) ? V(BmUsbVoltage) / 1000 : 0;
        s->adapter_ma = HAS(BmUsbMax) && V(BmUsbMax) > 0 ? V(BmUsbMax) / 1000 : HAS(BmUsbCurrent) ? V(BmUsbCurrent) / 1000 : 0;
        if (s->adapter_mv < 0) s->adapter_mv = 0;
        if (s->adapter_ma < 0) s->adapter_ma = -s->adapter_ma;
        const int measured_watts = (int)(((int64_t)s->adapter_mv * s->adapter_ma + 500000) / 1000000);
        const int verified_pd = adapter >= 6 && adapter <= 8 && HAS(BmPdVerified) && V(BmPdVerified) != 0;
        s->adapter_watts = HAS(BmPowerMax) && V(BmPowerMax) > 0 && (verified_pd || measured_watts <= 0)
            ? V(BmPowerMax) : measured_watts;
        if (adapter >= 6 && adapter <= 8) s->adapter_mv = adapter_nominal_mv(s->adapter_mv);
    } else {
        s->adapter_family = 0;
        s->adapter_mv = s->adapter_ma = s->adapter_watts = 0;
    }
#undef HAS
#undef V
}

int sheng_battmgr_should_notify_status(ShengBattmgr *b, const ShengBatterySnapshot *s, uint64_t now_ms)
{
    /* Only advertised current and verified PD power describe the contract. Instantaneous
     * draw and measured watts can vary on every refresh, even when charging has stopped. */
    const int rated = ((b->valid >> BmUsbMax) & 1u) && b->value[BmUsbMax] > 0;
    const int pd = s->adapter_family == family(6);
    const int verified = pd && ((b->valid >> BmPdVerified) & 1u) && b->value[BmPdVerified] &&
                         ((b->valid >> BmPowerMax) & 1u) && b->value[BmPowerMax] > 0;
    const ShengBatteryStatusKey cur = {
        s->present, s->percent, s->critical, s->external_known, s->external, s->status_known,
        s->charging, s->fully_charged, s->adapter_family, pd ? s->adapter_mv : adapter_nominal_mv(s->adapter_mv),
        rated ? s->adapter_ma : 0, verified ? s->adapter_watts : 0
    };
    const ShengBatteryStatusKey *prev = &b->last_status;
    if (b->status_notified && now_ms >= b->last_notify_ms && now_ms - b->last_notify_ms < SHENG_BATTMGR_STATUS_HEARTBEAT_MS &&
        prev->present == cur.present && prev->percent == cur.percent && prev->critical == cur.critical &&
        prev->external_known == cur.external_known && prev->external == cur.external && prev->status_known == cur.status_known &&
        prev->charging == cur.charging && prev->fully_charged == cur.fully_charged && prev->adapter_family == cur.adapter_family &&
        prev->adapter_mv == cur.adapter_mv && prev->rated_ma == cur.rated_ma && prev->rated_watts == cur.rated_watts) return 0;
    b->last_status = cur;
    b->last_notify_ms = now_ms;
    b->status_notified = 1;
    return 1;
}
