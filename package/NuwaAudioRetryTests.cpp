// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
#include "NuwaAudioRetry.h"
#include <assert.h>
struct Mock {
    unsigned calls = 0, waits = 0, fail_count = 0;
    bool transfer() {return ++calls > fail_count;}
    void delay(uint32_t ms) {waits += ms;}
};
int main() {
    unsigned attempts = 0;
    Mock immediate; assert(nuwa_cs35_first_read_retry([&] {return immediate.transfer();}, [&](uint32_t ms) {immediate.delay(ms);}, &attempts));
    assert(attempts == 1 && immediate.calls == 1 && immediate.waits == 0);
    Mock recovered; recovered.fail_count = 1;
    assert(nuwa_cs35_first_read_retry([&] {return recovered.transfer();}, [&](uint32_t ms) {recovered.delay(ms);}, &attempts));
    assert(attempts == 2 && recovered.calls == 2 && recovered.waits == kNuwaCs35FirstReadDelayMs);
    Mock absent; absent.fail_count = kNuwaCs35FirstReadAttempts;
    assert(!nuwa_cs35_first_read_retry([&] {return absent.transfer();}, [&](uint32_t ms) {absent.delay(ms);}, &attempts));
    assert(attempts == kNuwaCs35FirstReadAttempts && absent.calls == kNuwaCs35FirstReadAttempts);
    assert(absent.waits == (kNuwaCs35FirstReadAttempts - 1) * kNuwaCs35FirstReadDelayMs);
}
