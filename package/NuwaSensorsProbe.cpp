/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* The nuwa SSC sensor probe: one kernel thread owns the sensor client (QMI service 0x190 over ShengQrtr) and feeds the HID
 * devices (NuwaSensorHid). The ADSP thread's callbacks only copy into the ring, record the service state and wake this thread.
 * Nothing here invents data: samples exist only after a hub event. See docs/nuwa-sensors-ssc.md. */
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" {
#include "NuwaSensorsCore.h"
#include "NuwaSensorsHid.h"
#include "NuwaSensorsRing.h"
#include "ShengQrtr.h"
/* NuwaSensorsFastRpc.cpp: starts the independent sensor-PD FastRPC reverse file service thread when sensors= has 0x100. */
int nuwa_sensors_rpc_start(uint32_t log_level);
}
#include "NuwaSensorHid.h"
#include "NuwaSensorsProbe.h"

extern "C" {
volatile int32_t native_sensors_stats[16];
volatile int32_t native_sensors_rpc[10];
char native_sensors_text[96];
extern volatile int32_t native_qrtr_stats[16];
}

namespace {

static_assert(SHENG_QRTR_SENSOR_CONNS == NSC_CONNS, "sensor QRTR ports");

Nsring *gRing;
uint8_t gPacket[NSRING_PACKET];
IOSimpleLock *gRingLock;
volatile uint32_t gWakePending;
volatile int gCallbacksOff;
volatile uint32_t gCallbacksActive;
volatile int gServiceUp;
volatile uint32_t gServiceNode, gServicePort, gServiceInstance, gServiceGeneration;
volatile uint32_t gSeenGeneration;
volatile int gSeenUp;
NuwaSnsCore gCore;
NuwaSnsConfig gCfg;
int gStarted;
uint32_t gTraceLines;
volatile uint32_t gDemandValue[NSH_KIND_COUNT];
volatile uint32_t gDemandPendingMask;
volatile int gDisplayPowerReq = 1;
volatile uint32_t gDisplayPowerSeq = 0;

/* Called from the IOHIDEventDriver::setProperties hook on whatever thread sets the property; the owner sensor
 * thread applies the demand to gCore. One slot per HID kind so concurrent properties cannot overwrite each other. */
void probeHidDemand(unsigned kind, uint32_t value)
{
    if (kind >= NSH_KIND_COUNT) return;
    __atomic_store_n(&gDemandValue[kind], value, __ATOMIC_RELAXED);
    __atomic_fetch_or(&gDemandPendingMask, 1u << kind, __ATOMIC_RELEASE);
    __atomic_fetch_or(&gWakePending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWakePending);
}

uint64_t nowMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ull;
}

void note(const char *text)
{
    uint32_t at = 0;
    for (; text && text[at] && at < sizeof native_sensors_text - 1; ++at) native_sensors_text[at] = text[at];
    native_sensors_text[at] = 0;
}

/* Publish a non-volatile snapshot of the live counters on the orientation (or accel) HID node, so ioreg always
 * shows the same values as kern.unixnu_als_diag. */
void publishDiagSnapshot()
{
    int32_t stats[16], rpc[10], qrtr[16];
    for (unsigned i = 0; i < 16; ++i) stats[i] = native_sensors_stats[i];
    for (unsigned i = 0; i < 10; ++i) rpc[i] = native_sensors_rpc[i];
    for (unsigned i = 0; i < 16; ++i) qrtr[i] = native_qrtr_stats[i];
    nuwa_sensor_hid_publish_diag(stats, rpc, native_sensors_text, qrtr);
}

void traceLine(const char *line)
{
    if (!line) return;
    note(line);
    if (gTraceLines < 48) printf("[nuwa-sensors] %s\n", line);
    gTraceLines++;
}

/* The ADSP thread: copy the packet, wake the owner thread. Oversized packets are rejected before enqueue (never
 * truncated) and counted as ring drops; stats[2] counts only packets accepted into the ring. The active counter lets
 * failure cleanup wait out an in-flight callback before freeing gRingLock; callbacks arriving after gCallbacksOff are
 * set return without touching the lock. */
