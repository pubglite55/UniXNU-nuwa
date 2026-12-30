/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Portable HID policy: see NuwaSensorsHid.h. No floating point, no C library. */
#include "NuwaSensorsHid.h"
#include <stddef.h>

/* Ambient-light ceiling reported to CoreBrightness, matching the SM8550 QSH ALS kit (SHENG_ALS_HID_MAX_LUX). */
#define NSH_LIGHT_MAX_LUX 100000u

static const NuwaHidKind kKinds[NSH_KIND_COUNT] = {
    {0xff00, 0x03, 0x0020, 0x73, "Nuwa Accelerometer", "ADSP", 0},
    {0xff00, 0x09, 0x0020, 0x7a, "Nuwa Gyroscope", "ADSP", 0},
    {0x0020, 0x8a, 0x0020, 0x8a, "Nuwa Device Orientation", "ADSP", 0},
    {0xff00, 0x04, 0xff00, 0x04, "Nuwa Ambient Light", "ADSP", 0},
    {0xff00, 0x08, 0xff00, 0x08, "Nuwa Proximity", "ADSP", 1},
    {0xff00, 0x0a, 0xff00, 0x0a, "Nuwa Magnetometer", "ADSP", 0},
    {0xff0c, 0x0008, 0xff0c, 0x0008, "Nuwa Device Motion", "ADSP", 0},
    {0xff0c, 0x0004, 0xff0c, 0x0004, "Nuwa Device Motion 9Axis", "ADSP", 0},
    {0xff0c, 0x0005, 0xff0c, 0x0005, "Nuwa Device Motion 6Axis", "ADSP", 0},
};

static int nsh_is_devmotion(unsigned kind)
{
    return kind == NSH_KIND_DEVMOTION || kind == NSH_KIND_DEVMOTION_9AXIS || kind == NSH_KIND_DEVMOTION_6AXIS;
}

const NuwaHidKind *nsh_kind(unsigned kind)
{
    return kind < NSH_KIND_COUNT ? &kKinds[kind] : 0;
}

/* Magnetometer 0xff00/0x0a, report 7: Data Field Magnetic Flux X/Y/Z (0x485..0x487) on Sensor page 0x20,
 * int16 mG, unit exponent -3 (the shape IOHIDEventDriver's compass parser takes; event 21, 16.16 uT). */
static const uint8_t kMag[] = {
    0x06,0x00,0xff,0x09,0x0a,0xa1,0x01,0x85,0x07,
    0x05,0x20,0x0a,0x85,0x04,0x0a,0x86,0x04,0x0a,0x87,0x04,
    0x16,0x01,0x80,0x26,0xff,0x7f,0x55,0x0d,
    0x75,0x10,0x95,0x03,0x81,0x02,0xc0
};

/* Keyboard application collection, reports 1 and 2 (never sent): gives the generic keyboard personality a match. */
static const uint8_t kKeyboard[] = {
    0x05,0x01,0x09,0x06,0xa1,0x01,0x85,0x01,
    0x05,0x07,0x19,0xe0,0x29,0xe7,0x15,0x00,0x25,0x01,
    0x75,0x01,0x95,0x08,0x81,0x02,
    0x75,0x08,0x95,0x01,0x81,0x03,
    0x19,0x00,0x29,0x65,0x15,0x00,0x25,0x65,
    0x75,0x08,0x95,0x06,0x81,0x00,
    0x85,0x02,0x05,0x0c,0x09,0x40,0x09,0x30,0x09,0xe9,0x09,0xea,0x15,0x00,0x25,0x01,
    0x75,0x01,0x95,0x04,0x81,0x02,
    0x75,0x04,0x95,0x01,0x81,0x03,0xc0
};

/* Accelerometer 0x20/0x73, report 4: Data Field Acceleration Axis X/Y/Z (0x453..0x455), int16 mg, unit exponent -3. */
static const uint8_t kAccel[] = {
    0x05,0x20,0x09,0x73,0xa1,0x01,0x85,0x04,
    0x0a,0x53,0x04,0x0a,0x54,0x04,0x0a,0x55,0x04,
    0x16,0x00,0x80,0x26,0xff,0x7f,0x36,0x00,0x80,0x46,0xff,0x7f,0x55,0x0d,
    0x75,0x10,0x95,0x03,0x81,0x02,0xc0
};

