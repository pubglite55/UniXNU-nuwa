/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host unit test for camera/NuwaCameraFormats.h against 22G100 D64AP
 * CMCapture!csu_resolveFormatIndexForNamedStreamFormat resolution rules.
 *
 * Verifies that every Back (12) and Front (14) FigCaptureStreamFormat,
 * every sanitized companion format (7 Back FullBinSIFRCompanionFormat,
 * 2 Front NonSIFRCompanionFormat), every AVCaptureDeviceFormat (24 Back,
 * 23 Front), and every AVCaptureSessionPreset (13 Back, 12 Front) resolves
 * cleanly so AVFCapture never returns nil from
 * -[AVCaptureFigVideoDevice deviceFormatForSessionPreset:sourceVideoFormat:]. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "NuwaCameraFormats.h"

typedef struct {
    const char *name;
    int32_t sensorW;
    int32_t sensorH;
    uint8_t binned;
    uint8_t quadraBin;
    uint8_t hdr;
    uint8_t fes;
    int32_t fesW;
    int32_t fesH;
    int32_t maxFps;     /* 0 if omitted in plist */
    uint8_t sifr;
    uint8_t sifrBin;    /* 0 if omitted in plist -> defaults to (binned ? 2 : 1) */
    uint8_t afSystem;   /* 0 if omitted in plist -> matches default 2 when HAL afSystem != 0 */
    uint8_t mfs;
    uint8_t hasFullBinSifr;
    uint8_t hasNonSifr;
} D64StreamFormatSpec;

typedef struct {
    const char *deviceFormat;
    const char *streamFormat;
} D64DeviceFormatMap;

typedef struct {
    const char *preset;
    const char *deviceFormat;
} D64PresetMap;

static int g_checks = 0;

#define CHECK(cond) do { \
    assert(cond); \
    g_checks++; \
} while (0)

/* Exact replica of 22G100 CMCapture!csu_resolveFormatIndexForNamedStreamFormat (0x1a63c8b80). */
static int csu_resolve_format_index(const NuwaStreamFormatSpec *table,
                                    size_t count,
                                    const D64StreamFormatSpec *q) {
    const uint8_t wantSifrBin = (q->sifrBin > 0u) ? q->sifrBin : (q->binned ? 2u : 1u);

    for (size_t i = 0; i < count; ++i) {
        const NuwaStreamFormatSpec *h = &table[i];
        const bool halHasFes = (h->fesW > 0 && h->fesH > 0);

        if (h->sensorW != q->sensorW || h->sensorH != q->sensorH) continue;
        if ((h->binned != 0u) != (q->binned != 0u)) continue;
        if (0u != q->quadraBin) continue;
        if (false != (q->hdr != 0u)) continue;

        if (q->fes) {
            if (!halHasFes || h->fesW != q->fesW || h->fesH != q->fesH) continue;
        } else {
            if (halHasFes) continue;
        }

        if (q->maxFps > 0 && h->maxFps != q->maxFps) continue;

        /* AutoFocusSystem: CMCapture defaults omitted plist value (0) to 2 when HAL > 0. */
        const uint8_t expectedAf = (q->afSystem != 0u) ? q->afSystem : ((h->afSystem != 0u) ? 2u : 0u);
        if (h->afSystem != expectedAf) continue;

        if ((h->sifr != 0u) != (q->sifr != 0u)) continue;
        if (q->sifr) {
            const uint8_t halSifrBin = (h->sifrBin > 1u) ? h->sifrBin : 1u;
            if (halSifrBin != wantSifrBin) continue;
        }
        if (false != (q->mfs != 0u)) continue;

        return (int)i;
    }
    return -1;
}