void sensorReceiveConn(void *, unsigned conn, const uint8_t *data, uint32_t length)
{
    __atomic_fetch_add(&gCallbacksActive, 1u, __ATOMIC_ACQ_REL);
    if (!__atomic_load_n(&gCallbacksOff, __ATOMIC_ACQUIRE) && gRingLock && gRing && data && length) {
        int pushed = 0;
        IOSimpleLockLock(gRingLock);
        const int rc = nsring_push_conn(gRing, conn, data, length);
        if (rc == NSRING_OK) {
            native_sensors_stats[2] = native_sensors_stats[2] + 1;
            pushed = 1;
        } else {
            native_sensors_stats[6] = native_sensors_stats[6] + 1;
        }
        IOSimpleLockUnlock(gRingLock);
        if (pushed) {
            __atomic_fetch_or(&gWakePending, 1u, __ATOMIC_RELEASE);
            thread_wakeup((event_t)&gWakePending);
        }
    }
    __atomic_fetch_sub(&gCallbacksActive, 1u, __ATOMIC_ACQ_REL);
}

/* One atomic snapshot of the service transition: the owner thread never reads generation/up/node/port/instance from
 * different transitions. */
void sensorService(void *, int up, uint32_t node, uint32_t port, uint32_t instance, uint32_t generation)
{
    __atomic_fetch_add(&gCallbacksActive, 1u, __ATOMIC_ACQ_REL);
    if (!__atomic_load_n(&gCallbacksOff, __ATOMIC_ACQUIRE)) {
        if (gRingLock) {
            IOSimpleLockLock(gRingLock);
            gServiceNode = node;
            gServicePort = port;
            gServiceInstance = instance;
            gServiceGeneration = generation;
            gServiceUp = up ? 1 : 0;
            IOSimpleLockUnlock(gRingLock);
        } else {
            gServiceNode = node;
            gServicePort = port;
            gServiceInstance = instance;
            gServiceGeneration = generation;
            gServiceUp = up ? 1 : 0;
        }
        __atomic_fetch_or(&gWakePending, 1u, __ATOMIC_RELEASE);
        thread_wakeup((event_t)&gWakePending);
    }
    __atomic_fetch_sub(&gCallbacksActive, 1u, __ATOMIC_ACQ_REL);
}

/* Waits for an event up to ms milliseconds; returns the event bits (0: the deadline passed). Same race-free exchange as
 * AdspProbe's waitEvents. */
uint32_t waitEvents(uint32_t ms)
{
    uint32_t bits = __atomic_exchange_n(&gWakePending, 0u, __ATOMIC_ACQ_REL);
    if (bits) return bits;
    assert_wait_timeout((event_t)&gWakePending, THREAD_UNINT, ms, kMillisecondScale);
    bits = __atomic_exchange_n(&gWakePending, 0u, __ATOMIC_ACQ_REL);
    if (bits) {clear_wait(current_thread(), THREAD_AWAKENED); return bits;}
    thread_block(THREAD_CONTINUE_NULL);
    return __atomic_exchange_n(&gWakePending, 0u, __ATOMIC_ACQ_REL);
}

uint64_t opsNow(void *) {return nowMs();}
int opsSend(void *, const uint8_t *data, uint32_t length) {return sheng_qrtr_sensor_send(data, length) ? -1 : 0;}
int opsSendConn(void *, unsigned conn, const uint8_t *data, uint32_t length)
{
    return sheng_qrtr_sensor_send_conn(conn, data, length) ? -1 : 0;
}
void opsTrace(void *, const char *line) {traceLine(line);}
void opsFound(void *, unsigned) {}

void opsSample(void *, const NuwaSnsSample *sample)
{
    if (!sample) return;
    native_sensors_stats[4] = native_sensors_stats[4] + 1;
    switch (sample->kind) {
    case NSK_ACCEL:
        nuwa_sensor_hid_dispatch_sample(NSH_KIND_ACCEL, sample->value[0], sample->value[1], sample->value[2]);
        break;
    case NSK_GYRO:
        nuwa_sensor_hid_dispatch_sample(NSH_KIND_GYRO, sample->value[0], sample->value[1], sample->value[2]);
        break;
    case NSK_MAG:
        nuwa_sensor_hid_dispatch_sample(NSH_KIND_MAG, sample->value[0], sample->value[1], sample->value[2]);
        break;
    case NSK_LIGHT:
        native_sensors_stats[11] = sample->value[0] > 0 ? sample->value[0] : 0;
        nuwa_sensor_hid_dispatch_light(sample->value[0]);
        break;
    case NSK_PROX:
        native_sensors_stats[12] = sample->value[0] ? 1 : 0;
        native_sensors_stats[13] = sample->value[1];
        nuwa_sensor_hid_dispatch_proximity(sample->value[0] ? 1 : 0, sample->value[1]);
        break;
    default:
        break;
    }
}