/* Gyrometer 0x20/0x7a, report 6: Data Field Angular Velocity about X/Y/Z (0x457..0x459), int16 mrad/s, exponent -3. */
static const uint8_t kGyro[] = {
    0x05,0x20,0x09,0x7a,0xa1,0x01,0x85,0x06,
    0x0a,0x57,0x04,0x0a,0x58,0x04,0x0a,0x59,0x04,
    0x16,0x00,0x80,0x26,0xff,0x7f,0x36,0x00,0x80,0x46,0xff,0x7f,0x55,0x0d,
    0x75,0x10,0x95,0x03,0x81,0x02,0xc0
};

/* Device orientation 0x20/0x8a, report 5: seven one-bit flags (0xff0c usages 0x64..0x6a) and an AppleVendor Message
 * collection (0xff00/0x23) holding eight 0xff15/2 bytes (locationd's sample time). ReportSize 64 makes IOHIDParser mark
 * the element VariableSize and hidutil reports Length -1, so the timestamp is ReportCount 8, ReportSize 8. */
static const uint8_t kOrient[] = {
    0x05,0x20,0x09,0x8a,0xa1,0x01,0x85,0x05,
    0x06,0x0c,0xff,0x19,0x64,0x29,0x6a,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x07,0x81,0x02,
    0x75,0x01,0x95,0x01,0x81,0x03,
    0x06,0x00,0xff,0x09,0x23,0xa1,0x00,
    0x15,0x00,0x26,0xff,0x00,0x06,0x15,0xff,0x09,0x02,0x95,0x08,0x75,0x08,0x81,0x02,
    0xc0,0xc0
};

/* Sensor-page property feature report 1: report interval (0x30e) and report latency (0x31b), two 32-bit values. */
#define NSH_PROPERTIES \
    0x85,0x01,0x05,0x20,0x0a,0x0e,0x03,0x0a,0x1b,0x03,0x15,0x00,0x27,0xff,0xff,0xff,0x7f,0x55,0x00,0x75,0x20, \
    0x95,0x02,0xb1,0x02

/* Vendor-page application collections (PaganiSensors policy): 0xff00/0x04 light, 0xff00/0x08 proximity. */
/* Device motion {0xff0c, 8} (locationd CLCompass7), {0xff0c, 4} (CoreMotion CLSensorFusionService9AxisSPU,
 * used by Compass/Maps/Weather), and {0xff0c, 5} (CoreMotion CLSensorFusionService6AxisSPU, used by Measure/ARKit).
 * Feature report 2 is ReportInterval + ReportLatency (8 bytes of payload). IOHIDEventDriver::parseVendorMessageElement
 * only accepts a vendor input whose immediate parent is Application or Physical 0xff00/0x23. handleReport strips
 * report id 0x02 before copying the element, so the input is 100 bytes (22G100 CMDeviceMotionReport v2: 88B base +
 * 12B magBiasEstVar[3], byte 0 = 2) inside Physical(0xff00, 0x23). The caller prepends report id 0x02 and submits
 * 101 bytes. */
#define NSH_DEVMOTION_DESC(u) \
    0x06,0x0c,0xff, 0x09,(u), 0xa1,0x01, \
    0x85,0x02, 0x05,0x20, 0x0a,0x0e,0x03, 0x0a,0x1b,0x03, 0x15,0x00, 0x27,0xff,0xff,0xff,0x7f, \
    0x55,0x00, 0x75,0x20, 0x95,0x02, 0xb1,0x02, \
    0x85,0x02, 0x06,0x00,0xff, 0x09,0x23, 0xa1,0x00, \
    0x06,0x0c,0xff, 0x09,(u), 0x15,0x00, 0x26,0xff,0x00, 0x75,0x08, 0x95,0x64, 0x81,0x02, \
    0xc0, 0xc0
static const uint8_t kDevMotion[] = { NSH_DEVMOTION_DESC(0x08) };
static const uint8_t kDevMotion9Axis[] = { NSH_DEVMOTION_DESC(0x04) };
static const uint8_t kDevMotion6Axis[] = { NSH_DEVMOTION_DESC(0x05) };
#undef NSH_DEVMOTION_DESC

