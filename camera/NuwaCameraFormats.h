// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Pure-C D64 (iPhone 14 Pro, iOS 18.6.2 22G100) FigCaptureStreamFormats tables
// for camera/NuwaIspCapture.m and package/tests/nuwa_camera_formats_host.c.
//
// Matching contract verified against 22G100 CMCapture!csu_resolveFormatIndexForNamedStreamFormat:
//   - When SIFREnabled is true, expected SIFRBinningFactor is plist["SIFRBinningFactor"]
//     if present, else (Binned ? 2 : 1). Unbinned SIFR stream formats therefore require
//     sifrBin = 1 (previously set to 2 on Back/Front video formats, which dropped 6/12
//     Back and 3/14 Front stream formats and all 11 Back video AVCaptureSessionPresets,
//     crashing Camera.app in Video mode with NSInvalidArgumentException "Unsupported format ((null))").
//   - Back formats carrying FullBinSIFRCompanionFormat:{} resolve a companion entry with
//     SIFRBinningFactor=2; Front Photo / Photo-3088x2316 carry NonSIFRCompanionFormat
//     with SIFREnabled=false. Appending those disjoint companion entries after the primary
//     formats keeps table length < 28 (below CMCapture's index 0x1c skip quirk) and never
//     shadows any primary format lookup.
#ifndef NUWA_CAMERA_FORMATS_H
#define NUWA_CAMERA_FORMATS_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t sensorW;
    int32_t sensorH;
    int32_t fesW;       /* 0 if FES=false */
    int32_t fesH;       /* 0 if FES=false */
    int32_t maxFps;     /* exact VideoMaxFrameRate matched by csu_resolveFormatIndexForNamedStreamFormat */
    uint8_t binned;
    uint8_t sifr;
    uint8_t sifrBin;    /* 1 (unbinned) or 2 (binned / FullBinSIFRCompanionFormat) when sifr=1 */
    uint8_t afSystem;   /* 2 = phase detection AF (matches both AutoFocusSystem=2 and omitted) */
} NuwaStreamFormatSpec;

#define NUWA_BACK_PRIMARY_FORMAT_COUNT  12u
#define NUWA_FRONT_PRIMARY_FORMAT_COUNT 14u

/* Exact D64 (iPhone 14 Pro, 22G100) FigCaptureStreamFormats from CMCapture.framework/D64/AVCaptureSession.plist
 * (AVCaptureDevices[0] Back Camera -> PortTypeBack, [6] Front Camera -> PortTypeFront). */
static const NuwaStreamFormatSpec kNuwaBackFormats[] = {
    /* Primary Back FigCaptureStreamFormats (12) */
    /*  0: Video-Binned-FES-240          */ { 2112, 1188, 1536,  864, 240, 1, 0, 0, 2 },
    /*  1: Video-FES-60                  */ { 4224, 2384, 2464, 1386,  60, 0, 1, 1, 2 },
    /*  2: Video-4by3-Low-Resolution     */ { 4224, 3024, 1440, 1080,  60, 0, 1, 1, 2 },
    /*  3: Photo                         */ { 4224, 3024,    0,    0,  60, 0, 1, 1, 2 },
    /*  4: Video-30                      */ { 4224, 2384,    0,    0,  30, 0, 1, 1, 2 },
    /*  5: Video-Binned-60               */ { 2112, 1512,    0,    0,  60, 1, 0, 0, 2 },
    /*  6: Video-60                      */ { 4224, 2384,    0,    0,  60, 0, 1, 1, 2 },
    /*  7: Video-Binned-FES-60           */ { 2112, 1512, 1440, 1080,  60, 1, 0, 0, 2 },
    /*  8: Video-FullSensor-FES-30       */ { 4224, 3024, 2464, 1764,  30, 0, 1, 1, 2 },
    /*  9: Video-120                     */ { 4224, 2384, 2112, 1188, 120, 0, 0, 0, 2 },
    /* 10: Video-4by3-Medium-Resolution  */ { 4224, 3024, 2464, 1764,  60, 0, 1, 1, 2 },
    /* 11: Video-Binned-240              */ { 2112, 1188,    0,    0, 240, 1, 0, 0, 2 },
    /* FullBinSIFRCompanionFormat (SIFRBinningFactor=2, disjoint from primary sifrBin=1) */
    /* 12: Video-FES-60 [FullBinSIFR]    */ { 4224, 2384, 2464, 1386,  60, 0, 1, 2, 2 },
    /* 13: Video-4by3-Low [FullBinSIFR]  */ { 4224, 3024, 1440, 1080,  60, 0, 1, 2, 2 },
    /* 14: Photo [FullBinSIFR]           */ { 4224, 3024,    0,    0,  60, 0, 1, 2, 2 },
    /* 15: Video-30 [FullBinSIFR]        */ { 4224, 2384,    0,    0,  30, 0, 1, 2, 2 },
    /* 16: Video-60 [FullBinSIFR]        */ { 4224, 2384,    0,    0,  60, 0, 1, 2, 2 },
    /* 17: Video-FullSensor [FullBinSIFR]*/ { 4224, 3024, 2464, 1764,  30, 0, 1, 2, 2 },
    /* 18: Video-4by3-Med [FullBinSIFR]  */ { 4224, 3024, 2464, 1764,  60, 0, 1, 2, 2 },
};

