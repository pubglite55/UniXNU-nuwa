// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// SM8550: relax only the Prime frame floor during sustained Gold-heavy work.
// Two activity streams corroborate the load; neither measures FPS or foreground identity.
#ifndef NUWA_ADAPTIVE_FRAME_H
#define NUWA_ADAPTIVE_FRAME_H

#include <stdint.h>

namespace nuwa_frame {

// Use the governor's existing method window and Prime down-hold as time scales.
// Sleep duration and the number of governor iterations are not elapsed time.
constexpr uint64_t kGapNs = 64000000ull;
constexpr uint64_t kShortNs = 160000000ull;
constexpr uint64_t kLongNs = 4 * kShortNs;

struct Input {
    unsigned mode, framePct, primePct, d1Busy, d2Busy; // busy units: per mille
    uint64_t dtNs;
    uint32_t methods, frames, hid, generation;
    bool valid; // current sample only; the caller owns power, boost, sensor and limiter checks
};

struct State {
    unsigned mode;
    uint32_t methods, frames, hid, generation;
    uint64_t methodGapNs, frameGapNs, sustainedNs;
    bool sawMethods, sawFrames;
};

struct Decision {
    unsigned candidatePct, appliedPct;
};

static inline unsigned normalize(unsigned mode) {
    return mode == 1u || mode == 2u ? mode : 0u;
}

static inline Decision step(State &s, const Input &in) {
    const Decision baseline = {in.primePct, in.primePct};
    const unsigned mode = normalize(in.mode);
    // Keep short bursts unmodified. After entry allow some X3 jitter, but
    // return immediately on a real rebound, lost Gold load or disqualification.
    if (!mode || !in.valid || !in.dtNs || in.dtNs > kGapNs || in.primePct > 100u ||
        !in.framePct || in.framePct >= in.primePct || in.d1Busy < 400u || in.d1Busy > 1000u ||
        in.d2Busy >= 300u || (in.d2Busy >= 150u && s.sustainedNs < kShortNs)) {
        s = {};
        return baseline;
    }
    // Small forward differences are valid even across uint32_t wrap. Reject
    // resets or implausible jumps; never convert event counts into elapsed time.
    const uint32_t methods = in.methods - s.methods;
    const uint32_t frames = in.frames - s.frames;
    if (mode != s.mode || in.generation != s.generation || in.hid != s.hid ||
        methods > 4096u || frames > 64u || s.methodGapNs > kGapNs - in.dtNs ||
        s.frameGapNs > kGapNs - in.dtNs) {
        s = {};
        s.mode = mode;
        s.generation = in.generation;
        s.hid = in.hid;
        s.methods = in.methods;
        s.frames = in.frames;
        return baseline;
    }
    s.methods = in.methods;
    s.frames = in.frames;
    s.methodGapNs = methods ? 0 : s.methodGapNs + in.dtNs;
    s.frameGapNs = frames ? 0 : s.frameGapNs + in.dtNs;
    s.sawMethods = s.sawMethods || methods != 0;
    s.sawFrames = s.sawFrames || frames != 0;
    if (!s.sawMethods || !s.sawFrames) return baseline;
    s.sustainedNs += in.dtNs;
    if (s.sustainedNs > kLongNs) s.sustainedNs = kLongNs;
    if (s.sustainedNs < kShortNs) return baseline;
    const unsigned candidate = s.sustainedNs < kLongNs ? (in.primePct + in.framePct + 1u) / 2u : in.framePct;
    return {candidate, mode == 2u ? candidate : in.primePct};
}

} // namespace nuwa_frame
#endif
