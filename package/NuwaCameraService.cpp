// SPDX-License-Identifier: BSD-2-Clause-Patent
// Publishes the native IOKit "AppleH16CamIn" and "AppleH13CamIn" services matched by iOS 18.6.2
// (22G100 / D64AP) CMCapture.framework ProbeCameraDriverService table:
//   entry 0: "AppleH16CamIn" -> "/System/Library/MediaCapture/H16ISP.mediacapture" -> "H16ISPCaptureDeviceCreate"
//   entry 1: "AppleH13CamIn" -> "/System/Library/MediaCapture/H13ISP.mediacapture" -> "H13ISPCaptureDeviceCreate"
// D64's dyld shared cache ships an Apple H13ISP.mediacapture that shadows any mounted file at that
// path ("No H13ISP Capture Device Available"). ProbeCameraDriverService drains matches in table
// order (H16 first), so publishing AppleH16CamIn deterministically selects our H16ISP.mediacapture
// bindfs file instead; AppleH13CamIn stays published for other clients that match the H13 class.
// Phase 1 registers the services with zero camera hardware touches so cameracaptured loads our
// HAL plugin cleanly; Phase 2 will attach an SM8550 CCI/CSIPHY/IFE backend.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>

extern "C" {
// [0] camera state (1 published; negative on failure), [1] postModLoad status,
// [2] AppleH16CamIn state, [3] AppleH13CamIn state
volatile int32_t native_camera_service[4];
}

class AppleH16CamIn : public IOService {
    OSDeclareDefaultStructors(AppleH16CamIn)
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
OSDefineMetaClassAndStructors(AppleH16CamIn, IOService)

class AppleH13CamIn : public IOService {
    OSDeclareDefaultStructors(AppleH13CamIn)
public:
    bool startCamera() {
        setProperty("NativeSandboxGrantProcess", "cameracaptured,mediaserverd");
        setProperty("NuwaCameraPhase", "1-mock-d64");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(AppleH13CamIn, IOService)

static int32_t nuwa_camera_publish_h16(IOService *platform) {
    AppleH16CamIn *cam = OSTypeAlloc(AppleH16CamIn);
    if (!cam || !cam->init() || !cam->attach(platform)) {
        if (cam) cam->release();
        IOLog("[nuwa-camera] AppleH16CamIn attach failed\n");
        return -1;
    }
    if (!cam->start(platform) || !cam->startCamera()) {
        cam->detach(platform);
        cam->release();
        IOLog("[nuwa-camera] AppleH16CamIn start failed\n");
        return -2;
    }
    cam->release();   // the platform's attachment keeps it
    IOLog("[nuwa-camera] AppleH16CamIn service published\n");
    return 1;
}

static int32_t nuwa_camera_publish_h13(IOService *platform) {
    AppleH13CamIn *cam = OSTypeAlloc(AppleH13CamIn);
    if (!cam || !cam->init() || !cam->attach(platform)) {
        if (cam) cam->release();
        IOLog("[nuwa-camera] AppleH13CamIn attach failed\n");
        return -1;
    }
    if (!cam->start(platform) || !cam->startCamera()) {
        cam->detach(platform);
        cam->release();
        IOLog("[nuwa-camera] AppleH13CamIn start failed\n");
        return -2;
    }
    cam->release();   // the platform's attachment keeps it
    IOLog("[nuwa-camera] AppleH13CamIn service published\n");
    return 1;
}

extern "C" void nuwa_camera_service_start(void) {
    IOService *platform = IOService::getPlatform();
    const int32_t h16 = nuwa_camera_publish_h16(platform);
    const int32_t h13 = nuwa_camera_publish_h13(platform);
    native_camera_service[2] = h16;
    native_camera_service[3] = h13;
    native_camera_service[0] = h16 > 0 ? 1 : h16;
}
