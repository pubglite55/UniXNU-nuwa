// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stage 1 stubs for nuwa (SM8550) iPadOS 27 bring-up: satisfies LegacyDisplayProbe.cpp and
// NativeHidInput.cpp strong symbols for deferred board probes without pulling sheng hardware blobs.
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

}
