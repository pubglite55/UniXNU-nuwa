/* SPDX-License-Identifier: BSD-2-Clause-Patent */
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
#include "ShengQrtr.h"
}
#include "NuwaSensorHid.h"
#include "NuwaSensorsProbe.h"

extern "C" {
volatile int32_t native_sensors_stats[16];
char native_sensors_text[96];
}

namespace {

enum { kRingSlots = 8, kRingPacket = 1056 };

struct RingSlot {
    uint32_t length;
    uint8_t data[kRingPacket];
};

RingSlot gRing[kRingSlots];
IOSimpleLock *gRingLock;
volatile uint32_t gRingHead, gRingCount;
volatile uint32_t gWakePending;
volatile int gServiceUp;
volatile uint32_t gServiceNode, gServicePort, gServiceInstance, gServiceGeneration;
volatile uint32_t gSeenGeneration;
volatile int gSeenUp;
NuwaSnsCore gCore;
NuwaSnsConfig gCfg;
int gStarted;
uint32_t gTraceLines;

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

void traceLine(const char *line)
{
    if (!line) return;
    note(line);
    if (gTraceLines < 48) printf("[nuwa-sensors] %s\n", line);
    gTraceLines++;
}

/* The ADSP thread: copy the packet, wake the owner thread. */
void sensorReceive(void *, const uint8_t *data, uint32_t length)
{
    if (!gRingLock || !data || !length) return;
    IOSimpleLockLock(gRingLock);
    if (gRingCount < kRingSlots) {
        RingSlot &slot = gRing[(gRingHead + gRingCount) % kRingSlots];
        slot.length = length < kRingPacket ? length : kRingPacket;
        for (uint32_t i = 0; i < slot.length; ++i) slot.data[i] = data[i];
        gRingCount++;
        native_sensors_stats[2] = native_sensors_stats[2] + 1;
    } else {
        native_sensors_stats[6] = native_sensors_stats[6] + 1;
    }
    IOSimpleLockUnlock(gRingLock);
    __atomic_fetch_or(&gWakePending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWakePending);
}

void sensorService(void *, int up, uint32_t node, uint32_t port, uint32_t instance, uint32_t generation)
{
    __atomic_store_n(&gServiceNode, node, __ATOMIC_RELAXED);
    __atomic_store_n(&gServicePort, port, __ATOMIC_RELAXED);
    __atomic_store_n(&gServiceInstance, instance, __ATOMIC_RELAXED);
    __atomic_store_n(&gServiceUp, up ? 1 : 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gServiceGeneration, generation, __ATOMIC_RELEASE);
    __atomic_fetch_or(&gWakePending, 1u, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWakePending);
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
    case NSK_LIGHT:
        native_sensors_stats[11] = sample->value[0] > 0 ? sample->value[0] : 0;
        break;
    case NSK_PROX:
        native_sensors_stats[12] = sample->value[0] ? 1 : 0;
        native_sensors_stats[13] = sample->value[1];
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

const NuwaSnsOps kOps = {nullptr, opsNow, opsSend, opsTrace, opsSample, opsFound, opsOrientation};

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
    for (;;) {
        const uint32_t generation = __atomic_load_n(&gServiceGeneration, __ATOMIC_ACQUIRE);
        const int up = __atomic_load_n(&gServiceUp, __ATOMIC_ACQUIRE);
        if (generation != gSeenGeneration || up != gSeenUp) {
            gSeenGeneration = generation;
            gSeenUp = up;
            const uint32_t node = __atomic_load_n(&gServiceNode, __ATOMIC_RELAXED);
            const uint32_t port = __atomic_load_n(&gServicePort, __ATOMIC_RELAXED);
            const uint32_t instance = __atomic_load_n(&gServiceInstance, __ATOMIC_RELAXED);
            nuwa_sns_core_server(&gCore, up, node, port, instance, generation);
            native_sensors_stats[1] = native_sensors_stats[1] + 1;
            if (up) native_sensors_stats[0] = 3;
        }
        for (;;) {
            uint8_t packet[kRingPacket];
            uint32_t length = 0;
            IOSimpleLockLock(gRingLock);
            if (gRingCount) {
                RingSlot &slot = gRing[gRingHead % kRingSlots];
                length = slot.length;
                for (uint32_t i = 0; i < length; ++i) packet[i] = slot.data[i];
                gRingHead = (gRingHead + 1) % kRingSlots;
                gRingCount--;
            }
            IOSimpleLockUnlock(gRingLock);
            if (!length) break;
            native_sensors_stats[3] = native_sensors_stats[3] + 1;
            nuwa_sns_core_receive(&gCore, packet, length);
        }
        nuwa_sns_core_tick(&gCore);
        nuwa_sensor_hid_poll();
        native_sensors_stats[7] = (int32_t)gCore.failures;
        native_sensors_stats[8] = (int32_t)gCore.malformed;
        native_sensors_stats[9] = (int32_t)gCore.sent;
        native_sensors_stats[10] = (int32_t)gCore.responses;
        native_sensors_stats[15] = (int32_t)gCore.refused;
        uint32_t ms = nuwa_sns_core_idle_ms(&gCore);
        if (ms < 1) ms = 1;
        if (ms > 60000) ms = 60000;
        if (nuwa_sensor_hid_poll_pending() && ms > 250) ms = 250;
        waitEvents(ms);
    }
}

}  // namespace

