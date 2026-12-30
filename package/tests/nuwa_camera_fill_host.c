/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host ASan+UBSan unit test for Nuwa Camera Phase 1 pixel fill helpers and CMBase/FigCapture vtable offsets. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "NuwaCameraFill.h"

typedef struct {
    uint64_t version;
    size_t derivedStorageSize;
    void *reserved;
    void (*invalidate)(void *);
    void (*finalize)(void *);
    void *(*copyDebugDescription)(void *);
    int32_t (*copyProperty)(void *, void *, void *, void *);
    int32_t (*setProperty)(void *, void *, void *);
} TestCMBaseClass;

typedef struct {
    uint64_t version;
    int32_t (*copySyncGroup)(void *, void *, void *);
    int32_t (*requestControl)(void *, void *, void *);
    int32_t (*relinquishControl)(void *, void *, void *);
} TestDeviceClass;

typedef struct {
    uint64_t version;
    const TestCMBaseClass *baseClass;
    const TestDeviceClass *device;
} TestDeviceVTable;

typedef struct {
    uint64_t version;
    int32_t (*start)(void *);
    int32_t (*stop)(void *);
    int32_t (*addAttachments)(void *, void *, void *);
    int32_t (*v3Noop)(void *);
} TestStreamClass;

typedef struct {
    uint64_t version;
    const TestCMBaseClass *baseClass;
    const TestStreamClass *stream;
} TestStreamVTable;

static void test_abi_offsets(void) {
    assert(offsetof(TestCMBaseClass, version) == 0x00);
    assert(offsetof(TestCMBaseClass, derivedStorageSize) == 0x08);
    assert(offsetof(TestCMBaseClass, invalidate) == 0x18);
    assert(offsetof(TestCMBaseClass, finalize) == 0x20);
    assert(offsetof(TestCMBaseClass, copyDebugDescription) == 0x28);
    assert(offsetof(TestCMBaseClass, copyProperty) == 0x30);
    assert(offsetof(TestCMBaseClass, setProperty) == 0x38);

    assert(offsetof(TestDeviceClass, version) == 0x00);
    assert(offsetof(TestDeviceClass, copySyncGroup) == 0x08);
    assert(offsetof(TestDeviceClass, requestControl) == 0x10);
    assert(offsetof(TestDeviceClass, relinquishControl) == 0x18);
    assert(offsetof(TestDeviceVTable, baseClass) == 0x08);
    assert(offsetof(TestDeviceVTable, device) == 0x10);

    assert(offsetof(TestStreamClass, version) == 0x00);
    assert(offsetof(TestStreamClass, start) == 0x08);
    assert(offsetof(TestStreamClass, stop) == 0x10);
    assert(offsetof(TestStreamClass, addAttachments) == 0x18);
    assert(offsetof(TestStreamClass, v3Noop) == 0x20);
    assert(offsetof(TestStreamVTable, baseClass) == 0x08);
    assert(offsetof(TestStreamVTable, stream) == 0x10);
}

static void test_nv12_fill(uint32_t pixfmt, int is_front, uint8_t expect_y,
                           uint8_t expect_cb, uint8_t expect_cr) {
    const uint32_t w = 64, h = 48;
    const size_t y_stride = 80;  /* padded > w */
    const size_t uv_stride = 80;
    uint8_t *y = calloc(h, y_stride);
    uint8_t *uv = calloc(h / 2, uv_stride);
    assert(y && uv);
    memset(y, 0x5A, h * y_stride);
    memset(uv, 0x5A, (h / 2) * uv_stride);

    nuwa_camera_fill_nv12(y, y_stride, uv, uv_stride, w, h, pixfmt, is_front);
    for (uint32_t r = 0; r < h; ++r) {
        for (uint32_t c = 0; c < w; ++c) {
            assert(y[r * y_stride + c] == expect_y);
        }
        for (uint32_t c = w; c < y_stride; ++c) {
            assert(y[r * y_stride + c] == 0x5A); /* padding untouched */
        }
    }
    for (uint32_t r = 0; r < h / 2; ++r) {
        for (uint32_t c = 0; c < w; c += 2) {
            assert(uv[r * uv_stride + c] == expect_cb);
            assert(uv[r * uv_stride + c + 1] == expect_cr);
        }
        for (uint32_t c = w; c < uv_stride; ++c) {
            assert(uv[r * uv_stride + c] == 0x5A);
        }
    }
    free(y);
    free(uv);
}

static void test_nv12_odd_width_and_small_stride(void) {
    const uint32_t w = 63, h = 47;
    const uint32_t uv_w = (w + 1u) & ~1u;
    const uint32_t uv_h = (h + 1u) / 2u;
    const size_t y_stride = 96, uv_stride = 96;
    uint8_t *y = calloc(h, y_stride);
    uint8_t *uv = calloc(uv_h, uv_stride);
    assert(y && uv);
    memset(y, 0x33, h * y_stride);
    memset(uv, 0x33, uv_h * uv_stride);
    nuwa_camera_fill_nv12(y, y_stride, uv, uv_stride, w, h, NUWA_PIXFMT_420F, 1);
    for (uint32_t r = 0; r < h; ++r) {
        for (uint32_t c = 0; c < w; ++c) assert(y[r * y_stride + c] == 255u);
        for (uint32_t c = w; c < y_stride; ++c) assert(y[r * y_stride + c] == 0x33);
    }
    for (uint32_t r = 0; r < uv_h; ++r) {
        for (uint32_t c = 0; c < uv_w; ++c) assert(uv[r * uv_stride + c] == 128u);
        for (uint32_t c = uv_w; c < uv_stride; ++c) assert(uv[r * uv_stride + c] == 0x33);
    }
    /* Too-small strides must leave memory untouched. */
    uint8_t guard[64];
    memset(guard, 0x77, sizeof guard);
    nuwa_camera_fill_nv12(guard, w - 1, guard, uv_w - 1, w, h, NUWA_PIXFMT_420F, 1);
    for (size_t i = 0; i < sizeof guard; ++i) assert(guard[i] == 0x77);
    free(y);
    free(uv);
}

