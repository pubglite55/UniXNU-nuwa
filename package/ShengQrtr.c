/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The IPC router link to the audio DSP (GLINK channel "IPCRTR", which the DSP opens) and the service locator on it. The DSP's protection
 * domains (audio, charger, sensors) ask the application processor's locator which domains provide a service before they start; the
 * battery manager runs in the charger domain. Started with adsp=2. Everything runs in the DSP thread's callbacks: each packet is
 * handled at once and any answer is queued with sheng_adsp_send, so nothing here waits. */
#include <stddef.h>
#include <stdint.h>
#include "QcomQrtr.h"
#include "ShengAdsp.h"
#include "ShengQrtr.h"

/* [0] stage (1 channel registered, 2 link up, 3 the DSP's hello, negative: registration failed), [1] packets in, [2] data packets in,
 * [3] bad packets, [4] packets out, [5] sends refused, [6] locator requests, [7] locator answers, [8] the DSP's node, [9] services the
 * DSP announced, [10] link ups, [11] link downs, [12] data for ports we do not have, [13] the last locator request's service name
 * length | its first byte << 8 */
volatile int32_t native_qrtr_stats[16];
/* the services the DSP announced, as service:instance in hex */
char native_qrtr_text[96];

enum {kLocalNode = 1, kLocatorPort = 1};

static const char *const kAudio[] = {"avs/audio", NULL};
static const char *const kGps[] = {"gps/gps_service", NULL};
static const QcomPdDomain kDomains[] = {
    {"msm/adsp/audio_pd", 74, kAudio},   {"msm/adsp/root_pd", 74, NULL}, {"msm/adsp/charger_pd", 74, NULL},
    {"msm/adsp/sensor_pd", 74, NULL},    {"msm/cdsp/root_pd", 76, NULL}, {"msm/modem/root_pd", 180, kGps},
};

static QcomQrtr gQrtr;
static ShengAdspChannel *gChannel;

/* ---- the sensor client (service 0x190) ---- */
/* Two slots: bind writes the inactive slot completely before release-publishing it, so a concurrent ADSP callback holding
 * the previously published pointer never observes a half-updated struct. bind/unbind are single-writer (serialized by the
 * owner). */
static ShengQrtrSensor gBoundSensor[2];
static const ShengQrtrSensor *gSensorOps;
static unsigned gBoundSlot;
static int gSensorUp;
static uint32_t gSensorNode, gSensorPort, gSensorInstance, gSensorGeneration, gSensorGenerations;
static uint32_t gSensorStale, gSensorEvents;

static const ShengQrtrSensor *sensor_ops(void)
{
    return __atomic_load_n(&gSensorOps, __ATOMIC_ACQUIRE);
}

static void sensor_notify(int up, uint32_t node, uint32_t port, uint32_t instance, uint32_t generation)
{
    const ShengQrtrSensor *ops = sensor_ops();
    if (ops && ops->service) ops->service(ops->context, up, node, port, instance, generation);
}

static void sensor_down(void)
{
    if (!__atomic_load_n(&gSensorUp, __ATOMIC_ACQUIRE)) return;
    const uint32_t node = __atomic_load_n(&gSensorNode, __ATOMIC_RELAXED);
    const uint32_t port = __atomic_load_n(&gSensorPort, __ATOMIC_RELAXED);
    const uint32_t instance = __atomic_load_n(&gSensorInstance, __ATOMIC_RELAXED);
    const uint32_t generation = ++gSensorGenerations;
    __atomic_store_n(&gSensorUp, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gSensorGeneration, generation, __ATOMIC_RELEASE);
    gSensorEvents++;
    sensor_notify(0, node, port, instance, generation);
}

static void sensor_up(uint32_t node, uint32_t port, uint32_t instance)
{
    const uint32_t generation = ++gSensorGenerations;
    __atomic_store_n(&gSensorNode, node, __ATOMIC_RELEASE);
    __atomic_store_n(&gSensorPort, port, __ATOMIC_RELEASE);
    __atomic_store_n(&gSensorInstance, instance, __ATOMIC_RELEASE);
    __atomic_store_n(&gSensorGeneration, generation, __ATOMIC_RELEASE);
    __atomic_store_n(&gSensorUp, 1, __ATOMIC_RELEASE);
    gSensorEvents++;
    sensor_notify(1, node, port, instance, generation);
}

