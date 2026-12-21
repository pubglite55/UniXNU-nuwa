// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 Pro (nuwa, SM8550) panel constants and color/DisplayAttributes
// scaffolding for the ported SM8550 DPU 9.0 kit. Pure header; not kernel-linked.
#pragma once
#include <stdint.h>
#include "dpu/Sm8550Dpu9Catalog.h"
#include "dpu/Sm8550Dpu9Planes.h"

namespace sm8550_dpu9 {
namespace nuwa {

constexpr uint32_t kPanelWidth = 1440u;
constexpr uint32_t kPanelHeight = 3200u;
constexpr uint32_t kPanelMixers = 2u;
constexpr PanelTopology kTopology{kPanelWidth, kPanelHeight, kPanelMixers};
constexpr uint32_t kPanelSliceWidth = kPanelWidth / kPanelMixers; // 720 px per LM

// 22G100 board.toml logical canvas and the exact-aspect (0.45) candidate evaluated
// for a uniform 1440x3200 scale without DPU source cropping.
constexpr uint32_t kLogicalWidth = 1284u;
constexpr uint32_t kLogicalHeight = 2778u;
constexpr uint32_t kMatchedLogicalWidth = 1242u;
constexpr uint32_t kMatchedLogicalHeight = 2760u;
static_assert(uint64_t(kMatchedLogicalWidth) * kPanelHeight ==
              uint64_t(kPanelWidth) * kMatchedLogicalHeight,
              "1242x2760 matches 1440x3200 aspect");

// DCI-P3 primaries / D65 white point in 16.16 fixed point, matching the iOS
// DisplayAttributes scaffolding published by GopFramebuffer 0010.
constexpr uint32_t kDciP3RedX = 41943u, kDciP3RedY = 21627u;
constexpr uint32_t kDciP3GreenX = 19661u, kDciP3GreenY = 39322u;
constexpr uint32_t kDciP3BlueX = 9830u, kDciP3BlueY = 3932u;
constexpr uint32_t kD65X = 20493u, kD65Y = 21561u;
constexpr uint32_t kGamma2p2 = 144179u;
// PQ/EDR scaffolding stays disabled until the DPU color pipeline/EDR headroom is
// validated on device; this mirrors Gop 0010 SupportsPQEOTF=false.
constexpr bool kSupportsPQEOTF = false;

}  // namespace nuwa
}  // namespace sm8550_dpu9
