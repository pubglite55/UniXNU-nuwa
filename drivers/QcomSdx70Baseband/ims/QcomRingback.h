// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace marble_voice {
// Local-only ringback. Periods at 96 kHz. Q31, peak below -24 dBFS.
// Integer sine approximation, 450 Hz = 3/640 cycles per frame.
struct Ringback {
    unsigned frame=0;
    int32_t sample() {
        const unsigned i=frame;
        if (++frame==480000) frame=0;
        if (i>=96000) return 0;
        const unsigned phase=(i*3)%640,x=phase%320;
        const unsigned product=x*(320-x);
        const unsigned ramp=i<768?i:(95999-i<768?95999-i:768);
        const int32_t value=int32_t((uint64_t(1)<<27)*16*product*ramp/
                                    (uint64_t(5*320*320-4*product)*768));
        return phase>=320?-value:value;
    }
};
}
