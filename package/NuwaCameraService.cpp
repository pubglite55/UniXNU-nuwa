// SPDX-License-Identifier: BSD-2-Clause-Patent
// Publishes the native IOKit "AppleH13CamIn" service matched by iOS 18.6.2 (22G100 / D64AP)
// CMCapture.framework ProbeCameraDriverService table entry 1:
//   "AppleH13CamIn" -> "/System/Library/MediaCapture/H13ISP.mediacapture" -> "H13ISPCaptureDeviceCreate".
// Phase 1 registers the service with zero camera hardware touches so cameracaptured loads our
// H13ISP.mediacapture HAL plugin cleanly; Phase 2 will attach an SM8550 CCI/CSIPHY/IFE backend.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>

extern "C" {
// [0] state (1 published; negative on failure), [1] postModLoad status, [2..3] reserved
volatile int32_t native_camera_service[4];
}

class AppleH13CamIn : public IOService {
    OSDeclareDefaultStructors(AppleH13CamIn)
public:
    bool startCamera() {
        setProperty("NativeSandboxGrantProcess", "cameracaptured,mediaserverd");
        setProperty("NuwaCameraPhase", "1-mock-d64");
        /* Publish IODeviceTree:/arm-io/isp (camera-front=1, camera-rear=1) matching real D64AP
         * DeviceTree so MobileGestalt reports Front/Rear/Still camera capabilities and SpringBoard
         * exposes Camera.app on the Home Screen. */
        if (IORegistryEntry *armIo = IORegistryEntry::fromPath("/arm-io", gIODTPlane)) {
            const uint32_t one = 1;
            setProperty("camera-front", (void *)&one, sizeof(one));
            setProperty("camera-rear", (void *)&one, sizeof(one));
            setProperty("device_type", (void *)"isp", 4);
            setName("isp", gIODTPlane);
            attachToParent(armIo, gIODTPlane);
            armIo->release();
        }
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AppleH13CamIn, IOService)

extern "C" void nuwa_camera_service_start(void) {
    AppleH13CamIn *cam = OSTypeAlloc(AppleH13CamIn);
    if (!cam || !cam->init() || !cam->attach(IOService::getPlatform())) {
        if (cam) cam->release();
        native_camera_service[0] = -1;
        IOLog("[nuwa-camera] AppleH13CamIn attach failed\n");
        return;
    }
    if (!cam->start(IOService::getPlatform()) || !cam->startCamera()) {
        native_camera_service[0] = -2;
        cam->detach(IOService::getPlatform());
        cam->release();
        IOLog("[nuwa-camera] AppleH13CamIn start failed\n");
        return;
    }
    native_camera_service[0] = 1;
    cam->release();   // the platform's attachment keeps it
    IOLog("[nuwa-camera] AppleH13CamIn service published\n");
}
