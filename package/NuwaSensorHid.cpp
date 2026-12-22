/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The iOS side of the nuwa SSC sensors: one IOHIDDevice per sensor kind with the descriptor and report shape the HID event
 * stack parses (accelerometer 0x20/0x73 report 4, gyro 0x20/0x7a report 6, device orientation 0x20/0x8a report 5 with the
 * 0xff15/2 timestamp child). The keyboard collection comes first so the generic HID event personality takes the service; once
 * IOHIDEventDriver has attached, its primary usage is stamped to the Apple identity clients look up (0xff00/3 accel,
 * 0xff00/9 gyro, 0x20/0x8a orientation). Ambient light/proximity services carry the PaganiSensors policy descriptors but are
 * published only when asked: their event delivery needs original IOHIDEventDriver constructors not qualified for 22G100. */
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include "NuwaSensorsHid.h"
#include "NuwaSensorHid.h"

extern "C" {
volatile uint32_t native_sensor_hid[5][5];
}

namespace {
IOWorkLoop *gLoop;
volatile uint32_t gUnboundMask;
volatile uint32_t gLiveDevices;
volatile int gOrientPending;
}

void maybeReleaseLoop();

class NuwaSensorHid : public IOHIDDevice {
    OSDeclareDefaultStructors(NuwaSensorHid)
    unsigned kind = NSH_KIND_COUNT;
    bool sensorOnly = false;
    bool counted = false;
    bool eventDriverFound = false;
    int lastOrient = -1;
    bool hasOrient = false;
    bool orientDelivered = false;

    IOReturn submitReport(const uint8_t *bytes, uint32_t length)
    {
        IOBufferMemoryDescriptor *buffer = IOBufferMemoryDescriptor::withBytes(bytes, length, kIODirectionNone);
        const IOReturn result = buffer ? handleReport(buffer, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
        OSSafeReleaseNULL(buffer);
        return result;
    }

    static IORegistryEntry *eventDriver(IORegistryEntry *parent, unsigned depth)
    {
        if (!depth) return nullptr;
        OSIterator *it = parent->getChildIterator(gIOServicePlane);
        if (!it) return nullptr;
        IORegistryEntry *found = nullptr;
        while (OSObject *child = it->getNextObject()) {
            IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, child);
            if (!entry) continue;
            found = entry->metaCast("IOHIDEventDriver") ? entry : eventDriver(entry, depth - 1);
            if (found) break;
        }
        it->release();
        return found;
    }

    void stampDriver(IORegistryEntry *driver)
    {
        const NuwaHidKind *k = nsh_kind(kind);
        if (!driver || !k) return;
        IORegistryEntry *targets[2] = {driver, driver->getParentEntry(gIOServicePlane)};
        OSArray *pairs = nullptr;
        uint16_t usage[2][2];
        const unsigned pair_count = nsh_stamp_pairs(kind, usage);
        if (pair_count) {
            pairs = OSArray::withCapacity(pair_count);
            for (unsigned i = 0; pairs && i < pair_count; ++i) {
                OSDictionary *pair = OSDictionary::withCapacity(2);
                OSNumber *page = OSNumber::withNumber((unsigned long long)usage[i][0], 32);
                OSNumber *use = OSNumber::withNumber((unsigned long long)usage[i][1], 32);
                if (pair && page && use) {
                    pair->setObject("DeviceUsagePage", page);
                    pair->setObject("DeviceUsage", use);
                    pairs->setObject(pair);
                }
                OSSafeReleaseNULL(page);
                OSSafeReleaseNULL(use);
                OSSafeReleaseNULL(pair);
            }
        }
        for (IORegistryEntry *t : targets) {
            if (!t) continue;
            t->setProperty("Built-In", kOSBooleanTrue);
            t->setProperty("PrimaryUsagePage", (unsigned long long)k->page, 32);
            t->setProperty("PrimaryUsage", (unsigned long long)k->usage, 32);
            if (k->placement) t->setProperty("Placement", (unsigned long long)k->placement, 32);
            if (pairs) t->setProperty("DeviceUsagePairs", pairs);
        }
        OSSafeReleaseNULL(pairs);
    }

    bool ensureDriver()
    {
        if (eventDriverFound) return true;
        IORegistryEntry *driver = eventDriver(this, 4);
        if (!driver) return false;
        stampDriver(driver);
        eventDriverFound = true;
        __atomic_fetch_and(&gUnboundMask, ~(1u << kind), __ATOMIC_ACQ_REL);
        if (kind < NSH_KIND_COUNT) native_sensor_hid[kind][0] = 3;
        return true;
    }