static const D64StreamFormatSpec kD64BackStreamFormats[] = {
    /* name                         sw    sh   bin q  hdr fes fw    fh   fps sifr sb af mfs fullBin nonSifr */
    { "Photo",                      4224, 3024, 0, 0, 0,  0,    0,    0,  60, 1,  0, 2, 0,  1,      0 },
    { "Video-120",                  4224, 2384, 0, 0, 0,  1, 2112, 1188, 120, 0,  0, 2, 0,  0,      0 },
    { "Video-30",                   4224, 2384, 0, 0, 0,  0,    0,    0,  30, 1,  0, 2, 0,  1,      0 },
    { "Video-4by3-Low-Resolution",  4224, 3024, 0, 0, 0,  1, 1440, 1080,  60, 1,  0, 2, 0,  1,      0 },
    { "Video-4by3-Medium-Resolution",4224,3024, 0, 0, 0,  1, 2464, 1764,  60, 1,  0, 2, 0,  1,      0 },
    { "Video-60",                   4224, 2384, 0, 0, 0,  0,    0,    0,  60, 1,  0, 2, 0,  1,      0 },
    { "Video-Binned-240",           2112, 1188, 1, 0, 0,  0,    0,    0, 240, 0,  0, 2, 0,  0,      0 },
    { "Video-Binned-60",            2112, 1512, 1, 0, 0,  0,    0,    0,   0, 0,  0, 2, 0,  0,      0 },
    { "Video-Binned-FES-240",       2112, 1188, 1, 0, 0,  1, 1536,  864, 240, 0,  0, 2, 0,  0,      0 },
    { "Video-Binned-FES-60",        2112, 1512, 1, 0, 0,  1, 1440, 1080,  60, 0,  0, 2, 0,  0,      0 },
    { "Video-FES-60",               4224, 2384, 0, 0, 0,  1, 2464, 1386,  60, 1,  0, 2, 0,  1,      0 },
    { "Video-FullSensor-FES-30",    4224, 3024, 0, 0, 0,  1, 2464, 1764,  30, 1,  0, 2, 0,  1,      0 },
};

static const D64DeviceFormatMap kD64BackDeviceFormats[] = {
    { "1024x768",         "Video-4by3-Low-Resolution" },
    { "1080p120",         "Video-120" },
    { "1080p240",         "Video-Binned-240" },
    { "1080p30",          "Video-FullSensor-FES-30" },
    { "1080p60",          "Video-FES-60" },
    { "1080p60-Binned",   "Video-Binned-240" },
    { "12MP",             "Photo" },
    { "1440x1080-Binned", "Video-Binned-FES-60" },
    { "1920x1440",        "Video-4by3-Medium-Resolution" },
    { "1920x1440-Binned", "Video-Binned-60" },
    { "192x144",          "Video-4by3-Low-Resolution" },
    { "352x288",          "Video-4by3-Low-Resolution" },
    { "480x360",          "Video-4by3-Low-Resolution" },
    { "540p60",           "Video-FES-60" },
    { "5MP",              "Photo" },
    { "640x480",          "Video-4by3-Low-Resolution" },
    { "640x480-Binned",   "Video-Binned-FES-60" },
    { "720p240",          "Video-Binned-FES-240" },
    { "720p30",           "Video-FullSensor-FES-30" },
    { "720p60",           "Video-FES-60" },
    { "720p60-Binned",    "Video-Binned-FES-240" },
    { "8MP",              "Photo" },
    { "UHD30",            "Video-30" },
    { "UHD60",            "Video-60" },
};

static const D64PresetMap kD64BackPresets[] = {
    { "AVCaptureSessionPreset1280x720",       "720p30" },
    { "AVCaptureSessionPreset1920x1080",      "1080p30" },
    { "AVCaptureSessionPreset352x288",        "352x288" },
    { "AVCaptureSessionPreset3840x2160",      "UHD30" },
    { "AVCaptureSessionPreset640x480",        "640x480" },
    { "AVCaptureSessionPresetHigh",           "1080p30" },
    { "AVCaptureSessionPresetHigh60",         "1080p60" },
    { "AVCaptureSessionPresetLow",            "192x144" },
    { "AVCaptureSessionPresetMedium",         "480x360" },
    { "AVCaptureSessionPresetPhoto",          "12MP" },
    { "AVCaptureSessionPresetPhoto2592x1936", "5MP" },
    { "AVCaptureSessionPresetiFrame1280x720", "720p30" },
    { "AVCaptureSessionPresetiFrame960x540",  "540p60" },
};

