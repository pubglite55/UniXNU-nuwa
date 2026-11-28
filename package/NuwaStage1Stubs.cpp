// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stage 1 stubs for nuwa (SM8550) iOS 27.0.1 bring-up: satisfies LegacyDisplayProbe.cpp,
// NativeHidInput.cpp, BootLog.c, BootDiagExport.c, BootUiTraceProbe.c, and NativeRamBlock.cpp
// symbols on arm64e static kernel link without pulling unported hardware blobs.
// All definitions are strong non-weak symbols so Apple ld -fixup_chains emits zero DYLD_CHAINED_IMPORT entries.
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

volatile uint32_t native_touch_seq = 0;
volatile uint32_t native_touch_count = 0;
volatile uint32_t native_touch_hid_reports = 0;
volatile int native_touch_xs[12] = {0};
volatile int native_touch_ys[12] = {0};
volatile int native_touch_ids[12] = {0};

// D94AP (iPhone17,2 / 24A446) IOMFBSwapIORequest field layout for LegacyDisplayProbe.cpp.
extern const unsigned native_legacy_request_layout[6] = {17, 81, 984, 996, 1008, 2944};

// Multi-line weak_import counters in BootLog.c skipped by build-sheng-source-storage.py weak_defaults().
volatile uint32_t vt_paravirt_stage = 0;
volatile uint32_t vt_paravirt_opens = 0;
volatile uint32_t vt_paravirt_messages = 0;
volatile uint32_t vt_paravirt_refused = 0;
volatile uint32_t vt_host_sessions = 0;
volatile uint32_t vt_host_frames_in = 0;
volatile uint32_t vt_host_frames_out = 0;
volatile uint32_t vt_host_frames_dropped = 0;
volatile uint32_t vt_host_errors = 0;
volatile uint32_t vt_host_error_stage = 0;

uint64_t cs_native4k_digest_wall[2] = {0, 0};
uint64_t cs_native4k_digest_cpu[2] = {0, 0};
uint64_t cs_native4k_digest_bytes[2] = {0, 0};
uint64_t cs_native4k_chunk_ticks = 0;
uint64_t cs_native4k_record_ticks = 0;

// Deferred Stage 2 GPU / CPUFreq data globals.
void (*native_adreno_bo_hook)(const void *) = nullptr;
volatile uint64_t (*native_adreno_tl)[8] = nullptr;
volatile uint32_t native_adreno_tl_cap = 0;
volatile uint32_t native_cpufreq_count = 0;
void *native_cpufreq_ring = nullptr;

// Deferred GPU / Touch / RamBlock hooks.
bool ml_static_mfree_prepare(uintptr_t, size_t) { return false; }
uint32_t native_adreno_fences(void *, void *, uint32_t) { return 0; }
uint32_t native_adreno_fences_detail(void *, void *, uint32_t) { return 0; }
uint64_t native_gpu_role_thread(uint32_t, uint32_t) { return 0; }
bool native_gpu_trace_enabled(void) { return false; }
void native_gpu_trace_record(void) {}
uint32_t native_gpu_trace_snapshot(void *, uint32_t) { return 0; }
void native_touch_set_sink(void (*)(void *), void *) {}
const void *sheng_touch_trace_freeze(uint32_t *total) { if (total) *total = 0; return nullptr; }

// Optional LegacyDisplayProbe.cpp board probes.
void sheng_bluetooth_probe(void) {}
void sheng_board_clock_probe(void) {}
void sheng_ethernet_probe(void) {}
void sheng_gpu_pool_probe(void) {}
void sheng_keyboard_probe(void) {}
void sheng_sleep_probe(void) {}
void sheng_software_aes_probe(void) {}
void sheng_thermal_level_probe(void) {}
void sheng_thermal_probe(void) {}
void sheng_usb_probe(void) {}
void sheng_video_probe(void) {}

// Single-element strong overrides for BootLog.c weak Wi-Fi rings (72 KiB in BootLogDefaults.o);
// BootLog guards all reads on native_wifi_text_n / native_wifi_note_n / native_wifi_pmic[0] / native_wifi_stats[20].
char native_wifi_text[1][112] = {{0}};
volatile uint32_t native_wifi_text_n = 0;
char native_wifi_note[1][112] = {{0}};
volatile uint32_t native_wifi_note_n = 0;
volatile uint32_t native_wifi_pmic[1] = {0};
volatile uint32_t native_wifi_dump[1] = {0};

}