void opsOrientation(void *, int state)
{
    native_sensors_stats[14] = state;
    nuwa_sensor_hid_dispatch_orientation(state);
}

void opsCompass(void *, const uint8_t report[NSC_COMPASS_REPORT_BYTES])
{
    nuwa_sensor_hid_send_compass(report);
}

const NuwaSnsOps kOps = {nullptr, opsNow, opsSend, opsTrace, opsSample, opsFound, opsOrientation, opsCompass, opsSendConn};

void copyArg(const char *name, char *out, uint32_t capacity, const char *fallback)
{
    char temp[48];
    int max = (int)sizeof temp;
    if (PE_parse_boot_argn(name, temp, max)) {
        temp[sizeof temp - 1] = 0;
        uint32_t i = 0;
        for (; temp[i] && i + 1 < capacity; ++i) out[i] = temp[i];
        out[i] = 0;
    } else {
        uint32_t i = 0;
        for (; fallback && fallback[i] && i + 1 < capacity; ++i) out[i] = fallback[i];
        out[i] = 0;
    }
}

void sensorThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "nuwa-sensors");
    nuwa_sns_core_init(&gCore, &kOps, &gCfg);
    uint32_t seenDisplaySeq = 0u;
    uint64_t lastDiagMs = 0;
    for (;;) {
        const uint32_t dispSeq = __atomic_load_n(&gDisplayPowerSeq, __ATOMIC_ACQUIRE);
        if (dispSeq != seenDisplaySeq) {
            seenDisplaySeq = dispSeq;
            nuwa_sns_core_display_power(&gCore, __atomic_load_n(&gDisplayPowerReq, __ATOMIC_ACQUIRE));
        }
        uint32_t generation, node, port, instance;
        int up;
        IOSimpleLockLock(gRingLock);
        generation = gServiceGeneration;
        up = gServiceUp;
        node = gServiceNode;
        port = gServicePort;
        instance = gServiceInstance;
        IOSimpleLockUnlock(gRingLock);
        if (generation != gSeenGeneration || up != gSeenUp) {
            gSeenGeneration = generation;
            gSeenUp = up;
            nuwa_sns_core_server(&gCore, up, node, port, instance, generation);
            native_sensors_stats[1] = native_sensors_stats[1] + 1;
            if (up) native_sensors_stats[0] = 3;
            publishDiagSnapshot();
        }
        const uint32_t demand_mask = __atomic_exchange_n(&gDemandPendingMask, 0u, __ATOMIC_ACQ_REL);
        for (unsigned k = 0; demand_mask && k < NSH_KIND_COUNT; ++k) {
            if (!(demand_mask & (1u << k))) continue;
            const uint32_t value = __atomic_load_n(&gDemandValue[k], __ATOMIC_RELAXED);
            unsigned core_kind = 0;
            if (nsh_core_kind(k, &core_kind)) nuwa_sns_core_demand(&gCore, core_kind, value);
        }
        for (;;) {
            uint32_t length = 0;
            uint32_t conn = 0;
            IOSimpleLockLock(gRingLock);
            if (!gRing || nsring_pop_conn(gRing, gPacket, sizeof gPacket, &length, &conn) != NSRING_OK) length = 0;
            IOSimpleLockUnlock(gRingLock);
            if (!length) break;
            native_sensors_stats[3] = native_sensors_stats[3] + 1;
            nuwa_sns_core_receive_conn(&gCore, conn, gPacket, length);
        }
        nuwa_sns_core_tick(&gCore);
        nuwa_sensor_hid_poll();
        native_sensors_stats[7] = (int32_t)gCore.failures;
        native_sensors_stats[8] = (int32_t)gCore.malformed;
        native_sensors_stats[9] = (int32_t)gCore.sent;
        native_sensors_stats[10] = (int32_t)gCore.responses;
        native_sensors_stats[15] = (int32_t)gCore.refused;
        const uint64_t diagMs = nowMs();
        if (diagMs >= lastDiagMs + 1000ull) {
            lastDiagMs = diagMs;
            publishDiagSnapshot();
        }
        uint32_t ms = nuwa_sns_core_idle_ms(&gCore);
        if (ms < 1) ms = 1;
        if (ms > 60000) ms = 60000;
        if (nuwa_sensor_hid_poll_pending() && ms > 250) ms = 250;
        waitEvents(ms);
    }
}

