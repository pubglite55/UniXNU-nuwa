// SPDX-License-Identifier: BSD-2-Clause-Patent
// Native iOS 18.6.2 (22G100) /System/Library/MediaCapture/H16ISP.mediacapture HAL plugin for Xiaomi 13 Pro (nuwa).
//
// Loaded natively by cameracaptured / CMCapture.framework when the kernel publishes IOKit class
// "AppleH16CamIn" (ProbeCameraDriverService table entry 0: "AppleH16CamIn" ->
// "/System/Library/MediaCapture/H16ISP.mediacapture" -> "H16ISPCaptureDeviceCreate"). H16 is probed
// before H13; the D64 dyld shared cache ships an Apple H13ISP.mediacapture that shadows that path.
//
// Phase 1 (mock pipeline verification):
//   - PortTypeFront: 30 fps IOSurface-backed NV12/BGRA pure-white frames
//   - PortTypeBack:  30 fps IOSurface-backed NV12/BGRA vivid-blue frames
//   - Full FigCaptureDevice + FigCaptureStream CMBaseObject vtables with exact 22G100 arm64e PAC diversities.
//
// Phase 2 will swap the PortTypeFront frame producer to live frames from SM8550 qcom,cam-sensor1.
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <os/lock.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#if __has_include(<ptrauth.h>)
#include <ptrauth.h>
#endif

#include "NuwaCameraFill.h"
#include "NuwaCameraDictMerge.h"

#if __has_feature(ptrauth_calls)
#define NUWA_PA_DATA(disc) __ptrauth(ptrauth_key_process_independent_data, 1, disc)
#define NUWA_PA_FUNC(disc) __ptrauth(ptrauth_key_function_pointer, 1, disc)
#else
#define NUWA_PA_DATA(disc)
#define NUWA_PA_FUNC(disc)
#endif

/* ============================================================================
 * iOS 18.6.2 (22G100) CoreMedia / CMCaptureDevice vtable ABI
 * Verified via zword disassembly of CoreMedia.framework & CMCapture.framework:
 *   CMBaseVTable.baseClass       : DA, addrDiv=1, disc=0xb911
 *   CMBaseClass.invalidate (+18) : IA, addrDiv=1, disc=0x3af8
 *   CMBaseClass.finalize   (+20) : IA, addrDiv=1, disc=0x5680
 *   CMBaseClass.copyDebug  (+28) : IA, addrDiv=1, disc=0xf18e
 *   CMBaseClass.copyProp   (+30) : IA, addrDiv=1, disc=0x9725
 *   CMBaseClass.setProp    (+38) : IA, addrDiv=1, disc=0x2724
 *   FigCaptureDeviceVTable       : DA, addrDiv=1, disc=0xe0cc
 *     +0x08 copySyncGroup        : IA, addrDiv=1, disc=0x14b9
 *     +0x10 requestControl       : IA, addrDiv=1, disc=0x0d64
 *     +0x18 relinquishControl    : IA, addrDiv=1, disc=0x8abf
 *   FigCaptureStreamVTable       : DA, addrDiv=1, disc=0x49c6
 *     +0x08 start                : IA, addrDiv=1, disc=0x0d9f
 *     +0x10 stop                 : IA, addrDiv=1, disc=0x82f5
 *     +0x18 v2AddAttachments     : IA, addrDiv=1, disc=0xd980
 *     +0x20 v3Prepare            : IA, addrDiv=1, disc=0x1c5f
 * ============================================================================ */

typedef CFTypeRef NuwaBaseObjectRef;

typedef struct {
    uint64_t version;
    size_t derivedStorageSize;
    void *reserved;
    void (* NUWA_PA_FUNC(0x3af8) invalidate)(NuwaBaseObjectRef obj);
    void (* NUWA_PA_FUNC(0x5680) finalize)(NuwaBaseObjectRef obj);
    CFStringRef (* NUWA_PA_FUNC(0xf18e) copyDebugDescription)(NuwaBaseObjectRef obj);
    OSStatus (* NUWA_PA_FUNC(0x9725) copyProperty)(NuwaBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *valueOut);
    OSStatus (* NUWA_PA_FUNC(0x2724) setProperty)(NuwaBaseObjectRef obj, CFStringRef key, CFTypeRef value);
} NuwaCMBaseClass;

typedef struct {
    uint64_t version;
    OSStatus (* NUWA_PA_FUNC(0x14b9) copySynchronizedStreamsGroupForStreams)(NuwaBaseObjectRef dev, CFArrayRef streams, CFTypeRef *groupOut);
    OSStatus (* NUWA_PA_FUNC(0x0d64) requestControlOfStreams)(NuwaBaseObjectRef dev, CFArrayRef streams, CFDictionaryRef options);
    OSStatus (* NUWA_PA_FUNC(0x8abf) relinquishControlOfStreams)(NuwaBaseObjectRef dev, CFArrayRef streams, CFDictionaryRef options);
} NuwaFigCaptureDeviceClass;

typedef struct {
    uint64_t version;
    const NuwaCMBaseClass * NUWA_PA_DATA(0xb911) baseClass;
    const NuwaFigCaptureDeviceClass * NUWA_PA_DATA(0xe0cc) device;
} NuwaFigCaptureDeviceVTable;

typedef struct {
    uint64_t version;
    OSStatus (* NUWA_PA_FUNC(0x0d9f) start)(NuwaBaseObjectRef stream);
    OSStatus (* NUWA_PA_FUNC(0x82f5) stop)(NuwaBaseObjectRef stream);
    OSStatus (* NUWA_PA_FUNC(0xd980) addAttachments)(NuwaBaseObjectRef stream, CMSampleBufferRef sampleBuffer, CFDictionaryRef options);
    OSStatus (* NUWA_PA_FUNC(0x1c5f) v3Noop)(NuwaBaseObjectRef stream);
} NuwaFigCaptureStreamClass;

typedef struct {
    uint64_t version;
    const NuwaCMBaseClass * NUWA_PA_DATA(0xb911) baseClass;
    const NuwaFigCaptureStreamClass * NUWA_PA_DATA(0x49c6) stream;
} NuwaFigCaptureStreamVTable;

/* Exact block signatures verified from CMCapture.framework block descriptors:
 *   PixelBufferHandler: v40@?0^{__CVBuffer=}8{?=qiIq}16
 *   SampleBufferHandler: v16@?0^{opaqueCMSampleBuffer=}8 */
typedef void (^NuwaPixelBufferHandler)(CVPixelBufferRef pixelBuffer, CMTime pts);
typedef void (^NuwaSampleBufferHandler)(CMSampleBufferRef sampleBuffer);

enum {
    kNuwaErrNotSupported = -12782, /* kFigBaseObjectError_PropertyNotSupported */
    kNuwaErrParam        = -12780, /* kFigBaseObjectError_ParamErr */
    kNuwaErrInvalidated  = -12785, /* kFigBaseObjectError_Invalidated */
};

/* ============================================================================
 * Runtime CoreMedia / CMCaptureDevice symbol bridge
 * ============================================================================ */
typedef OSStatus (*fn_CMDerivedObjectCreate)(CFAllocatorRef, const void *, CFTypeID, CFTypeRef *);
typedef void *(*fn_CMBaseObjectGetDerivedStorage)(CFTypeRef);
typedef CFTypeRef (*fn_CMNotificationCenterGetDefaultLocalCenter)(void);
typedef OSStatus (*fn_CMNotificationCenterPostNotification)(CFTypeRef, CFStringRef, const void *, CFDictionaryRef);
typedef CFTypeID (*fn_GetClassID)(void);

static fn_CMDerivedObjectCreate gCMDerivedObjectCreate;
static fn_CMBaseObjectGetDerivedStorage gCMBaseObjectGetDerivedStorage;
static fn_CMNotificationCenterGetDefaultLocalCenter gCMNotifCenter;
static fn_CMNotificationCenterPostNotification gCMNotifPost;
static fn_GetClassID gDeviceClassID;
static fn_GetClassID gStreamClassID;

static os_log_t gLog;
static os_unfair_lock gUnknownKeyLock = OS_UNFAIR_LOCK_INIT;
static NSMutableSet<NSString *> *gLoggedUnknownKeys;

static void nuwa_cam_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void nuwa_cam_log(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (gLog) {
        os_log_error(gLog, "[nuwa-camera-hal] %{public}s", buf);
    }
}

static void nuwa_log_unknown_prop(const char *who, const char *op, CFStringRef key) {
    if (!key) return;
    NSString *tag = [NSString stringWithFormat:@"%s.%s.%@", who, op, (__bridge NSString *)key];
    bool first = false;
    os_unfair_lock_lock(&gUnknownKeyLock);
    if (!gLoggedUnknownKeys) {
        gLoggedUnknownKeys = [NSMutableSet set];
    }
    if (![gLoggedUnknownKeys containsObject:tag]) {
        [gLoggedUnknownKeys addObject:tag];
        first = true;
    }
    os_unfair_lock_unlock(&gUnknownKeyLock);
    if (first) {
        nuwa_cam_log("%s %s unhandled key=%s", who, op, ((__bridge NSString *)key).UTF8String ?: "?");
    }
}

