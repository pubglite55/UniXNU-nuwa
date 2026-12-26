// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// At most eight short tests per boot, including the initial one. Only a
// completed, freshly registered NAS sample can trigger an event retest.
enum MarbleLinkReason : unsigned { MLinkInitial=1, MLinkTimer=2, MLinkResume=4, MLinkRat=8, MLinkUser=16 };
struct MarbleLinkSchedule {
    uint32_t began, last, wake, user, rat, count, timers;
};
static inline unsigned marbleLinkDue(const MarbleLinkSchedule &s,uint32_t now,
        uint32_t wake,uint32_t user,uint32_t rat,bool registered) {
    if (!s.count) return MLinkInitial;
    if (!registered || !rat || s.count>=8 || now-s.last<10000) return 0;
    unsigned flags=0;
    if (s.timers<2 && now-s.began>=(s.timers?45000u:15000u)) flags|=MLinkTimer;
    if (wake!=s.wake) flags|=MLinkResume;
    if (user!=s.user) flags|=MLinkUser;
    if (rat!=s.rat) flags|=MLinkRat;
    return flags;
}
static inline void marbleLinkRecord(MarbleLinkSchedule &s,unsigned reason,uint32_t now,
        uint32_t wake,uint32_t user,uint32_t rat) {
    if (!s.count) s.began=now;
    if (reason&MLinkTimer) ++s.timers;
    s.last=now;s.wake=wake;s.user=user;s.rat=rat;++s.count;
}
