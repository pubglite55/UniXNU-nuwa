// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Stage 1 stubs for nuwa (SM8550) iOS 27.0.1 bring-up: satisfies LegacyDisplayProbe.cpp,
// NativeHidInput.cpp, BootLog.c, BootDiagExport.c, BootUiTraceProbe.c, and NativeRamBlock.cpp
// symbols on arm64e static kernel link without pulling unported hardware blobs.
// All definitions are strong non-weak symbols so Apple ld -fixup_chains emits zero DYLD_CHAINED_IMPORT entries.
#include <stddef.h>
#include <stdint.h>

extern "C" {

// Hardware probes (WifiProbe.cpp, AudioProbe.cpp, BacklightProbe.cpp, ShengSleep.cpp) are compiled directly.
// qcom_dwc3_* / qcom_ucsi_* and sheng_usb_probe are provided by drivers/QcomDwc3/QcomDwc3.cpp and package/UsbProbe.cpp.
// native_legacy_request_layout is emitted per-build from legacy-display-*.json in LegacyDisplaySupport27.cpp.

// Multi-line weak_import counters in BootLog.c skipped by build-sheng-source-storage.py weak_defaults().
#ifndef NUWA_VIDEO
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
#endif

uint64_t cs_native4k_digest_wall[2] = {0, 0};
uint64_t cs_native4k_digest_cpu[2] = {0, 0};
uint64_t cs_native4k_digest_bytes[2] = {0, 0};
uint64_t cs_native4k_chunk_ticks = 0;
uint64_t cs_native4k_record_ticks = 0;

// Deferred Stage 2+ Touch / RamBlock / NativeAdrenoPool hooks.
bool ml_static_mfree_prepare(uintptr_t, size_t) { return false; }
int iokit_physical_descriptor_close_notify(void *, void (*)(void *), void *) { return 5; } // KERN_FAILURE (NativeAdrenoPool unused on iOS 27)
const void *sheng_touch_trace_freeze(uint32_t *total) { if (total) *total = 0; return nullptr; }

// Strong defaults for upstream ArmCpu@13a27d4, GopFramebuffer@53f49cd, Adreno740@0bd6c5e,
// and RamBlock@847e720 weak_import hooks not yet wired on nuwa.
// native_ufs_store_readv lives in ShengUfs; native_aks_* live in KeyStoreProbe.cpp;
// sheng_sched_note_gpu_client_thread / sheng_sched_has_active_gpu_render live in the XNU
// sheng-edge-prime-cpu patch. Do not stub those here (duplicate strong symbols).
// Non-weak definitions keep static kernel link clean with zero DYLD_CHAINED_IMPORT entries.
volatile uint32_t native_external_display_active = 0;
bool native_dpu_ubwc_ready(void) { return false; }
volatile int32_t native_dpu9_ubwc_mode = 0;
void native_dpu_set_scanout_slot(unsigned, uint64_t) {}
bool native_dpu_retain_ubwc_companion(uint64_t, void **, uint32_t *, uint32_t *, uint32_t *, uint32_t *) { return false; }
bool native_dpu_ubwc_companion_matches(uint64_t, const void *, bool) { return false; }

// Optional LegacyDisplayProbe.cpp board probes.
// 24A446 builds do not compile BluetoothProbe.cpp. ShengSleep.cpp weak_imports these
// two hooks; empty strong definitions avoid a DYLD_CHAINED_IMPORT on the missing symbols.
#ifndef NUWA_QCA_BLUETOOTH
void sheng_bluetooth_probe(void) {}
void sheng_bt_sleep_quiesce(void) {}
void sheng_bt_sleep_resume(void) {}
#endif
#ifndef NUWA_RTC_PERSIST
void sheng_board_clock_probe(void) {}
#endif
void sheng_ethernet_probe(void) {}
void sheng_gpu_pool_probe(void) {}
void sheng_keyboard_probe(void) {}
void sheng_software_aes_probe(void) {}
#ifndef NUWA_VIDEO
void sheng_video_probe(void) {}
#endif
#ifndef NUWA_BASEBAND
volatile int nuwa_baseband_ipcc_armed = 0;
void nuwa_modem_ipcc_irq(uint32_t) {}
#endif

// Strong overrides for BootLog.c weak rings. VideoProbe.cpp / VtHost.cpp own the
// real arrays when NUWA_VIDEO=1; 24A446 keeps the C7 dimensions so the BootLog
// externs (vt_host_trace[8][112], native_video_fw_error[6][200],
// native_video_fw_text[4][100]) cannot overflow. Counts stay 0.
#ifndef NUWA_VIDEO
char vt_host_trace[8][112] = {{0}};
volatile uint32_t vt_host_trace_count = 0;
#endif
char boot_progress_banner_text[1][120] = {{0}};
volatile unsigned boot_progress_banner_rows = 0;
#ifndef NUWA_VIDEO
char native_video_fw_error[6][200] = {{0}};
volatile uint32_t native_video_fw_errors = 0;
char native_video_fw_text[4][100] = {{0}};
volatile uint32_t native_video_fw_lines = 0;
#endif

}