static bool nuwa_resolve_symbols(void) {
    static dispatch_once_t once;
    static bool ok = false;
    dispatch_once(&once, ^{
        gLog = os_log_create("org.unixnu.nuwa.camera", "isp");
        void *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", RTLD_LAZY | RTLD_LOCAL);
        void *cd = dlopen("/System/Library/PrivateFrameworks/CMCaptureDevice.framework/CMCaptureDevice", RTLD_LAZY | RTLD_LOCAL);
        gCMDerivedObjectCreate = (fn_CMDerivedObjectCreate)dlsym(cm ? cm : RTLD_DEFAULT, "CMDerivedObjectCreate");
        gCMBaseObjectGetDerivedStorage = (fn_CMBaseObjectGetDerivedStorage)dlsym(cm ? cm : RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
        gCMNotifCenter = (fn_CMNotificationCenterGetDefaultLocalCenter)dlsym(cm ? cm : RTLD_DEFAULT, "CMNotificationCenterGetDefaultLocalCenter");
        gCMNotifPost = (fn_CMNotificationCenterPostNotification)dlsym(cm ? cm : RTLD_DEFAULT, "CMNotificationCenterPostNotification");
        gDeviceClassID = (fn_GetClassID)dlsym(cd ? cd : RTLD_DEFAULT, "FigCaptureDeviceGetClassID");
        gStreamClassID = (fn_GetClassID)dlsym(cd ? cd : RTLD_DEFAULT, "FigCaptureStreamGetClassID");
        ok = (gCMDerivedObjectCreate && gCMBaseObjectGetDerivedStorage && gDeviceClassID && gStreamClassID);
        nuwa_cam_log("resolve_symbols ok=%d cm=%d cd=%d create=%d storage=%d devID=%d strmID=%d",
                     ok ? 1 : 0, cm != NULL, cd != NULL,
                     gCMDerivedObjectCreate != NULL, gCMBaseObjectGetDerivedStorage != NULL,
                     gDeviceClassID != NULL, gStreamClassID != NULL);
    });
    return ok;
}

static NSDictionary *nuwa_prop_desc(NSString *type, NSString *rw) {
    return @{ @"PropertyType": type, @"ReadWriteStatus": rw };
}

/* ============================================================================
 * FigCaptureStream implementation (Front = pure white, Back = vivid blue)
 * ============================================================================ */
#define NUWA_FILLED_CACHE_CAP 16u

typedef struct {
    uint32_t surfaceID;
    uint32_t surfaceSeed;
    OSType fmt;
    uint32_t w;
    uint32_t h;
    bool isFront;
} NuwaFilledSurfaceEntry;

typedef struct {
    NuwaBaseObjectRef selfRef; /* unretained back-pointer */
    os_unfair_lock lock;
    bool isFront;
    bool invalidated;
    bool running;
    int32_t formatIndex;
    double minFps;
    double maxFps;
    double maxAllowedFps;
    bool multiOutputEnabled;
    uint64_t framesSent;
    uint64_t startFramesSent;
    uint64_t poolDrops;
    uint64_t noPoolDrops;
    uint64_t fillCacheHits;
    NuwaFilledSurfaceEntry filledCache[NUWA_FILLED_CACHE_CAP];
    uint32_t filledCacheCount;
    uint32_t filledCacheCursor;
    CFTypeRef portType;          /* CFStringRef */
    CFTypeRef supportedProps;    /* CFDictionaryRef */
    CFTypeRef supportedFormats;  /* CFArrayRef */
    CFTypeRef moduleInfo;        /* CFDictionaryRef */
    CFTypeRef outputsEnabled;    /* CFDictionaryRef */
    CFTypeRef outputConfigs;     /* CFDictionaryRef */
    CFTypeRef outputHandlers;    /* CFDictionaryRef */
    CFTypeRef bufferPools;       /* CFDictionaryRef */
    CFTypeRef stillBufferQueue;  /* CMBufferQueueRef / CFTypeRef */
    CFTypeRef extraProps;        /* CFMutableDictionaryRef */
    void *queue;                 /* retained dispatch_queue_t via CFBridgingRetain */
    void *timer;                 /* retained dispatch_source_t via CFBridgingRetain */
} NuwaStreamStorage;

typedef struct {
    int32_t sensorW;
    int32_t sensorH;
    int32_t fesW;       /* 0 if FES=false */
    int32_t fesH;       /* 0 if FES=false */
    int32_t maxFps;     /* exact VideoMaxFrameRate matched by csu_resolveFormatIndexForNamedStreamFormat */
    uint8_t binned;
    uint8_t sifr;
    uint8_t sifrBin;    /* 1, 2, or 4 when sifr=1 */
    uint8_t afSystem;   /* 2 = phase detection AF (matches both AutoFocusSystem=2 and omitted) */
} NuwaStreamFormatSpec;

/* Exact D64 (iPhone 14 Pro, 22G100) FigCaptureStreamFormats from CMCapture.framework/D64/AVCaptureSession.plist
 * (AVCaptureDevices[0] Back Camera -> PortTypeBack, [6] Front Camera -> PortTypeFront).
 * Every field matches CMCapture!csu_resolveFormatIndexForNamedStreamFormat. */
static const NuwaStreamFormatSpec kNuwaBackFormats[] = {
    /* Video-Binned-FES-240             */ { 2112, 1188, 1536,  864, 240, 1, 0, 0, 2 },
    /* Video-FES-60                     */ { 4224, 2384, 2464, 1386,  60, 0, 1, 2, 2 },
    /* Video-4by3-Low-Resolution        */ { 4224, 3024, 1440, 1080,  60, 0, 1, 2, 2 },
    /* Photo                            */ { 4224, 3024,    0,    0,  60, 0, 1, 1, 2 },
    /* Video-30                         */ { 4224, 2384,    0,    0,  30, 0, 1, 2, 2 },
    /* Video-Binned-60                  */ { 2112, 1512,    0,    0,  60, 1, 0, 0, 2 },
    /* Video-60                         */ { 4224, 2384,    0,    0,  60, 0, 1, 2, 2 },
    /* Video-Binned-FES-60              */ { 2112, 1512, 1440, 1080,  60, 1, 0, 0, 2 },
    /* Video-FullSensor-FES-30          */ { 4224, 3024, 2464, 1764,  30, 0, 1, 2, 2 },
    /* Video-120                        */ { 4224, 2384, 2112, 1188, 120, 0, 0, 0, 2 },
    /* Video-4by3-Medium-Resolution     */ { 4224, 3024, 2464, 1764,  60, 0, 1, 2, 2 },
    /* Video-Binned-240                 */ { 2112, 1188,    0,    0, 240, 1, 0, 0, 2 },
};

static const NuwaStreamFormatSpec kNuwaFrontFormats[] = {
    /* Video-FES-60                     */ { 4032, 2272, 2112, 1188,  60, 0, 0, 0, 2 },
    /* Photo-3088x2316                  */ { 4032, 3024,    0,    0,  30, 0, 1, 1, 2 },
    /* Video-4by3-Low-Resolution        */ { 4032, 3024, 1136,  852,  60, 0, 0, 0, 2 },
    /* Photo                            */ { 4032, 3024,    0,    0,  30, 0, 1, 1, 2 },
    /* Video-30                         */ { 4032, 2272,    0,    0,  30, 0, 1, 2, 2 },
    /* Video-4by3-Binned-FES-60         */ { 2016, 1512, 1440, 1080,  60, 1, 1, 2, 2 },
    /* Video-60                         */ { 4032, 2272,    0,    0,  60, 0, 0, 0, 2 },
    /* Video-4by3-Binned-60             */ { 2016, 1512,    0,    0,  60, 1, 1, 2, 2 },
    /* Video-Binned-120                 */ { 2016, 1136,    0,    0, 120, 1, 0, 0, 2 },
    /* Video-FullSensor-FES-30          */ { 4032, 3024, 2112, 1584,  30, 0, 1, 2, 2 },
    /* Video-Binned-FES-120             */ { 2016, 1136, 1536,  864, 120, 1, 0, 0, 2 },
    /* Video-4by3-Medium-Resolution     */ { 4032, 3024, 2112, 1584,  30, 0, 1, 2, 2 },
    /* Video-Binned-FES-SIFR-60         */ { 2016, 1136, 1536,  864,  60, 1, 1, 2, 2 },
    /* Video-Binned-SIFR-60             */ { 2016, 1136,    0,    0,  60, 1, 1, 2, 2 },
};

static NSDictionary *nuwa_make_format_entry(const NuwaStreamFormatSpec *spec, bool isFront) {
    const int32_t outW = (spec->fesW > 0) ? spec->fesW : spec->sensorW;
    const int32_t outH = (spec->fesH > 0) ? spec->fesH : spec->sensorH;
    CMVideoFormatDescriptionRef desc = NULL;
    OSStatus err = CMVideoFormatDescriptionCreate(kCFAllocatorDefault, NUWA_PIXFMT_420F, outW, outH, NULL, &desc);
    if (err != noErr || !desc) return nil;

    NSArray<NSNumber *> *videoPixfmts = @[
        @(NUWA_PIXFMT_420F),
        @(NUWA_PIXFMT_420V),
        @(NUWA_PIXFMT_X420),
        @(NUWA_PIXFMT_XF20),
        @(NUWA_PIXFMT_X422),
        @(NUWA_PIXFMT_BGRA),
    ];
    NSArray<NSNumber *> *rawPixfmts = @[
        @(NUWA_PIXFMT_BXC8),
        @(NUWA_PIXFMT_BGG4),
        @(NUWA_PIXFMT_RGG4),
        @(NUWA_PIXFMT_GRB4),
        @(NUWA_PIXFMT_GBR4),
        @(NUWA_PIXFMT_BP10),
        @(NUWA_PIXFMT_BP12),
        @(NUWA_PIXFMT_BP14),
        @(NUWA_PIXFMT_RGGB),
    ];
    NSDictionary *outCaps = @{
        @"NativeWidth": @(outW),
        @"NativeHeight": @(outH),
        @"NativeWidthPostGeometricDistortionCorrection": @(outW),
        @"NativeHeightPostGeometricDistortionCorrection": @(outH),
        @"OutputWidthMinimum": @160,
        @"OutputWidthMaximum": @(outW),
        @"OutputHeightMinimum": @120,
        @"OutputHeightMaximum": @(outH),
        @"MaxOutputDimensions": @{
            @"Width": @(outW),
            @"Height": @(outH),
            @"width": @(outW),
            @"height": @(outH),
        },
        @"MinScaleFactor": @1.0,
        @"MaxScaleFactor": @16.0,
        @"MaxDownscaleFactor": @16.0,
        @"SupportedPixelFormats": videoPixfmts,
        @"StabilizationSupported": @YES,
        @"GeometricDistortionCorrectionSupported": @YES,
        @"StyleEngineSupported": @NO,
        @"CompressedStillImageCaptureSupported": @YES,
        @"FaceTrackingSupported": @YES,
        @"StreamingForegroundSegmentationSupported": @YES,
        @"VisionDataConfigurationSupported": @YES,
        @"BufferPoolBytesPerRowAlignmentRequirement": @64,
        @"BufferPoolPlaneAlignmentRequirement": @4096,
    };
    NSMutableDictionary *rawCapsMut = [outCaps mutableCopy];
    rawCapsMut[@"SupportedPixelFormats"] = rawPixfmts;
    NSDictionary *rawCaps = [rawCapsMut copy];
    /* Metadata sub-capabilities verified from CMCapture!BWMultiStreamCameraSourceNode:
     *   - line 5313/5318/5335: SupportedOutputs[@"Metadata"][@"LightSourceMask" / @"KeypointDescriptorData" / semanticMaskType]
     *   - line 8656: SupportedOutputs[@"Metadata"][@"LTMThumbnail"][@"PostLTMThumbnailSupported" / @"MaxOutputDimensions" (lowercase width/height)] */
    NSDictionary *maskCaps = @{
        @"Supported": @YES,
        @"MaxOutputDimensions": @{ @"width": @1024, @"height": @1024, @"Width": @1024, @"Height": @1024 },
        @"SupportedPixelFormats": @[ @(NUWA_PIXFMT_L008), @(NUWA_PIXFMT_BGRA), @(NUWA_PIXFMT_420F) ],
        @"BufferPoolBytesPerRowAlignmentRequirement": @64,
        @"BufferPoolPlaneAlignmentRequirement": @4096,
    };
    NSDictionary *ltmCaps = @{
        @"Supported": @YES,
        @"PostLTMThumbnailSupported": @YES,
        @"MaxOutputDimensions": @{ @"width": @512, @"height": @512, @"Width": @512, @"Height": @512 },
        @"SupportedPixelFormats": @[ @(NUWA_PIXFMT_BGRA), @(NUWA_PIXFMT_420F), @(NUWA_PIXFMT_L008) ],
        @"BufferPoolBytesPerRowAlignmentRequirement": @64,
        @"BufferPoolPlaneAlignmentRequirement": @4096,
    };
    NSDictionary *metadataCaps = @{
        @"HumanFullBodiesMask": maskCaps,
        @"HumanSkinsMask": maskCaps,
        @"HumanHairMask": maskCaps,
        @"SkyMask": maskCaps,
        @"FocusSegmentationMask": maskCaps,
        @"LightSourceMask": maskCaps,
        @"KeypointDescriptorData": maskCaps,
        @"WeightSegmentMap": maskCaps,
        @"LTMThumbnail": ltmCaps,
        @"PreLTMThumbnail": ltmCaps,
        @"PostColorProcessingThumbnail": ltmCaps,
        @"BufferPoolBytesPerRowAlignmentRequirement": @64,
        @"BufferPoolPlaneAlignmentRequirement": @4096,
    };

    NSMutableDictionary *entry = [NSMutableDictionary dictionaryWithDictionary:@{
        @"FormatDescription": (__bridge id)desc,
        @"PixelFormat": @(NUWA_PIXFMT_420F),
        @"Experimental": @NO,
        @"VideoMinFrameRate": @1.0,
        @"VideoMaxFrameRate": @((double)spec->maxFps),
        @"VideoFieldOfView": isFront ? @112.0 : @77.0,
        @"VideoMinIntegrationTime": @0.00001,
        @"VideoMaxIntegrationTime": @1.0,
        @"ISOBase": @50.0,
        @"DefaultAEMaxGain": @16.0,
        @"VideoScaleFactor": @1.0,
        @"VideoIsBinned": spec->binned ? @YES : @NO,
        @"VideoBinningFactorHorizontal": spec->binned ? @2 : @1,
        @"VideoBinningFactorVertical": spec->binned ? @2 : @1,
        @"SensorWidth": @(spec->sensorW),
        @"SensorHeight": @(spec->sensorH),
        @"SensorHDRMode": @0,
        @"QuadraBinningFactor": @0,
        @"SubBandSplitEnabled": @NO,
        @"FocusPixelDataSupported": (spec->afSystem == 2) ? @YES : @NO,
        @"AutoFocusSystem": @(spec->afSystem),
        @"SIFREnabled": spec->sifr ? @YES : @NO,
        @"OptimizedForMidFrameSynchronization": @NO,
        @"SensorSigningEnabled": @NO,
        @"SupportedOutputs": @{
            @"PrimaryScaler": outCaps,
            @"SecondaryScaler": outCaps,
            @"IntermediateTap": outCaps,
            @"StillImage": outCaps,
            @"StillImageIntermediateTap": outCaps,
            @"StillImageRaw": rawCaps,
            @"Raw": rawCaps,
            @"ProResRaw": rawCaps,
            @"HueMap": outCaps,
            @"SynthRefFusMap": outCaps,
            @"SensorInterfaceRaw": rawCaps,
            @"SashimiRaw": rawCaps,
            @"SushiRaw": rawCaps,
            @"FocusPixelData": rawCaps,
            @"Metadata": metadataCaps,
        },
    }];
    if (spec->fesW > 0 && spec->fesH > 0) {
        entry[@"FrontEndScalerOutputWidth"] = @(spec->fesW);
        entry[@"FrontEndScalerOutputHeight"] = @(spec->fesH);
    }
    if (spec->sifr && spec->sifrBin > 0) {
        entry[@"SIFRBinningFactor"] = @(spec->sifrBin);
    }
    CFRelease(desc);
    return [entry copy];
}

static NSDictionary *nuwa_stream_supported_properties(void) {
    return @{
        @"PortType": nuwa_prop_desc(@"String", @"ReadOnly"),
        @"SupportedPropertiesDictionary": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"SupportedFormatsArray": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"FormatIndex": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"MinimumFrameRate": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"MaximumFrameRate": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"MaximumAllowedFrameRate": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"ModuleInfo": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"SensorID": nuwa_prop_desc(@"Number", @"ReadOnly"),
        @"VideoOutputsEnabled": nuwa_prop_desc(@"Collection", @"ReadWrite"),
        @"VideoOutputConfigurations": nuwa_prop_desc(@"Collection", @"ReadWrite"),
        @"VideoOutputHandlers": nuwa_prop_desc(@"Collection", @"ReadWrite"),
        @"BufferPoolsByOutput": nuwa_prop_desc(@"Collection", @"ReadWrite"),
        @"StillImageCaptureNow": nuwa_prop_desc(@"Collection", @"WriteOnly"),
        @"StillImageCaptureNowAfterAutofocusTimeout": nuwa_prop_desc(@"Collection", @"WriteOnly"),
        @"StillImageBufferQueue": nuwa_prop_desc(@"BufferQueue", @"ReadWrite"),
        @"MultipleOutputSupportEnabled": nuwa_prop_desc(@"Boolean", @"ReadWrite"),
        @"FocalLength": nuwa_prop_desc(@"Number", @"ReadOnly"),
        @"LensFNumber": nuwa_prop_desc(@"Number", @"ReadOnly"),
        @"PixelSize": nuwa_prop_desc(@"Number", @"ReadOnly"),
        @"SensorDimensions": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"AEMaxGain": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"MemoryPoolID": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"WhiteBalanceGain": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"SupportedColorSpaces": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"VideoOutputsColorInfo": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"GeometricDistortionCorrectedRects": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"StyleEngineConfigurations": nuwa_prop_desc(@"Collection", @"ReadWrite"),
        @"SensorRawOutputBufferPoolRequirements": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"ActiveNondisruptiveSwitchingFormatsSensorRawOutputBufferPoolRequirements": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"SensorRawOutputBufferPool": nuwa_prop_desc(@"BufferPool", @"ReadWrite"),
        @"SensorRawOutputBufferPools": nuwa_prop_desc(@"Collection", @"ReadWrite"),
        @"SensorRawOutputRetainedBufferCount": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"SensorRawOutputRetainedBufferCounts": nuwa_prop_desc(@"Collection", @"ReadWrite"),
        @"MaximumFrameRateForSensorRawOutputBufferPoolRequirements": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"SceneClassifierVersion": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"ColorSpace": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"Streaming_YCbCrMatrix": nuwa_prop_desc(@"String", @"ReadWrite"),
        @"ZoomFactor": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"MaxZoomFactor": nuwa_prop_desc(@"Number", @"ReadOnly"),
        @"MaxExposureDuration": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"ExposureMode": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"FocusMode": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"WhiteBalanceMode": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"FlashMode": nuwa_prop_desc(@"String", @"ReadWrite"),
        @"AEStability": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"AEConvergenceSpeed": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"ExposureBias": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"HistogramParams": nuwa_prop_desc(@"Collection", @"ReadWrite"),
        @"VideoStabilizationStrength": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"FrameMetadataEnabled": nuwa_prop_desc(@"Boolean", @"ReadWrite"),
        @"CameraChannelIndex": nuwa_prop_desc(@"Number", @"ReadOnly"),
        @"ClientPriority": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"Clock": nuwa_prop_desc(@"Clock", @"ReadOnly"),
    };
}

/* Must return a mutable dictionary: CMCapture!-[BWFigVideoCaptureStream
 * sourceNodeWillEmitVideoSampleBuffer:drivesCameraControls:deliversStills:]
 * (0x1b04e72dc -> 0x1b04e7368) mutates MetadataDictionary in-place via
 * setObject:forKeyedSubscript:. */
static NSMutableDictionary *nuwa_make_frame_metadata(bool isFront, int32_t fmtIdx, double maxFps, CMTime pts, uint64_t frameNum) {
    const NuwaStreamFormatSpec *table = isFront ? kNuwaFrontFormats : kNuwaBackFormats;
    const size_t count = isFront ? (sizeof(kNuwaFrontFormats) / sizeof(kNuwaFrontFormats[0]))
                                 : (sizeof(kNuwaBackFormats) / sizeof(kNuwaBackFormats[0]));
    size_t idx = (fmtIdx >= 0 && (size_t)fmtIdx < count) ? (size_t)fmtIdx : 0u;
    const NuwaStreamFormatSpec *spec = &table[idx];
    int64_t tsNs = (pts.timescale > 0) ? (int64_t)(((__int128)pts.value * 1000000000LL) / pts.timescale) : 0;
    NSDictionary *unitRect = @{ @"X": @0.0, @"Y": @0.0, @"Width": @1.0, @"Height": @1.0 };
    return [NSMutableDictionary dictionaryWithDictionary:@{
        @"PortType": isFront ? @"PortTypeFront" : @"PortTypeBack",
        @"SensorID": isFront ? @0x0514 : @0x0703,
        @"RawSensorWidth": @(spec->sensorW),
        @"RawSensorHeight": @(spec->sensorH),
        @"QuadraBinningFactor": @1,
        @"FinalCropRect": [NSMutableDictionary dictionaryWithDictionary:unitRect],
        @"TotalSensorCropRect": [NSMutableDictionary dictionaryWithDictionary:unitRect],
        @"ValidBufferRect": [NSMutableDictionary dictionaryWithDictionary:unitRect],
        @"ExposureTime": @(1.0 / 30.0),
        @"CurrentFrameRate": @(maxFps > 0.0 ? maxFps : 30.0),
        @"Gain": @1.0,
        @"NormalizedSNR": @25.0,
        @"LuxLevel": @500,
        @"FocalLenIn35mmFilm": isFront ? @23 : @26,
        @"Timestamp": @(tsNs),
        @"FrameCount": @(frameNum),
        @"FocusPosition": @128,
        @"CurrentFocusPosition": @128,
        @"AEStable": @YES,
        @"AFStable": @YES,
        @"AWBStable": @YES,
    }];
}

static NSDictionary *nuwa_color_info_for_params(NSString *outID,
                                                uint32_t pixfmt,
                                                int32_t width,
                                                int32_t height,
                                                int32_t colorSpace) {
    /* Exact match for CMCapture!+[BWVideoFormat colorSpacePropertiesWithSourceColorSpace:...]
     * (0x1b047cb6c), sub_1b047abcc (isFullRange), sub_1b0465710 (is422_10bit),
     * sub_1b0480410 (StillImage firmware override), and
     * +[BWVideoFormat pixelBufferAttachmentsForColorSpaceProperties:] (0x1b05551a4),
     * checked via isEqualToDictionary: in BWMultiStreamCameraSourceNode.m:15572/15578/15588. */
    const bool isWideColor = (colorSpace == 1 || colorSpace == 2 || colorSpace == 5);
    const bool isStillOut = ([outID isEqualToString:@"StillImage"] ||
                             [outID isEqualToString:@"StillImageIntermediateTap"]);

    CFStringRef primaries = kCVImageBufferColorPrimaries_ITU_R_709_2;
    CFStringRef matrix = kCVImageBufferYCbCrMatrix_ITU_R_601_4;
    CFStringRef transfer = kCVImageBufferTransferFunction_ITU_R_709_2;

    if (pixfmt == NUWA_PIXFMT_420V) {
        int32_t maxDim = (width > height) ? width : height;
        if (maxDim >= 960) {
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_709_2;
            if (isWideColor) primaries = kCVImageBufferColorPrimaries_P3_D65;
        }
    } else if (pixfmt == NUWA_PIXFMT_420F) {
        matrix = kCVImageBufferYCbCrMatrix_ITU_R_601_4;
        if (isWideColor) primaries = kCVImageBufferColorPrimaries_P3_D65;
    } else if (pixfmt == NUWA_PIXFMT_XF20) {
        /* 'xf20' is 10-bit 4:2:0 full-range (sub_1b047abcc('xf20')==1, sub_1b0465710==0).
         * For StillImage with usesFirmwareStillImageOutput && stillImageOutputRequires10BitPixelFormat,
         * sub_1b0480410 returns case 1 (709/601/709) for sRGB and case 3 (P3/601/709) for wide color. */
        if (isStillOut) {
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_601_4;
            if (isWideColor) primaries = kCVImageBufferColorPrimaries_P3_D65;
        } else if (colorSpace == 3) {
            primaries = kCVImageBufferColorPrimaries_ITU_R_2020;
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_2020;
            transfer = kCVImageBufferTransferFunction_ITU_R_2100_HLG;
        } else if (isWideColor) {
            primaries = kCVImageBufferColorPrimaries_P3_D65;
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_709_2;
            transfer = kCVImageBufferTransferFunction_ITU_R_2100_HLG;
        } else {
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_601_4;
        }
    } else if (pixfmt == NUWA_PIXFMT_X420) {
        /* 'x420' is 10-bit 4:2:0 video-range (sub_1b047abcc('x420')==0, sub_1b0465710==0).
         * sub_1b0480410 maps StillImage wide-color to case 7 (P3/601/HLG) and sRGB to case 1. */
        if (isStillOut) {
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_601_4;
            if (isWideColor) {
                primaries = kCVImageBufferColorPrimaries_P3_D65;
                transfer = kCVImageBufferTransferFunction_ITU_R_2100_HLG;
            }
        } else if (colorSpace == 3) {
            primaries = kCVImageBufferColorPrimaries_ITU_R_2020;
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_2020;
            transfer = kCVImageBufferTransferFunction_ITU_R_2100_HLG;
        } else if (isWideColor) {
            primaries = kCVImageBufferColorPrimaries_P3_D65;
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_709_2;
            transfer = kCVImageBufferTransferFunction_ITU_R_2100_HLG;
        }
    } else if (pixfmt == NUWA_PIXFMT_X422) {
        /* 'x422' is 10-bit 4:2:2 video-range (sub_1b0465710('x422')==1 -> case 2 for sRGB). */
        if (colorSpace == 3) {
            primaries = kCVImageBufferColorPrimaries_ITU_R_2020;
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_2020;
            transfer = kCVImageBufferTransferFunction_ITU_R_2100_HLG;
        } else if (isWideColor) {
            primaries = kCVImageBufferColorPrimaries_P3_D65;
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_709_2;
            transfer = kCVImageBufferTransferFunction_ITU_R_2100_HLG;
        } else {
            matrix = kCVImageBufferYCbCrMatrix_ITU_R_709_2;
        }
    }

    return @{
        (__bridge NSString *)kCVImageBufferColorPrimariesKey: (__bridge NSString *)primaries,
        (__bridge NSString *)kCVImageBufferYCbCrMatrixKey: (__bridge NSString *)matrix,
        (__bridge NSString *)kCVImageBufferTransferFunctionKey: (__bridge NSString *)transfer,
    };
}

static NSDictionary *nuwa_color_info_for_output(const NuwaStreamStorage *st, NSString *outID) {
    uint32_t pixfmt = NUWA_PIXFMT_420F;
    int32_t width = 1280;
    int32_t height = 720;
    int32_t colorSpace = 0;

    if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, CFSTR("ColorSpace"))) {
        CFTypeRef csVal = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, CFSTR("ColorSpace"));
        if (csVal && [(__bridge id)csVal respondsToSelector:@selector(intValue)]) {
            colorSpace = [(__bridge id)csVal intValue];
        }
    }
    if (st->outputConfigs) {
        NSDictionary *allCfgs = (__bridge NSDictionary *)st->outputConfigs;
        id rawCfg = [allCfgs isKindOfClass:NSDictionary.class] ? allCfgs[outID] : nil;
        if ([rawCfg isKindOfClass:NSDictionary.class]) {
            NSDictionary *cfg = (NSDictionary *)rawCfg;
            id fObj = cfg[@"PixelFormat"] ?: cfg[@"OutputPixelFormat"];
            id wObj = cfg[@"Width"] ?: cfg[@"OutputWidth"];
            id hObj = cfg[@"Height"] ?: cfg[@"OutputHeight"];
            id csObj = cfg[@"ColorSpace"];
            if ([fObj respondsToSelector:@selector(unsignedIntValue)]) pixfmt = [fObj unsignedIntValue];
            if ([wObj respondsToSelector:@selector(intValue)]) width = [wObj intValue];
            if ([hObj respondsToSelector:@selector(intValue)]) height = [hObj intValue];
            if ([csObj respondsToSelector:@selector(intValue)]) colorSpace = [csObj intValue];
        }
    }

    return nuwa_color_info_for_params(outID, pixfmt, width, height, colorSpace);
}

/* Exact 6 CoreVideo keys required by CMCapture!-[BWFigVideoCaptureDevice sensorRawPixelFormat]
 * (0x1b0481268 -> sub_1b0481330, verified via zword GOT resolution) and FigCaptureSession.m:10539.
 * PixelFormatType = 'bxc8' (kCVPixelFormatType_VersatileSenselArray10CompandedIn8), verified in
 * CoreVideo (dyld_shared_cache_arm64e.09) and CMCapture!BWPhotoEncoderController. */
