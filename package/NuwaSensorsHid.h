/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Portable HID policy for the nuwa SSC sensors: identity each service is published as, report descriptors, report packing,
 * property stamping and iOS's demand keys. The descriptor/report shapes for accelerometer, gyroscope and device orientation
 * follow the proven gts7xlwifi sensor HID layout (Sensor page collections with the Apple vendor identity stamped after
 * IOHIDEventDriver attaches); the magnetometer follows the reference compass descriptor shape (0xff00/0x0a, report 7,
 * Sensor page 0x485..0x487 int16 mG); ambient light and proximity follow the PaganiSensors policy (identity, placement,
 * mask), whose event delivery needs IOHIDEventDriver event constructors that are not qualified for 22G100 yet. Host-tested. */
#ifndef NUWA_SENSORS_HID_H
#define NUWA_SENSORS_HID_H
#include <stdint.h>
#include "NuwaSensorsCore.h"
#ifdef __cplusplus
extern "C" {
#endif

enum {
    NSH_KIND_ACCEL = 0, NSH_KIND_GYRO = 1, NSH_KIND_ORIENT = 2, NSH_KIND_LIGHT = 3, NSH_KIND_PROX = 4,
    NSH_KIND_MAG = 5, NSH_KIND_COUNT = 6,
};
#define NSH_BIT(kind) (1u << (kind))
#define NSH_PROXIMITY_NEAR 0x40u   /* backboardd's object-present mask */
#define NSH_ORIENT_REPORT 5u
#define NSH_ACCEL_REPORT 4u
#define NSH_GYRO_REPORT 6u
#define NSH_MAG_REPORT 7u

typedef struct {
    uint16_t page, usage;                 /* identity stamped on the event driver and its interface */
    uint16_t collection_page, collection_usage;
    const char *product;
    const char *transport;
    uint32_t placement;                   /* 0: not set; proximity needs 1 (top) */
} NuwaHidKind;

const NuwaHidKind *nsh_kind(unsigned kind);

/* Descriptors: the keyboard collection (so the generic HID event personality takes the service), then the kind's collection. */
const uint8_t *nsh_keyboard_descriptor(uint32_t *length);
const uint8_t *nsh_kind_descriptor(unsigned kind, uint32_t *length);
/* Copies the descriptor for kind into out (keyboard first unless sensor_only): 0, or -1 when it does not fit. */
int nsh_combined_descriptor(unsigned kind, int sensor_only, uint8_t *out, uint32_t capacity, uint32_t *length);

/* DeviceUsagePairs to stamp for kinds whose clients look up the Apple vendor identity (accel/gyro); returns the pair count. */
unsigned nsh_stamp_pairs(unsigned kind, uint16_t pairs[2][2]);

/* Report packing (accel/gyro/mag): report id and three int16 LE (mg / mrad/s / mG; 16.16 input rounded,
 * clamped). Returns 7 or 0. */
int nsh_pack_motion_report(unsigned kind, int32_t x, int32_t y, int32_t z, uint8_t out[7]);
int16_t nsh_fixed16_milli(int32_t fixed16);
/* 16.16 uT to int16 mG (1 mG = 0.1 uT), rounded, clamped. */
int16_t nsh_fixed16_ut_milligauss(int32_t fixed16_ut);
/* Orientation report: id, one bit per state (0x64 + state), 8-byte LE mach timestamp. Returns 10 or 0 for a bad state. */
int nsh_orient_report(int state, uint64_t timestamp, uint8_t out[10]);
/* Environment values as the iOS event arguments expect them. */
uint32_t nsh_light_lux(int32_t fixed_lux);
uint16_t nsh_prox_mask(int near);
uint32_t nsh_prox_level(int32_t raw_adc);

/* MobileGestalt accel/gyro IODeviceTree nodes: bit 0 accel, bit 1 gyro; only mode 3 and only for published services. */
enum { NSH_NODE_ACCEL = 1, NSH_NODE_GYRO = 2 };
unsigned nsh_gestalt_nodes(unsigned mode, uint32_t published);

/* iOS's demand keys on the sensor services. */
enum { NSH_KEY_REPORT_INTERVAL = 1, NSH_KEY_DETECTION_MODE = 2 };
/* 1 and *demand (interval_us, or proximity 0 off / nonzero on) when the key concerns kind, else 0. */
int nsh_demand(unsigned kind, unsigned key, uint64_t value, uint32_t *demand);

#ifdef __cplusplus
}
#endif
#endif
