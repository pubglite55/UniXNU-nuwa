// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for SM8550 DPU 9.0 catalog, planes, color, and sync headers.
#include <cstdio>
#include <cstring>

#include "Sm8550Dpu9Catalog.h"
#include "Sm8550Dpu9Planes.h"
#include "Sm8550Dpu9Color.h"
#include "Sm8550Dpu9Sync.h"

using namespace sm8550_dpu9;

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++failures; \
    } \
} while (0)

static void test_catalog_and_ubwc4() {
    CHECK(kMdssPhysBase == 0x0ae00000u && kMdpPhysBase == 0x0ae01000u);
    CHECK(vigBase(0) == 0x04000u && vigBase(3) == 0x0a000u);
    CHECK(dmaBase(0) == 0x24000u && dmaBase(5) == 0x2e000u);
    CHECK(ctlBase(0) == 0x15000u && ctlBase(3) == 0x18000u);
    CHECK(kIntf1Base == 0x35000u && kIntf2Base == 0x36000u);
    CHECK(kWbCount == 1u && kWb2Base == 0x65000u);
    CHECK(kQseed4Version == 0x3002u);

    // Dynamic MDSS+0x58 readback (HBB=15 -> enc=2 in bits [10:8])
    const UbwcConfig hw15 = resolveUbwcConfig((2u << 8) | 6u, 0u);
    CHECK(hw15.highestBankBit == 15u && hw15.version == kUbwcVersion);
    const uint32_t reg15 = encodeMdssUbwcStatic(hw15);
    CHECK(decodeHighestBankBitFromMdss58(reg15) == 15u);

    // FDT highest_bank_bit overrides MDSS+0x58 when present and valid
    const UbwcConfig fdt16 = resolveUbwcConfig((2u << 8) | 6u, 16u);
    CHECK(fdt16.highestBankBit == 16u);
    CHECK(decodeHighestBankBitFromMdss58(encodeMdssUbwcStatic(fdt16)) == 16u);

    // Fallback default when both unset
    const UbwcConfig defCfg = resolveUbwcConfig(0u, 0u);
    CHECK(defCfg.highestBankBit == kUbwcDefaultHbb);

    if (!failures) std::printf("PASS Sm8550Dpu9Catalog & UBWC 4.0 HBB resolution\n");
}