static NSDictionary *nuwa_sensor_raw_pool_requirements(const NuwaStreamStorage *st) {
    const NuwaStreamFormatSpec *table = st->isFront ? kNuwaFrontFormats : kNuwaBackFormats;
    const size_t count = st->isFront ? (sizeof(kNuwaFrontFormats) / sizeof(kNuwaFrontFormats[0]))
                                     : (sizeof(kNuwaBackFormats) / sizeof(kNuwaBackFormats[0]));
    size_t idx = (st->formatIndex >= 0 && (size_t)st->formatIndex < count) ? (size_t)st->formatIndex : 0u;
    const NuwaStreamFormatSpec *spec = &table[idx];
    return @{
        @"MinimumBufferCount": @4,
        @"Width": @(spec->sensorW),
        @"Height": @(spec->sensorH),
        @"BytesPerRowAlignment": @64,
        @"PlaneAlignment": @4096,
        @"PixelFormatType": @(NUWA_PIXFMT_BXC8),
    };
}

static CVPixelBufferRef nuwa_create_filled_pixel_buffer(NuwaStreamStorage *st,
                                                        NSString *outputID,
                                                        NSDictionary *cfg,
                                                        CVPixelBufferPoolRef pool,
                                                        bool stillOnly) {
    uint32_t width = 1280u;
    uint32_t height = 720u;
    uint32_t pixfmt = NUWA_PIXFMT_420F;
    if ([cfg isKindOfClass:NSDictionary.class]) {
        id wObj = cfg[@"Width"] ?: cfg[@"OutputWidth"];
        id hObj = cfg[@"Height"] ?: cfg[@"OutputHeight"];
        id fObj = cfg[@"PixelFormat"] ?: cfg[@"OutputPixelFormat"];
        if ([wObj isKindOfClass:NSNumber.class]) {
            uint32_t w = [wObj unsignedIntValue];
            if (w >= 64 && w <= 4224) width = w;
        }
        if ([hObj isKindOfClass:NSNumber.class]) {
            uint32_t h = [hObj unsignedIntValue];
            if (h >= 64 && h <= 4224) height = h;
        }
        if ([fObj isKindOfClass:NSNumber.class]) {
            uint32_t f = [fObj unsignedIntValue];
            if (f != 0) pixfmt = f;
        }
    }

    CVPixelBufferRef pb = NULL;
    CVReturn cr = kCVReturnError;
    if (pool) {
        if (stillOnly) {
            cr = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb);
        } else {
            /* Strict bounded backpressure for continuous preview: cap in-flight pool
             * allocations so slow software BWPixelTransferNode scaling can never grow
             * cameracaptured into a Jetsam OOM storm, and NEVER fall back to unpooled
             * CVPixelBufferCreate() for preview frames. */
            NSUInteger maxBufs = 4u;
            CFDictionaryRef poolAttrs = CVPixelBufferPoolGetAttributes(pool);
            if (poolAttrs) {
                id minObj = ((__bridge NSDictionary *)poolAttrs)[(__bridge NSString *)kCVPixelBufferPoolMinimumBufferCountKey];
                if ([minObj respondsToSelector:@selector(unsignedIntegerValue)]) {
                    NSUInteger minCount = [minObj unsignedIntegerValue];
                    if (minCount > maxBufs) maxBufs = minCount;
                }
            }
            if (maxBufs > 6u) maxBufs = 6u;
            NSDictionary *aux = @{
                (__bridge NSString *)kCVPixelBufferPoolAllocationThresholdKey: @(maxBufs),
            };
            cr = CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(
                kCFAllocatorDefault, pool, (__bridge CFDictionaryRef)aux, &pb);
            if (cr != kCVReturnSuccess || !pb) {
                uint64_t drops = __atomic_add_fetch(&st->poolDrops, 1ULL, __ATOMIC_RELAXED);
                if (drops == 1ULL || (drops % 300ULL) == 0ULL) {
                    nuwa_cam_log("stream(%s) preview pool backpressure drop #%llu out=%s cr=%d maxBufs=%lu",
                                 st->isFront ? "Front-WHITE" : "Back-BLUE",
                                 (unsigned long long)drops,
                                 outputID ? outputID.UTF8String : "?",
                                 (int)cr, (unsigned long)maxBufs);
                }
                return NULL;
            }
        }
    } else if (!stillOnly) {
        uint64_t drops = __atomic_add_fetch(&st->noPoolDrops, 1ULL, __ATOMIC_RELAXED);
        if (drops == 1ULL || (drops % 300ULL) == 0ULL) {
            nuwa_cam_log("stream(%s) preview waiting for graph BufferPool (skip #%llu out=%s)",
                         st->isFront ? "Front-WHITE" : "Back-BLUE",
                         (unsigned long long)drops,
                         outputID ? outputID.UTF8String : "?");
        }
        return NULL;
    }

    if ((cr != kCVReturnSuccess || !pb) && stillOnly) {
        NSDictionary *attrs = @{
            (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{},
            (__bridge NSString *)kCVPixelBufferMetalCompatibilityKey: @YES,
        };
        cr = CVPixelBufferCreate(kCFAllocatorDefault, width, height, pixfmt,
                                 (__bridge CFDictionaryRef)attrs, &pb);
        if (cr != kCVReturnSuccess || !pb) {
            pixfmt = NUWA_PIXFMT_420F;
            cr = CVPixelBufferCreate(kCFAllocatorDefault, width, height, pixfmt,
                                     (__bridge CFDictionaryRef)attrs, &pb);
        }
    }
    if (cr != kCVReturnSuccess || !pb) return NULL;

    const OSType actualFmt = CVPixelBufferGetPixelFormatType(pb);
    const uint32_t actualW = (uint32_t)CVPixelBufferGetWidth(pb);
    const uint32_t actualH = (uint32_t)CVPixelBufferGetHeight(pb);

    /* Phase 1 outputs constant solid-color frames (Front=WHITE, Back=BLUE). Recycled
     * pool IOSurfaces whose ID and modification seed are unchanged still hold the exact
     * pixels we filled, so skip redundant 18-31 MB CPU memsets per frame. */
    IOSurfaceRef surf = CVPixelBufferGetIOSurface(pb);
    const uint32_t surfID = surf ? IOSurfaceGetID(surf) : 0u;
    const uint32_t surfSeed = surf ? IOSurfaceGetSeed(surf) : 0u;
    bool alreadyFilled = false;
    if (surfID != 0u && !stillOnly) {
        for (uint32_t i = 0; i < st->filledCacheCount; i++) {
            const NuwaFilledSurfaceEntry *e = &st->filledCache[i];
            if (e->surfaceID == surfID && e->surfaceSeed == surfSeed &&
                e->fmt == actualFmt && e->w == actualW && e->h == actualH &&
                e->isFront == st->isFront) {
                alreadyFilled = true;
                break;
            }
        }
    }

    if (!alreadyFilled) {
        if (CVPixelBufferLockBaseAddress(pb, 0) == kCVReturnSuccess) {
            if (CVPixelBufferIsPlanar(pb) && CVPixelBufferGetPlaneCount(pb) >= 2) {
                uint8_t *yPlane = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
                size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
                uint8_t *uvPlane = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
                size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
                if (!yPlane || yStride < actualW) {
                    static uint32_t sStrideWarn = 0;
                    if (__atomic_fetch_add(&sStrideWarn, 1u, __ATOMIC_RELAXED) < 8u) {
                        nuwa_cam_log("stream(%s) WARN planar fill skipped fmt=0x%08x %ux%u yPlane=%p yStride=%zu uvStride=%zu",
                                     st->isFront ? "Front-WHITE" : "Back-BLUE",
                                     (unsigned)actualFmt, actualW, actualH, yPlane, yStride, uvStride);
                    }
                }
                if (nuwa_camera_is_10bit_biplanar(actualFmt)) {
                    nuwa_camera_fill_nv12_10bit(yPlane, yStride, uvPlane, uvStride,
                                                actualW, actualH, actualFmt, st->isFront ? 1 : 0);
                } else {
                    nuwa_camera_fill_nv12(yPlane, yStride, uvPlane, uvStride,
                                          actualW, actualH, actualFmt, st->isFront ? 1 : 0);
                }
            } else {
                uint8_t *base = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
                size_t stride = CVPixelBufferGetBytesPerRow(pb);
                if (actualFmt == NUWA_PIXFMT_BGRA && stride >= (size_t)actualW * 4u) {
                    nuwa_camera_fill_bgra(base, stride, actualW, actualH, st->isFront ? 1 : 0);
                } else if (base && stride > 0 && actualH > 0) {
                    memset(base, st->isFront ? 0xFF : 0x00, stride * (size_t)actualH);
                }
            }
            CVPixelBufferUnlockBaseAddress(pb, 0);
            if (surf && surfID != 0u && !stillOnly) {
                const uint32_t newSeed = IOSurfaceGetSeed(surf);
                uint32_t slot = st->filledCacheCount;
                for (uint32_t i = 0; i < st->filledCacheCount; i++) {
                    if (st->filledCache[i].surfaceID == surfID) {
                        slot = i;
                        break;
                    }
                }
                if (slot >= NUWA_FILLED_CACHE_CAP) {
                    slot = st->filledCacheCursor % NUWA_FILLED_CACHE_CAP;
                    st->filledCacheCursor++;
                } else if (slot == st->filledCacheCount) {
                    st->filledCacheCount++;
                }
                st->filledCache[slot] = (NuwaFilledSurfaceEntry){
                    .surfaceID = surfID,
                    .surfaceSeed = newSeed,
                    .fmt = actualFmt,
                    .w = actualW,
                    .h = actualH,
                    .isFront = st->isFront,
                };
            }
        }
    } else {
        __atomic_fetch_add(&st->fillCacheHits, 1ULL, __ATOMIC_RELAXED);
    }

    int32_t cs = 0;
    if ([cfg isKindOfClass:NSDictionary.class] && [cfg[@"ColorSpace"] respondsToSelector:@selector(intValue)]) {
        cs = [cfg[@"ColorSpace"] intValue];
    }
    NSDictionary *colorInfo = nuwa_color_info_for_params(outputID ?: @"PrimaryScaler", actualFmt,
                                                         (int32_t)actualW, (int32_t)actualH, cs);
    CVBufferSetAttachments(pb, (__bridge CFDictionaryRef)colorInfo, kCVAttachmentMode_ShouldPropagate);
    return pb;
}

static void nuwa_deliver_frame(NuwaStreamStorage *st, bool stillOnly, NSDictionary *stillOpts) {
    @autoreleasepool {
    NSDictionary *enabled = nil;
    NSDictionary *configs = nil;
    NSDictionary *handlers = nil;
    NSDictionary *pools = nil;
    CMBufferQueueRef stillQ = NULL;
    int32_t fmtIdx = 0;
    double maxFps = 30.0;
    os_unfair_lock_lock(&st->lock);
    if (st->invalidated || (!stillOnly && !st->running)) {
        os_unfair_lock_unlock(&st->lock);
        return;
    }
    fmtIdx = st->formatIndex;
    maxFps = st->maxFps;
    enabled = st->outputsEnabled ? [(__bridge NSDictionary *)st->outputsEnabled copy] : nil;
    configs = st->outputConfigs ? [(__bridge NSDictionary *)st->outputConfigs copy] : nil;
    handlers = st->outputHandlers ? [(__bridge NSDictionary *)st->outputHandlers copy] : nil;
    pools = st->bufferPools ? [(__bridge NSDictionary *)st->bufferPools copy] : nil;
    if (stillOnly && st->stillBufferQueue) {
        stillQ = (CMBufferQueueRef)CFRetain(st->stillBufferQueue);
    }
    os_unfair_lock_unlock(&st->lock);

    CMTime pts = CMClockGetTime(CMClockGetHostTimeClock());
    bool delivered = false;
    if (handlers && handlers.count > 0) {
        for (NSString *outID in handlers) {
            if (stillOnly) {
                if (![outID isEqualToString:@"StillImage"]) continue;
            } else {
                if (![outID isEqualToString:@"PrimaryScaler"] &&
                    ![outID isEqualToString:@"SecondaryScaler"] &&
                    ![outID isEqualToString:@"IntermediateTap"]) {
                    continue;
                }
            }
            if (!stillOnly && enabled && enabled.count > 0) {
                id enObj = enabled[outID];
                if (!enObj || enObj == [NSNull null] ||
                    ([enObj respondsToSelector:@selector(boolValue)] && ![enObj boolValue])) {
                    continue;
                }
            }

            NSDictionary *outHandlers = handlers[outID];
            if (![outHandlers isKindOfClass:NSDictionary.class]) continue;
            id pbBlockObj = outHandlers[@"PixelBufferHandler"];
            if (pbBlockObj == [NSNull null]) pbBlockObj = nil;
            id sbBlockObj = outHandlers[@"SampleBufferHandler"];
            if (sbBlockObj == [NSNull null]) sbBlockObj = nil;
            if (!sbBlockObj) {
                sbBlockObj = outHandlers[@"DataBufferHandler"];
                if (sbBlockObj == [NSNull null]) sbBlockObj = nil;
            }
            if (!pbBlockObj && !sbBlockObj) continue;

            NSDictionary *cfg = [configs isKindOfClass:NSDictionary.class] ? configs[outID] : nil;
            CVPixelBufferPoolRef pool = NULL;
            if ([pools isKindOfClass:NSDictionary.class]) {
                id pObj = pools[outID];
                if (pObj && CFGetTypeID((__bridge CFTypeRef)pObj) == CVPixelBufferPoolGetTypeID()) {
                    pool = (__bridge CVPixelBufferPoolRef)pObj;
                }
            }
            if (!pool && [cfg isKindOfClass:NSDictionary.class]) {
                id pObj = cfg[@"BufferPool"];
                if (pObj && CFGetTypeID((__bridge CFTypeRef)pObj) == CVPixelBufferPoolGetTypeID()) {
                    pool = (__bridge CVPixelBufferPoolRef)pObj;
                }
            }

            CVPixelBufferRef pb = nuwa_create_filled_pixel_buffer(st, outID, cfg, pool, stillOnly);
            if (!pb) continue;

            if (!stillOnly) {
                os_unfair_lock_lock(&st->lock);
                bool activeNow = !st->invalidated && st->running;
                os_unfair_lock_unlock(&st->lock);
                if (!activeNow) {
                    CFRelease(pb);
                    break;
                }
            }

            uint64_t seq = __atomic_load_n(&st->framesSent, __ATOMIC_RELAXED) + 1ULL;
            NSMutableDictionary *meta = nuwa_make_frame_metadata(st->isFront, fmtIdx, maxFps, pts, seq);
            if (stillOnly && [stillOpts isKindOfClass:NSDictionary.class]) {
                for (NSString *sk in @[ @"SettingsID", @"CaptureSettingsID", @"StillImageCaptureType", @"CaptureType" ]) {
                    if (stillOpts[sk]) meta[sk] = stillOpts[sk];
                }
            }
            CVBufferSetAttachment(pb, CFSTR("MetadataDictionary"), (__bridge CFDictionaryRef)meta,
                                  kCVAttachmentMode_ShouldPropagate);

            bool sentThisOut = false;
            if (pbBlockObj) {
                NuwaPixelBufferHandler h = (NuwaPixelBufferHandler)pbBlockObj;
                h(pb, pts);
                sentThisOut = true;
            } else if (sbBlockObj) {
                CMVideoFormatDescriptionRef fdesc = NULL;
                if (CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pb, &fdesc) == noErr && fdesc) {
                    CMSampleTimingInfo timing = {
                        .duration = CMTimeMake(1, 30),
                        .presentationTimeStamp = pts,
                        .decodeTimeStamp = kCMTimeInvalid,
                    };
                    CMSampleBufferRef sbuf = NULL;
                    if (CMSampleBufferCreateForImageBuffer(kCFAllocatorDefault, pb, true, NULL, NULL, fdesc, &timing, &sbuf) == noErr && sbuf) {
                        CMSetAttachment(sbuf, CFSTR("MetadataDictionary"), (__bridge CFDictionaryRef)meta,
                                        kCMAttachmentMode_ShouldPropagate);
                        NuwaSampleBufferHandler h = (NuwaSampleBufferHandler)sbBlockObj;
                        h(sbuf);
                        CFRelease(sbuf);
                        sentThisOut = true;
                    }
                    CFRelease(fdesc);
                }
            }
            OSType pbFmt = CVPixelBufferGetPixelFormatType(pb);
            unsigned pbW = (unsigned)CVPixelBufferGetWidth(pb);
            unsigned pbH = (unsigned)CVPixelBufferGetHeight(pb);
            int pbPlanar = CVPixelBufferIsPlanar(pb) ? 1 : 0;
            unsigned long pbPlanes = (unsigned long)CVPixelBufferGetPlaneCount(pb);
            CFRelease(pb);

            if (sentThisOut) {
                delivered = true;
                uint64_t n = __atomic_add_fetch(&st->framesSent, 1ULL, __ATOMIC_RELAXED);
                uint64_t sn = stillOnly ? 0ULL : __atomic_add_fetch(&st->startFramesSent, 1ULL, __ATOMIC_RELAXED);
                if (stillOnly || sn == 1ULL || sn == 15ULL || (sn % 300ULL) == 0ULL) {
                    uint8_t b0 = (uint8_t)((pbFmt >> 24) & 0xffu);
                    uint8_t b1 = (uint8_t)((pbFmt >> 16) & 0xffu);
                    uint8_t b2 = (uint8_t)((pbFmt >> 8) & 0xffu);
                    uint8_t b3 = (uint8_t)(pbFmt & 0xffu);
                    nuwa_cam_log("stream(%s) delivered frame #%llu (sess=%llu) out=%s still=%d fmt=%c%c%c%c(0x%08x) %ux%u planar=%d/%lu pool=%d",
                                 st->isFront ? "Front-WHITE" : "Back-BLUE",
                                 (unsigned long long)n, (unsigned long long)sn,
                                 outID.UTF8String ?: "?", stillOnly ? 1 : 0,
                                 (b0 >= 32 && b0 < 127) ? (char)b0 : '?',
                                 (b1 >= 32 && b1 < 127) ? (char)b1 : '?',
                                 (b2 >= 32 && b2 < 127) ? (char)b2 : '?',
                                 (b3 >= 32 && b3 < 127) ? (char)b3 : '?',
                                 (unsigned)pbFmt,
                                 pbW, pbH, pbPlanar, pbPlanes, pool != NULL ? 1 : 0);
                }
                if (stillOnly && pool) {
                    CVPixelBufferPoolFlush(pool, kCVPixelBufferPoolFlushExcessBuffers);
                }
            }
        }
    }

    if (stillOnly && stillQ) {
        if (!delivered) {
            CVPixelBufferRef pb = nuwa_create_filled_pixel_buffer(st, @"StillImage", nil, NULL, true);
            if (pb) {
                uint64_t seq = __atomic_load_n(&st->framesSent, __ATOMIC_RELAXED) + 1ULL;
                NSMutableDictionary *meta = nuwa_make_frame_metadata(st->isFront, fmtIdx, maxFps, pts, seq);
                if ([stillOpts isKindOfClass:NSDictionary.class]) {
                    for (NSString *sk in @[ @"SettingsID", @"CaptureSettingsID", @"StillImageCaptureType", @"CaptureType" ]) {
                        if (stillOpts[sk]) meta[sk] = stillOpts[sk];
                    }
                }
                CVBufferSetAttachment(pb, CFSTR("MetadataDictionary"), (__bridge CFDictionaryRef)meta,
                                      kCVAttachmentMode_ShouldPropagate);
                CMVideoFormatDescriptionRef fdesc = NULL;
                if (CMVideoFormatDescriptionCreateForImageBuffer(kCFAllocatorDefault, pb, &fdesc) == noErr && fdesc) {
                    CMSampleTimingInfo timing = {
                        .duration = CMTimeMake(1, 30),
                        .presentationTimeStamp = pts,
                        .decodeTimeStamp = kCMTimeInvalid,
                    };
                    CMSampleBufferRef sbuf = NULL;
                    if (CMSampleBufferCreateForImageBuffer(kCFAllocatorDefault, pb, true, NULL, NULL, fdesc, &timing, &sbuf) == noErr && sbuf) {
                        CMSetAttachment(sbuf, CFSTR("MetadataDictionary"), (__bridge CFDictionaryRef)meta,
                                        kCMAttachmentMode_ShouldPropagate);
                        (void)CMBufferQueueEnqueue(stillQ, sbuf);
                        CFRelease(sbuf);
                        nuwa_cam_log("stream(%s) enqueued still frame into StillImageBufferQueue",
                                     st->isFront ? "Front-WHITE" : "Back-BLUE");
                    }
                    CFRelease(fdesc);
                }
                CFRelease(pb);
            }
        }
        CFRelease(stillQ);
    }
    } /* @autoreleasepool */
}

