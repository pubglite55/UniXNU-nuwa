// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DPU 9.0 multi-layer SSPP/LM resource allocator, SmartDMA v2.5 Multi-Rect
// planner, FetchLayout fast-flip matcher, QSEED4 v3.2 scaler, NV12/P010 CSC10,
// 10-bit l10r / FP16 RGhA format encoders, and UBWC 4.0 per-pipe helpers.
#pragma once

#include <stdint.h>
#include "Sm8550Dpu9Catalog.h"

namespace sm8550_dpu9 {

constexpr unsigned kMaxLayers = 4u;
constexpr unsigned kMaxMixers = 4u;
constexpr unsigned kMaxAssign = 16u;

struct PanelTopology {
    uint32_t width;
    uint32_t height;
    uint8_t mixers; // 1, 2, or 4 LMs across panel width

    constexpr uint32_t sliceWidth() const {
        return mixers ? (width / mixers) : 0u;
    }
    constexpr bool valid() const {
        return mixers >= 1u && mixers <= kMaxMixers && width > 0u && height > 0u &&
               (width % mixers) == 0u && sliceWidth() <= kMaxSsppLineWidth;
    }
};

struct Geometry {
    uint32_t sx, sy, sw, sh;
    uint32_t dx, dy, dw, dh;

    constexpr bool operator==(const Geometry &o) const {
        return sx == o.sx && sy == o.sy && sw == o.sw && sh == o.sh &&
               dx == o.dx && dy == o.dy && dw == o.dw && dh == o.dh;
    }
    constexpr bool scaled() const { return sw != dw || sh != dh; }
};

enum class Transfer : uint8_t {
    Sdr     = 0,
    Linear  = 1,
    Pq      = 2,
    Hlg     = 3,
    Gamma22 = 4,
};

struct Video {
    uint32_t yBase, uvBase, yPitch, uvPitch, bytes;
    uint16_t matrix; // 601, 709, or 2020
    bool ten;        // true for P010 ('x420'/'xf20'), false for NV12 ('420v'/'420f')
    bool full;       // true for full range ('420f'/'xf20'), false for video range
    uint8_t transfer = 0;

    constexpr bool enabled() const { return uvPitch != 0u; }
};

struct UbwcSurface {
    bool active;
    uint32_t pixelOffset, pixelPitch, flagPitch, totalBytes;
};

struct PlaneDesc {
    uint64_t offset, row, width, height, element, size;
};

// Same-layout fast-flip optimizer: if active layer masks, strides, geometries,
// formats, transfers, UBWC pitches, and video CSC parameters all match, only
// surface base addresses need updating before CTL_FLUSH.
struct FetchLayout {
    const bool *active;
    const uint32_t *stride;
    const Geometry *geom;
    const UbwcSurface *ubwc;
    const Video *video;
    const uint32_t *format = nullptr;
    const uint8_t *transfer = nullptr;