void cleanupFailedStart(void)
{
    __atomic_store_n(&gCallbacksOff, 1, __ATOMIC_RELEASE);
    sheng_qrtr_sensor_bind(nullptr);
    while (__atomic_load_n(&gCallbacksActive, __ATOMIC_ACQUIRE)) {}
    nuwa_sensor_hid_set_demand(nullptr);
    __atomic_store_n(&gDemandPendingMask, 0u, __ATOMIC_RELEASE);
    for (unsigned k = 0; k < NSH_KIND_COUNT; ++k) __atomic_store_n(&gDemandValue[k], 0u, __ATOMIC_RELAXED);
    nuwa_sensor_hid_unpublish();
    if (gRingLock) {
        IOSimpleLockFree(gRingLock);
        gRingLock = nullptr;
    }
    gServiceNode = 0;
    gServicePort = 0;
    gServiceInstance = 0;
    gServiceGeneration = 0;
    gServiceUp = 0;
    gSeenGeneration = 0;
    gSeenUp = 0;
    __atomic_store_n(&gWakePending, 0u, __ATOMIC_RELEASE);
    if (gRing) {
        IOFreeData(gRing, sizeof(Nsring));
        gRing = nullptr;
    }
    native_sensors_stats[5] = 0;
    gStarted = 0;
    __atomic_store_n(&gCallbacksOff, 0, __ATOMIC_RELEASE);
}

}  // namespace

extern "C" void nuwa_sensors_display_power(int on)
{
    __atomic_store_n(&gDisplayPowerReq, on ? 1 : 0, __ATOMIC_RELEASE);
    __atomic_fetch_add(&gDisplayPowerSeq, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&gStarted, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_or(&gWakePending, 4u, __ATOMIC_RELEASE);
        thread_wakeup((event_t)&gWakePending);
    }
}

