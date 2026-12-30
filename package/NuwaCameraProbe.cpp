// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Registers and publishes AppleH16CamIn (NuwaCameraService.cpp) for iOS 18.6.2
// (22G100 / D64AP) cameracaptured / CMCapture.framework. The service's UserClient
// opens SM8550 CAMSS through qcom_camera_probe / qcom_camera_phase2_open.
// Enabled by default (camera=1); pass camera=0 in boot-args to disable.
//
// Module load + service registration runs on a dedicated kernel thread so the
// synchronous legacy display probe path (LegacyDisplayProbe.cpp) never blocks
// boot waiting for IOKit registry publishing (matches NuwaFlashProbe.cpp).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void nuwa_camera_service_static_init(void) __asm__("__GLOBAL__sub_I_NuwaCameraService.cpp");
extern "C" void nuwa_camera_service_start(void);
extern "C" { extern volatile int32_t native_camera_service[4]; }

static void nuwa_camera_probe_sync(void) {
    if (native_camera_service[0] != 0) return;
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

static void nuwa_camera_probe_thread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nuwa-camera");
    nuwa_camera_probe_sync();
}

extern "C" void nuwa_camera_probe(void) {
    unsigned enabled = 1;
    PE_parse_boot_argn("camera", &enabled, sizeof(enabled));
    if (enabled == 0 || native_camera_service[0] != 0) return;
    static bool sProbeStarted = false;
    if (__atomic_exchange_n(&sProbeStarted, true, __ATOMIC_ACQ_REL)) return;
    thread_t th = nullptr;
    if (kernel_thread_start(nuwa_camera_probe_thread, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
        return;
    }
    /* Kernel thread creation failed: fall back to synchronous probe. */
    nuwa_camera_probe_sync();
}
