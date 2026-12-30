/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Kernel probe glue for the nuwa SSC sensors (NuwaSensorsProbe.cpp): boots the sensor client thread once HidInputProbe has
 * loaded IOHIDFamily and the sensor HID class is registered. Default off (boot arg sensors=0/absent). */
#ifndef NUWA_SENSORS_PROBE_H
#define NUWA_SENSORS_PROBE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* resource: the IOHIDResource service; mode: the sensors boot argument (low 2 bits: 1 services, 2 lookup, 3 streams;
 * 0x10 orientation service, 0x20 ambient light, 0x40 proximity, 0x80 sensor-only descriptor; 0x100 FastRPC reverse file
 * service for the sensor PD, default off; magnetometer defaults on with sensors-mag=TYPE, '-' disables). */
void nuwa_sensors_probe_start(void *resource, unsigned mode);

/* [0] stage (1 HID published, 2 thread running, 3 service up, negative error), [1] service transitions, [2] packets accepted
 * into the ring, [3] core reports, [4] samples, [5] HID published mask (NSH_BIT(kind): accel 0, gyro 1, orient 2,
 * light 3, prox 4, mag 5), [6] ring drops (full or oversized >1056, never truncated), [7] core failures, [8] core
 * malformed, [9] requests sent, [10] responses, [11] last light lux, [12] proximity near, [13] proximity raw ADC,
 * [14] orientation state, [15] refused. */
extern volatile int32_t native_sensors_stats[16];
extern char native_sensors_text[96];
/* ADSP sensor-PD FastRPC reverse file service (NuwaSensorsFastRpc.cpp, sensors bit 0x100): [0] stage (SsrSt*; 0 until the
 * service thread starts, negative: failed to start), [1] error, [2] calls, [3] opens, [4] missing, [5] refused,
 * [6] bytes read/written, [7] arena heap used, [8] pack state (SsrPack*), [9] channel up. */
extern volatile int32_t native_sensors_rpc[10];

#ifdef __cplusplus
}
#endif
#endif