static const uint8_t kLight[] = {0x06,0x00,0xff,0x09,0x04,0xa1,0x01, NSH_PROPERTIES, 0xc0};
static const uint8_t kProx[] = {0x06,0x00,0xff,0x09,0x08,0xa1,0x01, NSH_PROPERTIES, 0xc0};
#undef NSH_PROPERTIES

const uint8_t *nsh_keyboard_descriptor(uint32_t *length)
{
    if (length) *length = (uint32_t)sizeof kKeyboard;
    return kKeyboard;
}

const uint8_t *nsh_kind_descriptor(unsigned kind, uint32_t *length)
{
    const uint8_t *bytes = 0;
    uint32_t size = 0;
    switch (kind) {
    case NSH_KIND_ACCEL: bytes = kAccel; size = (uint32_t)sizeof kAccel; break;
    case NSH_KIND_GYRO: bytes = kGyro; size = (uint32_t)sizeof kGyro; break;
    case NSH_KIND_ORIENT: bytes = kOrient; size = (uint32_t)sizeof kOrient; break;
    case NSH_KIND_LIGHT: bytes = kLight; size = (uint32_t)sizeof kLight; break;
    case NSH_KIND_PROX: bytes = kProx; size = (uint32_t)sizeof kProx; break;
    case NSH_KIND_MAG: bytes = kMag; size = (uint32_t)sizeof kMag; break;
    case NSH_KIND_DEVMOTION: bytes = kDevMotion; size = (uint32_t)sizeof kDevMotion; break;
    case NSH_KIND_DEVMOTION_9AXIS: bytes = kDevMotion9Axis; size = (uint32_t)sizeof kDevMotion9Axis; break;
    case NSH_KIND_DEVMOTION_6AXIS: bytes = kDevMotion6Axis; size = (uint32_t)sizeof kDevMotion6Axis; break;
    default: break;
    }
    if (length) *length = size;
    return bytes;
}

int nsh_combined_descriptor(unsigned kind, int sensor_only, uint8_t *out, uint32_t capacity, uint32_t *length)
{
    uint32_t motion_length = 0, keyboard_length = 0;
    const uint8_t *motion = nsh_kind_descriptor(kind, &motion_length);
    const uint8_t *keyboard = nsh_keyboard_descriptor(&keyboard_length);
    if (!out || !motion) return -1;
    const int bare = sensor_only || kind == NSH_KIND_ORIENT || nsh_is_devmotion(kind);
    const uint32_t total = motion_length + (bare ? 0u : keyboard_length);
    if (total > capacity) return -1;
    uint32_t at = 0;
    if (!bare) {
        for (uint32_t i = 0; i < keyboard_length; ++i) out[at++] = keyboard[i];
    }
    for (uint32_t i = 0; i < motion_length; ++i) out[at++] = motion[i];
    if (length) *length = total;
    return 0;
}

unsigned nsh_stamp_pairs(unsigned kind, uint16_t pairs[2][2])
{
    if (!pairs) return 0;
    if (kind == NSH_KIND_ACCEL) {
        pairs[0][0] = 0xff00; pairs[0][1] = 0x03;
        pairs[1][0] = 0x0020; pairs[1][1] = 0x73;
        return 2;
    }
    if (kind == NSH_KIND_GYRO) {
        pairs[0][0] = 0xff00; pairs[0][1] = 0x09;
        pairs[1][0] = 0x0020; pairs[1][1] = 0x7a;
        return 2;
    }
    if (kind == NSH_KIND_MAG) {
        pairs[0][0] = 0xff00; pairs[0][1] = 0x0a;
        return 1;
    }
    if (kind == NSH_KIND_LIGHT) {
        pairs[0][0] = 0xff00; pairs[0][1] = 0x04;
        return 1;
    }
    if (kind == NSH_KIND_PROX) {
        pairs[0][0] = 0xff00; pairs[0][1] = 0x08;
        return 1;
    }
    if (kind == NSH_KIND_ORIENT) {
        pairs[0][0] = 0x0020; pairs[0][1] = 0x008a;
        return 1;
    }
    if (kind == NSH_KIND_DEVMOTION) {
        pairs[0][0] = 0xff0c; pairs[0][1] = 0x0008;
        return 1;
    }
    if (kind == NSH_KIND_DEVMOTION_9AXIS) {
        pairs[0][0] = 0xff0c; pairs[0][1] = 0x0004;
        return 1;
    }
    if (kind == NSH_KIND_DEVMOTION_6AXIS) {
        pairs[0][0] = 0xff0c; pairs[0][1] = 0x0005;
        return 1;
    }
    return 0;
}