    bool matches(const FetchLayout &o) const {
        for (unsigned i = 0; i < kMaxLayers; ++i) {
            if (active[i] != o.active[i]) return false;
            if (!active[i]) continue;
            if (stride[i] != o.stride[i] || !(geom[i] == o.geom[i])) return false;
            if (format && o.format && format[i] != o.format[i]) return false;
            if (transfer && o.transfer && transfer[i] != o.transfer[i]) return false;
            const auto &u = ubwc[i], &v = o.ubwc[i];
            if (u.active != v.active || (u.active &&
                (u.pixelPitch != v.pixelPitch || u.flagPitch != v.flagPitch)))
                return false;
            const auto &a = video[i], &b = o.video[i];
            if (a.enabled() != b.enabled() || (a.enabled() &&
                (a.yPitch != b.yPitch || a.uvPitch != b.uvPitch ||
                 a.matrix != b.matrix || a.ten != b.ten ||
                 a.full != b.full || a.transfer != b.transfer)))
                return false;
        }
        return true;
    }
};

// ---------------------------------------------------------------------------
// Pixel formats: BGRA / 10-bit l10r / FP16 RGhA / NV12 / P010
// ---------------------------------------------------------------------------
struct PixelFormat {
    uint32_t srcFormat;
    uint32_t unpackPattern;
    uint8_t bpp;
    bool is10Bit;
    bool isFp16;
    bool defaultLinear;
};

inline bool decodePixelFormat(uint32_t fourcc, uint32_t planes,
                              uint32_t defaultFmt, uint32_t defaultPat,
                              PixelFormat &out) {
    const uint32_t bgraFmt = defaultFmt ? defaultFmt : 0x237ffu;
    const uint32_t bgraPat = (3u << 24) | ((defaultPat ? defaultPat : 0x03020001u) & 0xffffffu);
    if ((fourcc == 0x42475241u && planes == 0u) || (fourcc == 0x26424741u && planes <= 1u)) {
        out = {bgraFmt, bgraPat, 4u, false, false, false};
        return true;
    }
    if (fourcc == 0x6c313072u && planes == 0u) {
        // 'l10r': ARGB2101010LEPacked (B10G10R10A2), DX flag = BIT(14).
        out = {0x237ffu | (1u << 14), 0x03020001u, 4u, true, false, false};
        return true;
    }
    if (fourcc == 0x52476841u && planes == 0u) {
        // 'RGhA': 64RGBAHalf (R16G16B16A16F), FP16 flag = BIT(16).
        out = {0x237ffu | (1u << 16), 0x03010002u, 8u, false, true, true};
        return true;
    }
    return false;
}

inline uint32_t fp16OpMode(Transfer src, Transfer dst) {
    uint32_t v = 0u;
    if (src == Transfer::Linear && dst != Transfer::Linear) {
        v |= (1u << 4); // FP16_GC_EN
        if (dst == Transfer::Pq) v |= (1u << 5);
    } else if (src == Transfer::Sdr && dst == Transfer::Linear) {
        v |= (1u << 1); // FP16_IGC_EN
    }
    return v;
}

inline bool isVideoFourcc(uint32_t f) {
    return f == 0x34323076u || f == 0x34323066u || // '420v', '420f' (NV12)
           f == 0x78343230u || f == 0x78663230u;   // 'x420', 'xf20' (P010)
}

inline bool validateVideo(uint32_t f, const Geometry &g, const PlaneDesc (&plane)[2],
                          uint64_t bytes, unsigned matrix, Video &out) {
    if (!isVideoFourcc(f) || !bytes || bytes > (64u << 20) || !g.sw || !g.sh ||
        ((g.sx | g.sy | g.sw | g.sh) & 1u) ||
        (matrix != 601u && matrix != 709u && matrix != 2020u))
        return false;
    const bool ten = (f == 0x78343230u || f == 0x78663230u);
    uint64_t end = 0u;
    for (unsigned i = 0; i < 2u; ++i) {
        const auto &p = plane[i];
        const uint64_t sample = (ten ? 2u : 1u) << i;
        const uint64_t w = (uint64_t(g.sx) + g.sw) >> i;
        const uint64_t h = (uint64_t(g.sy) + g.sh) >> i;
        if (p.element != sample || p.width < w || p.height < h || (p.row & 15u) ||
            (p.offset & 63u) || p.row > 65535u || w * sample > p.row ||
            p.offset < end || p.offset >= bytes || !p.size || p.size > bytes - p.offset ||
            (h - 1u) * p.row + w * sample > p.size)
            return false;
        end = p.offset + p.size;
    }
    out = {uint32_t(plane[0].offset), uint32_t(plane[1].offset),
           uint32_t(plane[0].row), uint32_t(plane[1].row), uint32_t(end),
           uint16_t(matrix), ten, (f == 0x34323066u || f == 0x78663230u), 0u};
    return true;
}

inline uint32_t encodeVideoSrcFormat(const Video &v) {
    return (3u << 23) | (2u << 19) | (1u << 15) | (1u << 12) | (1u << 9) | 0x3fu |
           (v.ten ? ((1u << 14) | (1u << 18)) : (1u << 17));
}

// Signed S4.9 Y'CbCr -> RGB inverse matrices for CSC10 (10-bit normalized domain).
inline const int16_t *csc10Matrix(const Video &v) {
    static constexpr int16_t k601[2][9] = {
        {596, 0, 817, 596, -201, -416, 596, 1033, 0},
        {512, 0, 718, 512, -176, -366, 512,  907, 0},
    };
    static constexpr int16_t k709[2][9] = {
        {596, 0, 918, 596, -109, -273, 596, 1082, 0},
        {512, 0, 806, 512,  -96, -240, 512,  950, 0},
    };
    static constexpr int16_t k2020[2][9] = {
        {596, 0, 860, 596,  -96, -333, 596, 1097, 0},
        {512, 0, 755, 512,  -84, -293, 512,  963, 0},
    };
    return v.matrix == 601u ? k601[v.full] : (v.matrix == 2020u ? k2020[v.full] : k709[v.full]);
}

struct Csc10Regs {
    uint32_t opMode;
    uint32_t coeff[5];
    uint32_t preClamp[3];
    uint32_t postClamp[3];
    uint32_t preBias[3];
    uint32_t postBias[3];
};

inline Csc10Regs encodeCsc10Regs(const Video &v) {
    Csc10Regs r{};
    if (!v.enabled()) return r;
    r.opMode = 3u; // CSC_EN | SRC_DATA_FORMAT_YUV
    const int16_t *c = csc10Matrix(v);
    for (unsigned j = 0; j < 9u; j += 2u) {
        uint32_t w = uint32_t(c[j]) & 0x1fffu;
        if (j + 1u < 9u) w |= (uint32_t(c[j + 1u]) & 0x1fffu) << 16;
        r.coeff[j / 2u] = w;
    }
    for (unsigned j = 0; j < 3u; ++j) {
        r.preClamp[j]  = v.full ? 1023u : ((64u << 16) | (j ? 960u : 940u));
        r.postClamp[j] = 1023u;
        r.preBias[j]   = j ? 0xfe00u : (v.full ? 0u : 0xffc0u);
        r.postBias[j]  = 0u;
    }
    return r;
}

// ---------------------------------------------------------------------------
// QSEED4 v3.2 (0x3002) scaling configuration
// ---------------------------------------------------------------------------
struct Qseed4Config {
    bool enabled;
    uint32_t opMode;
    uint32_t phaseStepX; // Q11.21 fixed point (unit = 1 << 21)
    uint32_t phaseStepY;
    uint32_t initPhaseX;
    uint32_t initPhaseY;
    uint32_t preloadX;
    uint32_t preloadY;
};

inline bool computeQseed4Config(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
                                bool yuv420, Qseed4Config &out) {
    out = {};
    if (!sw || !sh || !dw || !dh) return false;
    // DPU 9.0 QSEED4 v3.2 supports up to 4x upscale / 4x downscale per axis.
    if (dw > sw * 4u || sw > dw * 4u || dh > sh * 4u || sh > dh * 4u) return false;
    const bool scaleX = (sw != dw);
    const bool scaleY = (sh != dh);
    if (!scaleX && !scaleY && !yuv420) return true;

    constexpr uint64_t kUnit = 1ull << 21;
    out.enabled    = true;
    out.phaseStepX = uint32_t((uint64_t(sw) * kUnit) / dw);
    out.phaseStepY = uint32_t((uint64_t(sh) * kUnit) / dh);
    out.initPhaseX = 0u;
    out.initPhaseY = 0u;
    out.preloadX   = scaleX ? 0x1bu : 0x1fu;
    out.preloadY   = scaleY ? 0x1bu : 0x1fu;
    // Bit 0: QSEED4_EN; Bit 1: DIR_EN; Bit 8/9: bilinear/CAF filter selection.
    out.opMode     = 1u | ((scaleX || scaleY) ? (1u << 1) : 0u) | (yuv420 ? (1u << 8) : 0u);
    return true;
}

// Two-VIG variant: both pipes share one scanout-wide phase step and the right
// pipe carries the fractional phase at the panel centre. This mirrors
// NativeDpuGeometry.h for the host-model tests instead of restarting at phase 0.
inline bool computeQseed4ConfigWithPhase(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
                                         uint32_t phaseStepX, uint32_t phaseStepY,
                                         uint32_t initPhaseX, uint32_t initPhaseY,
                                         bool yuv420, Qseed4Config &out) {
    out = {};
    if (!sw || !sh || !dw || !dh) return false;
    if (dw > sw * 4u || sw > dw * 4u || dh > sh * 4u || sh > dh * 4u) return false;
    const bool scaleX = (sw != dw);
    const bool scaleY = (sh != dh);
    if (!scaleX && !scaleY && !yuv420) return true;
    if (!phaseStepX || !phaseStepY || phaseStepX >= (1u << 24) || phaseStepY >= (1u << 24)) return false;
    if (initPhaseX >= (1u << 21) || initPhaseY >= (1u << 21)) return false;
    out.enabled    = true;
    out.phaseStepX = phaseStepX;
    out.phaseStepY = phaseStepY;
    out.initPhaseX = initPhaseX;
    out.initPhaseY = initPhaseY;
    out.preloadX   = scaleX ? 0x1bu : 0x1fu;
    out.preloadY   = scaleY ? 0x1bu : 0x1fu;
    out.opMode     = 1u | ((scaleX || scaleY) ? (1u << 1) : 0u) | (yuv420 ? (1u << 8) : 0u);
    return true;
}

inline bool computeDualPipeQseed4Config(uint32_t srcW, uint32_t srcH, uint32_t panelW, uint32_t panelH,
                                        unsigned pipe, bool yuv420, Qseed4Config &out) {
    out = {};
    if (pipe > 1u || srcW < 2u || !srcH || panelW < 2u || !panelH || (panelW & 1u)) return false;
    if (srcW > 16384u || srcH > 16384u || panelW > 16384u || panelH > 16384u) return false;
    const uint32_t leftW = srcW / 2u;
    const uint32_t rightW = srcW - leftW;
    const uint32_t dstW = panelW / 2u;
    const uint32_t stepX = uint32_t((uint64_t(srcW) << 21) / panelW);
    const uint32_t stepY = uint32_t((uint64_t(srcH) << 21) / panelH);
    uint32_t initX = 0u;
    if (pipe == 1u) {
        const uint64_t half = uint64_t(dstW) * stepX;
        const uint64_t origin = uint64_t(leftW) << 21;
        if (half > origin) initX = uint32_t(half - origin);
    }
    return computeQseed4ConfigWithPhase(pipe == 0u ? leftW : rightW, srcH, dstW, panelH,
                                        stepX, stepY, initX, 0u, yuv420, out);
}

// ---------------------------------------------------------------------------
// UBWC 4.0 per-pipe programming & error counters
// ---------------------------------------------------------------------------
inline bool ubwcCovers(uint32_t bytes, uint32_t offset, uint32_t pitch, uint32_t flags,
                       uint64_t right, uint64_t bottom) {
    return bytes <= (64u << 20) && offset >= 4096u && offset < bytes && !(offset & 4095u) &&
           pitch && pitch <= 0xffffu && !(pitch & 255u) && flags && flags <= 0xffffu && !(flags & 63u) &&
           right && bottom && right <= pitch / 4u && bottom <= (bytes - offset) / pitch &&
           (right + 15u) / 16u <= flags && (bottom + 3u) / 4u <= offset / flags;
}

struct UbwcPipeRegs {
    uint32_t src0Addr;
    uint32_t src2Addr;
    uint32_t ystride0;
    uint32_t ystride1;
    uint32_t srcOpModeBit;
    uint32_t ubwcStaticCtrl;
    uint32_t fetchConfig;
};

inline UbwcPipeRegs encodeUbwcPipeRegs(uint32_t iova, const UbwcSurface &surf, const UbwcConfig &cfg) {
    UbwcPipeRegs r{};
    if (!surf.active) return r;
    r.src0Addr       = iova + surf.pixelOffset;
    r.src2Addr       = iova; // metadata tile flags at offset 0
    r.ystride0       = surf.pixelPitch;
    r.ystride1       = surf.flagPitch;
    r.srcOpModeBit   = 1u << 0; // UBWC_DEC_EN
    r.ubwcStaticCtrl = encodeMdssUbwcStatic(cfg);
    r.fetchConfig    = (cfg.minAccLength == 64u ? 2u : 1u) | (1u << 7);
    return r;
}

struct UbwcErrorCounters {
    uint32_t pipeErrors[kPipeCount];
    uint32_t totalEvents;
    uint32_t lastMask;