static void nuwa_stream_stop_timer_locked(NuwaStreamStorage *st) {
    if (st->timer) {
        dispatch_source_t t = (dispatch_source_t)CFBridgingRelease(st->timer);
        st->timer = NULL;
        dispatch_source_cancel(t);
    }
    st->running = false;
}

static void nuwa_stream_invalidate(NuwaBaseObjectRef obj) {
    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return;
    os_unfair_lock_lock(&st->lock);
    st->invalidated = true;
    nuwa_stream_stop_timer_locked(st);
    os_unfair_lock_unlock(&st->lock);
}

static void nuwa_stream_finalize(NuwaBaseObjectRef obj) {
    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return;
    nuwa_stream_invalidate(obj);
    if (st->portType) { CFRelease(st->portType); st->portType = NULL; }
    if (st->supportedProps) { CFRelease(st->supportedProps); st->supportedProps = NULL; }
    if (st->supportedFormats) { CFRelease(st->supportedFormats); st->supportedFormats = NULL; }
    if (st->moduleInfo) { CFRelease(st->moduleInfo); st->moduleInfo = NULL; }
    if (st->outputsEnabled) { CFRelease(st->outputsEnabled); st->outputsEnabled = NULL; }
    if (st->outputConfigs) { CFRelease(st->outputConfigs); st->outputConfigs = NULL; }
    if (st->outputHandlers) { CFRelease(st->outputHandlers); st->outputHandlers = NULL; }
    if (st->bufferPools) { CFRelease(st->bufferPools); st->bufferPools = NULL; }
    if (st->stillBufferQueue) { CFRelease(st->stillBufferQueue); st->stillBufferQueue = NULL; }
    if (st->extraProps) { CFRelease(st->extraProps); st->extraProps = NULL; }
    if (st->queue) {
        dispatch_queue_t q = (dispatch_queue_t)CFBridgingRelease(st->queue);
        st->queue = NULL;
        dispatch_sync(q, ^{});
    }
}

static CFStringRef nuwa_stream_copy_debug(NuwaBaseObjectRef obj) {
    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(obj);
    return CFStringCreateWithFormat(kCFAllocatorDefault, NULL, CFSTR("<NuwaCaptureStream %p %s>"),
                                    obj, (st && st->isFront) ? "Front-WHITE" : "Back-BLUE");
}

static NSDictionary *nuwa_default_output_configs(void);

static OSStatus nuwa_stream_copy_property(NuwaBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *valueOut) {
    (void)alloc;
    if (!obj || !key || !valueOut) return kNuwaErrParam;
    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return kNuwaErrParam;
    os_unfair_lock_lock(&st->lock);
    if (st->invalidated) {
        os_unfair_lock_unlock(&st->lock);
        return kNuwaErrInvalidated;
    }

    CFTypeRef val = NULL;
    OSStatus err = noErr;
    NSString *k = (__bridge NSString *)key;
    if ([k isEqualToString:@"PortType"]) {
        val = st->portType ? CFRetain(st->portType) : NULL;
    } else if ([k isEqualToString:@"SupportedPropertiesDictionary"]) {
        val = st->supportedProps ? CFRetain(st->supportedProps) : NULL;
    } else if ([k isEqualToString:@"SupportedFormatsArray"]) {
        val = st->supportedFormats ? CFRetain(st->supportedFormats) : NULL;
    } else if ([k isEqualToString:@"FormatIndex"]) {
        val = CFBridgingRetain(@(st->formatIndex));
    } else if ([k isEqualToString:@"MinimumFrameRate"]) {
        val = CFBridgingRetain(@(st->minFps));
    } else if ([k isEqualToString:@"MaximumFrameRate"]) {
        val = CFBridgingRetain(@(st->maxFps));
    } else if ([k isEqualToString:@"MaximumAllowedFrameRate"]) {
        val = CFBridgingRetain(@(st->maxAllowedFps));
    } else if ([k isEqualToString:@"ModuleInfo"]) {
        val = st->moduleInfo ? CFRetain(st->moduleInfo) : NULL;
    } else if ([k isEqualToString:@"SensorID"]) {
        val = CFBridgingRetain(st->isFront ? @0x0514 : @0x0703);
    } else if ([k isEqualToString:@"FocalLength"]) {
        val = CFBridgingRetain(st->isFront ? @(2.22f) : @(4.25f));
    } else if ([k isEqualToString:@"LensFNumber"]) {
        val = CFBridgingRetain(st->isFront ? @(1.9f) : @(1.6f));
    } else if ([k isEqualToString:@"PixelSize"]) {
        /* Required by BWFigVideoCaptureStream init (0.0 < pixelSize < 100.0 microns). */
        val = CFBridgingRetain(st->isFront ? @(1.0f) : @(1.22f));
    } else if ([k isEqualToString:@"SensorDimensions"]) {
        val = CFBridgingRetain(st->isFront
                                   ? @{ @"width": @4032, @"height": @3024 }
                                   : @{ @"width": @4224, @"height": @3024 });
    } else if ([k isEqualToString:@"AEMaxGain"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@(16.0f));
        } else {
            val = CFBridgingRetain(@(16.0f));
        }
    } else if ([k isEqualToString:@"MemoryPoolID"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@0);
        } else {
            val = CFBridgingRetain(@0);
        }
    } else if ([k isEqualToString:@"WhiteBalanceGain"]) {
        val = CFBridgingRetain(@{ @"Red": @1.0f, @"Green": @1.0f, @"Blue": @1.0f });
    } else if ([k isEqualToString:@"SupportedColorSpaces"]) {
        val = CFBridgingRetain(@[ @0 ]);
    } else if ([k isEqualToString:@"VideoOutputsColorInfo"]) {
        NSArray<NSString *> *outs = @[
            @"PrimaryScaler",
            @"SecondaryScaler",
            @"IntermediateTap",
            @"StillImage",
            @"StillImageIntermediateTap",
            @"StillImageRaw",
            @"Raw",
            @"ProResRaw",
            @"HueMap",
        ];
        NSMutableDictionary *colorMap = [NSMutableDictionary dictionaryWithCapacity:outs.count];
        for (NSString *outID in outs) {
            colorMap[outID] = nuwa_color_info_for_output(st, outID);
        }
        val = CFBridgingRetain([colorMap copy]);
    } else if ([k isEqualToString:@"GeometricDistortionCorrectedRects"]) {
        /* Verified from CMCapture!csu_createResolvedStreamFormatsDict (0x1b07b5780..0x1b07b57a4,
         * 0x1b07b70e0 -> 0x1b07b5980): FigCaptureSourceBackingsProvider requires rects[@"PrimaryScaler"]
         * (non-nil CGRect dictionary representation parsed via FigCFDictionaryGetCGRectIfPresent at
         * 0x1b05aee5c / 0x1b0967ab0, where height / nativeHeight <= 1.0). Returning @{} caused
         * Fig assert "gdcRectForPrimaryScaler" -> [resolvedStreamFormats removeAllObjects], leaving
         * FrontSuperWide with 0 formats and crashing Camera.app in AVCaptureMultiCamSession. */
        const NuwaStreamFormatSpec *table = st->isFront ? kNuwaFrontFormats : kNuwaBackFormats;
        const size_t count = st->isFront ? (sizeof(kNuwaFrontFormats) / sizeof(kNuwaFrontFormats[0]))
                                         : (sizeof(kNuwaBackFormats) / sizeof(kNuwaBackFormats[0]));
        size_t idx = (st->formatIndex >= 0 && (size_t)st->formatIndex < count) ? (size_t)st->formatIndex : 0u;
        int32_t outW = (table[idx].fesW > 0) ? table[idx].fesW : table[idx].sensorW;
        int32_t outH = (table[idx].fesH > 0) ? table[idx].fesH : table[idx].sensorH;
        if (st->outputConfigs && [(__bridge id)st->outputConfigs isKindOfClass:NSDictionary.class]) {
            id psRaw = ((__bridge NSDictionary *)st->outputConfigs)[@"PrimaryScaler"];
            if ([psRaw isKindOfClass:NSDictionary.class]) {
                NSDictionary *ps = (NSDictionary *)psRaw;
                int32_t cfgW = [ps[@"Width"] respondsToSelector:@selector(intValue)] ? [ps[@"Width"] intValue] : 0;
                int32_t cfgH = [ps[@"Height"] respondsToSelector:@selector(intValue)] ? [ps[@"Height"] intValue] : 0;
                if (cfgW > 0 && cfgH > 0) {
                    outW = cfgW;
                    outH = cfgH;
                }
            }
        }
        NSDictionary *rect = @{
            @"X": @0.0,
            @"Y": @0.0,
            @"Width": @((double)outW),
            @"Height": @((double)outH),
        };
        val = CFBridgingRetain(@{
            @"PrimaryScaler": rect,
            @"SecondaryScaler": rect,
            @"StillImage": rect,
            @"IntermediateTap": rect,
        });
    } else if ([k isEqualToString:@"StyleEngineConfigurations"] ||
               [k isEqualToString:@"HistogramParams"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@{});
        } else {
            val = CFBridgingRetain(@{});
        }
    } else if ([k isEqualToString:@"SensorRawOutputBufferPoolRequirements"]) {
        val = CFBridgingRetain(nuwa_sensor_raw_pool_requirements(st));
    } else if ([k isEqualToString:@"ActiveNondisruptiveSwitchingFormatsSensorRawOutputBufferPoolRequirements"]) {
        val = CFBridgingRetain(@[ nuwa_sensor_raw_pool_requirements(st) ]);
    } else if ([k isEqualToString:@"SensorRawOutputBufferPool"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : NULL;
        }
    } else if ([k isEqualToString:@"SensorRawOutputBufferPools"] ||
               [k isEqualToString:@"SensorRawOutputRetainedBufferCounts"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@{});
        } else {
            val = CFBridgingRetain(@{});
        }
    } else if ([k isEqualToString:@"SensorRawOutputRetainedBufferCount"] ||
               [k isEqualToString:@"SceneClassifierVersion"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@0);
        } else {
            val = CFBridgingRetain(@0);
        }
    } else if ([k isEqualToString:@"MaximumFrameRateForSensorRawOutputBufferPoolRequirements"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@(st->maxFps));
        } else {
            val = CFBridgingRetain(@(st->maxFps));
        }
    } else if ([k isEqualToString:@"MaxZoomFactor"]) {
        val = CFBridgingRetain(@16.0);
    } else if ([k isEqualToString:@"CameraChannelIndex"]) {
        val = CFBridgingRetain(st->isFront ? @1 : @0);
    } else if ([k isEqualToString:@"MaxExposureDuration"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@(1.0 / 30.0));
        } else {
            val = CFBridgingRetain(@(1.0 / 30.0));
        }
    } else if ([k isEqualToString:@"Streaming_YCbCrMatrix"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFRetain(kCVImageBufferYCbCrMatrix_ITU_R_709_2);
        } else {
            val = CFRetain(kCVImageBufferYCbCrMatrix_ITU_R_709_2);
        }
    } else if ([k isEqualToString:@"ZoomFactor"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@1.0);
        } else {
            val = CFBridgingRetain(@1.0);
        }
    } else if ([k isEqualToString:@"ColorSpace"] ||
               [k isEqualToString:@"VideoStabilizationStrength"] ||
               [k isEqualToString:@"AEStability"] ||
               [k isEqualToString:@"AEConvergenceSpeed"] ||
               [k isEqualToString:@"ExposureBias"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@0);
        } else {
            val = CFBridgingRetain(@0);
        }
    } else if ([k isEqualToString:@"ExposureMode"] ||
               [k isEqualToString:@"FocusMode"] ||
               [k isEqualToString:@"WhiteBalanceMode"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@2);
        } else {
            val = CFBridgingRetain(@2);
        }
    } else if ([k isEqualToString:@"FlashMode"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@"ForceFlashOff");
        } else {
            val = CFBridgingRetain(@"ForceFlashOff");
        }
    } else if ([k isEqualToString:@"FrameMetadataEnabled"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFRetain(kCFBooleanTrue);
        } else {
            val = CFRetain(kCFBooleanTrue);
        }
    } else if ([k isEqualToString:@"ClientPriority"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@0);
        } else {
            val = CFBridgingRetain(@0);
        }
    } else if ([k isEqualToString:@"VideoOutputsEnabled"]) {
        val = st->outputsEnabled ? CFRetain(st->outputsEnabled) : CFBridgingRetain(@{});
    } else if ([k isEqualToString:@"VideoOutputConfigurations"]) {
        val = st->outputConfigs ? CFRetain(st->outputConfigs) : CFBridgingRetain(nuwa_default_output_configs());
    } else if ([k isEqualToString:@"VideoOutputHandlers"]) {
        val = st->outputHandlers ? CFRetain(st->outputHandlers) : CFBridgingRetain(@{});
    } else if ([k isEqualToString:@"BufferPoolsByOutput"]) {
        val = st->bufferPools ? CFRetain(st->bufferPools) : CFBridgingRetain(@{});
    } else if ([k isEqualToString:@"StillImageBufferQueue"]) {
        val = st->stillBufferQueue ? CFRetain(st->stillBufferQueue) : NULL;
    } else if ([k isEqualToString:@"MultipleOutputSupportEnabled"]) {
        val = CFRetain(st->multiOutputEnabled ? kCFBooleanTrue : kCFBooleanFalse);
    } else if ([k isEqualToString:@"Clock"]) {
        val = CFRetain(CMClockGetHostTimeClock());
    } else if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
        CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
        val = found ? CFRetain(found) : NULL;
    } else {
        err = kNuwaErrNotSupported;
    }
    os_unfair_lock_unlock(&st->lock);

    if (err == noErr) {
        *(CFTypeRef *)valueOut = val;
    } else {
        nuwa_log_unknown_prop(st->isFront ? "StreamFront" : "StreamBack", "copyProp", key);
    }
    return err;
}

static void nuwa_cf_replace(CFTypeRef *slot, CFTypeRef value) {
    CFTypeRef next = value ? CFRetain(value) : NULL;
    if (*slot) CFRelease(*slot);
    *slot = next;
}

typedef struct {
    bool copyBlocks;
} NuwaCfMergeCtx;

static NuwaDictIncomingKind nuwa_cf_classify_incoming(void *ctx, const void *val) {
    (void)ctx;
    if (!val) return NUWA_DICT_INCOMING_CLEAR;
    CFTypeRef ref = (CFTypeRef)val;
    if (ref == kCFNull || CFGetTypeID(ref) == CFNullGetTypeID()) {
        return NUWA_DICT_INCOMING_CLEAR;
    }
    if (CFGetTypeID(ref) == CFDictionaryGetTypeID()) {
        return NUWA_DICT_INCOMING_DICT;
    }
    return NUWA_DICT_INCOMING_IGNORE;
}

static NuwaDictValKind nuwa_cf_classify_value(void *ctx, const void *val) {
    NuwaCfMergeCtx *mctx = (NuwaCfMergeCtx *)ctx;
    if (!val) return NUWA_DICT_VAL_NULL;
    CFTypeRef ref = (CFTypeRef)val;
    /* Pointer compare only: VideoOutputHandlers sub-values are ObjC blocks and
     * CFGetTypeID() is undefined for non-CF objects (NSNull is kCFNull). */
    if (ref == kCFNull) return NUWA_DICT_VAL_NULL;
    if (mctx && mctx->copyBlocks) {
        id obj = (__bridge id)ref;
        Class blockCls = objc_getClass("NSBlock");
        if (blockCls && [obj isKindOfClass:blockCls]) return NUWA_DICT_VAL_SCALAR;
        if ([obj isKindOfClass:NSDictionary.class]) {
            return (((NSDictionary *)obj).count == 0) ? NUWA_DICT_VAL_EMPTY_DICT : NUWA_DICT_VAL_DICT;
        }
        return NUWA_DICT_VAL_SCALAR;
    }
    if (CFGetTypeID(ref) == CFNullGetTypeID()) {
        return NUWA_DICT_VAL_NULL;
    }
    if (CFGetTypeID(ref) == CFDictionaryGetTypeID()) {
        return (CFDictionaryGetCount((CFDictionaryRef)ref) == 0)
                   ? NUWA_DICT_VAL_EMPTY_DICT
                   : NUWA_DICT_VAL_DICT;
    }
    return NUWA_DICT_VAL_SCALAR;
}

static void *nuwa_cf_mutable_copy_or_new(void *ctx, const void *existing_dict) {
    (void)ctx;
    if (existing_dict && CFGetTypeID((CFTypeRef)existing_dict) == CFDictionaryGetTypeID()) {
        return (void *)CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, (CFDictionaryRef)existing_dict);
    }
    return (void *)CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                             &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
}

static const void *nuwa_cf_dict_get(void *ctx, const void *dict, const void *key) {
    (void)ctx;
    if (!dict || !key) return NULL;
    return CFDictionaryGetValue((CFDictionaryRef)dict, key);
}

static void nuwa_cf_dict_set(void *ctx, void *mut_dict, const void *key, const void *val) {
    NuwaCfMergeCtx *mctx = (NuwaCfMergeCtx *)ctx;
    if (!mut_dict || !key || !val) return;
    if (mctx && mctx->copyBlocks) {
        Class blockCls = objc_getClass("NSBlock");
        id obj = (__bridge id)val;
        if (blockCls && [obj isKindOfClass:blockCls]) {
            id copied = [obj copy];
            if (copied) {
                CFDictionarySetValue((CFMutableDictionaryRef)mut_dict, key, (__bridge CFTypeRef)copied);
                return;
            }
        }
    }
    CFDictionarySetValue((CFMutableDictionaryRef)mut_dict, key, val);
}

static void nuwa_cf_dict_remove(void *ctx, void *mut_dict, const void *key) {
    (void)ctx;
    if (!mut_dict || !key) return;
    CFDictionaryRemoveValue((CFMutableDictionaryRef)mut_dict, key);
}

static size_t nuwa_cf_dict_count(void *ctx, const void *dict) {
    (void)ctx;
    if (!dict) return 0u;
    CFIndex n = CFDictionaryGetCount((CFDictionaryRef)dict);
    return (n > 0) ? (size_t)n : 0u;
}