static const NuwaStreamFormatSpec kNuwaFrontFormats[] = {
    /* Primary Front FigCaptureStreamFormats (14) */
    /*  0: Video-FES-60                  */ { 4032, 2272, 2112, 1188,  60, 0, 0, 0, 2 },
    /*  1: Photo-3088x2316               */ { 4032, 3024,    0,    0,  30, 0, 1, 1, 2 },
    /*  2: Video-4by3-Low-Resolution     */ { 4032, 3024, 1136,  852,  60, 0, 0, 0, 2 },
    /*  3: Photo                         */ { 4032, 3024,    0,    0,  30, 0, 1, 1, 2 },
    /*  4: Video-30                      */ { 4032, 2272,    0,    0,  30, 0, 1, 1, 2 },
    /*  5: Video-4by3-Binned-FES-60      */ { 2016, 1512, 1440, 1080,  60, 1, 1, 2, 2 },
    /*  6: Video-60                      */ { 4032, 2272,    0,    0,  60, 0, 0, 0, 2 },
    /*  7: Video-4by3-Binned-60          */ { 2016, 1512,    0,    0,  60, 1, 1, 2, 2 },
    /*  8: Video-Binned-120              */ { 2016, 1136,    0,    0, 120, 1, 0, 0, 2 },
    /*  9: Video-FullSensor-FES-30       */ { 4032, 3024, 2112, 1584,  30, 0, 1, 1, 2 },
    /* 10: Video-Binned-FES-120          */ { 2016, 1136, 1536,  864, 120, 1, 0, 0, 2 },
    /* 11: Video-4by3-Medium-Resolution  */ { 4032, 3024, 2112, 1584,  30, 0, 1, 1, 2 },
    /* 12: Video-Binned-FES-SIFR-60      */ { 2016, 1136, 1536,  864,  60, 1, 1, 2, 2 },
    /* 13: Video-Binned-SIFR-60          */ { 2016, 1136,    0,    0,  60, 1, 1, 2, 2 },
    /* NonSIFRCompanionFormat for Photo / Photo-3088x2316 (disjoint sifr=0) */
    /* 14: Photo [NonSIFR]               */ { 4032, 3024,    0,    0,  30, 0, 0, 0, 2 },
};

#define NUWA_BACK_FORMAT_COUNT  (sizeof(kNuwaBackFormats) / sizeof(kNuwaBackFormats[0]))
#define NUWA_FRONT_FORMAT_COUNT (sizeof(kNuwaFrontFormats) / sizeof(kNuwaFrontFormats[0]))

#endif /* NUWA_CAMERA_FORMATS_H */