static void test_plane_allocation_and_multirect() {
    // 2-LM split-DSI SM8550 panel (e.g. 2880x1800, 2 mixers x 1440px)
    const PanelTopology topo{2880u, 1800u, 2u};
    CHECK(topo.valid() && topo.sliceWidth() == 1440u);

    // 1) Scaled YUV underlay (slot 2) + UI overlay (slot 1) -> VIGs reserved for YUV, DMAs for UI
    bool active[kMaxLayers] = {false, true, true, false};
    Geometry geom[kMaxLayers]{};
    Video video[kMaxLayers]{};
    rm::LayerCaps caps[kMaxLayers]{};
    geom[1] = {0, 0, 2880, 1800, 0, 0, 2880, 1800};
    geom[2] = {0, 0, 1920, 1080, 0, 0, 2880, 1800};
    video[2] = {0, 1920 * 1088, 1920, 1920, 1920 * 1088 * 3 / 2, 709, false, false, 0};
    caps[1] = {true};
    caps[2] = {false};

    rm::Plan plan{};
    CHECK(rm::allocate(topo, active, geom, video, caps, false, true, plan));
    CHECK(plan.count == 4u && !plan.usesMr);
    // Slot 2 (video underlay) should be at stage 5 on VIG0/VIG1; slot 1 (UI) at stage 6 on DMA0/DMA1
    unsigned vigVideoCount = 0, dmaUiCount = 0;
    for (unsigned i = 0; i < plan.count; ++i) {
        const auto &it = plan.items[i];
        if (it.layer == 2u) {
            CHECK(rm::isVig(it.pipe) && it.stage == 5u);
            ++vigVideoCount;
        } else if (it.layer == 1u) {
            CHECK(!rm::isVig(it.pipe) && it.stage == 6u);
            ++dmaUiCount;
        }
    }
    CHECK(vigVideoCount == 2u && dmaUiCount == 2u);

    // 2) SmartDMA v2.5 Multi-Rect packing on 1-LM topology with 4 unscaled layers
    // Force SmartDMA by using 4 full-width vertically disjoint layers on a 4-LM panel (16 reqs > 10 pipes)
    const PanelTopology quad{3200u, 2000u, 4u};
    bool a4[kMaxLayers] = {true, true, true, true};
    Geometry g4[kMaxLayers] = {
        {0, 0, 3200, 400, 0,    0, 3200, 400},
        {0, 0, 3200, 400, 0,  500, 3200, 400},
        {0, 0, 3200, 400, 0, 1000, 3200, 400},
        {0, 0, 3200, 400, 0, 1500, 3200, 400},
    };
    Video v4[kMaxLayers]{};
    rm::LayerCaps c4[kMaxLayers] = {{true}, {true}, {true}, {true}};
    rm::Plan mrPlan{};
    CHECK(rm::allocate(quad, a4, g4, v4, c4, true, true, mrPlan));
    CHECK(mrPlan.usesMr && mrPlan.mrPipeMask != 0u && mrPlan.count == 16u);
    bool sawTimeMx = false;
    for (unsigned i = 0; i < mrPlan.count; ++i)
        if (mrPlan.items[i].rect == 1u && mrPlan.items[i].mrMode == rm::kTimeMx) sawTimeMx = true;
    CHECK(sawTimeMx);

    // 3) SmartDMA Parallel mode when horizontally disjoint on same scanlines
    rm::Assign left{4, 0, 0, 0, 5, rm::kSolo, 0, 400, 100, 300};
    rm::Assign right{0, 1, 1, 0, 6, rm::kSolo, 400, 800, 100, 300};
    rm::MrMode mode = rm::kSolo;
    CHECK(rm::canShareMr(left, right, mode) && mode == rm::kParallel);

    // Overlapping rects cannot share MR
    rm::Assign overlap{0, 1, 1, 0, 6, rm::kSolo, 350, 800, 100, 300};
    CHECK(!rm::canShareMr(left, overlap, mode));

    // CTL stage encoder & flush bits
    uint32_t ext[5]{};
    rm::encodeStage(0, 0, 5, ext); // VIG0 REC0 stage 5
    rm::encodeStage(4, 1, 6, ext); // DMA0 REC1 stage 6
    CHECK((ext[0] & 7u) == 5u && ((ext[2] >> 8) & 0xfu) == 6u);
    CHECK(rm::ctlFlushBit(0) == 1u && rm::fetchActiveBit(0) == (1u << 16) && rm::fetchActiveBit(4) == 1u);

    if (!failures) std::printf("PASS Sm8550Dpu9Planes (SSPP/LM allocator & SmartDMA Multi-Rect)\n");
}

