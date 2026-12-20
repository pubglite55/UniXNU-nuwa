// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Encoder-session request policy for VtHost.cpp: VideoToolbox sends eset/emul/epfr/ecfr to an encoder
// instance (+enc). When the iris encoder is not offered (VtEncoder=false) +enc fails before creating a
// session, so those requests must answer kVTInvalidSessionErr (-12903) instead of success, letting
// VideoToolbox fall back to its software encoder.
#pragma once
#include <stdint.h>

namespace vthost {

constexpr int32_t InvalidSession = -12903;

// The reply status for an encoder-session request: success only when the paravirtualized encoder exists
// and +enc created the session the request names.
constexpr int32_t encoderSessionReply(bool vtEncoder, bool hasSession) {
    return vtEncoder && hasSession ? 0 : InvalidSession;
}

}   // namespace vthost
