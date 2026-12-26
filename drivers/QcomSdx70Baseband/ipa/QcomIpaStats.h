#pragma once
#include <stdint.h>
#include <stddef.h>

// IPA 5.1 MSM peripheral statistics, vendor ipa_stats.h / ipa_i.h.
// Initialize only fresh AP-owned storage before MPSS starts. Each word is
// little-endian on marble. Publish the count after all TLVs are present.
static inline int marble_ipa_stats_init(volatile uint32_t *words, size_t bytes)
{
    const uint16_t tags[] = {0,1,2,7,8,9,10,11,12,13,17,19};
    if (!words || ((uintptr_t)words & 3) || bytes < 2048) return -1;
    for (unsigned i=0; i<25; ++i) if (words[i]) return -1;
    for (unsigned i=0; i<12; ++i) words[1+2*i] = (4u<<16) | tags[i];
    __atomic_thread_fence(__ATOMIC_RELEASE);
    words[0] = 12;
    return 0;
}