static void test_fetch_layout_and_formats() {
    bool act1[kMaxLayers] = {true, false, false, false};
    uint32_t str1[kMaxLayers] = {11520, 0, 0, 0};
    Geometry g1[kMaxLayers] = {{0, 0, 2880, 1800, 0, 0, 2880, 1800}, {}, {}, {}};
    UbwcSurface u1[kMaxLayers] = {{true, 0x10000, 11520, 256, 0x1400000}, {}, {}, {}};
    Video vid1[kMaxLayers]{};
    uint32_t fmt1[kMaxLayers] = {0x42475241u, 0, 0, 0};
    uint8_t tr1[kMaxLayers] = {0, 0, 0, 0};

    FetchLayout a{act1, str1, g1, u1, vid1, fmt1, tr1};
    uint32_t str2[kMaxLayers] = {11520, 0, 0, 0};
    UbwcSurface u2[kMaxLayers] = {{true, 0x20000, 11520, 256, 0x1400000}, {}, {}, {}}; // pixelOffset differs; pitches match
    FetchLayout b{act1, str2, g1, u2, vid1, fmt1, tr1};
    CHECK(a.matches(b));

    str2[0] = 11776;
    CHECK(!a.matches(b));
    str2[0] = 11520;
    u2[0].flagPitch = 320;
    CHECK(!a.matches(b));

    // QSEED4 v3.2
    Qseed4Config q{};
    CHECK(computeQseed4Config(1920, 1080, 2880, 1620, true, q));
    CHECK(q.enabled && (q.opMode & 1u) && (q.opMode & (1u << 8)));
    CHECK(q.phaseStepX == uint32_t((1920ull << 21) / 2880u));
    CHECK(!computeQseed4Config(100, 100, 500, 500, false, q)); // >4x rejected

    // NV12 ('420v') & P010 ('x420') validation + CSC10 encoding
    PlaneDesc nv12Planes[2] = {
        {0, 1920, 1920, 1080, 1, 1920 * 1088},
        {1920 * 1088, 1920, 960, 540, 2, 1920 * 544},
    };
    Video nv12{};
    const Geometry vg{0, 0, 1920, 1080, 0, 0, 1920, 1080};
    CHECK(validateVideo(0x34323076u, vg, nv12Planes, 1920 * 1088 * 2, 709, nv12));
    CHECK(nv12.enabled() && !nv12.ten && !nv12.full);
    const Csc10Regs cscRegs = encodeCsc10Regs(nv12);
    CHECK(cscRegs.opMode == 3u && (cscRegs.coeff[0] & 0x1fffu) == 596u);
    CHECK(encodeVideoSrcFormat(nv12) & (1u << 17));

    PlaneDesc p010Planes[2] = {
        {0, 3840, 1920, 1080, 2, 3840 * 1088},
        {3840 * 1088, 3840, 960, 540, 4, 3840 * 544},
    };
    Video p010{};
    CHECK(validateVideo(0x78343230u, vg, p010Planes, 3840 * 1088 * 2, 2020, p010));
    CHECK(p010.ten && !p010.full);
    CHECK((encodeVideoSrcFormat(p010) & ((1u << 14) | (1u << 18))) == ((1u << 14) | (1u << 18)));

    // 10-bit 'l10r' & FP16 'RGhA'
    PixelFormat pf{};
    CHECK(decodePixelFormat(0x6c313072u, 0, 0, 0, pf) && pf.is10Bit && (pf.srcFormat & (1u << 14)));
    CHECK(decodePixelFormat(0x52476841u, 0, 0, 0, pf) && pf.isFp16 && pf.bpp == 8u && (pf.srcFormat & (1u << 16)));
    CHECK(fp16OpMode(Transfer::Linear, Transfer::Pq) == ((1u << 4) | (1u << 5)));

    // UBWC 4.0 coverage, pipe regs, and error counters
    CHECK(ubwcCovers(0x1400000, 0x20000, 11520, 256, 2880, 1800));
    const UbwcPipeRegs pr = encodeUbwcPipeRegs(0x10000000u, u1[0], resolveUbwcConfig(0, 16));
    CHECK(pr.src0Addr == 0x10010000u && pr.src2Addr == 0x10000000u && pr.srcOpModeBit == 1u);
    UbwcErrorCounters errs{};
    errs.reset();
    CHECK(!errs.observe(0, 0));
    CHECK(errs.observe(0, 0x5u) && errs.pipeErrors[0] == 1u && errs.totalEvents == 1u && errs.lastMask == 0x5u);

    if (!failures) std::printf("PASS FetchLayout, QSEED4 v3.2, CSC10, l10r/RGhA & UBWC 4.0\n");
}