    void sendMotion(unsigned motion_kind, int32_t x, int32_t y, int32_t z)
    {
        if (motion_kind != kind || (kind != NSH_KIND_ACCEL && kind != NSH_KIND_GYRO)) return;
        if (!ensureDriver()) {if (kind < NSH_KIND_COUNT) native_sensor_hid[kind][3] = native_sensor_hid[kind][3] + 1u; return;}
        uint8_t report[7];
        if (nsh_pack_motion_report(kind, x, y, z, report) != 7) return;
        const IOReturn result = submitReport(report, sizeof report);
        if (result == kIOReturnSuccess) native_sensor_hid[kind][1] = native_sensor_hid[kind][1] + 1u;
        else native_sensor_hid[kind][2] = native_sensor_hid[kind][2] + 1u;
        native_sensor_hid[kind][4] = (uint32_t)result;
    }

    void sendOrientation()
    {
        if (kind != NSH_KIND_ORIENT || !hasOrient) return;
        if (!ensureDriver()) {native_sensor_hid[kind][3] = native_sensor_hid[kind][3] + 1u; return;}
        uint8_t report[10];
        const int length = nsh_orient_report(lastOrient, mach_absolute_time(), report);
        if (length != 10) return;
        const IOReturn result = submitReport(report, (uint32_t)length);
        if (result == kIOReturnSuccess) {
            orientDelivered = true;
            native_sensor_hid[kind][1] = native_sensor_hid[kind][1] + 1u;
            __atomic_store_n(&gOrientPending, 0, __ATOMIC_RELEASE);
        } else {
            native_sensor_hid[kind][2] = native_sensor_hid[kind][2] + 1u;
        }
        native_sensor_hid[kind][4] = (uint32_t)result;
    }

    static IOReturn sampleAction(OSObject *owner, void *a0, void *a1, void *a2, void *a3)
    {
        NuwaSensorHid *self = OSDynamicCast(NuwaSensorHid, owner);
        if (!self) return kIOReturnSuccess;
        self->sendMotion((unsigned)(uintptr_t)a0, (int32_t)(intptr_t)a1, (int32_t)(intptr_t)a2, (int32_t)(intptr_t)a3);
        return kIOReturnSuccess;
    }

    static IOReturn orientAction(OSObject *owner, void *a0, void *, void *, void *)
    {
        NuwaSensorHid *self = OSDynamicCast(NuwaSensorHid, owner);
        if (!self || self->kind != NSH_KIND_ORIENT) return kIOReturnSuccess;
        const int state = (int)(intptr_t)a0;
        if (state < 0 || state > 6) return kIOReturnSuccess;
        self->lastOrient = state;
        self->hasOrient = true;
        self->orientDelivered = false;
        self->sendOrientation();
        return kIOReturnSuccess;
    }

    static IOReturn pollAction(OSObject *, void *, void *, void *, void *)
    {
        for (unsigned k = 0; k < NSH_KIND_COUNT; ++k) {
            NuwaSensorHid *device = NuwaSensorHid::gDevice[k];
            if (!device) continue;
            if (!device->ensureDriver()) continue;
            if (k == NSH_KIND_ORIENT && device->hasOrient && !device->orientDelivered) device->sendOrientation();
        }
        return kIOReturnSuccess;
    }

public:
    static NuwaSensorHid *gDevice[NSH_KIND_COUNT];

    void setKind(unsigned k) {kind = k;}
    void setSensorOnly(bool only) {sensorOnly = only;}
    void markLive() {counted = true;}