int16_t nsh_fixed16_milli(int32_t fixed16)
{
    int64_t scaled = (int64_t)fixed16 * 1000;
    scaled += scaled >= 0 ? 32768 : -32768;
    scaled /= 65536;
    if (scaled > 32767) scaled = 32767;
    if (scaled < -32768) scaled = -32768;
    return (int16_t)scaled;
}

int16_t nsh_fixed16_ut_milligauss(int32_t fixed16_ut)
{
    /* The HID magnetic-flux elements are mG (0.1 uT): uT * 10. */
    int64_t scaled = (int64_t)fixed16_ut * 10;
    scaled += scaled >= 0 ? 32768 : -32768;
    scaled /= 65536;
    if (scaled > 32767) scaled = 32767;
    if (scaled < -32768) scaled = -32768;
    return (int16_t)scaled;
}

int nsh_pack_motion_report(unsigned kind, int32_t x, int32_t y, int32_t z, uint8_t out[7])
{
    if (!out || (kind != NSH_KIND_ACCEL && kind != NSH_KIND_GYRO && kind != NSH_KIND_MAG)) return 0;
    int16_t values[3];
    if (kind == NSH_KIND_MAG) {
        values[0] = nsh_fixed16_ut_milligauss(x);
        values[1] = nsh_fixed16_ut_milligauss(y);
        values[2] = nsh_fixed16_ut_milligauss(z);
    } else {
        values[0] = nsh_fixed16_milli(x);
        values[1] = nsh_fixed16_milli(y);
        values[2] = nsh_fixed16_milli(z);
    }
    out[0] = (uint8_t)(kind == NSH_KIND_ACCEL ? NSH_ACCEL_REPORT : kind == NSH_KIND_GYRO ? NSH_GYRO_REPORT : NSH_MAG_REPORT);
    for (unsigned i = 0; i < 3; ++i) {
        const uint16_t bits = (uint16_t)values[i];
        out[1 + 2 * i] = (uint8_t)bits;
        out[2 + 2 * i] = (uint8_t)(bits >> 8);
    }
    return 7;
}

static void nsh_orient_stamp(uint64_t timestamp, uint8_t out[8])
{
    for (unsigned i = 0; i < 8; ++i) out[i] = (uint8_t)(timestamp >> (8 * i));
}

int nsh_orient_report(int state, uint64_t timestamp, uint8_t out[10])
{
    if (!out || state < 0 || state > 6) return 0;
    out[0] = (uint8_t)NSH_ORIENT_REPORT;
    out[1] = (uint8_t)(1u << state);
    nsh_orient_stamp(timestamp, out + 2);
    return 10;
}

int nsh_orient_clear_report(uint64_t timestamp, uint8_t out[10])
{
    if (!out) return 0;
    out[0] = (uint8_t)NSH_ORIENT_REPORT;
    out[1] = 0;
    nsh_orient_stamp(timestamp, out + 2);
    return 10;
}

uint32_t nsh_light_lux(int32_t fixed_lux)
{
    if (fixed_lux <= 0) return 0;
    return (uint32_t)fixed_lux > NSH_LIGHT_MAX_LUX ? NSH_LIGHT_MAX_LUX : (uint32_t)fixed_lux;
}

uint16_t nsh_prox_mask(int near)
{
    return near ? (uint16_t)NSH_PROXIMITY_NEAR : 0;
}

unsigned nsh_gestalt_nodes(unsigned mode, uint32_t published)
{
    if ((mode & 3u) != 3u) return 0;
    unsigned nodes = 0;
    if (published & NSH_BIT(NSH_KIND_ACCEL)) nodes |= NSH_NODE_ACCEL;
    if (published & NSH_BIT(NSH_KIND_GYRO)) nodes |= NSH_NODE_GYRO;
    return nodes;
}

