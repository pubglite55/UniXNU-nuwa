// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DPU 9.0 DSPP color processing (PCC v4.0 3x3 matrix, 257-entry GC gamma,
// IGC inverse gamma, PA/PP Bayer Dither) and LM border/dim color helpers.
#pragma once

#include <stdint.h>
#include "Sm8550Dpu9Catalog.h"

namespace sm8550_dpu9 {

// IOMFBGammaTable layout: 257 endpoints per R, G, B channel.
struct Gamma {
    uint32_t rgb[3][257];
};
static_assert(sizeof(Gamma) == 0xc0c, "IOMFBGammaTable wire size");

struct Matrix {
    int64_t q[9];
};
static_assert(sizeof(Matrix) == 72, "3x3 Q32.32 color matrix");

struct SwapMatrix {
    int64_t pre[3];
    Matrix transform;
    int64_t post[3];
};
static_assert(sizeof(SwapMatrix) == 120, "SwapMatrix wire size");

// Full affine transform y = m * x + offset (Q32.32 normalized [0, 1]).
struct AffineMatrix {
    Matrix m;
    int64_t offset[3];
};

constexpr int64_t kQ32One = 1LL << 32;
constexpr Matrix kUnityMatrix = {{kQ32One, 0, 0, 0, kQ32One, 0, 0, 0, kQ32One}};
constexpr AffineMatrix kUnityAffine = {kUnityMatrix, {0, 0, 0}};
constexpr unsigned kGammaOne = 65536u;

// Standard 4x4 Bayer ordered dithering matrix (16 x 4-bit entries).
constexpr uint8_t kBayer4x4[16] = {
    0,  8,  2, 10,
    12, 4, 14,  6,
    3, 11,  1,  9,
    15, 7, 13,  5,
};

// ---------------------------------------------------------------------------
// GC (257-entry gamma -> 512-pair / 1024-sample G/B/R FIFO)
// ---------------------------------------------------------------------------
inline void linearGamma(Gamma &g) {
    for (auto &color : g.rgb)
        for (unsigned i = 0; i <= 256u; ++i) color[i] = i * (kGammaOne / 256u);
}

inline bool validGamma(const Gamma &g, bool &linear) {
    linear = true;
    for (const auto &color : g.rgb) {
        for (unsigned i = 0; i <= 256u; ++i) {
            if (color[i] > kGammaOne) return false;
            const unsigned nominal = i * (kGammaOne / 256u);
            if (color[i] != nominal && color[i] + 1u != nominal) linear = false;
        }
    }
    return true;
}

inline uint32_t sampleGamma10(const uint32_t *src, unsigned i) {
    const unsigned n = i * 256u, j = n / 1023u, f = n % 1023u;
    uint32_t value = src[j] * (1023u - f);
    if (f) value += src[j + 1u] * f;
    return (value + kGammaOne / 2u) / kGammaOne;
}

inline uint32_t gcPair(const Gamma &g, unsigned channel, unsigned pair) {
    // Qualcomm GC stores channels in G, B, R order, two 10-bit samples per FIFO word.
    const uint32_t *src = g.rgb[(channel + 1u) % 3u];
    return sampleGamma10(src, pair * 2u) | (sampleGamma10(src, pair * 2u + 1u) << 16);
}

// ---------------------------------------------------------------------------
// IGC (DSPP +0x1260 inverse gamma LUT packing)
// ---------------------------------------------------------------------------
constexpr uint32_t kIgcEntriesPerChannel = 257u;
constexpr uint32_t kIgcOpModeEnableBit   = 1u << 8;

inline uint32_t igcSample12(const uint32_t *src, unsigned i) {
    if (i > 256u) i = 256u;
    // Scale [0..65536] to 12-bit [0..4095].
    const uint32_t v = (src[i] * 4095u + kGammaOne / 2u) / kGammaOne;
    return v > 4095u ? 4095u : v;
}

inline uint32_t igcPair(const Gamma &g, unsigned channel, unsigned pair) {
    const unsigned i0 = pair * 2u;
    const unsigned i1 = (i0 + 1u <= 256u) ? (i0 + 1u) : 256u;
    const uint32_t *src = g.rgb[channel % 3u];
    return igcSample12(src, i0) | (igcSample12(src, i1) << 16);
}

// ---------------------------------------------------------------------------
// PCC v4.0 (DSPP +0x1700, signed S3.15 3x3 matrix + constant offset)
// ---------------------------------------------------------------------------
inline bool validCoeff(int64_t x) {
    return x >= -4 * kQ32One && x <= 4 * kQ32One - (1 << 17);
}

inline bool validMatrix(const Matrix &m) {
    for (int64_t x : m.q) if (!validCoeff(x)) return false;
    return true;
}

inline bool validAffine(const AffineMatrix &a) {
    if (!validMatrix(a.m)) return false;
    for (int64_t c : a.offset) if (!validCoeff(c)) return false;
    return true;
}

inline bool isUnityAffine(const AffineMatrix &a) {
    for (unsigned i = 0; i < 9u; ++i) if (a.m.q[i] != kUnityMatrix.q[i]) return false;
    for (unsigned i = 0; i < 3u; ++i) if (a.offset[i] != 0) return false;
    return true;
}

inline uint32_t pccCoeff(int64_t x) {
    return uint32_t((x + (1 << 16) - (x < 0)) >> 17) & 0x3ffffu;
}

inline bool combine(const Matrix &a, const Matrix &b, Matrix &out) {
    if (!validMatrix(a) || !validMatrix(b)) return false;
    for (unsigned i = 0; i < 3u; ++i) {
        for (unsigned j = 0; j < 3u; ++j) {
            int64_t acc = 0;
            for (unsigned k = 0; k < 3u; ++k)
                acc += ((a.q[3u * i + k] + 16) >> 5) * ((b.q[3u * k + j] + 16) >> 5);
            out.q[3u * i + j] = (acc + (1 << 21)) >> 22;
        }
    }
    return validMatrix(out);
}

inline bool swapToAffine(const SwapMatrix &s, AffineMatrix &out) {
    if (!validMatrix(s.transform)) return false;
    for (unsigned i = 0; i < 3u; ++i)
        if (!validCoeff(s.pre[i]) || !validCoeff(s.post[i])) return false;
    out.m = s.transform;
    for (unsigned i = 0; i < 3u; ++i) {
        int64_t acc = 0;
        for (unsigned k = 0; k < 3u; ++k)
            acc += ((s.transform.q[3u * i + k] + 16) >> 5) * ((s.pre[k] + 16) >> 5);
        out.offset[i] = ((acc + (1 << 21)) >> 22) + s.post[i];
    }
    return validAffine(out);
}

inline bool combineAffine(const AffineMatrix &a, const AffineMatrix &b, AffineMatrix &out) {
    if (!combine(a.m, b.m, out.m)) return false;
    for (unsigned i = 0; i < 3u; ++i) {
        if (!validCoeff(a.offset[i]) || !validCoeff(b.offset[i])) return false;
        int64_t acc = 0;
        for (unsigned k = 0; k < 3u; ++k)
            acc += ((a.m.q[3u * i + k] + 16) >> 5) * ((b.offset[k] + 16) >> 5);
        out.offset[i] = ((acc + (1 << 21)) >> 22) + a.offset[i];
    }
    return validAffine(out);
}

struct PccRegs {
    uint32_t opMode;
    uint32_t words[33]; // 11 terms x 3 channels (term 0 = c, terms 1..3 = R/G/B linear, 4..10 = 0)
};

inline bool encodePccRegs(const AffineMatrix &a, PccRegs &out) {
    out = {};
    if (!validAffine(a)) return false;
    if (isUnityAffine(a)) { out.opMode = 0u; return true; }
    out.opMode = 1u;
    for (unsigned c = 0; c < 3u; ++c) {
        out.words[0u * 3u + c] = pccCoeff(a.offset[c]);
        for (unsigned col = 0; col < 3u; ++col)
            out.words[(1u + col) * 3u + c] = pccCoeff(a.m.q[3u * c + col]);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Dither (DSPP PA_DITHER +0x82c & PP_DITHER +0xe0)
// ---------------------------------------------------------------------------
struct DitherRegs {
    uint32_t paOpMode;
    uint32_t ppDepth;
    uint32_t ppOpMode;
    uint32_t rows[4];
};

inline bool encodeDither(uint32_t mode, DitherRegs &out) {
    out = {};
    if (mode > 3u) return false;
    if (mode == 0u) return true;
    for (unsigned r = 0; r < 4u; ++r) {
        out.rows[r] = (uint32_t(kBayer4x4[r * 4u + 0u]) << 0) |
                      (uint32_t(kBayer4x4[r * 4u + 1u]) << 4) |
                      (uint32_t(kBayer4x4[r * 4u + 2u]) << 8) |
                      (uint32_t(kBayer4x4[r * 4u + 3u]) << 12);
    }
    const uint32_t ddStrength = (mode == 2u) ? (2u << 4) : 0u;
    out.paOpMode = 1u | 2u | ddStrength;
    out.ppDepth  = 0xffu | (mode == 2u ? (1u << 8) : 0u);
    out.ppOpMode = (mode == 3u) ? 0x11u : 1u;
    return true;
}

// ---------------------------------------------------------------------------
// LM border & dim fill color packing (12-bit GBR+A)
// ---------------------------------------------------------------------------
inline void packBorderColor(uint32_t argb, uint32_t &c0, uint32_t &c1) {
    if ((argb & 0x00ffffffu) == 0u) { c0 = 0u; c1 = 0u; return; }
    auto e12 = [](uint32_t c) -> uint32_t { return ((c & 0xffu) << 4) | ((c & 0xffu) >> 4); };
    const uint32_t a = e12(argb >> 24), r = e12(argb >> 16), g = e12(argb >> 8), b = e12(argb);
    c0 = g | (b << 16);
    c1 = r | (a << 16);
}

inline void packDimColor(uint32_t argb, uint32_t &c0, uint32_t &c1, uint32_t &alpha) {
    alpha = (argb >> 24) & 0xffu;
    auto e12 = [](uint32_t c) -> uint32_t { return ((c & 0xffu) << 4) | ((c & 0xffu) >> 4); };
    const uint32_t r = e12(argb >> 16), g = e12(argb >> 8), b = e12(argb);
    c0 = g | (b << 16);
    c1 = r | ((alpha << 4) << 16);
}

} // namespace sm8550_dpu9