    IOWorkLoop *getWorkLoop() const override {return gLoop;}
    OSString *newTransportString() const override
    {
        const NuwaHidKind *k = nsh_kind(kind);
        return OSString::withCString(k ? k->transport : "ADSP");
    }
    OSString *newProductString() const override
    {
        const NuwaHidKind *k = nsh_kind(kind);
        return OSString::withCString(k ? k->product : "Nuwa Sensor");
    }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override
    {
        if (!out) return kIOReturnBadArgument;
        uint8_t bytes[256];
        uint32_t length = 0;
        if (nsh_combined_descriptor(kind, sensorOnly ? 1 : 0, bytes, sizeof bytes, &length)) return kIOReturnBadArgument;
        *out = IOBufferMemoryDescriptor::withBytes(bytes, length, kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    bool start(IOService *provider) override
    {
        const NuwaHidKind *k = nsh_kind(kind);
        if (!k || !gLoop) return false;
        setProperty("Built-In", kOSBooleanTrue);
        if (k->placement) setProperty("Placement", (unsigned long long)k->placement, 32);
        if (!IOHIDDevice::start(provider)) return false;
        if (kind < NSH_KIND_COUNT) native_sensor_hid[kind][0] = 1;
        return true;
    }
    void stop(IOService *provider) override
    {
        IOHIDDevice::stop(provider);
        if (kind < NSH_KIND_COUNT) {
            if (gDevice[kind] == this) gDevice[kind] = nullptr;
            __atomic_fetch_and(&gUnboundMask, ~(1u << kind), __ATOMIC_ACQ_REL);
        }
    }
    void free() override
    {
        const bool wasCounted = counted;
        if (kind < NSH_KIND_COUNT) {
            if (gDevice[kind] == this) gDevice[kind] = nullptr;
            __atomic_fetch_and(&gUnboundMask, ~(1u << kind), __ATOMIC_ACQ_REL);
        }
        counted = false;
        if (wasCounted) __atomic_fetch_sub(&gLiveDevices, 1u, __ATOMIC_ACQ_REL);
        /* Complete base IOHIDDevice teardown while gLoop is still valid; the shared work loop is released only
         * after the last live sensor device has finished free(). */
        IOHIDDevice::free();
        maybeReleaseLoop();
    }

    static void feedSample(unsigned motion_kind, int32_t x, int32_t y, int32_t z)
    {
        NuwaSensorHid *device = motion_kind < NSH_KIND_COUNT ? NuwaSensorHid::gDevice[motion_kind] : nullptr;
        if (!device || !gLoop) return;
        gLoop->runAction(sampleAction, device, (void *)(uintptr_t)motion_kind, (void *)(intptr_t)x, (void *)(intptr_t)y,
                         (void *)(intptr_t)z);
    }
    static void feedOrientation(int state)
    {
        NuwaSensorHid *device = gDevice[NSH_KIND_ORIENT];
        if (!device || !gLoop) return;
        __atomic_store_n(&gOrientPending, 1, __ATOMIC_RELEASE);
        gLoop->runAction(orientAction, device, (void *)(intptr_t)state, nullptr, nullptr, nullptr);
    }
    static void poll()
    {
        if (!gLoop) return;
        NuwaSensorHid *target = nullptr;
        for (unsigned k = 0; k < NSH_KIND_COUNT && !target; ++k) target = gDevice[k];
        if (!target) return;
        if (!__atomic_load_n(&gUnboundMask, __ATOMIC_ACQUIRE) && !__atomic_load_n(&gOrientPending, __ATOMIC_ACQUIRE)) return;
        gLoop->runAction(pollAction, target, nullptr, nullptr, nullptr, nullptr);
    }
};
OSDefineMetaClassAndStructors(NuwaSensorHid, IOHIDDevice)
NuwaSensorHid *NuwaSensorHid::gDevice[NSH_KIND_COUNT];

void maybeReleaseLoop()
{
    if (!gLoop) return;
    if (__atomic_load_n(&gLiveDevices, __ATOMIC_ACQUIRE)) return;
    for (unsigned k = 0; k < NSH_KIND_COUNT; ++k) if (NuwaSensorHid::gDevice[k]) return;
    gLoop->release();
    gLoop = nullptr;
}

extern "C" int nuwa_sensor_hid_publish(void *provider, unsigned kind, unsigned flags)
{
    if (kind >= NSH_KIND_COUNT || !provider) return -1;
    if (!gLoop) gLoop = IOWorkLoop::workLoop();
    if (!gLoop) return -2;
    if (NuwaSensorHid::gDevice[kind]) return 0;
    NuwaSensorHid *device = new NuwaSensorHid;
    if (!device) {maybeReleaseLoop(); return -3;}
    device->setKind(kind);
    device->setSensorOnly((flags & 1u) != 0);
    IOService *resource = static_cast<IOService *>(provider);
    const bool attached = device->init() && device->attach(resource);
    const bool started = attached && device->start(resource);
    if (!started) {
        if (attached) device->detach(resource);
        OSSafeReleaseNULL(device);
        native_sensor_hid[kind][0] = 2;
        maybeReleaseLoop();
        return -4;
    }
    NuwaSensorHid::gDevice[kind] = device;
    device->markLive();
    __atomic_fetch_add(&gLiveDevices, 1u, __ATOMIC_ACQ_REL);
    __atomic_fetch_or(&gUnboundMask, 1u << kind, __ATOMIC_ACQ_REL);
    return 0;
}

extern "C" void nuwa_sensor_hid_unpublish(void)
{
    for (unsigned k = 0; k < NSH_KIND_COUNT; ++k) {
        NuwaSensorHid *device = NuwaSensorHid::gDevice[k];
        if (!device) continue;
        NuwaSensorHid::gDevice[k] = nullptr;
        IOService *provider = device->getProvider();
        if (provider) {
            device->stop(provider);
            device->detach(provider);
        }
        device->release();
    }
    __atomic_store_n(&gUnboundMask, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&gOrientPending, 0, __ATOMIC_RELEASE);
    maybeReleaseLoop();
}

extern "C" void nuwa_sensor_hid_dispatch_sample(unsigned kind, int32_t x, int32_t y, int32_t z)
{
    NuwaSensorHid::feedSample(kind, x, y, z);
}

extern "C" void nuwa_sensor_hid_dispatch_orientation(int state)
{
    NuwaSensorHid::feedOrientation(state);
}

extern "C" void nuwa_sensor_hid_poll(void)
{
    NuwaSensorHid::poll();
}

extern "C" int nuwa_sensor_hid_poll_pending(void)
{
    return (__atomic_load_n(&gUnboundMask, __ATOMIC_ACQUIRE) || __atomic_load_n(&gOrientPending, __ATOMIC_ACQUIRE)) ? 1 : 0;
}