    void reset() {
        for (auto &c : pipeErrors) c = 0u;
        totalEvents = 0u;
        lastMask = 0u;
    }
    bool observe(unsigned pipe, uint32_t statusReg) {
        if (pipe >= kPipeCount || !statusReg) return false;
        ++pipeErrors[pipe];
        ++totalEvents;
        lastMask = statusReg;
        return true;
    }
};

// ---------------------------------------------------------------------------
// Dynamic SSPP/LM Resource Allocator & SmartDMA v2.5 Multi-Rect Planner
// ---------------------------------------------------------------------------
namespace rm {

enum MrMode : uint8_t { kSolo = 0, kParallel = 1, kTimeMx = 2 };

inline bool isVig(unsigned p)   { return p < kVigCount; }
inline bool isDma45(unsigned p) { return p == 8u || p == 9u; }

inline uint32_t ctlFlushBit(unsigned p) {
    static constexpr uint8_t kBits[kPipeCount] = {0, 1, 2, 18, 11, 12, 24, 25, 13, 14};
    return p < kPipeCount ? (1u << kBits[p]) : 0u;
}

inline uint32_t fetchActiveBit(unsigned p) {
    return p < kVigCount ? (1u << (16u + p)) : (p < kPipeCount ? (1u << (p - kVigCount)) : 0u);
}

inline void encodeStage(unsigned p, unsigned rect, unsigned stage, uint32_t ext[5]) {
    if (p >= kPipeCount || rect > 1u || stage == 0u || stage > 12u) return;
    struct Map { uint8_t reg, start, bits; uint32_t secMask; };
    static constexpr Map kTbl[kPipeCount][2] = {
        {{0,  0, 3, 1u <<  0}, {3,  0, 4, 0u}}, // VIG0
        {{0,  3, 3, 1u <<  2}, {3,  4, 4, 0u}}, // VIG1
        {{0,  6, 3, 1u <<  4}, {3,  8, 4, 0u}}, // VIG2
        {{0, 26, 3, 1u <<  6}, {3, 12, 4, 0u}}, // VIG3
        {{0, 18, 3, 1u << 16}, {2,  8, 4, 0u}}, // DMA0
        {{0, 21, 3, 1u << 18}, {2, 12, 4, 0u}}, // DMA1
        {{2,  0, 4, 0u},       {2, 16, 4, 0u}}, // DMA2
        {{2,  4, 4, 0u},       {2, 20, 4, 0u}}, // DMA3
        {{4,  0, 4, 0u},       {4,  8, 4, 0u}}, // DMA4
        {{4,  4, 4, 0u},       {4, 12, 4, 0u}}, // DMA5
    };
    const Map &m = kTbl[p][rect];
    const uint32_t mask = (1u << m.bits) - 1u;
    ext[m.reg] &= ~(mask << m.start);
    ext[m.reg] |= (stage & mask) << m.start;
    if (m.secMask) {
        if (stage & (1u << m.bits)) ext[1] |= m.secMask;
        else ext[1] &= ~m.secMask;
    }
}

struct Assign {
    uint8_t pipe;
    uint8_t rect;
    uint8_t layer;
    uint8_t slice;
    uint8_t stage;
    uint8_t mrMode;
    uint16_t ox0, ox1;
    uint16_t oy0, oy1;
};

struct Plan {
    Assign items[kMaxAssign];
    uint8_t count;
    uint32_t activeMask;
    uint32_t pipeMask;
    uint32_t mrPipeMask;
    uint8_t mrMode[kPipeCount];
    bool borrowed;
    bool usesDma45;
    bool usesMr;
};

struct LayerCaps {
    bool mrEligible; // linear, unscaled, non-YUV, single-plane RGB, no FP16
};

inline bool canShareMr(const Assign &a, const Assign &b, MrMode &outMode) {
    if (a.slice != b.slice) return false;
    // Vertically disjoint with >= 2 line guard band -> TIME_MX (shares line buffer).
    if (a.oy1 + 2u <= b.oy0 || b.oy1 + 2u <= a.oy0) {
        outMode = kTimeMx;
        return true;
    }
    // Horizontally disjoint within pipe linewidth -> PARALLEL.
    const unsigned wa = a.ox1 - a.ox0, wb = b.ox1 - b.ox0;
    if ((a.ox1 <= b.ox0 || b.ox1 <= a.ox0) && wa + wb <= kMaxSsppLineWidth) {
        outMode = kParallel;
        return true;
    }
    return false;
}

inline bool allocate(const PanelTopology &topo, const bool *active, const Geometry *geom,
                     const Video *video, const LayerCaps *caps,
                     bool allowDma45, bool allowMr, Plan &out) {
    out = {};
    if (!topo.valid()) return false;
    const uint32_t sliceW = topo.sliceWidth();
    const bool underlay = !active[0] && active[1] && active[2] && !video[1].enabled() && video[2].enabled();
    unsigned order[kMaxLayers]{}, nOrd = 0u;
    for (unsigned k = 0; k < kMaxLayers; ++k) {
        const unsigned l = underlay && (k == 1u || k == 2u) ? (3u - k) : k;
        if (!active[l]) continue;
        const auto &g = geom[l];
        if (!g.sw || !g.sh || g.sx > 16384u || g.sw > 16384u - g.sx ||
            g.sy > 16384u || g.sh > 16384u - g.sy || !g.dw || !g.dh ||
            g.dx >= topo.width || g.dw > topo.width - g.dx ||
            g.dy >= topo.height || g.dh > topo.height - g.dy ||
            g.dw > g.sw * 4u || g.sw > g.dw * 4u || g.dh > g.sh * 4u || g.sh > g.dh * 4u)
            return false;
        out.activeMask |= (1u << l);
        order[nOrd++] = l;
    }
    if (!nOrd) return true;

    struct Req {
        uint8_t layer, slice, stage;
        bool needVig, mrOk;
        uint16_t ox0, ox1, oy0, oy1;
        int8_t pipe;
        uint8_t rect;
    };
    Req reqs[kMaxAssign]{};
    unsigned nReq = 0u;
    for (unsigned oi = 0; oi < nOrd; ++oi) {
        const unsigned l = order[oi];
        const auto &g = geom[l];
        const bool needVig = video[l].enabled() || g.scaled();
        const bool mrOk = allowMr && !needVig && caps && caps[l].mrEligible;
        const unsigned s0 = g.dx / sliceW, s1 = (g.dx + g.dw - 1u) / sliceW;
        for (unsigned s = s0; s <= s1; ++s) {
            if (nReq >= kMaxAssign) return false;
            const uint32_t lx0 = s * sliceW, lx1 = lx0 + sliceW;
            const uint16_t ox0 = static_cast<uint16_t>(g.dx > lx0 ? g.dx : lx0);
            const uint16_t ox1 = static_cast<uint16_t>((g.dx + g.dw) < lx1 ? (g.dx + g.dw) : lx1);
            reqs[nReq++] = {uint8_t(l), uint8_t(s), uint8_t(5u + oi), needVig, mrOk,
                            ox0, ox1, uint16_t(g.dy), uint16_t(g.dy + g.dh), -1, 0u};
        }
    }

    uint32_t used = 0u;
    // Pass 1: reserve VIG pipes for scaled or YUV layers.
    for (unsigned r = 0; r < nReq; ++r) {
        if (!reqs[r].needVig) continue;
        const unsigned s = reqs[r].slice;
        int pick = -1;
        if (s < kVigCount && !(used & (1u << s))) pick = int(s);
        else {
            for (unsigned p = 0; p < kVigCount; ++p) if (!(used & (1u << p))) { pick = int(p); break; }
        }
        if (pick < 0) return false;
        reqs[r].pipe = int8_t(pick);
        used |= (1u << pick);
        if (unsigned(pick) != s) out.borrowed = true;
    }

    // Pass 2: assign unscaled RGB to local VIG[s] or local DMA[s].
    uint8_t sliceAssigned = 0u;
    for (unsigned r = 0; r < nReq; ++r) {
        if (reqs[r].pipe >= 0) { sliceAssigned |= uint8_t(1u << reqs[r].slice); continue; }
        const unsigned s = reqs[r].slice;
        if (!(sliceAssigned & (1u << s)) && s < kVigCount && !(used & (1u << s))) {
            reqs[r].pipe = int8_t(s);
            used |= (1u << s);
            sliceAssigned |= uint8_t(1u << s);
        } else if (kVigCount + s < kPipeCount && !(used & (1u << (kVigCount + s)))) {
            reqs[r].pipe = int8_t(kVigCount + s);
            used |= (1u << (kVigCount + s));
            sliceAssigned |= uint8_t(1u << s);
        }
    }

    // Pass 3: borrow idle DMA0..3, optional DMA4..5, then idle VIG0..3.
    const unsigned maxDma = allowDma45 ? kPipeCount : (kVigCount + 4u);
    for (unsigned r = 0; r < nReq; ++r) {
        if (reqs[r].pipe >= 0) continue;
        int pick = -1;
        for (unsigned p = kVigCount; p < maxDma; ++p) if (!(used & (1u << p))) { pick = int(p); break; }
        if (pick < 0) {
            for (unsigned p = 0; p < kVigCount; ++p) if (!(used & (1u << p))) { pick = int(p); break; }
        }
        if (pick >= 0) {
            reqs[r].pipe = int8_t(pick);
            used |= (1u << pick);
            out.borrowed = true;
            if (isDma45(unsigned(pick))) out.usesDma45 = true;
        }
    }

    // Pass 4: fold remaining MR-eligible requests into REC1 (DMA0..5 before VIG0..3).
    static constexpr uint8_t kMrOrder[kPipeCount] = {4, 5, 6, 7, 8, 9, 0, 1, 2, 3};
    for (unsigned r = 0; r < nReq; ++r) {
        if (reqs[r].pipe >= 0) continue;
        if (!reqs[r].mrOk) return false;
        const Assign cand{0, 1, reqs[r].layer, reqs[r].slice, reqs[r].stage, kSolo,
                          reqs[r].ox0, reqs[r].ox1, reqs[r].oy0, reqs[r].oy1};
        bool placed = false;
        for (unsigned pi = 0; pi < kPipeCount && !placed; ++pi) {
            const unsigned p = kMrOrder[pi];
            if (!(used & (1u << p)) || (out.mrPipeMask & (1u << p))) continue;
            for (unsigned h = 0; h < nReq; ++h) {
                if (reqs[h].pipe != int8_t(p) || reqs[h].rect != 0u) continue;
                if (!reqs[h].mrOk) break;
                const Assign host{uint8_t(p), 0, reqs[h].layer, reqs[h].slice, reqs[h].stage, kSolo,
                                  reqs[h].ox0, reqs[h].ox1, reqs[h].oy0, reqs[h].oy1};
                MrMode mode = kSolo;
                if (canShareMr(host, cand, mode)) {
                    reqs[r].pipe = int8_t(p);
                    reqs[r].rect = 1u;
                    out.mrPipeMask |= (1u << p);
                    out.mrMode[p] = mode;
                    out.usesMr = true;
                    placed = true;
                }
                break;
            }
        }
        if (!placed) return false;
    }

    out.pipeMask = used;
    out.count = uint8_t(nReq);
    for (unsigned r = 0; r < nReq; ++r) {
        const uint8_t p = uint8_t(reqs[r].pipe);
        out.items[r] = {p, reqs[r].rect, reqs[r].layer, reqs[r].slice, reqs[r].stage,
                        (out.mrPipeMask & (1u << p)) ? out.mrMode[p] : uint8_t(kSolo),
                        reqs[r].ox0, reqs[r].ox1, reqs[r].oy0, reqs[r].oy1};
    }
    return true;
}

} // namespace rm
} // namespace sm8550_dpu9