extern "C" void nuwa_sensors_probe_start(void *resource, unsigned mode)
{
    if (gStarted || !resource || !mode) return;
    gStarted = 1;
    nuwa_sns_config_defaults(&gCfg);
    NuwaSnsMode decoded;
    nuwa_sns_mode_decode(mode, &decoded);
    gCfg.mode = decoded.mode;
    gCfg.compass = decoded.compass;
    const unsigned wantOrient = decoded.orient;
    const unsigned wantLight = decoded.light;
    const unsigned wantProx = decoded.prox;
    const unsigned sensorOnly = decoded.sensor_only;

    unsigned hz = 25;
    if (PE_parse_boot_argn("sensors-hz", &hz, sizeof hz)) {
        if (!hz) hz = 1;
        if (hz > 500) hz = 500;
    }
    gCfg.motion_hz = hz;
    unsigned scale = 1000;
    if (PE_parse_boot_argn("sensors-als-scale", &scale, sizeof scale) && scale) gCfg.als_permille = scale;
    unsigned proxOn = 1;
    if (!PE_parse_boot_argn("sensors-prox-on", &proxOn, sizeof proxOn)) proxOn = 1;
    gCfg.prox_always = proxOn ? 1u : 0u;
    unsigned log = 1;
    if (PE_parse_boot_argn("sensors-log", &log, sizeof log)) gCfg.log = log > 2 ? 2 : log;
    char axes[96];
    if (PE_parse_boot_argn("sensors-axes", axes, sizeof axes)) {
        axes[sizeof axes - 1] = 0;
        NspAxes parsed[3];
        nsp_axes_identity(&parsed[0]);
        nsp_axes_identity(&parsed[1]);
        nsp_axes_identity(&parsed[2]);
        if (!nsp_axes_parse(axes, &parsed[0], &parsed[1], &parsed[2])) {
            for (unsigned i = 0; i < 3; ++i) gCfg.axes[i] = parsed[i];
        } else {
            note("bad sensors-axes; identity used");
        }
    }
    gCfg.orient = wantOrient ? 1u : 0u;
    gCfg.hid_mask = NSH_BIT_ACCEL | NSH_BIT_GYRO | NSH_BIT_MAG;
    copyArg("sensors-mag", gCfg.type[NSK_MAG], NSP_TYPE_MAX, "mag");
    if (gCfg.type[NSK_MAG][0] == '-' && !gCfg.type[NSK_MAG][1]) gCfg.type[NSK_MAG][0] = 0;
    if (wantLight) {
        copyArg("sensors-als", gCfg.type[NSK_LIGHT], NSP_TYPE_MAX, "ambient_light");
        gCfg.hid_mask |= NSH_BIT_LIGHT;
    } else {
        gCfg.type[NSK_LIGHT][0] = 0;
    }
    if (wantProx) {
        copyArg("sensors-prox", gCfg.type[NSK_PROX], NSP_TYPE_MAX, "proximity");
        gCfg.hid_mask |= NSH_BIT_PROX;
    } else {
        gCfg.type[NSK_PROX][0] = 0;
    }
    if (decoded.compass) {
        copyArg("sensors-rotv", gCfg.type[NSK_ROTV], NSP_TYPE_MAX, "rotv");
        copyArg("sensors-magcal", gCfg.type[NSK_MAGCAL], NSP_TYPE_MAX, "mag_cal");
        gCfg.hid_mask |= NSH_BIT(NSH_KIND_DEVMOTION);
    }

    nuwa_sensor_hid_set_demand(probeHidDemand);
    unsigned published = 0;
    const struct {unsigned kind; unsigned flag;} devices[] = {
        {NSH_KIND_ACCEL, 1}, {NSH_KIND_GYRO, 1}, {NSH_KIND_MAG, 1}, {NSH_KIND_ORIENT, wantOrient},
        {NSH_KIND_LIGHT, wantLight}, {NSH_KIND_PROX, wantProx}, {NSH_KIND_DEVMOTION, decoded.compass},
        {NSH_KIND_DEVMOTION_9AXIS, decoded.compass}, {NSH_KIND_DEVMOTION_6AXIS, decoded.compass},
    };
    for (unsigned i = 0; i < sizeof devices / sizeof devices[0]; ++i) {
        if (!devices[i].flag) continue;
        if (!nuwa_sensor_hid_publish(resource, devices[i].kind, sensorOnly))
            published |= NSH_BIT(devices[i].kind);
    }
    native_sensors_stats[5] = (int32_t)published;
    if (!published) {
        native_sensors_stats[0] = -1;
        cleanupFailedStart();
        return;
    }
    gRing = static_cast<Nsring *>(IOMallocData(sizeof(Nsring)));
    if (!gRing) {
        native_sensors_stats[0] = -2;
        cleanupFailedStart();
        return;
    }
    memset(gRing, 0, sizeof(Nsring));
    gRingLock = IOSimpleLockAlloc();
    if (!gRingLock) {
        native_sensors_stats[0] = -2;
        cleanupFailedStart();
        return;
    }
    native_sensors_stats[0] = 1;
    static const ShengQrtrSensor sensor = {sensorService, nullptr, nullptr, sensorReceiveConn};
    sheng_qrtr_sensor_bind(&sensor);
    thread_t thread = nullptr;
    if (kernel_thread_start(sensorThread, nullptr, &thread) != KERN_SUCCESS || !thread) {
        native_sensors_stats[0] = -3;
        cleanupFailedStart();
        return;
    }
    thread_deallocate(thread);
    native_sensors_stats[0] = 2;
    /* The sensor-PD FastRPC reverse file service (adsp_default_listener/apps_std) is opt-in through sensors bit 0x100:
     * with the default sensors=1011 (0x3f3 = 0x73 | 0x80 sensor-only | 0x100 FastRPC | 0x200 compass) this starts and
     * shares the audio-owned fastrpcglink-apps-dsp channel; with bit 0x100 clear (e.g. sensors=115, the iOS 27
     * override) nothing here starts and the audio channel is untouched. */
    if (decoded.rpc) nuwa_sensors_rpc_start(gCfg.log);
    const unsigned nodes = nsh_gestalt_nodes(gCfg.mode, published);
    if (nodes) nuwa_sensor_hid_publish_gestalt(nodes);
}
