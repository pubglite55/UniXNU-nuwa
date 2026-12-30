// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the nuwa (Xiaomi 13 Pro, 1440x3200 2-LM panel) adaptation of the
// SM8550 DPU 9.0 kit headers ported from UniXNU-sm8550-common.
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "dpu/Sm8550Dpu9Catalog.h"
#include "dpu/Sm8550Dpu9Planes.h"
#include "dpu/Sm8550Dpu9Color.h"
#include "dpu/Sm8550Dpu9Sync.h"
#include "Sm8550Dpu9Nuwa.h"

using namespace sm8550_dpu9;

static unsigned checks;
#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } \
    ++checks; \
} while (0)

int main() {
    // nuwa physical panel: 1440x3200 scanned by 2 LMs / 2 VIG halves (720 px each).
    CHECK(nuwa::kPanelWidth == 1440u && nuwa::kPanelHeight == 3200u);
    CHECK(nuwa::kTopology.valid() && nuwa::kTopology.sliceWidth() == 720u);
    CHECK(nuwa::kPanelSliceWidth == 720u);
    CHECK(nuwa::kLogicalWidth == 1284u && nuwa::kLogicalHeight == 2778u);
    CHECK(nuwa::kMatchedLogicalWidth == 1242u && nuwa::kMatchedLogicalHeight == 2760u);
    CHECK(nuwa::kDciP3RedX == 41943u && nuwa::kDciP3RedY == 21627u);
    CHECK(nuwa::kSupportsPQEOTF == false);
    const PanelTopology nuwa{1440u, 3200u, 2u};
    CHECK(nuwa.valid());
    CHECK(nuwa.sliceWidth() == 720u);
    CHECK(kMdssPhysBase == 0x0ae00000u && kMdpPhysBase == 0x0ae01000u);
    CHECK(kDsi0PhysBase == 0x0ae94000u && kIntf1Base == 0x35000u);

    // 1) Single scaled BGRA layer (1284x2778 logical canvas -> 1440x3200 physical panel).
    // The six-row allocator path splits horizontal geometry across both LM slices.
    bool active[kMaxLayers] = {true, false, false, false};
    Geometry geom[kMaxLayers]{};
    Video video[kMaxLayers]{};
    rm::LayerCaps caps[kMaxLayers]{};
    geom[0] = {0u, 0u, 1284u, 2778u, 0u, 0u, 1440u, 3200u};
    caps[0] = {false};
    rm::Plan plan{};
    CHECK(rm::allocate(nuwa, active, geom, video, caps, true, true, plan));
    CHECK(plan.count == 2u && !plan.usesMr);
    CHECK(rm::isVig(plan.items[0].pipe) && rm::isVig(plan.items[1].pipe));
    CHECK(plan.items[0].slice == 0u && plan.items[0].ox0 == 0u && plan.items[0].ox1 == 720u);
    CHECK(plan.items[1].slice == 1u && plan.items[1].ox0 == 720u && plan.items[1].ox1 == 1440u);
    CHECK(plan.items[0].oy0 == 0u && plan.items[0].oy1 == 3200u);

    // 2) QSEED4 v3.2 accepts the 1284x2778 -> 720x3200 per-slice scale (within 4x) and computes phase steps.
    Qseed4Config q{};
    CHECK(computeQseed4Config(642u, 2778u, 720u, 3200u, false, q));
    CHECK(q.enabled && (q.opMode & 1u) && (q.opMode & 2u));
    CHECK(q.phaseStepX == uint32_t((642ull << 21) / 720u));
    CHECK(q.phaseStepY == uint32_t((2778ull << 21) / 3200u));
    CHECK(q.preloadX == 0x1bu && q.preloadY == 0x1bu);
    // nuwa Display Zoom / odd width example 1125x2436 -> panel is accepted, >4x rejected.
    CHECK(computeQseed4Config(562u, 2436u, 720u, 3200u, false, q));
    CHECK(!computeQseed4Config(100u, 100u, 720u, 3200u, false, q));

    // 0019 dual-VIG continuity: both halves share one phase step; odd 1125 raw starts
    // the right pipe at 0.5 source pixel instead of phase 0, while even 1284/1242 use 0.
    Qseed4Config q0{}, q1{};
    CHECK(computeDualPipeQseed4Config(1125u, 2436u, 1440u, 3200u, 0u, false, q0));
    CHECK(computeDualPipeQseed4Config(1125u, 2436u, 1440u, 3200u, 1u, false, q1));
    CHECK(q0.phaseStepX == q1.phaseStepX && q0.phaseStepX == uint32_t((1125ull << 21) / 1440u));
    CHECK(q0.phaseStepY == q1.phaseStepY && q0.phaseStepY == uint32_t((2436ull << 21) / 3200u));
    CHECK(q0.initPhaseX == 0u && q0.initPhaseY == 0u);
    CHECK(q1.initPhaseX == (1u << 20) && q1.initPhaseY == 0u);
    CHECK(computeDualPipeQseed4Config(1284u, 2778u, 1440u, 3200u, 0u, false, q0));
    CHECK(computeDualPipeQseed4Config(1284u, 2778u, 1440u, 3200u, 1u, false, q1));
    CHECK(q0.phaseStepX == q1.phaseStepX && q1.initPhaseX == 0u);
    CHECK(computeDualPipeQseed4Config(1242u, 2760u, 1440u, 3200u, 0u, false, q0));
    CHECK(computeDualPipeQseed4Config(1242u, 2760u, 1440u, 3200u, 1u, false, q1));
    CHECK(q0.phaseStepX == q1.phaseStepX && q1.initPhaseX == 0u);
    CHECK(!computeDualPipeQseed4Config(1125u, 2436u, 1440u, 3200u, 2u, false, q0));
    CHECK(!computeDualPipeQseed4Config(0u, 2436u, 1440u, 3200u, 0u, false, q0));

    // 3) UBWC 4.0 HBB resolution / encode for nuwa display-subsystem properties.
    const UbwcConfig hbb15 = resolveUbwcConfig((2u << 8) | 6u, 15u);
    CHECK(hbb15.highestBankBit == 15u);
    const uint32_t stat = encodeMdssUbwcStatic(hbb15);
    CHECK(decodeHighestBankBitFromMdss58(stat) == 15u);
    CHECK(stat == (6u | (1u << 4) | (2u << 8) | (1u << 12)));

    // 4) DCI-P3 / gamma / PCC / dither scaffolding from Sm8550Dpu9Color.h.
    Gamma g{};
    linearGamma(g);
    bool isLinear = false;
    CHECK(validGamma(g, isLinear) && isLinear);
    CHECK(gcPair(g, 0u, 0u) == (0u | (1u << 16)));
    CHECK((igcPair(g, 0u, 128u) & 0xfffu) == 4095u);
    // DCI-P3 RGB->XYZ style rational coefficients remain inside the 32-bit fixed-point validator.
    Matrix p3{{(kQ32One * 486570ull) / 1000000ull, (kQ32One * 265668ull) / 1000000ull, (kQ32One * 198217ull) / 1000000ull,
               (kQ32One * 228975ull) / 1000000ull, (kQ32One * 691739ull) / 1000000ull, (kQ32One * 79174ull) / 1000000ull,
               (kQ32One * 0ull) / 1000000ull, (kQ32One * 45876ull) / 1000000ull, (kQ32One * 1088757ull) / 1000000ull}};
    CHECK(validMatrix(p3));
    AffineMatrix affine{p3, {0, 0, 0}};
    PccRegs pcc{};
    CHECK(encodePccRegs(affine, pcc) && pcc.opMode == 1u);
    CHECK(encodePccRegs(kUnityAffine, pcc) && pcc.opMode == 0u);
    DitherRegs dr{};
    CHECK(encodeDither(2u, dr) && !encodeDither(4u, dr));
    CHECK(fp16OpMode(Transfer::Linear, Transfer::Pq) == ((1u << 4) | (1u << 5)));

    // 5) Sync helpers and VFP-scheduled DCS for 1440x3200 (line count 3201 + vpw + vbp).
    CHECK(computeVfpDcsSchedule(4u, 16u, 3200u, false) == 0u);
    CHECK(computeVfpDcsSchedule(4u, 16u, 3200u, true) == (kDsiDmaScheduleEnable | (4u + 16u + 3200u + 1u)));
    RecoveryDrain drain{};
    CHECK(drain.ready(0u, 10u, 10u));
    CHECK(!drain.ready(1u, 20u, 15u));
    CHECK(drain.ready(1u, 25u, 20u));
    DeferredFenceQuery fq{};
    CHECK(fq.defer(1000ull, 500ull) && !fq.due(1400ull) && fq.due(1500ull));

    std::printf("PASS: nuwa_dpu9_kit_host (%u checks)\n", checks);
    return 0;
}