static const D64StreamFormatSpec kD64FrontStreamFormats[] = {
    /* name                         sw    sh   bin q  hdr fes fw    fh   fps sifr sb af mfs fullBin nonSifr */
    { "Photo",                      4032, 3024, 0, 0, 0,  0,    0,    0,   0, 1,  0, 0, 0,  0,      1 },
    { "Photo-3088x2316",            4032, 3024, 0, 0, 0,  0,    0,    0,   0, 1,  0, 0, 0,  0,      1 },
    { "Video-30",                   4032, 2272, 0, 0, 0,  0,    0,    0,  30, 1,  0, 0, 0,  0,      0 },
    { "Video-4by3-Binned-60",       2016, 1512, 1, 0, 0,  0,    0,    0,  60, 1,  0, 0, 0,  0,      0 },
    { "Video-4by3-Binned-FES-60",   2016, 1512, 1, 0, 0,  1, 1440, 1080,  60, 1,  0, 0, 0,  0,      0 },
    { "Video-4by3-Low-Resolution",  4032, 3024, 0, 0, 0,  1, 1136,  852,  60, 0,  0, 0, 0,  0,      0 },
    { "Video-4by3-Medium-Resolution",4032,3024, 0, 0, 0,  1, 2112, 1584,   0, 1,  0, 0, 0,  0,      0 },
    { "Video-60",                   4032, 2272, 0, 0, 0,  0,    0,    0,  60, 0,  0, 0, 0,  0,      0 },
    { "Video-Binned-120",           2016, 1136, 1, 0, 0,  0,    0,    0, 120, 0,  0, 0, 0,  0,      0 },
    { "Video-Binned-FES-120",       2016, 1136, 1, 0, 0,  1, 1536,  864, 120, 0,  0, 0, 0,  0,      0 },
    { "Video-Binned-FES-SIFR-60",   2016, 1136, 1, 0, 0,  1, 1536,  864,  60, 1,  0, 0, 0,  0,      0 },
    { "Video-Binned-SIFR-60",       2016, 1136, 1, 0, 0,  0,    0,    0,  60, 1,  0, 0, 0,  0,      0 },
    { "Video-FES-60",               4032, 2272, 0, 0, 0,  1, 2112, 1188,  60, 0,  0, 0, 0,  0,      0 },
    { "Video-FullSensor-FES-30",    4032, 3024, 0, 0, 0,  1, 2112, 1584,  30, 1,  0, 0, 0,  0,      0 },
};

static const D64DeviceFormatMap kD64FrontDeviceFormats[] = {
    { "1024x768",         "Video-4by3-Low-Resolution" },
    { "1080p120-Binned",  "Video-Binned-120" },
    { "1080p30",          "Video-FullSensor-FES-30" },
    { "1080p60",          "Video-FES-60" },
    { "1080p60-Binned",   "Video-Binned-SIFR-60" },
    { "12MP",             "Photo" },
    { "1440x1080-Binned", "Video-4by3-Binned-FES-60" },
    { "1920x1440",        "Video-4by3-Medium-Resolution" },
    { "1920x1440-Binned", "Video-4by3-Binned-60" },
    { "192x144",          "Video-4by3-Low-Resolution" },
    { "352x288",          "Video-4by3-Low-Resolution" },
    { "480x360",          "Video-4by3-Low-Resolution" },
    { "540p30",           "Video-FullSensor-FES-30" },
    { "640x480",          "Video-4by3-Low-Resolution" },
    { "640x480-Binned",   "Video-4by3-Binned-FES-60" },
    { "720p120-Binned",   "Video-Binned-FES-120" },
    { "720p30",           "Video-FullSensor-FES-30" },
    { "720p60",           "Video-FES-60" },
    { "720p60-Binned",    "Video-Binned-FES-SIFR-60" },
    { "7MP",              "Photo-3088x2316" },
    { "7MP-10Bit",        "Photo-3088x2316" },
    { "UHD30",            "Video-30" },
    { "UHD60",            "Video-60" },
};