typedef struct {
    NuwaDictIterFn fn;
    void *cb_ctx;
} NuwaCfApplierCtx;

static void nuwa_cf_applier(const void *key, const void *val, void *raw_ctx) {
    NuwaCfApplierCtx *actx = (NuwaCfApplierCtx *)raw_ctx;
    actx->fn(key, val, actx->cb_ctx);
}

static void nuwa_cf_dict_for_each(void *ctx, const void *dict, NuwaDictIterFn fn, void *cb_ctx) {
    (void)ctx;
    if (!dict || !fn) return;
    NuwaCfApplierCtx actx = { .fn = fn, .cb_ctx = cb_ctx };
    CFDictionaryApplyFunction((CFDictionaryRef)dict, nuwa_cf_applier, &actx);
}

static const void *nuwa_cf_finalize_immutable(void *ctx, void *mut_dict) {
    (void)ctx;
    if (!mut_dict) return NULL;
    CFDictionaryRef imm = CFDictionaryCreateCopy(kCFAllocatorDefault, (CFDictionaryRef)mut_dict);
    CFRelease((CFTypeRef)mut_dict);
    return (const void *)imm;
}

static void nuwa_cf_release_mutable(void *ctx, void *mut_dict) {
    (void)ctx;
    if (mut_dict) {
        CFRelease((CFTypeRef)mut_dict);
    }
}

static void nuwa_cf_release_immutable(void *ctx, const void *dict) {
    (void)ctx;
    if (dict) {
        CFRelease((CFTypeRef)dict);
    }
}

static void nuwa_cf_merge_dict(CFTypeRef *slot,
                               CFTypeRef incoming,
                               bool mergeSubdicts,
                               CFTypeRef *oldOut) {
    if (oldOut) *oldOut = NULL;
    if (!slot) return;
    NuwaCfMergeCtx mctx = { .copyBlocks = mergeSubdicts };
    const NuwaDictMergeOps ops = {
        .ctx = &mctx,
        .classify_incoming = nuwa_cf_classify_incoming,
        .classify_value = nuwa_cf_classify_value,
        .mutable_copy_or_new = nuwa_cf_mutable_copy_or_new,
        .dict_get = nuwa_cf_dict_get,
        .dict_set = nuwa_cf_dict_set,
        .dict_remove = nuwa_cf_dict_remove,
        .dict_count = nuwa_cf_dict_count,
        .dict_for_each = nuwa_cf_dict_for_each,
        .finalize_immutable = nuwa_cf_finalize_immutable,
        .release_mutable = nuwa_cf_release_mutable,
        .release_immutable = nuwa_cf_release_immutable,
    };
    const void *merged = NULL;
    NuwaDictMergeStatus status = nuwa_dict_merge_apply(&ops, *slot, incoming, mergeSubdicts, &merged);
    if (status == NUWA_DICT_MERGE_UNCHANGED) {
        return;
    }
    CFTypeRef old = *slot;
    *slot = (status == NUWA_DICT_MERGE_UPDATED) ? (CFTypeRef)merged : NULL;
    if (old) {
        if (oldOut) {
            *oldOut = old;
        } else {
            CFRelease(old);
        }
    }
}

static NSArray<NSString *> *nuwa_sorted_string_keys(NSDictionary *dict) {
    if (![dict isKindOfClass:NSDictionary.class] || dict.count == 0) return @[];
    NSMutableArray<NSString *> *keys = [NSMutableArray arrayWithCapacity:dict.count];
    for (id k in dict) {
        if ([k isKindOfClass:NSString.class]) {
            [keys addObject:(NSString *)k];
        }
    }
    [keys sortUsingSelector:@selector(compare:)];
    return keys;
}

static NSString *nuwa_format_dict_keys(CFTypeRef ref, bool showNullTag) {
    if (!ref) return showNullTag ? @"(null)" : @"-";
    if (ref == kCFNull || CFGetTypeID(ref) == CFNullGetTypeID()) {
        return showNullTag ? @"<null>" : @"-";
    }
    if (CFGetTypeID(ref) != CFDictionaryGetTypeID()) {
        return showNullTag ? @"<non-dict>" : @"-";
    }
    NSArray<NSString *> *keys = nuwa_sorted_string_keys((__bridge NSDictionary *)ref);
    return (keys.count > 0) ? [keys componentsJoinedByString:@","] : @"-";
}

static NSString *nuwa_format_handler_detail(CFTypeRef ref) {
    if (!ref || CFGetTypeID(ref) != CFDictionaryGetTypeID()) return @"-";
    NSDictionary *d = (__bridge NSDictionary *)ref;
    NSArray<NSString *> *keys = nuwa_sorted_string_keys(d);
    if (keys.count == 0) return @"-";
    NSMutableArray<NSString *> *parts = [NSMutableArray arrayWithCapacity:keys.count];
    NSUInteger total = 0;
    for (NSString *outID in keys) {
        id sub = d[outID];
        if (![sub isKindOfClass:NSDictionary.class]) continue;
        NSArray<NSString *> *subKeys = nuwa_sorted_string_keys((NSDictionary *)sub);
        NSString *piece = [NSString stringWithFormat:@"%@:%@", outID,
                           subKeys.count > 0 ? [subKeys componentsJoinedByString:@","] : @"-"];
        total += piece.length + 1u;
        if (total > 360u) {
            [parts addObject:@"..."];
            break;
        }
        [parts addObject:piece];
    }
    return (parts.count > 0) ? [parts componentsJoinedByString:@"|"] : @"-";
}

static NSString *nuwa_format_enabled_dict(CFTypeRef ref, bool showNullTag) {
    if (!ref) return showNullTag ? @"(null)" : @"-";
    if (ref == kCFNull || CFGetTypeID(ref) == CFNullGetTypeID()) {
        return showNullTag ? @"<null>" : @"-";
    }
    if (CFGetTypeID(ref) != CFDictionaryGetTypeID()) {
        return showNullTag ? @"<non-dict>" : @"-";
    }
    NSDictionary *d = (__bridge NSDictionary *)ref;
    NSArray<NSString *> *keys = nuwa_sorted_string_keys(d);
    if (keys.count == 0) return @"-";
    NSMutableArray<NSString *> *parts = [NSMutableArray arrayWithCapacity:keys.count];
    for (NSString *k in keys) {
        id v = d[k];
        if (!v || v == [NSNull null]) {
            [parts addObject:[NSString stringWithFormat:@"%@=null", k]];
        } else if ([v respondsToSelector:@selector(boolValue)]) {
            [parts addObject:[NSString stringWithFormat:@"%@=%d", k, [v boolValue] ? 1 : 0]];
        } else {
            [parts addObject:[NSString stringWithFormat:@"%@=?", k]];
        }
    }
    return [parts componentsJoinedByString:@","];
}

static NSDictionary *nuwa_default_meta_cfg(uint32_t pixfmt, bool isLtm, bool isDataBuf) {
    const uint32_t bpp = (pixfmt == NUWA_PIXFMT_BGRA) ? 4u : 1u;
    NSMutableDictionary *d = [NSMutableDictionary dictionaryWithDictionary:@{
        @"Width": @256,
        @"Height": @256,
        @"PixelFormat": @(pixfmt),
        @"BytesPerRow": @(256u * bpp),
        @"BufferPoolCountForCaptureStream": @4,
        @"BufferPoolBytesPerRowAlignmentRequirement": @64,
        @"BufferPoolPlaneAlignmentRequirement": @4096,
    }];
    if (isLtm) {
        d[@"PreLTMThumbnailEnabled"] = @NO;
        d[@"PostLTMThumbnailEnabled"] = @YES;
    }
    if (isDataBuf) {
        d[@"DataBufferSize"] = @65536;
    }
    return [d copy];
}

static NSDictionary *nuwa_default_output_configs(void) {
    NSDictionary *alignOnly = @{
        @"BufferPoolBytesPerRowAlignmentRequirement": @64,
        @"BufferPoolPlaneAlignmentRequirement": @4096,
    };
    NSDictionary *maskCfg = nuwa_default_meta_cfg(NUWA_PIXFMT_L008, false, false);
    NSDictionary *kpCfg = nuwa_default_meta_cfg(NUWA_PIXFMT_L008, false, true);
    NSDictionary *thumbCfg = nuwa_default_meta_cfg(NUWA_PIXFMT_BGRA, false, false);
    NSDictionary *ltmCfg = nuwa_default_meta_cfg(NUWA_PIXFMT_BGRA, true, false);
    /* Pre-populated hardware output configurations matching Apple H13ISP.mediacapture:
     * BWMultiStreamCameraSourceNode (0x1b0482494, 0x1b061061c, 0x1b06107a0, 0x1b0a0862c) queries
     * copyProperty("VideoOutputConfigurations")["Metadata"][*Configuration] BEFORE setProperty. */
    return @{
        @"PrimaryScaler": alignOnly,
        @"SecondaryScaler": alignOnly,
        @"IntermediateTap": alignOnly,
        @"StillImage": alignOnly,
        @"StillImageIntermediateTap": alignOnly,
        @"StillImageRaw": alignOnly,
        @"Raw": alignOnly,
        @"ProResRaw": alignOnly,
        @"HueMap": alignOnly,
        @"Depth": alignOnly,
        @"PointCloud": alignOnly,
        @"SynthRefFusMap": alignOnly,
        @"SensorInterfaceRaw": alignOnly,
        @"SashimiRaw": alignOnly,
        @"SushiRaw": alignOnly,
        @"FocusPixelData": alignOnly,
        @"Metadata": @{
            @"HumanFullBodiesMaskConfiguration": maskCfg,
            @"HumanSkinsMaskConfiguration": maskCfg,
            @"HumanHairMaskConfiguration": maskCfg,
            @"SkyMaskConfiguration": maskCfg,
            @"FocusSegmentationMaskConfiguration": maskCfg,
            @"LightSourceMaskConfiguration": maskCfg,
            @"KeypointDescriptorDataConfiguration": kpCfg,
            @"WeightSegmentMapConfiguration": maskCfg,
            @"LTMThumbnailConfiguration": ltmCfg,
            @"PreLTMThumbnailConfiguration": thumbCfg,
            @"PostColorProcessingThumbnailConfiguration": thumbCfg,
            @"BufferPoolBytesPerRowAlignmentRequirement": @64,
            @"BufferPoolPlaneAlignmentRequirement": @4096,
        },
    };
}

static NSDictionary *nuwa_merge_output_configs(CFTypeRef existingRef, CFTypeRef incomingRef) {
    NSMutableDictionary *merged = nil;
    if (existingRef && [(__bridge id)existingRef isKindOfClass:NSDictionary.class]) {
        merged = [(__bridge NSDictionary *)existingRef mutableCopy];
    } else {
        merged = [nuwa_default_output_configs() mutableCopy];
    }
    if (!incomingRef || ![(__bridge id)incomingRef isKindOfClass:NSDictionary.class]) {
        return [merged copy];
    }
    NSDictionary *incoming = (__bridge NSDictionary *)incomingRef;
    for (id rawOutID in incoming) {
        if (![rawOutID isKindOfClass:NSString.class]) continue;
        NSString *outID = (NSString *)rawOutID;
        id newVal = incoming[outID];
        if (newVal == [NSNull null]) {
            NSDictionary *defaults = nuwa_default_output_configs();
            merged[outID] = defaults[outID] ?: @{
                @"BufferPoolBytesPerRowAlignmentRequirement": @64,
                @"BufferPoolPlaneAlignmentRequirement": @4096,
            };
            continue;
        }
        if ([newVal isKindOfClass:NSDictionary.class]) {
            NSMutableDictionary *outDict = [merged[outID] isKindOfClass:NSDictionary.class]
                                               ? [merged[outID] mutableCopy]
                                               : [NSMutableDictionary dictionary];
            NSDictionary *inDict = (NSDictionary *)newVal;
            const bool isMetadata = [outID isEqualToString:@"Metadata"];
            if (!isMetadata && !inDict[@"BufferPool"]) {
                id oldW = outDict[@"Width"], newW = inDict[@"Width"];
                id oldH = outDict[@"Height"], newH = inDict[@"Height"];
                id oldF = outDict[@"PixelFormat"], newF = inDict[@"PixelFormat"];
                bool geomChanged = (newW && ![newW isEqual:oldW]) ||
                                   (newH && ![newH isEqual:oldH]) ||
                                   (newF && ![newF isEqual:oldF]);
                if (geomChanged) {
                    [outDict removeObjectForKey:@"BufferPool"];
                }
            }
            for (id rawSubKey in inDict) {
                if (![rawSubKey isKindOfClass:NSString.class]) continue;
                NSString *subKey = (NSString *)rawSubKey;
                id subVal = inDict[subKey];
                if (subVal == [NSNull null]) {
                    [outDict removeObjectForKey:subKey];
                    continue;
                }
                if (isMetadata && [subKey hasSuffix:@"Configuration"] && [subVal isKindOfClass:NSDictionary.class]) {
                    NSMutableDictionary *cfg = [outDict[subKey] isKindOfClass:NSDictionary.class]
                                                   ? [outDict[subKey] mutableCopy]
                                                   : [NSMutableDictionary dictionary];
                    [cfg addEntriesFromDictionary:(NSDictionary *)subVal];
                    if (!cfg[@"BufferPoolCountForCaptureStream"]) {
                        cfg[@"BufferPoolCountForCaptureStream"] = @4;
                    }
                    if (!cfg[@"BufferPoolBytesPerRowAlignmentRequirement"]) {
                        cfg[@"BufferPoolBytesPerRowAlignmentRequirement"] = @64;
                    }
                    if (!cfg[@"BufferPoolPlaneAlignmentRequirement"]) {
                        cfg[@"BufferPoolPlaneAlignmentRequirement"] = @4096;
                    }
                    if (!cfg[@"Width"]) cfg[@"Width"] = @256;
                    if (!cfg[@"Height"]) cfg[@"Height"] = @256;
                    if (!cfg[@"PixelFormat"]) {
                        const BOOL isThumb = [subKey containsString:@"Thumbnail"];
                        cfg[@"PixelFormat"] = @(isThumb ? NUWA_PIXFMT_BGRA : NUWA_PIXFMT_L008);
                    }
                    if ([subKey isEqualToString:@"KeypointDescriptorDataConfiguration"] && !cfg[@"DataBufferSize"]) {
                        cfg[@"DataBufferSize"] = @65536;
                    }
                    outDict[subKey] = [cfg copy];
                } else {
                    outDict[subKey] = subVal;
                }
            }
            if (!outDict[@"BufferPoolBytesPerRowAlignmentRequirement"]) {
                outDict[@"BufferPoolBytesPerRowAlignmentRequirement"] = @64;
            }
            if (!outDict[@"BufferPoolPlaneAlignmentRequirement"]) {
                outDict[@"BufferPoolPlaneAlignmentRequirement"] = @4096;
            }
            merged[outID] = [outDict copy];
        } else {
            merged[outID] = newVal;
        }
    }
    return [merged copy];
}

