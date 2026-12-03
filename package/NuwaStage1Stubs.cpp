// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stage 1 stubs for nuwa (SM8550) iOS 27.0.1 bring-up: satisfies LegacyDisplayProbe.cpp,
// NativeHidInput.cpp, BootLog.c, BootDiagExport.c, BootUiTraceProbe.c, and NativeRamBlock.cpp
// symbols on arm64e static kernel link without pulling unported hardware blobs.
// All definitions are strong non-weak symbols so Apple ld -fixup_chains emits zero DYLD_CHAINED_IMPORT entries.
#include <stddef.h>
#include <stdint.h>

extern "C" {

void sheng_wifi_probe(void) {}
// sheng_adsp_probe and sheng_battery_probe are the real ADSP and battery sources (AdspProbe.cpp,
// BatteryProbe.cpp) since the battery bring-up; the empty definitions here used to satisfy
// LegacyDisplayProbe.cpp's calls and hid every adsp/battery boot argument.
void sheng_audio_probe(void) {}
void sheng_backlight_probe(void) {}
// sheng_dpu_probe is provided by NuwaPanelProbe.cpp (no-op unless nuwa-panel-hz != 0).

// qcom_dwc3_* / qcom_ucsi_* and sheng_usb_probe are provided by drivers/QcomDwc3/QcomDwc3.cpp and package/UsbProbe.cpp.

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

// Deferred Stage 2+ Touch / RamBlock / NativeAdrenoPool hooks.
bool ml_static_mfree_prepare(uintptr_t, size_t) { return false; }
int iokit_physical_descriptor_close_notify(void *, void (*)(void *), void *) { return 5; } // KERN_FAILURE (NativeAdrenoPool unused on iOS 27)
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
void sheng_video_probe(void) {}

// Single-element strong overrides for BootLog.c weak Wi-Fi rings (72 KiB in BootLogDefaults.o);
// BootLog guards all reads on native_wifi_text_n / native_wifi_note_n / native_wifi_pmic[0] / native_wifi_stats[20].
char native_wifi_text[1][112] = {{0}};
volatile uint32_t native_wifi_text_n = 0;
char native_wifi_note[1][112] = {{0}};
volatile uint32_t native_wifi_note_n = 0;
volatile uint32_t native_wifi_pmic[1] = {0};
volatile uint32_t native_wifi_dump[1] = {0};

// Single-element strong overrides for unused BootLog.c weak rings (BootLogDefaults.o);
// every read in BootLog.c is guarded by its corresponding count/rows/lines/errors == 0.
char vt_host_trace[1][112] = {{0}};
volatile uint32_t vt_host_trace_count = 0;
char boot_progress_banner_text[1][120] = {{0}};
volatile unsigned boot_progress_banner_rows = 0;
char native_video_fw_error[1][200] = {{0}};
volatile uint32_t native_video_fw_errors = 0;
char native_video_fw_text[1][100] = {{0}};
volatile uint32_t native_video_fw_lines = 0;

}
