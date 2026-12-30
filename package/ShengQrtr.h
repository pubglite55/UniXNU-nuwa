/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Client side of the ADSP IPC router link (ShengQrtr.c): the sensor client service (QMI service 0x190, msm/adsp/sensor_pd) is
 * discovered from the router's NEW_SERVER/DEL_SERVER announcements and reached over a local client port. Callbacks run on the ADSP
 * thread (the GLINK link callback): copy what you need and wake your own thread; never block there. */
#ifndef SHENG_QRTR_H
#define SHENG_QRTR_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SHENG_QRTR_SENSOR_SERVICE 0x190u
#define SHENG_QRTR_SENSOR_PORT 2u
/* Local client ports SHENG_QRTR_SENSOR_PORT + conn (2..10): conn 0 is lookup, conn 1 + kind is that sensor. */
#define SHENG_QRTR_SENSOR_CONNS 9u

typedef struct {
    /* The sensor service appeared, moved (restarted on another node/port) or went away; generation changes with every transition. */
    void (*service)(void *context, int up, uint32_t node, uint32_t port, uint32_t instance, uint32_t generation);
    /* One QMI message from the sensor service on the lookup port (conn 0). Unused when receive_conn is set. */
    void (*receive)(void *context, const uint8_t *data, uint32_t length);
    void *context;
    /* Same delivery with the local connection index. When set, receive is not called. */
    void (*receive_conn)(void *context, unsigned conn, const uint8_t *data, uint32_t length);
} ShengQrtrSensor;

/* Starts the IPCRTR link and the locator service (called by AdspProbe before the DSP can open the channel). */
void sheng_qrtr_start(void);
/* Binds (or with null unbinds) the sensor client. Callbacks normally run on the ADSP thread; when a service is already up,
 * the initial replay runs synchronously on the binding thread and must still be non-blocking. bind/unbind are single-writer
 * (serialize calls by the owner). */
void sheng_qrtr_sensor_bind(const ShengQrtrSensor *sensor);
/* One QMI request to the sensor service from local port SHENG_QRTR_SENSOR_PORT + conn.
 * 0 queued, -1 not up, conn out of range, or the router queue refused it. Safe from the client's own thread. */
int sheng_qrtr_sensor_send_conn(unsigned conn, const uint8_t *data, uint32_t length);
/* sheng_qrtr_sensor_send_conn(0, ...). */
int sheng_qrtr_sensor_send(const uint8_t *data, uint32_t length);
/* Current state: 1 up, 0 down. Any output pointer may be null. */
int sheng_qrtr_sensor_status(uint32_t *node, uint32_t *port, uint32_t *instance, uint32_t *generation);

#ifdef __cplusplus
}
#endif
#endif