static OSStatus nuwa_stream_set_property(NuwaBaseObjectRef obj, CFStringRef key, CFTypeRef value) {
    if (!obj || !key) return kNuwaErrParam;
    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return kNuwaErrParam;
    NSString *k = (__bridge NSString *)key;
    bool triggerStill = false;
    NSDictionary *stillOpts = nil;
    CFTypeRef oldPropToRelease = NULL;

    os_unfair_lock_lock(&st->lock);
    if (st->invalidated) {
        os_unfair_lock_unlock(&st->lock);
        return kNuwaErrInvalidated;
    }
    if ([k isEqualToString:@"FormatIndex"]) {
        if (value && [(__bridge id)value isKindOfClass:NSNumber.class]) {
            st->formatIndex = [(__bridge NSNumber *)value intValue];
        }
    } else if ([k isEqualToString:@"MinimumFrameRate"]) {
        if (value && [(__bridge id)value isKindOfClass:NSNumber.class]) {
            double v = [(__bridge NSNumber *)value doubleValue];
            if (v >= 1.0 && v <= 60.0) st->minFps = v;
        }
    } else if ([k isEqualToString:@"MaximumFrameRate"]) {
        if (value && [(__bridge id)value isKindOfClass:NSNumber.class]) {
            double v = [(__bridge NSNumber *)value doubleValue];
            if (v >= 1.0 && v <= 60.0) st->maxFps = v;
        }
    } else if ([k isEqualToString:@"MaximumAllowedFrameRate"]) {
        if (value && [(__bridge id)value isKindOfClass:NSNumber.class]) {
            double v = [(__bridge NSNumber *)value doubleValue];
            if (v >= 1.0 && v <= 60.0) st->maxAllowedFps = v;
        }
    } else if ([k isEqualToString:@"VideoOutputsEnabled"]) {
        nuwa_cf_merge_dict(&st->outputsEnabled, value, false, &oldPropToRelease);
        @autoreleasepool {
            NSString *inDesc = nuwa_format_enabled_dict(value, true);
            NSString *mergedDesc = nuwa_format_enabled_dict(st->outputsEnabled, false);
            nuwa_cam_log("stream(%s) VideoOutputsEnabled in=[%s] merged=[%s]",
                         st->isFront ? "Front" : "Back",
                         inDesc.UTF8String ?: "-",
                         mergedDesc.UTF8String ?: "-");
        }
    } else if ([k isEqualToString:@"VideoOutputConfigurations"]) {
        if (!value) {
            if (st->outputConfigs) CFRelease(st->outputConfigs);
            st->outputConfigs = CFBridgingRetain(nuwa_default_output_configs());
        } else {
            NSDictionary *merged = nuwa_merge_output_configs(st->outputConfigs, value);
            if (st->outputConfigs) CFRelease(st->outputConfigs);
            st->outputConfigs = CFBridgingRetain(merged);
            NSMutableString *summary = [NSMutableString string];
            for (NSString *outID in @[ @"PrimaryScaler", @"SecondaryScaler", @"StillImage" ]) {
                id rawCfg = merged[outID];
                if ([rawCfg isKindOfClass:NSDictionary.class]) {
                    NSDictionary *cfg = (NSDictionary *)rawCfg;
                    uint32_t pf = [cfg[@"PixelFormat"] respondsToSelector:@selector(unsignedIntValue)]
                                      ? [cfg[@"PixelFormat"] unsignedIntValue]
                                      : 0u;
                    int32_t w = [cfg[@"Width"] respondsToSelector:@selector(intValue)] ? [cfg[@"Width"] intValue] : 0;
                    int32_t h = [cfg[@"Height"] respondsToSelector:@selector(intValue)] ? [cfg[@"Height"] intValue] : 0;
                    uint8_t b0 = (uint8_t)((pf >> 24) & 0xffu);
                    uint8_t b1 = (uint8_t)((pf >> 16) & 0xffu);
                    uint8_t b2 = (uint8_t)((pf >> 8) & 0xffu);
                    uint8_t b3 = (uint8_t)(pf & 0xffu);
                    id bpObj = cfg[@"BufferPool"];
                    int hasPool = (bpObj && CFGetTypeID((__bridge CFTypeRef)bpObj) == CVPixelBufferPoolGetTypeID()) ? 1 : 0;
                    [summary appendFormat:@"%s=%c%c%c%c/%dx%d(pool=%d) ",
                                          outID.UTF8String,
                                          (b0 >= 32 && b0 < 127) ? (char)b0 : '?',
                                          (b1 >= 32 && b1 < 127) ? (char)b1 : '?',
                                          (b2 >= 32 && b2 < 127) ? (char)b2 : '?',
                                          (b3 >= 32 && b3 < 127) ? (char)b3 : '?',
                                          w, h, hasPool];
                }
            }
            nuwa_cam_log("stream(%s) VideoOutputConfigurations %s",
                         st->isFront ? "Front" : "Back", summary.UTF8String);
        }
    } else if ([k isEqualToString:@"VideoOutputHandlers"]) {
        nuwa_cf_merge_dict(&st->outputHandlers, value, true, &oldPropToRelease);
        @autoreleasepool {
            NSString *inKeys = nuwa_format_dict_keys(value, true);
            NSString *outKeys = nuwa_format_dict_keys(st->outputHandlers, false);
            NSString *psKeys = @"-";
            if (st->outputHandlers && CFGetTypeID(st->outputHandlers) == CFDictionaryGetTypeID()) {
                id ps = ((__bridge NSDictionary *)st->outputHandlers)[@"PrimaryScaler"];
                if ([ps isKindOfClass:NSDictionary.class] && ((NSDictionary *)ps).count > 0) {
                    psKeys = nuwa_format_dict_keys((__bridge CFTypeRef)ps, false);
                }
            }
            NSString *detail = nuwa_format_handler_detail(st->outputHandlers);
            nuwa_cam_log("stream(%s) VideoOutputHandlers in=[%s] outputs=[%s] PrimaryScaler=[%s] detail=%s",
                         st->isFront ? "Front" : "Back",
                         inKeys.UTF8String ?: "-",
                         outKeys.UTF8String ?: "-",
                         psKeys.UTF8String ?: "-",
                         detail.UTF8String ?: "-");
        }
    } else if ([k isEqualToString:@"BufferPoolsByOutput"]) {
        nuwa_cf_merge_dict(&st->bufferPools, value, false, &oldPropToRelease);
        @autoreleasepool {
            NSString *inKeys = nuwa_format_dict_keys(value, true);
            NSString *poolKeys = nuwa_format_dict_keys(st->bufferPools, false);
            nuwa_cam_log("stream(%s) BufferPoolsByOutput in=[%s] pools=[%s]",
                         st->isFront ? "Front" : "Back",
                         inKeys.UTF8String ?: "-",
                         poolKeys.UTF8String ?: "-");
        }
    } else if ([k isEqualToString:@"StillImageBufferQueue"]) {
        nuwa_cf_replace(&st->stillBufferQueue, value);
    } else if ([k isEqualToString:@"StillImageCaptureNow"] ||
               [k isEqualToString:@"StillImageCaptureNowAfterAutofocusTimeout"]) {
        triggerStill = true;
        if (value && [(__bridge id)value isKindOfClass:NSDictionary.class]) {
            stillOpts = [(__bridge NSDictionary *)value copy];
        }
        nuwa_cam_log("stream(%s) %s opts=%s",
                     st->isFront ? "Front-WHITE" : "Back-BLUE",
                     k.UTF8String, stillOpts ? stillOpts.description.UTF8String : "(null)");
    } else if ([k isEqualToString:@"MultipleOutputSupportEnabled"]) {
        if (value && [(__bridge id)value respondsToSelector:@selector(boolValue)]) {
            st->multiOutputEnabled = [(__bridge id)value boolValue];
        }
    } else if ([k isEqualToString:@"SensorRawOutputBufferPool"] ||
               [k isEqualToString:@"SensorRawOutputBufferPools"] ||
               [k isEqualToString:@"SensorRawOutputRetainedBufferCount"] ||
               [k isEqualToString:@"SensorRawOutputRetainedBufferCounts"] ||
               [k isEqualToString:@"MaximumFrameRateForSensorRawOutputBufferPoolRequirements"] ||
               [k isEqualToString:@"SceneClassifierVersion"] ||
               [k isEqualToString:@"AEMaxGain"] ||
               [k isEqualToString:@"MemoryPoolID"] ||
               [k isEqualToString:@"ColorSpace"] ||
               [k isEqualToString:@"Streaming_YCbCrMatrix"] ||
               [k isEqualToString:@"ZoomFactor"] ||
               [k isEqualToString:@"MaxExposureDuration"] ||
               [k isEqualToString:@"ExposureMode"] ||
               [k isEqualToString:@"FocusMode"] ||
               [k isEqualToString:@"WhiteBalanceMode"] ||
               [k isEqualToString:@"FlashMode"] ||
               [k isEqualToString:@"AEStability"] ||
               [k isEqualToString:@"AEConvergenceSpeed"] ||
               [k isEqualToString:@"ExposureBias"] ||
               [k isEqualToString:@"HistogramParams"] ||
               [k isEqualToString:@"VideoStabilizationStrength"] ||
               [k isEqualToString:@"FrameMetadataEnabled"]) {
        if (!st->extraProps) {
            st->extraProps = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                       &kCFTypeDictionaryKeyCallBacks,
                                                       &kCFTypeDictionaryValueCallBacks);
        }
        if (st->extraProps) {
            if (value) {
                CFDictionarySetValue((CFMutableDictionaryRef)st->extraProps, key, value);
            } else {
                CFDictionaryRemoveValue((CFMutableDictionaryRef)st->extraProps, key);
            }
        }
    } else {
        if (!st->extraProps) {
            st->extraProps = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                       &kCFTypeDictionaryKeyCallBacks,
                                                       &kCFTypeDictionaryValueCallBacks);
        }
        if (st->extraProps) {
            if (value) {
                CFDictionarySetValue((CFMutableDictionaryRef)st->extraProps, key, value);
            } else {
                CFDictionaryRemoveValue((CFMutableDictionaryRef)st->extraProps, key);
            }
        }
        nuwa_log_unknown_prop(st->isFront ? "StreamFront" : "StreamBack", "setProp", key);
    }
    os_unfair_lock_unlock(&st->lock);

    if (oldPropToRelease) {
        CFRelease(oldPropToRelease);
    }

    if (triggerStill && st->queue) {
        dispatch_queue_t q = (__bridge dispatch_queue_t)st->queue;
        CFRetain(obj);
        dispatch_async(q, ^{
            nuwa_deliver_frame(st, true, stillOpts);
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
                CFRelease(obj);
            });
        });
    }
    return noErr;
}

static OSStatus nuwa_stream_start(NuwaBaseObjectRef obj) {
    if (!obj) return kNuwaErrParam;
    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return kNuwaErrParam;

    os_unfair_lock_lock(&st->lock);
    if (st->invalidated) {
        os_unfair_lock_unlock(&st->lock);
        return kNuwaErrInvalidated;
    }
    if (st->running) {
        os_unfair_lock_unlock(&st->lock);
        return noErr;
    }
    double fps = st->maxFps > 0.0 ? st->maxFps : 30.0;
    if (fps < 1.0) fps = 1.0;
    if (fps > 30.0) fps = 30.0;
    uint64_t intervalNs = (uint64_t)(1000000000.0 / fps);
    __atomic_store_n(&st->startFramesSent, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&st->poolDrops, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&st->noPoolDrops, 0ULL, __ATOMIC_RELAXED);
    __atomic_store_n(&st->fillCacheHits, 0ULL, __ATOMIC_RELAXED);
    st->running = true;
    dispatch_queue_t q = (__bridge dispatch_queue_t)st->queue;
    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, intervalNs, intervalNs / 10);
    dispatch_source_set_event_handler(timer, ^{
        nuwa_deliver_frame(st, false, nil);
    });
    st->timer = (void *)CFBridgingRetain(timer);
    dispatch_resume(timer);
    CFTypeRef enabledSnap = st->outputsEnabled ? CFRetain(st->outputsEnabled) : NULL;
    CFTypeRef handlersSnap = st->outputHandlers ? CFRetain(st->outputHandlers) : NULL;
    CFTypeRef poolsSnap = st->bufferPools ? CFRetain(st->bufferPools) : NULL;
    os_unfair_lock_unlock(&st->lock);

    @autoreleasepool {
        NSString *enDesc = nuwa_format_enabled_dict(enabledSnap, false);
        NSString *hDesc = nuwa_format_dict_keys(handlersSnap, false);
        NSString *pDesc = nuwa_format_dict_keys(poolsSnap, false);
        nuwa_cam_log("stream(%s) START fps=%.1f enabled=[%s] handlers=[%s] pools=[%s]",
                     st->isFront ? "Front-WHITE" : "Back-BLUE", fps,
                     enDesc.UTF8String ?: "-",
                     hDesc.UTF8String ?: "-",
                     pDesc.UTF8String ?: "-");
    }
    if (enabledSnap) CFRelease(enabledSnap);
    if (handlersSnap) CFRelease(handlersSnap);
    if (poolsSnap) CFRelease(poolsSnap);
    if (gCMNotifCenter && gCMNotifPost) {
        gCMNotifPost(gCMNotifCenter(), CFSTR("StreamStarted"), obj, NULL);
    }
    return noErr;
}

static void nuwa_flush_dict_pools(NSDictionary *configs, NSDictionary *pools) {
    if ([pools isKindOfClass:NSDictionary.class]) {
        for (id key in pools) {
            id pObj = pools[key];
            if (pObj && CFGetTypeID((__bridge CFTypeRef)pObj) == CVPixelBufferPoolGetTypeID()) {
                CVPixelBufferPoolFlush((__bridge CVPixelBufferPoolRef)pObj,
                                       kCVPixelBufferPoolFlushExcessBuffers);
            }
        }
    }
    if ([configs isKindOfClass:NSDictionary.class]) {
        for (id key in configs) {
            id rawCfg = configs[key];
            if ([rawCfg isKindOfClass:NSDictionary.class]) {
                id pObj = ((NSDictionary *)rawCfg)[@"BufferPool"];
                if (pObj && CFGetTypeID((__bridge CFTypeRef)pObj) == CVPixelBufferPoolGetTypeID()) {
                    CVPixelBufferPoolFlush((__bridge CVPixelBufferPoolRef)pObj,
                                           kCVPixelBufferPoolFlushExcessBuffers);
                }
            }
        }
    }
}

static OSStatus nuwa_stream_stop(NuwaBaseObjectRef obj) {
    if (!obj) return kNuwaErrParam;
    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return kNuwaErrParam;

    NSDictionary *configsSnap = nil;
    NSDictionary *poolsSnap = nil;
    dispatch_queue_t qSnap = nil;
    os_unfair_lock_lock(&st->lock);
    bool wasRunning = st->running;
    nuwa_stream_stop_timer_locked(st);
    st->filledCacheCount = 0u;
    st->filledCacheCursor = 0u;
    configsSnap = st->outputConfigs ? [(__bridge NSDictionary *)st->outputConfigs copy] : nil;
    poolsSnap = st->bufferPools ? [(__bridge NSDictionary *)st->bufferPools copy] : nil;
    qSnap = st->queue ? (__bridge dispatch_queue_t)st->queue : nil;
    os_unfair_lock_unlock(&st->lock);

    if (wasRunning) {
        nuwa_flush_dict_pools(configsSnap, poolsSnap);
        if (qSnap) {
            /* Also flush after any in-flight frame callback on st->queue finishes returning its buffer. */
            dispatch_async(qSnap, ^{
                nuwa_flush_dict_pools(configsSnap, poolsSnap);
            });
        }
        nuwa_cam_log("stream(%s) STOP frames=%llu (sess=%llu hits=%llu poolDrops=%llu noPool=%llu)",
                     st->isFront ? "Front-WHITE" : "Back-BLUE",
                     (unsigned long long)__atomic_load_n(&st->framesSent, __ATOMIC_RELAXED),
                     (unsigned long long)__atomic_load_n(&st->startFramesSent, __ATOMIC_RELAXED),
                     (unsigned long long)__atomic_load_n(&st->fillCacheHits, __ATOMIC_RELAXED),
                     (unsigned long long)__atomic_load_n(&st->poolDrops, __ATOMIC_RELAXED),
                     (unsigned long long)__atomic_load_n(&st->noPoolDrops, __ATOMIC_RELAXED));
        if (gCMNotifCenter && gCMNotifPost) {
            gCMNotifPost(gCMNotifCenter(), CFSTR("StreamStopped"), obj, NULL);
        }
    }
    return noErr;
}

static OSStatus nuwa_stream_add_attachments(NuwaBaseObjectRef obj, CMSampleBufferRef sampleBuffer, CFDictionaryRef options) {
    (void)options;
    if (!obj || !sampleBuffer) return noErr;
    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return noErr;
    if (!CMGetAttachment(sampleBuffer, CFSTR("MetadataDictionary"), NULL)) {
        os_unfair_lock_lock(&st->lock);
        int32_t fmtIdx = st->formatIndex;
        double maxFps = st->maxFps;
        os_unfair_lock_unlock(&st->lock);
        CMTime pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
        if (!CMTIME_IS_VALID(pts)) pts = CMClockGetTime(CMClockGetHostTimeClock());
        uint64_t seq = __atomic_load_n(&st->framesSent, __ATOMIC_RELAXED);
        NSMutableDictionary *meta = nuwa_make_frame_metadata(st->isFront, fmtIdx, maxFps, pts, seq);
        CMSetAttachment(sampleBuffer, CFSTR("MetadataDictionary"), (__bridge CFDictionaryRef)meta,
                        kCMAttachmentMode_ShouldPropagate);
    }
    return noErr;
}

static OSStatus nuwa_stream_v3_noop(NuwaBaseObjectRef obj) {
    (void)obj;
    return noErr;
}

static const NuwaCMBaseClass kNuwaStreamBaseClass = {
    .version = 1,
    .derivedStorageSize = sizeof(NuwaStreamStorage),
    .reserved = NULL,
    .invalidate = nuwa_stream_invalidate,
    .finalize = nuwa_stream_finalize,
    .copyDebugDescription = nuwa_stream_copy_debug,
    .copyProperty = nuwa_stream_copy_property,
    .setProperty = nuwa_stream_set_property,
};

static const NuwaFigCaptureStreamClass kNuwaStreamClass = {
    .version = 3,
    .start = nuwa_stream_start,
    .stop = nuwa_stream_stop,
    .addAttachments = nuwa_stream_add_attachments,
    .v3Noop = nuwa_stream_v3_noop,
};

static const NuwaFigCaptureStreamVTable kNuwaStreamVTable = {
    .version = 0,
    .baseClass = &kNuwaStreamBaseClass,
    .stream = &kNuwaStreamClass,
};

static OSStatus nuwa_create_stream(CFAllocatorRef allocator, bool isFront, NuwaBaseObjectRef *outStream) {
    NuwaBaseObjectRef stream = NULL;
    OSStatus err = gCMDerivedObjectCreate(allocator, &kNuwaStreamVTable, gStreamClassID(), &stream);
    if (err != noErr || !stream) return err ? err : kNuwaErrParam;

    NuwaStreamStorage *st = (NuwaStreamStorage *)gCMBaseObjectGetDerivedStorage(stream);
    memset(st, 0, sizeof(*st));
    st->selfRef = stream;
    st->lock = OS_UNFAIR_LOCK_INIT;
    st->isFront = isFront;
    st->formatIndex = 0;
    st->minFps = 15.0;
    st->maxFps = 30.0;
    st->maxAllowedFps = 30.0;
    st->multiOutputEnabled = true;
    st->portType = CFRetain(isFront ? CFSTR("PortTypeFront") : CFSTR("PortTypeBack"));
    st->supportedProps = CFBridgingRetain(nuwa_stream_supported_properties());
    st->outputConfigs = CFBridgingRetain(nuwa_default_output_configs());

    const NuwaStreamFormatSpec *table = isFront ? kNuwaFrontFormats : kNuwaBackFormats;
    const size_t count = isFront ? (sizeof(kNuwaFrontFormats) / sizeof(kNuwaFrontFormats[0]))
                                 : (sizeof(kNuwaBackFormats) / sizeof(kNuwaBackFormats[0]));
    NSMutableArray *fmts = [NSMutableArray arrayWithCapacity:count];
    for (size_t i = 0; i < count; ++i) {
        NSDictionary *entry = nuwa_make_format_entry(&table[i], isFront);
        if (entry) [fmts addObject:entry];
    }
    st->supportedFormats = CFBridgingRetain([fmts copy]);
    /* Exact D64AP (iPhone 14 Pro, 22G100) CMCapture.framework/D64/CameraSetup.plist DefaultSensorIDs:
     *   PortTypeBack           -> 0x0703
     *   PortTypeFront -> 0x0514
     * CMCaptureCore.framework (.48 0x256d8a7f2..0x256d8a810) defines the ModuleInfo keys required by
     * FigMotionProcessingUtilities.c:1893 (lensIDcf && actuatorIDcf && integratorIDcf -> -12783 if missing):
     *   ModuleActuatorID, ModuleLensID, ModuleIntegratorID (0 matches D64 FocalLengthCharacterization [0]). */
    st->moduleInfo = CFBridgingRetain(@{
        @"ModuleManufacturer": @"Nuwa",
        @"sensorID": isFront ? @0x0514 : @0x0703,
        @"SensorID": isFront ? @0x0514 : @0x0703,
        @"ModuleActuatorID": @0,
        @"ModuleLensID": @0,
        @"ModuleIntegratorID": @0,
        @"ModuleFocusID": @0,
        @"ModuleIRFilterID": @0,
        @"ModuleSerialNumberString": isFront ? @"NUWAFCAM0001" : @"NUWABCAM0001",
        @"SensorSerialNumberString": isFront ? @"NUWAFS0001" : @"NUWABS0001",
        @"SensorDieSerialNumberString": isFront ? @"NUWAFD0001" : @"NUWABD0001",
        @"ModuleBuildNumberString": @"1",
        @"SensorWidth": isFront ? @4032 : @4224,
        @"SensorHeight": isFront ? @3024 : @3024,
    });
    dispatch_queue_t q = dispatch_queue_create(isFront ? "org.unixnu.nuwa.camera.front" : "org.unixnu.nuwa.camera.back",
                                               DISPATCH_QUEUE_SERIAL);
    st->queue = (void *)CFBridgingRetain(q);
    *outStream = stream;
    return noErr;
}

/* ============================================================================
 * FigCaptureDevice implementation
 * ============================================================================ */
typedef struct {
    os_unfair_lock lock;
    bool invalidated;
    int32_t clientPriority;
    CFTypeRef streamArray;    /* CFArrayRef of [FrontStream, BackStream] */
    CFTypeRef supportedProps; /* CFDictionaryRef */
    CFTypeRef extraProps;     /* CFMutableDictionaryRef */
} NuwaDeviceStorage;

static NSDictionary *nuwa_device_supported_properties(void) {
    return @{
        @"SupportedPropertiesDictionary": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"StreamArray": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"Clock": nuwa_prop_desc(@"Clock", @"ReadOnly"),
        @"FirmwareLoaded": nuwa_prop_desc(@"Boolean", @"ReadOnly"),
        @"Hidden": nuwa_prop_desc(@"Boolean", @"ReadOnly"),
        @"UniqueID": nuwa_prop_desc(@"String", @"ReadOnly"),
        @"LocalizedName": nuwa_prop_desc(@"String", @"ReadOnly"),
        @"NonLocalizedName": nuwa_prop_desc(@"String", @"ReadOnly"),
        @"SupportedISPProcessionSessionTypes": nuwa_prop_desc(@"Collection", @"ReadOnly"),
        @"MemoryPoolID": nuwa_prop_desc(@"Number", @"ReadWrite"),
        @"ClientPriority": nuwa_prop_desc(@"Number", @"ReadWrite"),
    };
}

