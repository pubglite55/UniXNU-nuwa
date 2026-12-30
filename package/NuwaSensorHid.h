/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Kernel glue declarations for the nuwa SSC sensor IOHIDDevice (NuwaSensorHid.cpp). The class is compiled against the pinned
 * IOHIDFamily headers with the source API; HidInputProbe registers it before postModLoad and the sensor thread publishes and
 * feeds it. */
#ifndef NUWA_SENSOR_HID_H
#define NUWA_SENSOR_HID_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The compiler-generated static initializer of NuwaSensorHid.cpp, globalised by the build script. */
void nuwa_sensor_hid_static_init(void) __asm__("__GLOBAL__sub_I_NuwaSensorHid.cpp");
/* Allocates, attaches and starts one sensor device on the IOHIDResource provider. flags bit 0: sensor-only descriptor.
 * Returns 0, or a negative error. */
int nuwa_sensor_hid_publish(void *provider, unsigned kind, unsigned flags);
/* Stops, detaches and releases every published sensor device, clears the pending masks and releases the shared work loop
 * after the last live device has completed IOHIDDevice::free(). Used on probe failure cleanup; publish can be called again
 * afterwards. The exact IOHIDDevice stop/detach/free order is host-syntax-checked only and needs ARM CI/device validation. */
void nuwa_sensor_hid_unpublish(void);
/* Feed one converted sample from the sensor thread (accelerometer/gyroscope/magnetometer: 16.16 g / rad/s / uT). */
void nuwa_sensor_hid_dispatch_sample(unsigned kind, int32_t x, int32_t y, int32_t z);
/* Feed one device-orientation state change (1..6, UIDeviceOrientation order). */
void nuwa_sensor_hid_dispatch_orientation(int state);
/* Feed one converted ambient-light sample (integer lux, clamped to >= 0). Caches the value for copyEvent replay and,
 * on the qualified 22G100 build, dispatches IOHIDEvent type 12 through the hooked IOHIDEventDriver. */
void nuwa_sensor_hid_dispatch_light(int32_t lux);
/* Feed one converted proximity sample (near != 0, raw ADC count). Caches the near mask (0x40) and raw level for
 * copyEvent replay and, on the qualified 22G100 build, dispatches IOHIDEvent type 14. */
void nuwa_sensor_hid_dispatch_proximity(int near, int32_t raw_adc);
/* Callback for iOS demand keys parsed from IOHIDEventDriver::setProperties (ReportInterval/DetectionMode). */
typedef void (*NuwaSensorHidDemandFn)(unsigned kind, uint32_t value);
void nuwa_sensor_hid_set_demand(NuwaSensorHidDemandFn fn);
/* Creates the MobileGestalt accel/gyro IODeviceTree nodes (NSH_NODE_* bits) when the services are published. */
int nuwa_sensor_hid_publish_gestalt(unsigned nodes);
/* Stamp event drivers that attached and replay a pending orientation state; called from the sensor thread. */
void nuwa_sensor_hid_poll(void);
/* 1 while a published device has no event driver yet or an orientation state has not been delivered. */
int nuwa_sensor_hid_poll_pending(void);

/* [kind][0] status (1 started, 2 refused, 3 bound, 4 bound with IOHIDEvent hooks for light/prox), [1] reports accepted
 * (light/prox: events dispatched), [2] refused (light/prox: hook qualification or event errors), [3] dropped (no driver),
 * [4] last result. First dimension is NSH_KIND_COUNT (9, including 0xff0c/8, 0xff0c/4, and 0xff0c/5 device motion). */
extern volatile uint32_t native_sensor_hid[9][5];
/* 100-byte device-motion report (22G100 CMDeviceMotionReport::Compass v2), byte 0 = version 2. */
void nuwa_sensor_hid_send_compass(const uint8_t report[100]);
/* Copy live counters onto the orientation device, or the accelerometer if orientation is absent. */
void nuwa_sensor_hid_publish_diag(const int32_t stats[16], const int32_t rpc[10], const char *text, const int32_t qrtr[16]);

#ifdef __cplusplus
}
#endif
#endif