static void test_color_and_lm() {
    Gamma g{};
    linearGamma(g);
    bool isLin = false;
    CHECK(validGamma(g, isLin) && isLin);
    CHECK(gcPair(g, 0, 0) == (0u | (1u << 16)));
    CHECK((igcPair(g, 0, 128) & 0xfffu) == 4095u);

    // PCC affine composition and register packing
    SwapMatrix sm{{0, 0, 0}, kUnityMatrix, {kQ32One / 4, 0, 0}};
    AffineMatrix aff{};
    CHECK(swapToAffine(sm, aff) && !isUnityAffine(aff));
    PccRegs pcc{};
    CHECK(encodePccRegs(aff, pcc) && pcc.opMode == 1u && pcc.words[0] == pccCoeff(kQ32One / 4));
    PccRegs unityPcc{};
    CHECK(encodePccRegs(kUnityAffine, unityPcc) && unityPcc.opMode == 0u);

    // Dither
    DitherRegs dr{};
    CHECK(encodeDither(2, dr) && dr.rows[0] == (0u | (8u << 4) | (2u << 8) | (10u << 12)));
    CHECK(!encodeDither(4, dr));

    // LM border & dim fill
    uint32_t c0 = 0, c1 = 0, alpha = 0;
    packBorderColor(0xff000000u, c0, c1);
    CHECK(c0 == 0u && c1 == 0u);
    packBorderColor(0xffffffffu, c0, c1);
    CHECK(c0 == 0x0fff0fffu && c1 == 0x0fff0fffu);
    packDimColor(0x80ff0000u, c0, c1, alpha);
    CHECK(alpha == 0x80u && c0 == 0u && (c1 & 0xfffu) == 0xfffu);

    if (!failures) std::printf("PASS Sm8550Dpu9Color (PCC, GC, IGC, Dither, LM border/dim)\n");
}

static void test_sync_and_vfp_dcs() {
    // SMMU leaf audit + ProofCache + PageIndex
    uint64_t ptes[5]{};
    ptes[0] = 0x80000000ull | 3u;
    ptes[1] = 0x80001000ull | 3u;
    ptes[2] = 0x80002000ull | 3u;
    ptes[3] = 0x80003000ull | 3u;
    ptes[4] = 0u; // terminator
    DpuSurface surf{0x80000000ull, 0x80002000ull, 0x80003000ull, 0x10000000u, 4u, 42u};
    const PageProof proof = checkSurfacePages(surf, ptes, [](uint64_t) { return Disjoint; });
    CHECK(proof == Disjoint);

    ProofCache cache{};
    CHECK(!cache.contains(42u));
    cache.remember(42u);
    CHECK(cache.contains(42u));
    cache.invalidate();
    CHECK(!cache.contains(42u));

    static PageIndex idx;
    CHECK(idx.build(surf, ptes));
    struct Span { uint64_t offset, physical, bytes; };
    Span hit{0, 0x80002000ull, 4096u};
    Span miss{0, 0x90000000ull, 4096u};
    CHECK(idx.overlaps(&hit, 1, 0, 4096u));
    CHECK(!idx.overlaps(&miss, 1, 0, 4096u));

    // RecoveryDrain
    RecoveryDrain drain{};
    CHECK(drain.ready(0, 10, 10));
    CHECK(!drain.ready(1, 20, 15));
    CHECK(!drain.ready(1, 25, 19));
    CHECK(drain.ready(1, 25, 20));

    // Live-scanout write-wait coordinator
    ScanoutWaitCoordinator sw{};
    sw.setLiveSlot(0, 0xdeadbeefull);
    CHECK(sw.scanoutBusy(0xdeadbeefull) && !sw.scanoutBusy(0x1234ull));
    CHECK(!sw.scanoutReleased());
    sw.enterWait();
    CHECK(sw.scanoutReleased() && sw.wakeups == 1u);
    sw.leaveWait();

    // Deferred lock-contention fence re-query
    DeferredFenceQuery fq{};
    CHECK(fq.defer(1000ull, 500ull) && !fq.due(1400ull) && fq.due(1500ull));
    fq.reset();
    CHECK(!fq.pending);

    // VFP-scheduled DCS
    CHECK(computeVfpDcsSchedule(4, 16, 1800, false) == 0u);
    CHECK(computeVfpDcsSchedule(4, 16, 1800, true) == (kDsiDmaScheduleEnable | 1821u));

    if (!failures) std::printf("PASS Sm8550Dpu9Sync (SMMU audit, ProofCache, RecoveryDrain, VFP DCS)\n");
}

int main() {
    test_catalog_and_ubwc4();
    test_plane_allocation_and_multirect();
    test_fetch_layout_and_formats();
    test_color_and_lm();
    test_sync_and_vfp_dcs();
    return failures ? 1 : 0;
}