static void nuwa_device_invalidate(NuwaBaseObjectRef obj) {
    NuwaDeviceStorage *st = (NuwaDeviceStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return;
    os_unfair_lock_lock(&st->lock);
    st->invalidated = true;
    os_unfair_lock_unlock(&st->lock);
}

static void nuwa_device_finalize(NuwaBaseObjectRef obj) {
    NuwaDeviceStorage *st = (NuwaDeviceStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return;
    nuwa_device_invalidate(obj);
    if (st->streamArray) { CFRelease(st->streamArray); st->streamArray = NULL; }
    if (st->supportedProps) { CFRelease(st->supportedProps); st->supportedProps = NULL; }
    if (st->extraProps) { CFRelease(st->extraProps); st->extraProps = NULL; }
}

static CFStringRef nuwa_device_copy_debug(NuwaBaseObjectRef obj) {
    return CFStringCreateWithFormat(kCFAllocatorDefault, NULL, CFSTR("<NuwaISPCaptureDevice %p>"), obj);
}

static OSStatus nuwa_device_copy_property(NuwaBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *valueOut) {
    (void)alloc;
    if (!obj || !key || !valueOut) return kNuwaErrParam;
    NuwaDeviceStorage *st = (NuwaDeviceStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return kNuwaErrParam;

    os_unfair_lock_lock(&st->lock);
    if (st->invalidated) {
        os_unfair_lock_unlock(&st->lock);
        return kNuwaErrInvalidated;
    }
    CFTypeRef val = NULL;
    OSStatus err = noErr;
    NSString *k = (__bridge NSString *)key;
    if ([k isEqualToString:@"SupportedPropertiesDictionary"]) {
        val = st->supportedProps ? CFRetain(st->supportedProps) : NULL;
    } else if ([k isEqualToString:@"StreamArray"]) {
        val = st->streamArray ? CFRetain(st->streamArray) : NULL;
    } else if ([k isEqualToString:@"Clock"]) {
        val = CFRetain(CMClockGetHostTimeClock());
    } else if ([k isEqualToString:@"FirmwareLoaded"]) {
        val = CFRetain(kCFBooleanTrue);
    } else if ([k isEqualToString:@"Hidden"]) {
        val = CFRetain(kCFBooleanFalse);
    } else if ([k isEqualToString:@"UniqueID"]) {
        val = CFRetain(CFSTR("NuwaISPCameraDevice"));
    } else if ([k isEqualToString:@"LocalizedName"] || [k isEqualToString:@"NonLocalizedName"]) {
        val = CFRetain(CFSTR("Nuwa Camera"));
    } else if ([k isEqualToString:@"SupportedISPProcessionSessionTypes"]) {
        val = CFBridgingRetain(@[]);
    } else if ([k isEqualToString:@"ClientPriority"]) {
        val = CFBridgingRetain(@(st->clientPriority));
    } else if ([k isEqualToString:@"MemoryPoolID"]) {
        if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
            CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
            val = found ? CFRetain(found) : CFBridgingRetain(@0);
        } else {
            val = CFBridgingRetain(@0);
        }
    } else if (st->extraProps && CFDictionaryContainsKey((CFDictionaryRef)st->extraProps, key)) {
        CFTypeRef found = CFDictionaryGetValue((CFDictionaryRef)st->extraProps, key);
        val = found ? CFRetain(found) : NULL;
    } else {
        err = kNuwaErrNotSupported;
    }
    os_unfair_lock_unlock(&st->lock);

    if (err == noErr) {
        *(CFTypeRef *)valueOut = val;
    } else {
        nuwa_log_unknown_prop("Device", "copyProp", key);
    }
    return err;
}

static OSStatus nuwa_device_set_property(NuwaBaseObjectRef obj, CFStringRef key, CFTypeRef value) {
    if (!obj || !key) return kNuwaErrParam;
    NuwaDeviceStorage *st = (NuwaDeviceStorage *)gCMBaseObjectGetDerivedStorage(obj);
    if (!st) return kNuwaErrParam;
    NSString *k = (__bridge NSString *)key;

    os_unfair_lock_lock(&st->lock);
    if (st->invalidated) {
        os_unfair_lock_unlock(&st->lock);
        return kNuwaErrInvalidated;
    }
    if ([k isEqualToString:@"ClientPriority"]) {
        if (value && [(__bridge id)value isKindOfClass:NSNumber.class]) {
            st->clientPriority = [(__bridge NSNumber *)value intValue];
        }
    } else {
        if (!st->extraProps) {
            st->extraProps = CFDictionaryCreateMutable(kCFAllocatorDefault, 0,
                                                       &kCFTypeDictionaryKeyCallBacks,
                                                       &kCFTypeDictionaryValueCallBacks);
        }
        if (st->extraProps) {
            if (value) {
                CFDictionarySetValue((CFMutableDictionaryRef)st->extraProps, key, value);
            } else {
                CFDictionaryRemoveValue((CFMutableDictionaryRef)st->extraProps, key);
            }
        }
        nuwa_log_unknown_prop("Device", "setProp", key);
    }
    os_unfair_lock_unlock(&st->lock);
    return noErr;
}

static OSStatus nuwa_device_request_control(NuwaBaseObjectRef dev, CFArrayRef streams, CFDictionaryRef options) {
    (void)dev;
    (void)streams;
    (void)options;
    return noErr;
}

static OSStatus nuwa_device_relinquish_control(NuwaBaseObjectRef dev, CFArrayRef streams, CFDictionaryRef options) {
    (void)dev;
    (void)streams;
    (void)options;
    return noErr;
}

static const NuwaCMBaseClass kNuwaDeviceBaseClass = {
    .version = 1,
    .derivedStorageSize = sizeof(NuwaDeviceStorage),
    .reserved = NULL,
    .invalidate = nuwa_device_invalidate,
    .finalize = nuwa_device_finalize,
    .copyDebugDescription = nuwa_device_copy_debug,
    .copyProperty = nuwa_device_copy_property,
    .setProperty = nuwa_device_set_property,
};

static const NuwaFigCaptureDeviceClass kNuwaDeviceClass = {
    .version = 1,
    .copySynchronizedStreamsGroupForStreams = NULL,
    .requestControlOfStreams = nuwa_device_request_control,
    .relinquishControlOfStreams = nuwa_device_relinquish_control,
};

static const NuwaFigCaptureDeviceVTable kNuwaDeviceVTable = {
    .version = 0,
    .baseClass = &kNuwaDeviceBaseClass,
    .device = &kNuwaDeviceClass,
};

/* ============================================================================
 * Path B1 runtime hooks (Redwood-aligned, minimal & surgical).
 *
 * D64 CMCapture capability plists (/System/Library/PrivateFrameworks/
 * CMCapture.framework/D64 directories containing plist files) are sanitized at build time by
 * scripts/sanitize-camera-d64.py and union-mounted via bindfs so BOTH
 * Camera.app / AVFoundation clients and cameracaptured agree on capabilities
 * with zero split-brain BWGraph _resolveFormats: (-666) mismatches.
 *
 * Only hardware-absent runtime bridges remain here:
 *   1. FigM2MController scaling bounds (no AppleM2ScalerCSCDriver kext).
 *   2. BWGNRNode/BWHDRNode/BWSISNode super-only prepare + passthrough render
 *      (legacy GNR/HDR/SIS VideoProcessor Metal bundles absent on D64).
 *   3. BWSmartFramingPerceptionSinkNode noop + BWInferenceScheduler nil-fb guard
 *      (safety net against ANE nil-framebuffer SIGSEGV).
 *   4. FigCaptureStillImageSettings qualityPrioritization -> 1 (single-frame),
 *      FigAudioCaptureConnectionConfiguration audioCaptureMode -> 1 (Stereo),
 *      VCPHEVC software HEVC ('hvc1') registration.
 *   5. Read-only BWNodeConnection / BWGraph failure diagnostics.
 * ============================================================================ */
static unsigned nuwa_zero_uint_getter(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    return 0u;
}

static unsigned nuwa_hook_clamp_int_property(Class cls, const char *getterName, const char *setterName, int maxVal) {
    unsigned hooked = 0;
    Method getter = class_getInstanceMethod(cls, sel_registerName(getterName));
    if (getter && class_getInstanceMethod(class_getSuperclass(cls), sel_registerName(getterName)) != getter &&
        method_getNumberOfArguments(getter) == 2) {
        const char *types = method_getTypeEncoding(getter);
        SEL getterSel = method_getName(getter);
        if (types && (types[0] == 'i' || types[0] == 'I')) {
            typedef int (*NuwaIntGetter)(id, SEL);
            NuwaIntGetter original = (NuwaIntGetter)method_getImplementation(getter);
            IMP replacement = imp_implementationWithBlock(^int(id obj) {
                int v = original(obj, getterSel);
                return (v > maxVal) ? maxVal : v;
            });
            method_setImplementation(getter, replacement);
            hooked++;
        } else if (types && (types[0] == 'q' || types[0] == 'Q')) {
            typedef long (*NuwaLongGetter)(id, SEL);
            NuwaLongGetter original = (NuwaLongGetter)method_getImplementation(getter);
            IMP replacement = imp_implementationWithBlock(^long(id obj) {
                long v = original(obj, getterSel);
                return (v > (long)maxVal) ? (long)maxVal : v;
            });
            method_setImplementation(getter, replacement);
            hooked++;
        }
    }
    if (setterName) {
        Method setter = class_getInstanceMethod(cls, sel_registerName(setterName));
        if (setter && class_getInstanceMethod(class_getSuperclass(cls), sel_registerName(setterName)) != setter &&
            method_getNumberOfArguments(setter) == 3) {
            char argType[8] = {0};
            method_getArgumentType(setter, 2, argType, sizeof(argType));
            SEL setterSel = method_getName(setter);
            if (argType[0] == 'i' || argType[0] == 'I') {
                typedef void (*NuwaIntSetter)(id, SEL, int);
                NuwaIntSetter original = (NuwaIntSetter)method_getImplementation(setter);
                IMP replacement = imp_implementationWithBlock(^(id obj, int value) {
                    original(obj, setterSel, (value > maxVal) ? maxVal : value);
                });
                method_setImplementation(setter, replacement);
                hooked++;
            } else if (argType[0] == 'q' || argType[0] == 'Q') {
                typedef void (*NuwaLongSetter)(id, SEL, long);
                NuwaLongSetter original = (NuwaLongSetter)method_getImplementation(setter);
                IMP replacement = imp_implementationWithBlock(^(id obj, long value) {
                    original(obj, setterSel, (value > (long)maxVal) ? (long)maxVal : value);
                });
                method_setImplementation(setter, replacement);
                hooked++;
            }
        }
    }
    return hooked;
}

static void nuwa_sbp_node_prepare(id self, SEL _cmd) {
    Class superCls = self ? class_getSuperclass(object_getClass(self)) : Nil;
    IMP superImp = NULL;
    while (superCls != Nil) {
        Method m = class_getInstanceMethod(superCls, _cmd);
        IMP cand = m ? method_getImplementation(m) : NULL;
        if (cand && cand != (IMP)nuwa_sbp_node_prepare) {
            superImp = cand;
            break;
        }
        superCls = class_getSuperclass(superCls);
    }
    if (superImp) {
        ((void (*)(id, SEL))superImp)(self, _cmd);
    }
}

static void nuwa_sbp_node_render(id self, SEL _cmd, CMSampleBufferRef sampleBuffer, id input) {
    (void)_cmd;
    (void)input;
    if (!self) return;
    static unsigned sPassCnt = 0;
    if (sPassCnt++ < 8) {
        nuwa_cam_log("Path B1 passthrough %s renderSampleBuffer", object_getClassName(self));
    }
    id output = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("output"));
    if (output) {
        ((void (*)(id, SEL, CMSampleBufferRef))objc_msgSend)(output, sel_registerName("emitSampleBuffer:"), sampleBuffer);
    }
}

static void nuwa_noop_render(id self, SEL _cmd, CMSampleBufferRef sampleBuffer, id input) {
    (void)self; (void)_cmd; (void)sampleBuffer; (void)input;
}

static IMP gOrigInferencePerform = NULL;

static int nuwa_inference_perform(id self, SEL _cmd, uint64_t connID,
                                  CMSampleBufferRef inputSB, CMSampleBufferRef attachSB, id skipTypes) {
    if (self) {
        Class cls = object_getClass(self);
        Ivar lockIv = class_getInstanceVariable(cls, "_connectionsLock");
        Ivar mapIv = class_getInstanceVariable(cls, "_connectionsByIdentifier");
        if (lockIv && mapIv) {
            os_unfair_lock_t lock = (os_unfair_lock_t)((char *)(__bridge void *)self + ivar_getOffset(lockIv));
            id map = object_getIvar(self, mapIv);
            id fb = nil;
            os_unfair_lock_lock(lock);
            if (map) {
                id conn = ((id (*)(id, SEL, uintptr_t))objc_msgSend)(map, sel_registerName("objectForKey:"),
                                                                     (uintptr_t)connID);
                if (conn) {
                    fb = ((id (*)(id, SEL))objc_msgSend)(conn, sel_registerName("framebuffer"));
                }
            }
            os_unfair_lock_unlock(lock);
            if (!fb) {
                static unsigned sSkipCnt = 0;
                if (sSkipCnt++ < 8) {
                    nuwa_cam_log("skipping BWInferenceScheduler performInferences (conn=%llu framebuffer=nil)",
                                 (unsigned long long)connID);
                }
                return 0;
            }
        }
    }
    return ((int (*)(id, SEL, uint64_t, CMSampleBufferRef, CMSampleBufferRef, id))gOrigInferencePerform)(
        self, _cmd, connID, inputSB, attachSB, skipTypes);
}

#define NUWA_VCP_HEVC_CFG_PATH "/System/Library/MediaCapture/vcp_hevc.cfg"

static bool nuwa_vcp_cfg_ready(void) {
    static int sReady = 0; /* 0=unknown, 1=ok, -1=absent */
    int st = __atomic_load_n(&sReady, __ATOMIC_ACQUIRE);
    if (st == 0) {
        st = (access(NUWA_VCP_HEVC_CFG_PATH, R_OK) == 0) ? 1 : -1;
        __atomic_store_n(&sReady, st, __ATOMIC_RELEASE);
    }
    return st > 0;
}

static bool nuwa_is_vcp_domain(CFStringRef ident) {
    return ident != NULL &&
           CFGetTypeID(ident) == CFStringGetTypeID() &&
           CFEqual(ident, CFSTR("com.apple.VideoProcessing"));
}

static bool nuwa_is_vcp_config_key(CFStringRef key) {
    return key != NULL &&
           CFGetTypeID(key) == CFStringGetTypeID() &&
           CFEqual(key, CFSTR("config"));
}

static CFDictionaryRef nuwa_vcp_prefs_dict(void) {
    static CFDictionaryRef sDict = NULL;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const void *k = CFSTR("config");
        const void *v = CFSTR(NUWA_VCP_HEVC_CFG_PATH);
        sDict = CFDictionaryCreate(kCFAllocatorDefault, &k, &v, 1,
                                   &kCFTypeDictionaryKeyCallBacks,
                                   &kCFTypeDictionaryValueCallBacks);
    });
    return sDict;
}

static CFArrayRef nuwa_vcp_prefs_keys(void) {
    static CFArrayRef sKeys = NULL;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const void *k = CFSTR("config");
        sKeys = CFArrayCreate(kCFAllocatorDefault, &k, 1, &kCFTypeArrayCallBacks);
    });
    return sKeys;
}

static void nuwa_log_vcp_cfg_hit(const char *via) {
    static int sLogged = 0;
    if (__atomic_exchange_n(&sLogged, 1, __ATOMIC_RELAXED) == 0) {
        nuwa_cam_log("VCPHEVC config served via %s -> %s", via, NUWA_VCP_HEVC_CFG_PATH);
    }
}

static bool nuwa_prefs_source_is_vcp(id src) {
    if (!src) return false;
    SEL domSel = sel_registerName("domainIdentifier");
    if (![src respondsToSelector:domSel]) return false;
    CFStringRef domain = ((CFStringRef (*)(id, SEL))objc_msgSend)(src, domSel);
    return nuwa_is_vcp_domain(domain);
}

/* VCPHEVC.videocodec reads com.apple.VideoProcessing via CFStringGetCStringPtr(), which
 * rejects arm64e NSTaggedPointerString keys from cfprefsd XPC (e.g. "config"). Intercept
 * CoreFoundation's internal CFPrefsSource / _CFXPreferences ObjC entrypoints in-process
 * and serve static compile-time non-tagged CFSTR("config") -> NUWA_VCP_HEVC_CFG_PATH so
 * VCPHEVC enables 8-thread WPP + fast RDO (~8.3s -> ~1s for 4032x3024 HEIC stills). */
