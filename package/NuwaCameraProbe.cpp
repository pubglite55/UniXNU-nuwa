// SPDX-License-Identifier: BSD-2-Clause-Patent
// Registers and publishes AppleH16CamIn + AppleH13CamIn (NuwaCameraService.cpp) for iOS 18.6.2
// (22G100 / D64AP) cameracaptured / CMCapture.framework. Enabled by default (camera=1); pass camera=0
// in boot-args to disable.
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void nuwa_camera_service_static_init(void) __asm__("__GLOBAL__sub_I_NuwaCameraService.cpp");
extern "C" void nuwa_camera_service_start(void);
extern "C" { extern volatile int32_t native_camera_service[4]; }

extern "C" void nuwa_camera_probe(void) {
    unsigned enabled = 1;
    PE_parse_boot_argn("camera", &enabled, sizeof(enabled));
    if (enabled == 0 || native_camera_service[0] != 0) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        native_camera_service[0] = -8;
        native_camera_service[1] = -12;
        printf("[nuwa-camera] preModLoad failed\n");
        return;
    }
    nuwa_camera_service_static_init();
    const OSReturn status = OSMetaClass::postModLoad(handle);
    if (status) {
        native_camera_service[0] = -9;
        native_camera_service[1] = status;
        printf("[nuwa-camera] postModLoad 0x%x\n", status);
        return;
    }
    nuwa_camera_service_start();
}