/* Compares the router's remote service list with the sensor service we know. The router calls this after every control packet. */
static void sync_sensor_service(void)
{
    const int index = qcom_qrtr_find_remote(&gQrtr, SHENG_QRTR_SENSOR_SERVICE);
    if (index < 0) {sensor_down(); return;}
    const uint32_t node = gQrtr.remote[index].node, port = gQrtr.remote[index].port, instance = gQrtr.remote[index].instance;
    if (__atomic_load_n(&gSensorUp, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&gSensorNode, __ATOMIC_RELAXED) == node &&
        __atomic_load_n(&gSensorPort, __ATOMIC_RELAXED) == port &&
        __atomic_load_n(&gSensorInstance, __ATOMIC_RELAXED) == instance) return;
    sensor_down();
    sensor_up(node, port, instance);
}

static void sensorReceive(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{
    (void)context; (void)q;
    if (!__atomic_load_n(&gSensorUp, __ATOMIC_ACQUIRE) || node != __atomic_load_n(&gSensorNode, __ATOMIC_RELAXED) ||
        from != __atomic_load_n(&gSensorPort, __ATOMIC_RELAXED)) {gSensorStale++; return;}
    const ShengQrtrSensor *ops = sensor_ops();
    if (!ops) return;
    if (port < SHENG_QRTR_SENSOR_PORT) return;
    const unsigned conn = port - SHENG_QRTR_SENSOR_PORT;
    if (conn >= SHENG_QRTR_SENSOR_CONNS) return;
    if (ops->receive_conn) ops->receive_conn(ops->context, conn, data, length);
    else if (conn == 0 && ops->receive) ops->receive(ops->context, data, length);
}

static int send(void *context, const uint8_t *packet, uint32_t length)
{
    (void)context;
    return sheng_adsp_send(gChannel, packet, length) ? -1 : 0;
}

static void hex(char *out, unsigned *at, unsigned cap, uint32_t value)
{
    char digits[8];
    unsigned n = 0;
    do {digits[n++] = "0123456789abcdef"[value & 15]; value >>= 4;} while (value && n < 8);
    while (n && *at + 1 < cap) out[(*at)++] = digits[--n];
}

static void counters(void)
{
    native_qrtr_stats[1] = (int32_t)gQrtr.rx_packets;
    native_qrtr_stats[2] = (int32_t)gQrtr.rx_data;
    native_qrtr_stats[3] = (int32_t)gQrtr.rx_bad;
    native_qrtr_stats[4] = (int32_t)__atomic_load_n(&gQrtr.tx_packets, __ATOMIC_RELAXED);
    native_qrtr_stats[5] = (int32_t)__atomic_load_n(&gQrtr.tx_refused, __ATOMIC_RELAXED);
    native_qrtr_stats[8] = gQrtr.hello_received ? (int32_t)gQrtr.remote_node : -1;
    native_qrtr_stats[9] = (int32_t)gQrtr.remote_count;
    native_qrtr_stats[12] = (int32_t)gQrtr.rx_unrouted;
    native_qrtr_stats[14] = (int32_t)(__atomic_load_n(&gSensorUp, __ATOMIC_ACQUIRE) | (uint32_t)(gSensorGenerations & 0x3fffu) << 1 |
                                       (uint32_t)(gSensorEvents & 7u) << 15);
    native_qrtr_stats[15] = (int32_t)gSensorStale;
    if (gQrtr.hello_received && native_qrtr_stats[0] == 2) native_qrtr_stats[0] = 3;
    unsigned at = 0;
    const unsigned cap = sizeof native_qrtr_text;
    for (uint32_t i = 0; i < gQrtr.remote_count && at + 4 < cap; ++i) {
        if (at) native_qrtr_text[at++] = ' ';
        hex(native_qrtr_text, &at, cap, gQrtr.remote[i].service);
        if (at + 1 < cap) native_qrtr_text[at++] = ':';
        hex(native_qrtr_text, &at, cap, gQrtr.remote[i].instance);
    }
    native_qrtr_text[at] = 0;
}

static void locator(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{
    (void)context;
    uint8_t answer[480];
    QcomQmiMessage m;
    uint32_t size = 0;
    native_qrtr_stats[6]++;
    if (!qcom_qmi_parse(data, length, &m)) {
        const uint8_t *name = qcom_qmi_tlv(&m, 0x01, &size);
        if (name) native_qrtr_stats[13] = (int32_t)(size | (size ? (uint32_t)name[0] << 8 : 0));
    }
    const uint32_t n = qcom_servloc_answer(kDomains, sizeof kDomains / sizeof kDomains[0], data, length, answer, sizeof answer);
    if (n && !qcom_qrtr_send_data(q, port, node, from, answer, n)) native_qrtr_stats[7]++;
}

static void linkState(void *context, int up)
{
    (void)context;
    if (up) {
        native_qrtr_stats[10]++;
        /* a fresh link: forget the old one's hello and services, keep ours */
        gQrtr.hello_sent = gQrtr.hello_received = 0;
        gQrtr.remote_count = 0;
        gQrtr.remote_node = QCOM_QRTR_NODE_BROADCAST;
        sensor_down();
        native_qrtr_stats[0] = 2;
        qcom_qrtr_start(&gQrtr);
    } else {
        native_qrtr_stats[11]++;
        sensor_down();
        native_qrtr_stats[0] = 1;
    }
    counters();
}

static void linkReceive(void *context, const uint8_t *data, uint32_t length)
{
    (void)context;
    qcom_qrtr_receive(&gQrtr, data, length);
    sync_sensor_service();
    counters();
}

void sheng_qrtr_start(void)
{
    static const ShengAdspClient client = {linkState, linkReceive};
    if (__atomic_load_n(&gSensorUp, __ATOMIC_ACQUIRE)) sensor_down();
    gSensorGenerations = 0;
    gSensorStale = 0;
    gSensorEvents = 0;
    qcom_qrtr_init(&gQrtr, kLocalNode, send, NULL);
    qcom_qrtr_add_service(&gQrtr, QCOM_SERVLOC_SERVICE, QCOM_SERVLOC_INSTANCE, kLocatorPort, locator, NULL);
    for (unsigned conn = 0; conn < SHENG_QRTR_SENSOR_CONNS; ++conn)
        qcom_qrtr_add_client(&gQrtr, SHENG_QRTR_SENSOR_PORT + conn, sensorReceive, NULL);
    gChannel = sheng_adsp_channel("IPCRTR", 2048, 12, 0, &client, NULL);
    native_qrtr_stats[0] = gChannel ? 1 : -1;
}

void sheng_qrtr_sensor_bind(const ShengQrtrSensor *sensor)
{
    if (sensor) {
        const unsigned slot = gBoundSlot ^ 1u;
        gBoundSensor[slot] = *sensor;
        __atomic_store_n(&gSensorOps, &gBoundSensor[slot], __ATOMIC_RELEASE);
        gBoundSlot = slot;
        if (__atomic_load_n(&gSensorUp, __ATOMIC_ACQUIRE)) {
            const ShengQrtrSensor published = gBoundSensor[slot];
            if (published.service)
                published.service(published.context, 1, __atomic_load_n(&gSensorNode, __ATOMIC_RELAXED),
                                  __atomic_load_n(&gSensorPort, __ATOMIC_RELAXED),
                                  __atomic_load_n(&gSensorInstance, __ATOMIC_RELAXED),
                                  __atomic_load_n(&gSensorGeneration, __ATOMIC_RELAXED));
        }
    } else {
        __atomic_store_n(&gSensorOps, (const ShengQrtrSensor *)0, __ATOMIC_RELEASE);
    }
}

int sheng_qrtr_sensor_send_conn(unsigned conn, const uint8_t *data, uint32_t length)
{
    int rc = -1;
    if (conn < SHENG_QRTR_SENSOR_CONNS && data && length && __atomic_load_n(&gSensorUp, __ATOMIC_ACQUIRE)) {
        const uint32_t node = __atomic_load_n(&gSensorNode, __ATOMIC_RELAXED);
        const uint32_t port = __atomic_load_n(&gSensorPort, __ATOMIC_RELAXED);
        rc = qcom_qrtr_send_data(&gQrtr, SHENG_QRTR_SENSOR_PORT + conn, node, port, data, length);
    }
    /* Refresh even when the send is refused or the service is down: otherwise qrtr.tx stays stale until the next RX. */
    native_qrtr_stats[4] = (int32_t)__atomic_load_n(&gQrtr.tx_packets, __ATOMIC_RELAXED);
    native_qrtr_stats[5] = (int32_t)__atomic_load_n(&gQrtr.tx_refused, __ATOMIC_RELAXED);
    return rc;
}

int sheng_qrtr_sensor_send(const uint8_t *data, uint32_t length)
{
    return sheng_qrtr_sensor_send_conn(0, data, length);
}

int sheng_qrtr_sensor_status(uint32_t *node, uint32_t *port, uint32_t *instance, uint32_t *generation)
{
    const int up = __atomic_load_n(&gSensorUp, __ATOMIC_ACQUIRE) ? 1 : 0;
    if (node) *node = __atomic_load_n(&gSensorNode, __ATOMIC_RELAXED);
    if (port) *port = __atomic_load_n(&gSensorPort, __ATOMIC_RELAXED);
    if (instance) *instance = __atomic_load_n(&gSensorInstance, __ATOMIC_RELAXED);
    if (generation) *generation = __atomic_load_n(&gSensorGeneration, __ATOMIC_RELAXED);
    return up;
}