static const D64PresetMap kD64FrontPresets[] = {
    { "AVCaptureSessionPreset1280x720",       "720p30" },
    { "AVCaptureSessionPreset1920x1080",      "1080p30" },
    { "AVCaptureSessionPreset352x288",        "352x288" },
    { "AVCaptureSessionPreset3840x2160",      "UHD30" },
    { "AVCaptureSessionPreset640x480",        "640x480" },
    { "AVCaptureSessionPresetHigh",           "1080p30" },
    { "AVCaptureSessionPresetHigh60",         "1080p60" },
    { "AVCaptureSessionPresetLow",            "192x144" },
    { "AVCaptureSessionPresetMedium",         "480x360" },
    { "AVCaptureSessionPresetPhoto",          "12MP" },
    { "AVCaptureSessionPresetiFrame1280x720", "720p30" },
    { "AVCaptureSessionPresetiFrame960x540",  "540p30" },
};

static const D64StreamFormatSpec *find_stream_spec(const D64StreamFormatSpec *specs,
                                                   size_t count,
                                                   const char *name) {
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(specs[i].name, name) == 0) return &specs[i];
    }
    return NULL;
}

static const char *find_stream_for_device_format(const D64DeviceFormatMap *maps,
                                                 size_t count,
                                                 const char *deviceFormat) {
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(maps[i].deviceFormat, deviceFormat) == 0) return maps[i].streamFormat;
    }
    return NULL;
}

static void verify_camera_side(const char *side,
                               const NuwaStreamFormatSpec *halTable,
                               size_t halCount,
                               size_t primaryCount,
                               const D64StreamFormatSpec *streamSpecs,
                               size_t streamCount,
                               const D64DeviceFormatMap *devFormats,
                               size_t devFormatCount,
                               const D64PresetMap *presets,
                               size_t presetCount) {
    (void)side;
    /* Keep well below index 0x1c (28), where CMCapture has a platform quirk skipping
     * Video-4by3-Medium-Resolution at format index 28. */
    CHECK(halCount < 28u);
    CHECK(halCount >= primaryCount);

    for (size_t i = 0; i < streamCount; ++i) {
        const D64StreamFormatSpec *q = &streamSpecs[i];
        int idx = csu_resolve_format_index(halTable, halCount, q);
        CHECK(idx >= 0);
        CHECK((size_t)idx < primaryCount);

        if (q->hasFullBinSifr) {
            D64StreamFormatSpec comp = *q;
            comp.sifrBin = 2u;
            int cidx = csu_resolve_format_index(halTable, halCount, &comp);
            CHECK(cidx >= 0);
            CHECK((size_t)cidx >= primaryCount);
            CHECK(cidx != idx);
        }
        if (q->hasNonSifr) {
            D64StreamFormatSpec comp = *q;
            comp.sifr = 0u;
            comp.sifrBin = 0u;
            int cidx = csu_resolve_format_index(halTable, halCount, &comp);
            CHECK(cidx >= 0);
            CHECK((size_t)cidx >= primaryCount);
            CHECK(cidx != idx);
        }
    }

    for (size_t i = 0; i < devFormatCount; ++i) {
        const D64StreamFormatSpec *q = find_stream_spec(streamSpecs, streamCount, devFormats[i].streamFormat);
        CHECK(q != NULL);
        int idx = csu_resolve_format_index(halTable, halCount, q);
        CHECK(idx >= 0);
    }

    for (size_t i = 0; i < presetCount; ++i) {
        const char *sf = find_stream_for_device_format(devFormats, devFormatCount, presets[i].deviceFormat);
        CHECK(sf != NULL);
        const D64StreamFormatSpec *q = find_stream_spec(streamSpecs, streamCount, sf);
        CHECK(q != NULL);
        int idx = csu_resolve_format_index(halTable, halCount, q);
        CHECK(idx >= 0);
    }
}

