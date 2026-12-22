/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The iOS side of the nuwa SSC sensors: one IOHIDDevice per sensor kind with the descriptor and report shape the HID event
 * stack parses (accelerometer 0x20/0x73 report 4, gyro 0x20/0x7a report 6, magnetometer 0xff00/0x0a report 7, device
 * orientation 0x20/0x8a report 5 with the 0xff15/2 timestamp child). The keyboard collection comes first so the generic HID
 * event personality takes the service; once IOHIDEventDriver has attached, its primary usage is stamped to the Apple
 * identity clients look up (0xff00/3 accel, 0xff00/9 gyro, 0xff00/0x0a magnetometer, 0x20/0x8a orientation). Ambient
 * light/proximity services carry the PaganiSensors policy descriptors but are published only when asked: their event
 * delivery needs original IOHIDEventDriver constructors not qualified for 22G100. HIDDefaultBehavior=true is set before
 * start; the orientation device also publishes the 'ashd' IOUserClient, IOCFPlugInTypes and sandbox grant it needs. */
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include "NuwaSensorsHid.h"
#include "NuwaSensorHid.h"

extern "C" {
volatile uint32_t native_sensor_hid[6][5];
}

namespace {
IOWorkLoop *gLoop;
volatile uint32_t gUnboundMask;
volatile uint32_t gLiveDevices;
volatile int gOrientPending;
constexpr UInt32 kSpuUserClientType = 0x61736864u;   /* 'ashd' */
constexpr const char *kSpuPluginType = "7ACF5332-1A35-4893-87CB-BA64E1887FAE";
constexpr const char *kSpuPluginPath = "AppleSPU.kext/PlugIns/AppleSPULib.plugin";
}

void maybeReleaseLoop();

/* The AppleSPULib plug-in's user client that CoreMotion's CLOrientationNotifier opens on the orientation
 * service's grandparent (slot selector 4 open, 5 close, 6 command). It acknowledges the configuration without
 * inventing orientation data; the orientation state still comes from the hub's accelerometer. */
class NuwaSensorSpuClient : public IOUserClient {
    OSDeclareDefaultStructors(NuwaSensorSpuClient)
public:
    IOReturn clientClose() override
    {
        terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                            IOExternalMethodDispatch *, OSObject *, void *) override
    {
        if (!arguments) return kIOReturnBadArgument;
        if (selector == 4u || selector == 5u) {
            arguments->scalarOutputCount = 0;
            arguments->structureOutputSize = 0;
            return kIOReturnSuccess;
        }
        if (selector == 6u) {
            if (!arguments->scalarInputCount || arguments->scalarInput[0] > 0xffffffffull) return kIOReturnUnsupported;
            arguments->scalarOutputCount = 0;
            arguments->structureOutputSize = 0;
            return kIOReturnSuccess;
        }
        return kIOReturnUnsupported;
    }
};
OSDefineMetaClassAndStructors(NuwaSensorSpuClient, IOUserClient)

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
        if (motion_kind != kind || (kind != NSH_KIND_ACCEL && kind != NSH_KIND_GYRO && kind != NSH_KIND_MAG)) return;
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

    IOReturn newUserClient(task_t owner, void *security, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override
    {
        if (kind != NSH_KIND_ORIENT || type != kSpuUserClientType || !handler)
            return IOHIDDevice::newUserClient(owner, security, type, properties, handler);
        NuwaSensorSpuClient *client = new NuwaSensorSpuClient;
        if (!client) return kIOReturnNoMemory;
        if (!client->initWithTask(owner, security, type, properties) || !client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        *handler = client;
        return kIOReturnSuccess;
    }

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
        if (kind == NSH_KIND_ORIENT) {
            OSDictionary *types = OSDictionary::withCapacity(1);
            OSString *path = OSString::withCString(kSpuPluginPath);
            const bool ready = types && path && types->setObject(kSpuPluginType, path) &&
                               setProperty("IOCFPlugInTypes", types) &&
                               setProperty("NativeSandboxGrantProcess", "backboardd,locationd");
            OSSafeReleaseNULL(types);
            OSSafeReleaseNULL(path);
            if (!ready) return false;
        }
        if (!setProperty("HIDDefaultBehavior", kOSBooleanTrue)) return false;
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

namespace {
int addDeviceTreeNode(const char *name)
{
    IORegistryEntry *product = IORegistryEntry::fromPath("/product", gIODTPlane);
    if (!product) return -2;
    IORegistryEntry *existing = product->childFromPath(name, gIODTPlane);
    if (existing) {
        existing->release();
        product->release();
        return 1;
    }
    IOService *node = new IOService;
    if (node && !node->init()) {
        node->release();
        node = nullptr;
    }
    if (!node) {
        product->release();
        return -12;
    }
    uint32_t length = 0;
    while (name[length]) length++;
    OSData *bytes = OSData::withBytes(name, length + 1);
    bool ok = bytes && node->setProperty("name", bytes);
    OSSafeReleaseNULL(bytes);
    node->setName(name);
    ok = ok && node->attachToParent(product, gIODTPlane);
    node->release();
    product->release();
    return ok ? 0 : -5;
}
}

extern "C" int nuwa_sensor_hid_publish_gestalt(unsigned nodes)
{
    int result = 0;
    if (nodes & NSH_NODE_ACCEL) result = addDeviceTreeNode("accel");
    if (nodes & NSH_NODE_GYRO) {
        const int rc = addDeviceTreeNode("gyro");
        if (!result) result = rc;
    }
    return result;
}
