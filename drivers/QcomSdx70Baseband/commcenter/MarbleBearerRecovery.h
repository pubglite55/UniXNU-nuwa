// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// Called only after confirmed STOP, fresh DDS GET and all existing start gates.
static inline bool marbleBearerGeneration(unsigned sub,uint64_t previous,uint64_t current,
    int32_t oldTray,int32_t newTray,unsigned published,unsigned stableMs) {
    if (sub<1 || sub>2 || !previous || !current || uint32_t(current)!=0x101u*sub) return false;
    if (current==previous) return true;
    return (current>>32)>(previous>>32) && uint32_t(previous)==uint32_t(current) &&
        newTray>oldTray && (published&(1u<<(sub-1))) && stableMs>=5000;
}