uint32_t nsh_prox_level(int32_t raw_adc)
{
    return raw_adc > 0 ? (uint32_t)raw_adc : 0;
}

uint32_t nsh_event_type(unsigned kind)
{
    if (kind == NSH_KIND_LIGHT) return NSH_EVENT_AMBIENT_LIGHT;
    if (kind == NSH_KIND_PROX) return NSH_EVENT_PROXIMITY;
    return 0;
}

int nsh_event_matches(unsigned kind, uint32_t type)
{
    const uint32_t expected = nsh_event_type(kind);
    return expected && type == expected ? 1 : 0;
}

int nsh_event_replay(unsigned kind, uint32_t type, int32_t cache0, int32_t cache1, uint32_t *level, uint16_t *mask)
{
    if (!level || !mask) return 0;
    if (kind == NSH_KIND_LIGHT) {
        if (type != NSH_EVENT_AMBIENT_LIGHT || cache0 < 0) return 0;
        *level = (uint32_t)cache0;
        *mask = 0;
        return 1;
    }
    if (kind == NSH_KIND_PROX) {
        if (type != NSH_EVENT_PROXIMITY || cache0 < 0) return 0;
        *mask = (uint16_t)cache0;
        *level = cache1 > 0 ? (uint32_t)cache1 : 0;
        return 1;
    }
    return 0;
}

int nsh_core_kind(unsigned hid_kind, unsigned *core_kind)
{
    if (!core_kind) return 0;
    switch (hid_kind) {
    case NSH_KIND_ACCEL: *core_kind = NSK_ACCEL; return 1;
    case NSH_KIND_GYRO: *core_kind = NSK_GYRO; return 1;
    case NSH_KIND_MAG: *core_kind = NSK_MAG; return 1;
    case NSH_KIND_LIGHT: *core_kind = NSK_LIGHT; return 1;
    case NSH_KIND_PROX: *core_kind = NSK_PROX; return 1;
    default: return 0;
    }
}

int nsh_gestalt_als_match(unsigned page, unsigned usage)
{
    return page == 0xff00u && usage == 0x04u ? 1 : 0;
}

int nsh_demand(unsigned kind, unsigned key, uint64_t value, uint32_t *demand)
{
    if (!demand) return 0;
    switch (kind) {
    case NSH_KIND_ACCEL:
    case NSH_KIND_GYRO:
    case NSH_KIND_MAG:
    case NSH_KIND_DEVMOTION:
    case NSH_KIND_DEVMOTION_9AXIS:
    case NSH_KIND_DEVMOTION_6AXIS:
        if (key != NSH_KEY_REPORT_INTERVAL) return 0;
        *demand = value > 0xffffffffu ? 0xffffffffu : (uint32_t)value;
        return 1;
    case NSH_KIND_PROX:
        if (key != NSH_KEY_DETECTION_MODE) return 0;
        *demand = value ? 1u : 0u;
        return 1;
    default:
        return 0;   /* ambient light: always on; orientation: computed from the accelerometer */
    }
}

static uint32_t nsh_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int nsh_feature_demand(unsigned kind, const uint8_t *buf, size_t len, uint32_t *out_value)
{
    size_t offset = 0;
    uint32_t value;
    if (!buf || !out_value || !len) return 0;
    if (buf[0] != 1 && buf[0] != 2) return 0;
    offset = 1;
    if (len <= offset) return 0;
    if (kind == NSH_KIND_PROX) {
        if (len - offset >= 4) value = nsh_le32(buf + offset);
        else value = buf[offset];
        *out_value = value ? 1u : 0u;
        return 1;
    }
    if (kind != NSH_KIND_ACCEL && kind != NSH_KIND_GYRO && kind != NSH_KIND_MAG &&
        kind != NSH_KIND_LIGHT && !nsh_is_devmotion(kind)) return 0;
    if (len - offset < 4) return 0;
    *out_value = nsh_le32(buf + offset);
    return 1;
}

typedef struct {
    char *out;
    size_t cap, len;
    int overflow;
} NshXml;

static void nsh_xml_put(NshXml *x, const char *s)
{
    size_t i = 0;
    if (!s) return;
    for (; s[i]; ++i) {
        if (x->len + 1 >= x->cap) {x->overflow = 1; return;}
        x->out[x->len++] = s[i];
    }
}

