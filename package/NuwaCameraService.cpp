// SPDX-License-Identifier: BSD-2-Clause-Patent
// Publishes the native IOKit "AppleH16CamIn" service matched by iOS 18.6.2 (22G100 / D64AP)
// CMCapture.framework ProbeCameraDriverService table entry 0:
//   "AppleH16CamIn" -> "/System/Library/MediaCapture/H16ISP.mediacapture" -> "H16ISPCaptureDeviceCreate".
// The table is drained in order (H16 before H13), and D64's dyld shared cache ships an Apple
// H13ISP.mediacapture that shadows any mounted file at that path, so probing H16 selects our
// bindfs-mounted H16ISP.mediacapture HAL plugin. Phase 1 registers the service with zero camera
// hardware touches so cameracaptured loads the plugin cleanly; Phase 2 will attach an SM8550
// CCI/CSIPHY/IFE backend.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>

extern "C" {
// [0] state (1 published; negative on failure), [1] postModLoad status, [2] last torch level (0..1000), [3] last torch rc
volatile int32_t native_camera_service[4];
int nuwa_flash_torch_set(uint32_t current_ma) __attribute__((weak_import));
bool nuwa_flash_available(void) __attribute__((weak_import));
}

class AppleH16CamIn : public IOService {
    OSDeclareDefaultStructors(AppleH16CamIn)
public:
    bool startCamera() {
        setProperty("NativeSandboxGrantProcess", "*");
        setProperty("NuwaCameraPhase", "1-mock-d64");
        setProperty("fuxi-torch-available", kOSBooleanTrue);
        setProperty("fuxi-torch-level", 0ULL, 32);
        /* Publish IODeviceTree:/arm-io/isp (camera-front=1, camera-rear=1, camera-flash=1) matching real D64AP
         * DeviceTree so MobileGestalt reports Front/Rear/Still/Flashlight capabilities and SpringBoard
         * exposes Camera.app and Lock Screen / Control Center Flashlight. */
        if (IORegistryEntry *armIo = IORegistryEntry::fromPath("/arm-io", gIODTPlane)) {
            const uint32_t one = 1;
            setProperty("camera-front", (void *)&one, sizeof(one));
            setProperty("camera-rear", (void *)&one, sizeof(one));
            setProperty("camera-flash", (void *)&one, sizeof(one));
            setProperty("device_type", (void *)"isp", 4);
            setName("isp", gIODTPlane);
            attachToParent(armIo, gIODTPlane);
            armIo->release();
        }
        registerService();
        return true;
    }

    IOReturn setProperties(OSObject *properties) override {
        OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
        if (!dict) return kIOReturnBadArgument;
        OSNumber *lvl = OSDynamicCast(OSNumber, dict->getObject("fuxi-torch-level"));
        if (!lvl) lvl = OSDynamicCast(OSNumber, dict->getObject("nuwa-torch-level"));
        if (lvl) {
            uint32_t level = lvl->unsigned32BitValue();
            if (level > 1000u) level = 1000u;
            uint32_t ma = 0u;
            if (level > 0u) {
                ma = (level * 500u + 500u) / 1000u;
                if (ma < 25u) ma = 25u;
                if (ma > 500u) ma = 500u;
            }
            const int rc = nuwa_flash_torch_set ? nuwa_flash_torch_set(ma) : -19;
            native_camera_service[2] = static_cast<int32_t>(level);
            native_camera_service[3] = static_cast<int32_t>(rc);
            setProperty("fuxi-torch-level", static_cast<unsigned long long>(level), 32);
            setProperty("fuxi-torch-available",
                        (nuwa_flash_available && nuwa_flash_available()) ? kOSBooleanTrue : kOSBooleanFalse);
            return (rc == 0) ? kIOReturnSuccess : kIOReturnIOError;
        }
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(AppleH16CamIn, IOService)

extern "C" void nuwa_camera_service_start(void) {
    AppleH16CamIn *cam = OSTypeAlloc(AppleH16CamIn);
    if (!cam || !cam->init() || !cam->attach(IOService::getPlatform())) {
        if (cam) cam->release();
        native_camera_service[0] = -1;
        IOLog("[nuwa-camera] AppleH16CamIn attach failed\n");
        return;
    }
    if (!cam->start(IOService::getPlatform()) || !cam->startCamera()) {
        native_camera_service[0] = -2;
        cam->detach(IOService::getPlatform());
        cam->release();
        IOLog("[nuwa-camera] AppleH16CamIn start failed\n");
        return;
    }
    native_camera_service[0] = 1;
    cam->release();   // the platform's attachment keeps it
    IOLog("[nuwa-camera] AppleH16CamIn service published\n");
}