extern "C" void nuwa_sensors_probe_start(void *resource, unsigned mode)
{
    if (gStarted || !resource || !mode) return;
    gStarted = 1;
    nuwa_sns_config_defaults(&gCfg);
    const unsigned base = (mode & 3u) ? (mode & 3u) : 1u;
    gCfg.mode = base;
    const unsigned wantOrient = (mode & 0x10u) ? 1u : 0u;
    const unsigned wantLight = (mode & 0x20u) ? 1u : 0u;
    const unsigned wantProx = (mode & 0x40u) ? 1u : 0u;
    const unsigned sensorOnly = (mode & 0x80u) ? 1u : 0u;

    unsigned hz = 25;
    if (PE_parse_boot_argn("sensors-hz", &hz, sizeof hz)) {
        if (!hz) hz = 1;
        if (hz > 500) hz = 500;
    }
    gCfg.motion_hz = hz;
    unsigned scale = 1000;
    if (PE_parse_boot_argn("sensors-als-scale", &scale, sizeof scale) && scale) gCfg.als_permille = scale;
    unsigned proxOn = 0;
    if (PE_parse_boot_argn("sensors-prox-on", &proxOn, sizeof proxOn)) gCfg.prox_always = proxOn ? 1u : 0u;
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
    gCfg.hid_mask = NSH_BIT_ACCEL | NSH_BIT_GYRO;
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

    unsigned published = 0;
    const struct {unsigned kind; unsigned flag;} devices[] = {
        {NSH_KIND_ACCEL, 1}, {NSH_KIND_GYRO, 1}, {NSH_KIND_ORIENT, wantOrient}, {NSH_KIND_LIGHT, wantLight},
        {NSH_KIND_PROX, wantProx},
    };
    for (unsigned i = 0; i < sizeof devices / sizeof devices[0]; ++i) {
        if (!devices[i].flag) continue;
        if (!nuwa_sensor_hid_publish(resource, devices[i].kind, sensorOnly))
            published |= NSH_BIT(devices[i].kind);
    }
    native_sensors_stats[5] = (int32_t)published;
    if (!published) {
        native_sensors_stats[0] = -1;
        return;
    }
    gRingLock = IOSimpleLockAlloc();
    if (!gRingLock) {
        native_sensors_stats[0] = -2;
        return;
    }
    native_sensors_stats[0] = 1;
    static const ShengQrtrSensor sensor = {sensorService, sensorReceive, nullptr};
    sheng_qrtr_sensor_bind(&sensor);
    thread_t thread = nullptr;
    if (kernel_thread_start(sensorThread, nullptr, &thread) != KERN_SUCCESS || !thread) {
        native_sensors_stats[0] = -3;
        return;
    }
    thread_deallocate(thread);
    native_sensors_stats[0] = 2;
}