static void nuwa_install_vcphevc_config_hooks(void) {
    if (!nuwa_vcp_cfg_ready()) {
        nuwa_cam_log("VCPHEVC config absent at %s (using slow encoder defaults)", NUWA_VCP_HEVC_CFG_PATH);
        return;
    }
    unsigned hooked = 0;
    const char *srcClasses[] = { "CFPrefsPlistSource", "CFPrefsSearchListSource" };
    SEL copyDictSel = sel_registerName("alreadylocked_copyDictionary");
    SEL copyKeysSel = sel_registerName("alreadylocked_copyKeyList");
    SEL copyValSel = sel_registerName("alreadylocked_copyValueForKey:");
    for (size_t i = 0; i < sizeof(srcClasses) / sizeof(srcClasses[0]); ++i) {
        Class cls = objc_getClass(srcClasses[i]);
        if (!cls) continue;
        Class superCls = class_getSuperclass(cls);

        Method md = class_getInstanceMethod(cls, copyDictSel);
        if (md && md != class_getInstanceMethod(superCls, copyDictSel)) {
            typedef CFDictionaryRef (*NuwaCopyDictFn)(id, SEL);
            NuwaCopyDictFn orig = (NuwaCopyDictFn)method_getImplementation(md);
            const char *cname = srcClasses[i];
            IMP repl = imp_implementationWithBlock(^CFDictionaryRef(id obj) {
                if (nuwa_prefs_source_is_vcp(obj)) {
                    CFDictionaryRef d = nuwa_vcp_prefs_dict();
                    if (d) {
                        nuwa_log_vcp_cfg_hit(cname);
                        return (CFDictionaryRef)CFRetain(d);
                    }
                }
                return orig(obj, copyDictSel);
            });
            method_setImplementation(md, repl);
            hooked++;
        }

        Method mk = class_getInstanceMethod(cls, copyKeysSel);
        if (mk && mk != class_getInstanceMethod(superCls, copyKeysSel)) {
            typedef CFArrayRef (*NuwaCopyKeysFn)(id, SEL);
            NuwaCopyKeysFn orig = (NuwaCopyKeysFn)method_getImplementation(mk);
            const char *cname = srcClasses[i];
            IMP repl = imp_implementationWithBlock(^CFArrayRef(id obj) {
                if (nuwa_prefs_source_is_vcp(obj)) {
                    CFArrayRef ks = nuwa_vcp_prefs_keys();
                    if (ks) {
                        nuwa_log_vcp_cfg_hit(cname);
                        return (CFArrayRef)CFRetain(ks);
                    }
                }
                return orig(obj, copyKeysSel);
            });
            method_setImplementation(mk, repl);
            hooked++;
        }

        Method mv = class_getInstanceMethod(cls, copyValSel);
        if (mv && mv != class_getInstanceMethod(superCls, copyValSel)) {
            typedef CFTypeRef (*NuwaCopyValFn)(id, SEL, CFStringRef);
            NuwaCopyValFn orig = (NuwaCopyValFn)method_getImplementation(mv);
            const char *cname = srcClasses[i];
            IMP repl = imp_implementationWithBlock(^CFTypeRef(id obj, CFStringRef key) {
                if (nuwa_prefs_source_is_vcp(obj) && nuwa_is_vcp_config_key(key)) {
                    nuwa_log_vcp_cfg_hit(cname);
                    return CFRetain(CFSTR(NUWA_VCP_HEVC_CFG_PATH));
                }
                return orig(obj, copyValSel, key);
            });
            method_setImplementation(mv, repl);
            hooked++;
        }
    }

    Class xprefs = objc_getClass("_CFXPreferences");
    if (xprefs) {
        SEL appValSel = sel_registerName("copyAppValueForKey:identifier:container:configurationURL:");
        Method ma = class_getInstanceMethod(xprefs, appValSel);
        if (ma) {
            typedef CFTypeRef (*NuwaCopyAppValFn)(id, SEL, CFStringRef, CFStringRef, CFStringRef, CFURLRef);
            NuwaCopyAppValFn orig = (NuwaCopyAppValFn)method_getImplementation(ma);
            IMP repl = imp_implementationWithBlock(^CFTypeRef(id obj, CFStringRef key, CFStringRef ident,
                                                              CFStringRef container, CFURLRef cfgURL) {
                if (nuwa_is_vcp_domain(ident) && nuwa_is_vcp_config_key(key)) {
                    nuwa_log_vcp_cfg_hit("_CFXPreferences.copyAppValue");
                    return CFRetain(CFSTR(NUWA_VCP_HEVC_CFG_PATH));
                }
                return orig(obj, appValSel, key, ident, container, cfgURL);
            });
            method_setImplementation(ma, repl);
            hooked++;
        }

        SEL valSel = sel_registerName("copyValueForKey:identifier:user:host:container:");
        Method mv = class_getInstanceMethod(xprefs, valSel);
        if (mv) {
            typedef CFTypeRef (*NuwaCopyValFullFn)(id, SEL, CFStringRef, CFStringRef, CFStringRef, CFStringRef, CFStringRef);
            NuwaCopyValFullFn orig = (NuwaCopyValFullFn)method_getImplementation(mv);
            IMP repl = imp_implementationWithBlock(^CFTypeRef(id obj, CFStringRef key, CFStringRef ident,
                                                              CFStringRef user, CFStringRef host, CFStringRef container) {
                if (nuwa_is_vcp_domain(ident) && nuwa_is_vcp_config_key(key)) {
                    nuwa_log_vcp_cfg_hit("_CFXPreferences.copyValue");
                    return CFRetain(CFSTR(NUWA_VCP_HEVC_CFG_PATH));
                }
                return orig(obj, valSel, key, ident, user, host, container);
            });
            method_setImplementation(mv, repl);
            hooked++;
        }
    }
    nuwa_cam_log("VCPHEVC preference hooks installed (%u methods, cfg=%s)", hooked, NUWA_VCP_HEVC_CFG_PATH);
}

static void nuwa_register_software_hevc(void) {
    nuwa_install_vcphevc_config_hooks();
    void *codec = dlopen("/System/Library/VideoCodecs/VCPHEVC.videocodec", RTLD_NOW | RTLD_LOCAL);
    void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW | RTLD_GLOBAL);
    void *create = codec ? dlsym(codec, "HEVCVideoEncoder_CreateInstance") : NULL;
    typedef int (*NuwaVtRegFn)(uint32_t, CFDictionaryRef, void *);
    NuwaVtRegFn regFn = vt ? (NuwaVtRegFn)dlsym(vt, "VTRegisterVideoEncoderWithInfo") : NULL;
    CFStringRef *idKey = vt ? (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_EncoderID") : NULL;
    CFStringRef *nameKey = vt ? (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_EncoderName") : NULL;
    CFStringRef *hwKey = vt ? (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_IsHardwareAccelerated") : NULL;
    if (!create || !regFn || !idKey || !nameKey || !hwKey || !*idKey || !*nameKey || !*hwKey) {
        nuwa_cam_log("VCPHEVC software HEVC encoder unavailable (codec=%p vt=%p)", codec, vt);
        return;
    }
    const void *keys[] = { *idKey, *nameKey, *hwKey };
    const void *vals[] = { CFSTR("com.apple.videotoolbox.videoencoder.hevc.vcp"),
                           CFSTR("HEVC (VCPHEVC, software)"), kCFBooleanFalse };
    CFDictionaryRef info = CFDictionaryCreate(NULL, keys, vals, 3,
                                              &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    if (info) {
        int st = regFn(0x68766331u /* 'hvc1' */, info, create);
        CFRelease(info);
        nuwa_cam_log("registered VCPHEVC software HEVC encoder ('hvc1' status=%d)", st);
    }
}

typedef struct {
    double width;
    double height;
} NuwaM2MSize;

static NuwaM2MSize nuwa_m2m_max_upscale(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    NuwaM2MSize sz = { 16.0, 16.0 };
    return sz;
}

static NuwaM2MSize nuwa_m2m_max_downscale(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    NuwaM2MSize sz = { 0.0625, 0.0625 };
    return sz;
}

static uint32_t nuwa_m2m_min_dim(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    return 16u;
}

static void nuwa_noop_void(id self, SEL _cmd) {
    (void)self; (void)_cmd;
}

static void nuwa_uncaught_exception_handler(NSException *ex) {
    NSArray<NSString *> *syms = ex.callStackSymbols;
    NSString *top = (syms.count > 0)
        ? [[syms subarrayWithRange:NSMakeRange(0, syms.count < 6 ? syms.count : 6)] componentsJoinedByString:@" | "]
        : @"-";
    nuwa_cam_log("UNCAUGHT NSException name=%s reason=%s stack=%s",
                 ex.name.UTF8String ?: "?",
                 ex.reason.UTF8String ?: "?",
                 top.UTF8String ?: "?");
}

static void nuwa_install_path_b1_hooks(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSSetUncaughtExceptionHandler(&nuwa_uncaught_exception_handler);

        /* Without Apple's hardware AppleM2ScalerCSCDriver, +[FigM2MController queryCapabilities]
         * leaves maxUpscale/maxDownscale as {0, 0}, causing BWPixelTransferNode.m:1788
         * ("supportedScalingConfiguration") to drop EVERY single preview frame before
         * VTPixelTransferSessionTransferImage ever runs. Supply standard [1/16, 16] bounds so
         * BWPixelTransferNode proceeds to VideoToolbox software/Metal transfer. */
        Class m2m = objc_getClass("FigM2MController");
        if (m2m) {
            unsigned hooked = 0;
            Method mUp = class_getClassMethod(m2m, sel_registerName("maxUpscale"));
            if (mUp) { method_setImplementation(mUp, (IMP)nuwa_m2m_max_upscale); hooked++; }
            Method mDn = class_getClassMethod(m2m, sel_registerName("maxDownscale"));
            if (mDn) { method_setImplementation(mDn, (IMP)nuwa_m2m_max_downscale); hooked++; }
            const char *dimSels[] = { "minSourceWidth", "minSourceHeight", "minDestinationWidth", "minDestinationHeight" };
            for (size_t i = 0; i < sizeof(dimSels) / sizeof(dimSels[0]); ++i) {
                Method md = class_getClassMethod(m2m, sel_registerName(dimSels[i]));
                if (md) { method_setImplementation(md, (IMP)nuwa_m2m_min_dim); hooked++; }
            }
            nuwa_cam_log("FigM2MController scaling bounds hooked (%u methods: upscale=16 downscale=0.0625 minDim=16)", hooked);
        }

        Class fmtCls = objc_getClass("FigCaptureSourceVideoFormat");
        if (fmtCls) {
            Method mSoft = class_getInstanceMethod(fmtCls, sel_registerName("configureForSoftISPSupport"));
            if (mSoft) {
                method_setImplementation(mSoft, (IMP)nuwa_noop_void);
            }
        }

        /* Path B1 (Redwood-aligned): neutralize legacy GNR/HDR/SIS VideoProcessor Metal bundles
         * so still photos pass straight through to BWPhotoEncoderNode without Apple H13/H17 Metal
         * shaders, and guard ANE-dependent BWSmartFramingPerceptionSinkNode / BWInferenceScheduler. */
        const char *passthroughNodes[] = { "BWGNRNode", "BWHDRNode", "BWSISNode" };
        SEL prepSel = sel_registerName("prepareForCurrentConfigurationToBecomeLive");
        SEL renderSel = sel_registerName("renderSampleBuffer:forInput:");
        unsigned b1Hooked = 0;
        for (size_t i = 0; i < sizeof(passthroughNodes) / sizeof(passthroughNodes[0]); ++i) {
            Class nc = objc_getClass(passthroughNodes[i]);
            if (!nc) continue;
            Method mp = class_getInstanceMethod(nc, prepSel);
            if (mp) { method_setImplementation(mp, (IMP)nuwa_sbp_node_prepare); b1Hooked++; }
            Method mr = class_getInstanceMethod(nc, renderSel);
            if (mr) { method_setImplementation(mr, (IMP)nuwa_sbp_node_render); b1Hooked++; }
        }
        Class smartFrame = objc_getClass("BWSmartFramingPerceptionSinkNode");
        if (smartFrame) {
            Method mp = class_getInstanceMethod(smartFrame, prepSel);
            if (mp) { method_setImplementation(mp, (IMP)nuwa_sbp_node_prepare); b1Hooked++; }
            Method mr = class_getInstanceMethod(smartFrame, renderSel);
            if (mr) { method_setImplementation(mr, (IMP)nuwa_noop_render); b1Hooked++; }
        }
        Class infSched = objc_getClass("BWInferenceScheduler");
        if (infSched) {
            SEL infSel = sel_registerName("performInferencesForConnection:usingInputSampleBuffer:attachingResultsToSampleBuffer:skippingInferencesWithTypes:");
            Method mi = class_getInstanceMethod(infSched, infSel);
            if (mi) {
                gOrigInferencePerform = method_getImplementation(mi);
                method_setImplementation(mi, (IMP)nuwa_inference_perform);
                b1Hooked++;
            }
        }
        Class matCfg = objc_getClass("BWMattingV2InferenceConfiguration");
        if (matCfg) {
            Method me = class_getInstanceMethod(matCfg, sel_registerName("enabledMattes"));
            if (me) { method_setImplementation(me, (IMP)nuwa_zero_uint_getter); b1Hooked++; }
        }
        Class camParams = objc_getClass("FigCaptureCameraParameters");
        if (camParams) {
            SEL schemeSel = sel_registerName("stillImageNoiseReductionAndFusionSchemeForPortType:sensorIDString:");
            Method ms = class_getInstanceMethod(camParams, schemeSel);
            if (ms) {
                typedef int (*NuwaSchemeFn)(id, SEL, id, id);
                NuwaSchemeFn origScheme = (NuwaSchemeFn)method_getImplementation(ms);
                IMP wrappedScheme = imp_implementationWithBlock(^int(id obj, id portType, id sensorID) {
                    int v = origScheme(obj, schemeSel, portType, sensorID);
                    return (v > 1) ? 1 : v;
                });
                method_setImplementation(ms, wrappedScheme);
                b1Hooked++;
            }
        }
        Class stillSettings = objc_getClass("FigCaptureStillImageSettings");
        if (stillSettings) {
            b1Hooked += nuwa_hook_clamp_int_property(stillSettings, "qualityPrioritization",
                                                     "setQualityPrioritization:", 1);
        }
        Class audioCfg = objc_getClass("FigAudioCaptureConnectionConfiguration");
        if (audioCfg) {
            b1Hooked += nuwa_hook_clamp_int_property(audioCfg, "audioCaptureMode",
                                                     "setAudioCaptureMode:", 1);
        }
        nuwa_cam_log("Path B1 runtime hooks installed (%u methods; D64 plists sanitized via bindfs)", b1Hooked);
        nuwa_register_software_hevc();

        /* Read-only BWNodeConnection & BWGraph failure diagnostics (zero mutation). */
        Class nodeConn = objc_getClass("BWNodeConnection");
        if (nodeConn) {
            SEL resSel = sel_registerName("resolveCommonBufferFormat");
            Method mr = class_getInstanceMethod(nodeConn, resSel);
            if (mr) {
                typedef BOOL (*NuwaResolveFn)(id, SEL);
                NuwaResolveFn origResolve = (NuwaResolveFn)method_getImplementation(mr);
                IMP wrappedRes = imp_implementationWithBlock(^BOOL(id connObj) {
                    BOOL ok = origResolve(connObj, resSel);
                    if (!ok) {
                        static unsigned sFailCnt = 0;
                        if (sFailCnt++ < 16) {
                            id outObj = ((id (*)(id, SEL))objc_msgSend)(connObj, sel_registerName("output"));
                            id inObj = ((id (*)(id, SEL))objc_msgSend)(connObj, sel_registerName("input"));
                            id outNode = outObj ? ((id (*)(id, SEL))objc_msgSend)(outObj, sel_registerName("node")) : nil;
                            id inNode = inObj ? ((id (*)(id, SEL))objc_msgSend)(inObj, sel_registerName("node")) : nil;
                            id outReq = outObj ? ((id (*)(id, SEL))objc_msgSend)(outObj, sel_registerName("formatRequirements")) : nil;
                            id inReq = inObj ? ((id (*)(id, SEL))objc_msgSend)(inObj, sel_registerName("formatRequirements")) : nil;
                            nuwa_cam_log("BWNodeConnection resolveCommonBufferFormat FAILED: %s -> %s | outReq=%s | inReq=%s",
                                         outNode ? object_getClassName(outNode) : "nil",
                                         inNode ? object_getClassName(inNode) : "nil",
                                         outReq ? ([outReq description].UTF8String ?: "nil") : "nil",
                                         inReq ? ([inReq description].UTF8String ?: "nil") : "nil");
                        }
                    }
                    return ok;
                });
                method_setImplementation(mr, wrappedRes);
            }
        }
        Class bwGraph = objc_getClass("BWGraph");
        if (bwGraph) {
            SEL commitSel = sel_registerName("commitConfigurationWithID:error:");
            Method mc = class_getInstanceMethod(bwGraph, commitSel);
            if (mc) {
                typedef BOOL (*NuwaCommitFn)(id, SEL, int64_t, NSError * __autoreleasing *);
                NuwaCommitFn origCommit = (NuwaCommitFn)method_getImplementation(mc);
                IMP wrapped = imp_implementationWithBlock(^BOOL(id graphObj, int64_t cfgID, NSError * __autoreleasing *errOut) {
                    @try {
                        BOOL ok = origCommit(graphObj, commitSel, cfgID, errOut);
                        if (!ok) {
                            static unsigned sCommitFail = 0;
                            if (sCommitFail++ < 16) {
                                NSError *e = errOut ? *errOut : nil;
                                nuwa_cam_log("BWGraph commitConfigurationWithID:%lld FAILED err=%ld %s",
                                             (long long)cfgID,
                                             e ? (long)e.code : 0L,
                                             e ? (e.description.UTF8String ?: "nil") : "nil");
                            }
                        }
                        return ok;
                    } @catch (NSException *ex) {
                        NSArray<NSString *> *syms = ex.callStackSymbols;
                        NSString *top = (syms.count > 0)
                            ? [[syms subarrayWithRange:NSMakeRange(0, syms.count < 8 ? syms.count : 8)] componentsJoinedByString:@" | "]
                            : @"-";
                        nuwa_cam_log("BWGraph commitConfigurationWithID:%lld EXC name=%s reason=%s",
                                     (long long)cfgID,
                                     ex.name.UTF8String ?: "?",
                                     ex.reason.UTF8String ?: "?");
                        nuwa_cam_log("BWGraph EXC stack=%s", top.UTF8String ?: "?");
                        @throw;
                    }
                });
                method_setImplementation(mc, wrapped);
            }
        }
    });
}

/* ============================================================================
 * Public entry point called by CMCapture.framework via dlsym
 * ============================================================================ */
__attribute__((visibility("default")))
OSStatus H16ISPCaptureDeviceCreate(CFAllocatorRef allocator, CFDictionaryRef options, CFTypeRef *deviceOut) {
    (void)options;
    if (!deviceOut) return kNuwaErrParam;
    *deviceOut = NULL;
    if (!nuwa_resolve_symbols()) return kNuwaErrNotSupported;
    nuwa_install_path_b1_hooks();

    @autoreleasepool {
        NuwaBaseObjectRef dev = NULL;
        OSStatus err = gCMDerivedObjectCreate(allocator, &kNuwaDeviceVTable, gDeviceClassID(), &dev);
        if (err != noErr || !dev) {
            nuwa_cam_log("H16ISPCaptureDeviceCreate CMDerivedObjectCreate(device) failed err=%d", (int)err);
            return err ? err : kNuwaErrParam;
        }
        NuwaDeviceStorage *st = (NuwaDeviceStorage *)gCMBaseObjectGetDerivedStorage(dev);
        memset(st, 0, sizeof(*st));
        st->lock = OS_UNFAIR_LOCK_INIT;
        st->supportedProps = CFBridgingRetain(nuwa_device_supported_properties());

        NuwaBaseObjectRef front = NULL;
        NuwaBaseObjectRef back = NULL;
        err = nuwa_create_stream(allocator, true, &front);
        if (err == noErr) err = nuwa_create_stream(allocator, false, &back);
        if (err != noErr || !front || !back) {
            if (front) CFRelease(front);
            if (back) CFRelease(back);
            CFRelease(dev);
            nuwa_cam_log("H16ISPCaptureDeviceCreate stream creation failed err=%d", (int)err);
            return err ? err : kNuwaErrParam;
        }
        const void *streams[2] = { front, back };
        st->streamArray = CFArrayCreate(allocator, streams, 2, &kCFTypeArrayCallBacks);
        CFRelease(front);
        CFRelease(back);

        *deviceOut = dev;
        nuwa_cam_log("H16ISPCaptureDeviceCreate OK dev=%p streams=2 (Front=WHITE, Back=BLUE)", dev);
        return noErr;
    }
}

/* Compatibility aliases for tools that still resolve the H13 or generic entry name. */
__attribute__((visibility("default")))
OSStatus H13ISPCaptureDeviceCreate(CFAllocatorRef allocator, CFDictionaryRef options, CFTypeRef *deviceOut) {
    return H16ISPCaptureDeviceCreate(allocator, options, deviceOut);
}

__attribute__((visibility("default")))
OSStatus ISPCaptureDeviceCreate(CFAllocatorRef allocator, CFDictionaryRef options, CFTypeRef *deviceOut) {
    return H16ISPCaptureDeviceCreate(allocator, options, deviceOut);
}