/* Regression test: reproduce the exact 4705a4c bug where unbinned SIFR video formats
 * advertised sifrBin=2 and failed to match Video-FullSensor-FES-30 / Video-30. */
static void test_sifr_binning_regression(void) {
    const NuwaStreamFormatSpec buggyTable[] = {
        { 4224, 3024, 2464, 1764, 30, 0, 1, 2, 2 }, /* buggy Video-FullSensor-FES-30 */
        { 4224, 2384,    0,    0, 30, 0, 1, 2, 2 }, /* buggy Video-30 */
    };
    const D64StreamFormatSpec *v1080 = find_stream_spec(
        kD64BackStreamFormats, sizeof(kD64BackStreamFormats) / sizeof(kD64BackStreamFormats[0]),
        "Video-FullSensor-FES-30");
    const D64StreamFormatSpec *v4k = find_stream_spec(
        kD64BackStreamFormats, sizeof(kD64BackStreamFormats) / sizeof(kD64BackStreamFormats[0]),
        "Video-30");
    CHECK(v1080 != NULL && v4k != NULL);
    CHECK(csu_resolve_format_index(buggyTable, 2u, v1080) == -1);
    CHECK(csu_resolve_format_index(buggyTable, 2u, v4k) == -1);

    /* Sanity-check every entry's invariants in the real tables. */
    for (size_t i = 0; i < NUWA_BACK_FORMAT_COUNT; ++i) {
        CHECK(kNuwaBackFormats[i].sensorW > 0 && kNuwaBackFormats[i].sensorH > 0);
        CHECK(kNuwaBackFormats[i].maxFps > 0);
        if (!kNuwaBackFormats[i].sifr) CHECK(kNuwaBackFormats[i].sifrBin == 0u);
    }
    for (size_t i = 0; i < NUWA_FRONT_FORMAT_COUNT; ++i) {
        CHECK(kNuwaFrontFormats[i].sensorW > 0 && kNuwaFrontFormats[i].sensorH > 0);
        CHECK(kNuwaFrontFormats[i].maxFps > 0);
        if (!kNuwaFrontFormats[i].sifr) CHECK(kNuwaFrontFormats[i].sifrBin == 0u);
    }
}

int main(void) {
    verify_camera_side(
        "Back",
        kNuwaBackFormats, NUWA_BACK_FORMAT_COUNT, NUWA_BACK_PRIMARY_FORMAT_COUNT,
        kD64BackStreamFormats, sizeof(kD64BackStreamFormats) / sizeof(kD64BackStreamFormats[0]),
        kD64BackDeviceFormats, sizeof(kD64BackDeviceFormats) / sizeof(kD64BackDeviceFormats[0]),
        kD64BackPresets, sizeof(kD64BackPresets) / sizeof(kD64BackPresets[0]));

    verify_camera_side(
        "Front",
        kNuwaFrontFormats, NUWA_FRONT_FORMAT_COUNT, NUWA_FRONT_PRIMARY_FORMAT_COUNT,
        kD64FrontStreamFormats, sizeof(kD64FrontStreamFormats) / sizeof(kD64FrontStreamFormats[0]),
        kD64FrontDeviceFormats, sizeof(kD64FrontDeviceFormats) / sizeof(kD64FrontDeviceFormats[0]),
        kD64FrontPresets, sizeof(kD64FrontPresets) / sizeof(kD64FrontPresets[0]));

    test_sifr_binning_regression();

    printf("nuwa_camera_formats_host: PASS (%d checks)\n", g_checks);
    return 0;
}