static void test_bgra_fill(int is_front, uint32_t expect_px) {
    const uint32_t w = 32, h = 16;
    const size_t stride = 160; /* 40 px > 32 px */
    uint8_t *buf = calloc(h, stride);
    assert(buf);
    memset(buf, 0x33, h * stride);
    nuwa_camera_fill_bgra(buf, stride, w, h, is_front);
    for (uint32_t r = 0; r < h; ++r) {
        const uint32_t *row = (const uint32_t *)(buf + r * stride);
        for (uint32_t c = 0; c < w; ++c) {
            assert(row[c] == expect_px);
        }
        for (uint32_t c = w * 4; c < stride; ++c) {
            assert(buf[r * stride + c] == 0x33);
        }
    }
    uint8_t guard[32];
    memset(guard, 0x44, sizeof guard);
    nuwa_camera_fill_bgra(guard, 4, 4, 4, is_front);
    for (size_t i = 0; i < sizeof guard; ++i) assert(guard[i] == 0x44);
    free(buf);
}

static void test_nv12_10bit(uint32_t pixfmt, int is_front, uint16_t expect_y,
                            uint16_t expect_cb, uint16_t expect_cr) {
    const uint32_t w = 32, h = 24;
    const uint32_t uv_h = (pixfmt == NUWA_PIXFMT_X422) ? h : (h / 2);
    const size_t y_stride = 80;
    const size_t uv_stride = 80;
    uint8_t *y = calloc(h, y_stride);
    uint8_t *uv = calloc(uv_h, uv_stride);
    assert(y && uv);
    memset(y, 0x5A, h * y_stride);
    memset(uv, 0x5A, uv_h * uv_stride);

    assert(nuwa_camera_is_10bit_biplanar(pixfmt) == 1);
    nuwa_camera_fill_nv12_10bit(y, y_stride, uv, uv_stride, w, h, pixfmt, is_front);
    for (uint32_t r = 0; r < h; ++r) {
        const uint16_t *row = (const uint16_t *)(y + r * y_stride);
        for (uint32_t c = 0; c < w; ++c) assert(row[c] == expect_y);
        for (size_t b = (size_t)w * 2u; b < y_stride; ++b) {
            assert(y[r * y_stride + b] == 0x5A);
        }
    }
    for (uint32_t r = 0; r < uv_h; ++r) {
        const uint16_t *row = (const uint16_t *)(uv + r * uv_stride);
        for (uint32_t c = 0; c < w; c += 2) {
            assert(row[c] == expect_cb);
            assert(row[c + 1] == expect_cr);
        }
        for (size_t b = (size_t)w * 2u; b < uv_stride; ++b) {
            assert(uv[r * uv_stride + b] == 0x5A);
        }
    }
    free(y);
    free(uv);
}

int main(void) {
    test_abi_offsets();
    test_nv12_fill(NUWA_PIXFMT_420F, 1, 255u, 128u, 128u);
    test_nv12_fill(NUWA_PIXFMT_420F, 0, 90u, 220u, 90u);
    test_nv12_fill(NUWA_PIXFMT_420V, 1, 235u, 128u, 128u);
    test_nv12_fill(NUWA_PIXFMT_420V, 0, 92u, 220u, 90u);
    test_nv12_odd_width_and_small_stride();
    test_bgra_fill(1, 0xFFFFFFFFu);
    test_bgra_fill(0, 0xFF1E64E6u);
    test_nv12_10bit(NUWA_PIXFMT_X420, 1, 0xEB00u, 0x8000u, 0x8000u);
    test_nv12_10bit(NUWA_PIXFMT_X420, 0, 0x5C00u, 0xDC00u, 0x5A00u);
    test_nv12_10bit(NUWA_PIXFMT_XF20, 1, 0xFFC0u, 0x8000u, 0x8000u);
    test_nv12_10bit(NUWA_PIXFMT_XF20, 0, 0x5A00u, 0xDC00u, 0x5A00u);
    test_nv12_10bit(NUWA_PIXFMT_X422, 1, 0xEB00u, 0x8000u, 0x8000u);
    test_nv12_10bit(NUWA_PIXFMT_X422, 0, 0x5C00u, 0xDC00u, 0x5A00u);
    assert(nuwa_camera_is_10bit_biplanar(NUWA_PIXFMT_420F) == 0);
    assert(nuwa_camera_is_10bit_biplanar(NUWA_PIXFMT_BGRA) == 0);
    printf("PASS: nuwa_camera_fill_host\n");
    return 0;
}