static void nsh_xml_u32(NshXml *x, uint32_t value)
{
    char digits[11];
    unsigned n = 0, i;
    do {
        digits[n++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value && n < sizeof digits);
    for (i = n; i > 0; --i) {
        char one[2];
        one[0] = digits[i - 1];
        one[1] = 0;
        nsh_xml_put(x, one);
    }
}

static void nsh_xml_key_int(NshXml *x, const char *key, uint32_t value)
{
    nsh_xml_put(x, "<key>");
    nsh_xml_put(x, key);
    nsh_xml_put(x, "</key><integer>");
    nsh_xml_u32(x, value);
    nsh_xml_put(x, "</integer>");
}

size_t nsh_personalities_plist(uint32_t kind_mask, char *out, size_t cap)
{
    NshXml xml;
    unsigned kind;
    if (!out || !cap) return 0;
    out[0] = 0;
    xml.out = out;
    xml.cap = cap;
    xml.len = 0;
    xml.overflow = 0;
    nsh_xml_put(&xml, "<array>");
    for (kind = 0; kind < NSH_KIND_COUNT; ++kind) {
        uint16_t pairs[2][2];
        unsigned npair, i;
        const NuwaHidKind *k;
        if (!(kind_mask & (1u << kind))) continue;
        k = &kKinds[kind];
        npair = nsh_stamp_pairs(kind, pairs);
        if (!npair) {
            pairs[0][0] = k->page;
            pairs[0][1] = k->usage;
            npair = 1;
        }
        nsh_xml_put(&xml, "<dict><key>IOClass</key><string>IOHIDEventDriver</string>"
                          "<key>IOProviderClass</key><string>IOHIDInterface</string>"
                          "<key>CFBundleIdentifier</key><string>com.apple.iokit.IOHIDFamily</string>");
        nsh_xml_key_int(&xml, "IOProbeScore", 6000);
        nsh_xml_put(&xml, "<key>IOPropertyMatch</key><dict><key>Product</key><string>");
        nsh_xml_put(&xml, k->product);
        nsh_xml_put(&xml, "</string></dict><key>Transport</key><string>");
        nsh_xml_put(&xml, k->transport ? k->transport : "ADSP");
        nsh_xml_put(&xml, "</string><key>DeviceUsagePairs</key><array>");
        for (i = 0; i < npair; ++i) {
            nsh_xml_put(&xml, "<dict>");
            nsh_xml_key_int(&xml, "DeviceUsagePage", pairs[i][0]);
            nsh_xml_key_int(&xml, "DeviceUsage", pairs[i][1]);
            nsh_xml_put(&xml, "</dict>");
        }
        nsh_xml_put(&xml, "</array>");
        /* Match the IOHIDInterface parsed from the report descriptor (collection page/usage:
           accel 0x20/0x73, gyro 0x20/0x7a). The Apple identity (k->page/k->usage, 0xff00/3 and
           0xff00/9) stays in DeviceUsagePairs and is stamped onto the driver after it attaches. */
        nsh_xml_key_int(&xml, "PrimaryUsagePage", k->collection_page);
        nsh_xml_key_int(&xml, "PrimaryUsage", k->collection_usage);
        /* 0xff0c0008 / 0xff0c0004 / 0xff0c0005: IOHIDEventDriver routes these usages straight to the primary
           vendor-message element. */
        if (nsh_is_devmotion(kind)) {
            nsh_xml_put(&xml, "<key>PrimaryVendorEvents</key><array><integer>");
            nsh_xml_u32(&xml, ((uint32_t)k->page << 16) | (uint32_t)k->usage);
            nsh_xml_put(&xml, "</integer></array>");
        }
        nsh_xml_put(&xml, "<key>Built-In</key><true/>");
        if (k->placement) nsh_xml_key_int(&xml, "Placement", k->placement);
        if (kind == NSH_KIND_PROX) nsh_xml_put(&xml, "<key>NeedsHostState</key><false/>");
        nsh_xml_put(&xml, "</dict>");
    }
    nsh_xml_put(&xml, "</array>");
    if (xml.overflow || xml.len + 1 > xml.cap) {
        out[0] = 0;
        return 0;
    }
    out[xml.len] = 0;
    return xml.len;
}
