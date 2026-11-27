// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stage 1 stubs for nuwa (SM8550) iOS 27.0.1 bring-up: satisfies LegacyDisplayProbe.cpp,
// NativeHidInput.cpp, BootLog.c, BootDiagExport.c, BootUiTraceProbe.c, and NativeRamBlock.cpp
// symbols on arm64e static kernel link without pulling unported hardware blobs.
#include <stddef.h>
#include <stdint.h>

extern "C" {

void native_touch_probe(void) {}
void sheng_cpufreq_probe(void) {}
void sheng_gpu_power_probe(void) {}
void sheng_wifi_probe(void) {}
void sheng_adsp_probe(void) {}
void sheng_battery_probe(void) {}
void sheng_audio_probe(void) {}
void sheng_backlight_probe(void) {}
void sheng_dpu_probe(void) {}

int boot_kthread_report_nth(const char *, unsigned, char *, unsigned, char *, unsigned) {
    return -1;
}

volatile uint32_t native_touch_seq = 0;
volatile uint32_t native_touch_count = 0;
volatile uint32_t native_touch_hid_reports = 0;
volatile int native_touch_xs[12] = {0};
volatile int native_touch_ys[12] = {0};
volatile int native_touch_ids[12] = {0};

// D94AP (iPhone17,2 / 24A446) IOMFBSwapIORequest field layout for LegacyDisplayProbe.cpp.
__attribute__((weak)) extern const unsigned native_legacy_request_layout[6] = {17, 81, 984, 996, 1008, 2944};

// Multi-line weak_import counters in BootLog.c skipped by build-sheng-source-storage.py weak_defaults().
__attribute__((weak)) volatile uint32_t vt_paravirt_stage = 0;
__attribute__((weak)) volatile uint32_t vt_paravirt_opens = 0;
__attribute__((weak)) volatile uint32_t vt_paravirt_messages = 0;
__attribute__((weak)) volatile uint32_t vt_paravirt_refused = 0;
__attribute__((weak)) volatile uint32_t vt_host_sessions = 0;
__attribute__((weak)) volatile uint32_t vt_host_frames_in = 0;
__attribute__((weak)) volatile uint32_t vt_host_frames_out = 0;
__attribute__((weak)) volatile uint32_t vt_host_frames_dropped = 0;
__attribute__((weak)) volatile uint32_t vt_host_errors = 0;
__attribute__((weak)) volatile uint32_t vt_host_error_stage = 0;

__attribute__((weak)) uint64_t cs_native4k_digest_wall[2] = {0, 0};
__attribute__((weak)) uint64_t cs_native4k_digest_cpu[2] = {0, 0};
__attribute__((weak)) uint64_t cs_native4k_digest_bytes[2] = {0, 0};
__attribute__((weak)) uint64_t cs_native4k_chunk_ticks = 0;
__attribute__((weak)) uint64_t cs_native4k_record_ticks = 0;

// Deferred Stage 2 GPU / CPUFreq data globals.
__attribute__((weak)) void (*native_adreno_bo_hook)(const void *) = nullptr;
__attribute__((weak)) volatile uint64_t (*native_adreno_tl)[8] = nullptr;
__attribute__((weak)) volatile uint32_t native_adreno_tl_cap = 0;
__attribute__((weak)) volatile uint32_t native_cpufreq_count = 0;
__attribute__((weak)) void *native_cpufreq_ring = nullptr;

// Deferred GPU / Touch / RamBlock weak_import hooks.
__attribute__((weak)) bool ml_static_mfree_prepare(uintptr_t, size_t) { return false; }
__attribute__((weak)) uint32_t native_adreno_fences(void *, void *, uint32_t) { return 0; }
__attribute__((weak)) uint32_t native_adreno_fences_detail(void *, void *, uint32_t) { return 0; }
__attribute__((weak)) uint64_t native_gpu_role_thread(uint32_t, uint32_t) { return 0; }
__attribute__((weak)) bool native_gpu_trace_enabled(void) { return false; }
__attribute__((weak)) void native_gpu_trace_record(void) {}
__attribute__((weak)) uint32_t native_gpu_trace_snapshot(void *, uint32_t) { return 0; }
__attribute__((weak)) void native_touch_set_sink(void (*)(void *), void *) {}
__attribute__((weak)) const void *sheng_touch_trace_freeze(uint32_t *total) { if (total) *total = 0; return nullptr; }

// Optional LegacyDisplayProbe.cpp weak_import board probes.
__attribute__((weak)) void sheng_bluetooth_probe(void) {}
__attribute__((weak)) void sheng_board_clock_probe(void) {}
__attribute__((weak)) void sheng_ethernet_probe(void) {}
__attribute__((weak)) void sheng_gpu_pool_probe(void) {}
__attribute__((weak)) void sheng_keyboard_probe(void) {}
__attribute__((weak)) void sheng_sleep_probe(void) {}
__attribute__((weak)) void sheng_software_aes_probe(void) {}
__attribute__((weak)) void sheng_thermal_level_probe(void) {}
__attribute__((weak)) void sheng_thermal_probe(void) {}
__attribute__((weak)) void sheng_usb_probe(void) {}
__attribute__((weak)) void sheng_video_probe(void) {}

}
