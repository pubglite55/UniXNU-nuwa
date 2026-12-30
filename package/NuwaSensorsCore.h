/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Portable manager for the ADSP sensor protection domain (msm/adsp/sensor_pd) sensor client
 * service (QMI 0x190): service up/down, SUID discovery, attributes, streams, sample conversion
 * and the device-orientation state machine. Single threaded: the kernel glue owns the thread
 * and feeds QMI packets into nuwa_sns_core_receive(); host tests use a simulated hub.
 * Nothing here invents sensor data: samples exist only after a hub event. */
#ifndef NUWA_SENSORS_CORE_H
#define NUWA_SENSORS_CORE_H
#include <stdint.h>
#include "NuwaSensorsProto.h"
#include "NuwaSensorsCompass.h"
#ifdef __cplusplus
extern "C" {
#endif

enum {
    NSK_ACCEL = 0, NSK_GYRO = 1, NSK_MAG = 2, NSK_LIGHT = 3, NSK_PROX = 4, NSK_PRESSURE = 5,
    NSK_ROTV = 6, NSK_MAGCAL = 7, NSK_COUNT = 8,
};
enum { NSC_MODE_SERVICES = 1, NSC_MODE_LOOKUP = 2, NSC_MODE_STREAM = 3 };
enum { NSC_OFF = 0, NSC_ON_CHANGE = 1, NSC_STREAMING = 2 };
enum { NSC_CONN_LOOKUP = 0, NSC_CONNS = 1 + NSK_COUNT };
enum {
    NSH_BIT_ACCEL = 1u << NSK_ACCEL, NSH_BIT_GYRO = 1u << NSK_GYRO, NSH_BIT_MAG = 1u << NSK_MAG,
    NSH_BIT_LIGHT = 1u << NSK_LIGHT, NSH_BIT_PROX = 1u << NSK_PROX, NSH_BIT_PRESSURE = 1u << NSK_PRESSURE,
};
/* UIDeviceOrientation order: the orientation event usage is 0x64 + state. */
enum {
    NSO_UNKNOWN = 0, NSO_PORTRAIT = 1, NSO_UPSIDE_DOWN = 2, NSO_LANDSCAPE_LEFT = 3,
    NSO_LANDSCAPE_RIGHT = 4, NSO_FACE_UP = 5, NSO_FACE_DOWN = 6, NSO_STATES = 7,
};
#define NSO_HOLD_MS 250u

typedef struct {
    unsigned kind;
    uint64_t timestamp;   /* hub QTimer ticks (19.2 MHz) */
    int32_t value[3];     /* iOS units: 16.16 g / rad/s / uT / kPa; lux (value[0]) + raw count; prox near + raw ADC */
    int32_t milli[3];     /* hub units x 1000, unmapped, for diagnostics */
    int32_t status;       /* accuracy 0..3, -1 when the hub did not give one */
} NuwaSnsSample;

typedef struct {
    void *context;
    uint64_t (*now_ms)(void *context);
    /* One QMI message to the sensor service; 0 queued, nonzero refused. */
    int (*send)(void *context, const uint8_t *data, uint32_t length);
    void (*trace)(void *context, const char *line);
    void (*sample)(void *context, const NuwaSnsSample *sample);
    void (*found)(void *context, unsigned kind);
    void (*orientation)(void *context, int state);
    /* 100-byte compass report (22G100 CMDeviceMotionReport::Compass v2). Byte 0 is version 2. */
    void (*send_compass)(void *context, const uint8_t report[NSC_COMPASS_REPORT_BYTES]);
    /* Per-connection send. conn 0 is lookup; conn 1 + kind is that sensor. Null falls back to send. */
    int (*send_conn)(void *context, unsigned conn, const uint8_t *data, uint32_t length);
} NuwaSnsOps;

typedef struct {
    uint16_t next_txn;
    uint16_t pending_txn;
    int pending;
    uint32_t pending_msg;
    uint32_t pending_arg;
    uint64_t sent_ms;
} NuwaSnsConn;

typedef struct {
    uint32_t mode;                        /* lowest two bits, with 0 coerced to 1 (NSC_MODE_SERVICES) */
    uint32_t orient, light, prox, sensor_only;   /* decoded sensors= argument flags */
    uint32_t rpc;                         /* 0x100: start the ADSP sensor-PD FastRPC reverse file service (default off) */
    uint32_t compass;                     /* 0x200: fuse rotv + mag_cal into the 100-byte compass report */
} NuwaSnsMode;

typedef struct {
    uint32_t mode;                        /* NSC_MODE_SERVICES / LOOKUP / STREAM */
    NspAxes axes[3];                      /* accelerometer, gyroscope, magnetometer */
    uint32_t als_permille;                /* ambient light scale, 1000 = identity */
    char type[NSK_COUNT][NSP_TYPE_MAX];   /* hub data types; empty skips the kind */
    uint32_t motion_hz;                   /* nonzero: fixed motion rate instead of iOS demand */
    uint32_t prox_always;                 /* stream proximity without a detection demand */
    uint32_t orient;                      /* compute device orientation from the accelerometer */
    uint32_t hid_mask;                    /* NSH_BIT_* kinds whose streams/samples are wanted */
    uint32_t log;                         /* 0 failures, 1 rationed, 2 verbose */
    uint32_t compass;                     /* 1: subscribe rotv (stream) and mag_cal (on change), emit compass reports */
    uint32_t compass_mode;                /* NSC_COMPASS_MODE_FUSION (0) or NSC_COMPASS_MODE_ROTV (1) */
} NuwaSnsConfig;

typedef struct {
    int found;
    NspSuid suid;
    unsigned suids;
    int attr_state;                       /* 0 ask, 1 asked/waiting, 2 described, 3 gave up (defaults) */
    unsigned attr_tries;
    uint64_t attr_deadline;
    NspAttrs attrs;
    uint32_t demand_us;
    int want, active, requested;          /* NSC_OFF / ON_CHANGE / STREAMING */
    uint32_t want_rate, active_rate, requested_rate;   /* float bits, Hz */
    unsigned tries;
    uint64_t retry_at;
    int failed;
    uint32_t events, errors, bad, skipped;
    int first_logged, quiet_logged;
    uint64_t active_since, sample_ms;
    NuwaSnsSample last;
} NuwaSnsSensor;

typedef struct {
    const NuwaSnsOps *ops;
    NuwaSnsConfig cfg;
    int32_t stage, error;
    int up;
    int display_asleep;                   /* 1 while display off: pause non-wakeup streams */
    uint32_t node, port, instance, generation;
    uint64_t wait_since;
    uint32_t sent, refused, responses, reports, malformed, unexpected, failures, timeouts, stale;
    NuwaSnsConn conn[NSC_CONNS];
    uint32_t lookup_sent;                 /* bit per kind: SUID request accepted; bit NSK_COUNT: every-type list */
    unsigned lookup_tries[NSK_COUNT + 1]; /* per-kind failed SUID lookups (NSK_COUNT: every-type list) */
    uint64_t lookup_retry_at;
    int discovery_done, discovery_logged;
    uint64_t discovery_started;
    NuwaSnsSensor sensor[NSK_COUNT];
    int orient_state, orient_candidate;
    uint64_t orient_since_ms;
    uint32_t samples[NSK_COUNT];
    uint32_t compass_reports;             /* 100-byte reports handed to send_compass */
    NscCompass compass;
    unsigned transitions, budget;
    char line[192];
} NuwaSnsCore;

void nuwa_sns_config_defaults(NuwaSnsConfig *cfg);
/* Decodes the sensors= bitmask: low 2 bits 1 services / 2 lookup / 3 streams (0 coerces to 1);
 * 0x10 orientation, 0x20 ambient light, 0x40 proximity, 0x80 sensor-only descriptor, 0x100 FastRPC
 * reverse file service (adsp_default_listener, default off), 0x200 compass. */
void nuwa_sns_mode_decode(unsigned mode, NuwaSnsMode *out);
const char *nuwa_sns_kind_name(unsigned kind);
void nuwa_sns_core_init(NuwaSnsCore *c, const NuwaSnsOps *ops, const NuwaSnsConfig *cfg);
/* Service state from the router (service 0x190 up/down, its address and port generation). */
void nuwa_sns_core_server(NuwaSnsCore *c, int up, uint32_t node, uint32_t port, uint32_t instance, uint32_t generation);
/* One QMI message that arrived from node:port. conn selects the local client (NSC_CONN_LOOKUP or 1 + kind). */
void nuwa_sns_core_receive_conn(NuwaSnsCore *c, unsigned conn, const uint8_t *data, uint32_t length);
/* nuwa_sns_core_receive_conn, matching a response to the connection whose pending transaction it is. */
void nuwa_sns_core_receive(NuwaSnsCore *c, const uint8_t *data, uint32_t length);
void nuwa_sns_core_tick(NuwaSnsCore *c);
/* How long the owner thread may sleep before the next tick is due (1..60000 ms). */
uint32_t nuwa_sns_core_idle_ms(const NuwaSnsCore *c);
/* iOS's request for a sensor (report interval in microseconds; 0 stops; proximity any nonzero). */
void nuwa_sns_core_demand(NuwaSnsCore *c, unsigned kind, uint32_t interval_us);
/* Display power transition: 0 pauses non-wakeup streams (keeps demanded proximity); 1 resumes. */
void nuwa_sns_core_display_power(NuwaSnsCore *c, int on);
void nuwa_sns_core_stage(NuwaSnsCore *c, int32_t stage, int32_t error);

/* Device orientation from the accelerometer (integer only, same thresholds as the reference). */
void nuwa_sns_orient_init(int *state, int *candidate, uint64_t *since_ms);
/* One 16.16 g sample in iOS's convention; returns the state when it changes, else -1. */
int nuwa_sns_orient_update(int *state, int *candidate, uint64_t *since_ms, int32_t x, int32_t y, int32_t z, uint64_t now_ms);

#ifdef __cplusplus
}
#endif
#endif
