// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
#ifndef NUWA_AUDIO_RETRY_H
#define NUWA_AUDIO_RETRY_H
#include <stdint.h>

enum {kNuwaCs35FirstReadAttempts = 3, kNuwaCs35FirstReadDelayMs = 10};
template <typename Transfer, typename Delay>
static inline bool nuwa_cs35_first_read_retry(Transfer transfer, Delay delay, unsigned *attempts) {
    unsigned count = 0;
    for (; count < kNuwaCs35FirstReadAttempts; ++count) {
        if (transfer()) {
            if (attempts) *attempts = count + 1;
            return true;
        }
        if (count + 1 < kNuwaCs35FirstReadAttempts) delay(kNuwaCs35FirstReadDelayMs);
    }
    if (attempts) *attempts = count;
    return false;
}
#endif
