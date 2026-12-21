// SPDX-License-Identifier: BSD-2-Clause-Patent
// The nuwa audio devices for the iOS 18.6.2 (22G100, D64AP, AID8004) audio server:
//   - "Speaker"    (Device_Speaker_Aspen, BuiltIn): stereo 48 kHz output stream (dual CS35L41) + output volume control
//                  + 2 stereo 48 kHz silence input streams (Telemetry idx 0, Tap idx 1 with 'taps'=1) required by VirtualAudio
//   - "DigitalMic" (Device_DigitalMic_Aspen, BuiltIn): mono 48 kHz input stream + DataSource & Mute controls
//   - "Actuator"   (Actuator_Aspen,          BuiltIn): mono 48 kHz haptic output stream -> ShengAudioSetHaptic -> PM8550B HAP525_HV LRA
// Samples move through rings shared with the kernel service ShengAudio (package/ShengAudioAbi.h); the service feeds the audio DSP.
// Objects: plug-in (1), Speaker (2), out stream (3), in stream (4), volume (5), DigitalMic (6), Actuator (7), actuator stream (8),
// speaker telemetry stream (9), speaker tap stream (10), mic data source control (11), mic mute control (12).
#include <CoreAudio/AudioServerPlugIn.h>
#include <TargetConditionals.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <mach-o/loader.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <os/log.h>
#include "ShengAudioAbi.h"

enum {
    kPlugIn = kAudioObjectPlugInObject,
    kSpeakerDevice = 2,
    kOutStream = 3,
    kInStream = 4,
    kVolume = 5,
    kMicDevice = 6,
    kActuatorDevice = 7,
    kActuatorStream = 8,
    kSpeakerTelemetryStream = 9,
    kSpeakerTapStream = 10,
    kMicDataSource = 11,
    kMicMute = 12,
    kMaxObjectID = kMicMute,
};
#define kPlugInBundleID "org.unixnu.sheng.audio"
#define kSpeakerUID "Speaker"
#define kMicUID "DigitalMic"
#define kMicChannels 1u
#define kActuatorUID "Actuator"
static const Float64 kRate = SHENG_AUDIO_RATE;
// The time stamp period. It must exceed the safety offset plus an IO cycle, or the audio server never runs IO.
static const UInt32 kZeroPeriod = SHENG_AUDIO_RING_FRAMES;
// The time stamps start at the frame IO started on, as in Apple's sample driver, not on a grid from boot.
static uint64_t gOutZeroOrigin, gOutZeroSeed;
static uint64_t gInZeroOrigin, gInZeroSeed;
static uint64_t gActAnchorHost, gActZeroOrigin, gActZeroSeed;
static bool gActStreaming;
static UInt32 gActSilentFrames;

enum {
    kShengDevicePropertyDataSource = 'ssrc',
    kShengDevicePropertyDataSources = 'ssc#',
    kShengDevicePropertyDataSourceNameForIDCFString = 'lscn',
    kShengDevicePropertyBufferFrameSizeRange = 'fsz#',
    kShengSelectorControlClassID = 'slct',
    kShengDataSourceControlClassID = 'dsrc',
    kShengSelectorControlPropertyCurrentItem = 'scci',
    kShengSelectorControlPropertyAvailableItems = 'scai',
    kShengSelectorControlPropertyItemNameForIDCFString = 'scin',
    kShengBooleanControlClassID = 'togl',
    kShengMuteControlClassID = 'mute',
    kShengBooleanControlPropertyValue = 'bcvl',
};

static const UInt32 kMicDataSourceIDs[4] = {'imic', 'smic', 'fmic', 'lmic'};

static AudioServerPlugInHostRef gHost;
static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint gRefs = 1;
static atomic_uint gWaitThreadStarted = 0;
static io_connect_t gConnect;
static ShengAudioControl *gControl;
static int16_t *gOut, *gIn;
static UInt32 gOutUsers, gInUsers, gActUsers;
static Float32 gVolume = 1.0f;   // the volume control's scalar (slider position)
static UInt32 gMicDataSources[8] = {'imic'};
static UInt32 gMicDataSourceCount = 1u;
static atomic_uint gMicMute = 0;
static Float64 gHostTicksPerFrame;
static void setHostClock(void);

static inline bool isDevice(AudioObjectID o) {
    return o == kSpeakerDevice || o == kMicDevice || o == kActuatorDevice;
}
static inline bool isControl(AudioObjectID o) {
    return o == kVolume || o == kMicDataSource || o == kMicMute;
}
static CFStringRef micDataSourceName(UInt32 item) {
    switch (item) {
    case 'smic': return CFSTR("Back");
    case 'fmic': return CFSTR("Front");
    case 'lmic': return CFSTR("Left");
    case 'imic':
    default:     return CFSTR("Bottom");
    }
}
static inline bool isStream(AudioObjectID o) {
    return o == kOutStream || o == kInStream || o == kActuatorStream ||
           o == kSpeakerTelemetryStream || o == kSpeakerTapStream;
}
static inline bool isInputStream(AudioObjectID o) {
    return o == kInStream || o == kSpeakerTelemetryStream || o == kSpeakerTapStream;
}
static inline UInt32 streamChannels(AudioObjectID o) {
    if (o == kInStream) return kMicChannels;
    // D64AP AID8004 speaker_*.dspg hardwires inTelemetry to 48000 4i (4ch interleaved Float32).
    if (o == kSpeakerTelemetryStream) return 4u;
    return (o == kOutStream || o == kSpeakerTapStream) ? 2u : 1u;
}

// ---- Kernel service ------------------------------------------------------------------------------------------------------------
static int mapType(uint32_t type, void **out) {
    mach_vm_address_t address = 0;
    mach_vm_size_t size = 0;
    if (IOConnectMapMemory64(gConnect, type, mach_task_self(), &address, &size, kIOMapAnywhere) != kIOReturnSuccess) return -1;
    *out = (void *)(uintptr_t)address;
    return 0;
}
static int connectService(void) {
    if (gControl) return 0;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(SHENG_AUDIO_CLASS));
    if (!service) return -1;
    kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &gConnect);
    IOObjectRelease(service);
    if (kr != KERN_SUCCESS) return -1;
    void *control = NULL, *out = NULL, *in = NULL;
    if (mapType(ShengAudioMemoryControl, &control) || mapType(ShengAudioMemoryOutput, &out) || mapType(ShengAudioMemoryInput, &in)) {
        IOServiceClose(gConnect); gConnect = 0; return -1;
    }
    ShengAudioControl *c = control;
    if (c->magic != SHENG_AUDIO_MAGIC || c->version != SHENG_AUDIO_VERSION) {IOServiceClose(gConnect); gConnect = 0; return -1;}
    gOut = out; gIn = in; gControl = c;
    gHostTicksPerFrame = (Float64)c->ticks_per_frame_q32 / 4294967296.0;
    setHostClock();
    return 0;
}
static kern_return_t call(uint32_t selector) {return gConnect ? IOConnectCallScalarMethod(gConnect, selector, NULL, 0, NULL, NULL) : KERN_FAILURE;}
static inline void sendHaptic(uint32_t amp, uint32_t dur_ms) {
    if (!gConnect) return;
    uint64_t args[2] = { amp, dur_ms };
    IOConnectCallScalarMethod(gConnect, ShengAudioSetHaptic, args, 2, NULL, NULL);
}

// CoreAudio's host clock frequency is 24 MHz; sync it to kernel ticks_per_frame if booted at 19.2 MHz.
static void setHostClock(void) {
    ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
#if TARGET_OS_OSX
    diag->host_clock_result = -2;
    return;
#endif
    void *const signed_symbol = dlsym(RTLD_DEFAULT, "AudioGetHostClockFrequency");
#if __has_feature(ptrauth_calls)
    const uintptr_t symbol = (uintptr_t)ptrauth_strip(signed_symbol, ptrauth_key_function_pointer);
    Float64 (*frequency)(void) = (Float64 (*)(void))signed_symbol;
#else
    const uintptr_t symbol = (uintptr_t)signed_symbol & (((uintptr_t)1 << 47) - 1);
    Float64 (*frequency)(void) = (Float64 (*)(void))symbol;
#endif
    if (!symbol) {diag->host_clock_result = -1; return;}
    const uint64_t kernel_hz = (uint64_t)(gHostTicksPerFrame * kRate + 0.5);
    const uint32_t cur_hz = (uint32_t)(frequency() + 0.5);
    if (kernel_hz == cur_hz) {
        diag->host_clock_result = 0;
        diag->host_clock = cur_hz;
        return;
    }
    const uint32_t *code = (const uint32_t *)symbol, adrp = code[0], ldr = code[1];
    if ((adrp & 0x9f000000u) != 0x90000000u || (ldr & 0xffc00000u) != 0xfd400000u || ((ldr >> 5) & 31) != (adrp & 31)) {
        diag->host_clock_result = -1;
        return;
    }
    int64_t page = (int64_t)(((adrp >> 5) & 0x7ffffu) << 2 | ((adrp >> 29) & 3u));
    if (page & (1 << 20)) page -= 1 << 21;
    const uint64_t address = ((uintptr_t)code & ~(uintptr_t)0xfff) + (uint64_t)(page << 12) + ((ldr >> 10) & 0xfffu) * 8;
    const kern_return_t r = IOConnectCallScalarMethod(gConnect, ShengAudioSetHostClock, &address, 1, NULL, NULL);
    diag->host_clock_result = r;
    diag->host_clock = (uint32_t)frequency();
}

static void *waitForServiceThread(void *unused) {
    (void)unused;
    for (unsigned attempt = 0; attempt < 120u; ++attempt) {
        usleep(500000);
        pthread_mutex_lock(&gLock);
        const int connected = connectService();
        if (connected == 0 && gControl) {
            ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
            diag->loads += 1;
            diag->volume_milli = (UInt32)(gVolume * 1000.0f);
        }
        pthread_mutex_unlock(&gLock);
        if (connected == 0) {
            os_log_error(OS_LOG_DEFAULT, "ShengAudio: connected to kernel service (attempt %u)", attempt + 1u);
            return NULL;
        }
    }
    return NULL;
}

// ---- Helpers ---------------------------------------------------------------------------------------------------------------------
static AudioStreamBasicDescription format(UInt32 channels) {
    AudioStreamBasicDescription f = {0};
    f.mSampleRate = kRate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = 4 * channels; f.mFramesPerPacket = 1; f.mBytesPerFrame = 4 * channels;
    f.mChannelsPerFrame = channels; f.mBitsPerChannel = 32;
    return f;
}
#define REPLY(type, value) do { if (inDataSize < sizeof(type)) return kAudioHardwareBadPropertySizeError; *(type *)outData = (value); *outDataSize = sizeof(type); return 0; } while (0)
#define REPLY_STR(text) REPLY(CFStringRef, CFSTR(text))
static UInt32 latencyFrames(void) {return gControl ? gControl->lead_frames : 2 * SHENG_AUDIO_PERIOD_FRAMES;}

// ---- IUnknown --------------------------------------------------------------------------------------------------------------------
static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out);
static ULONG AddRef(void *self) {(void)self; return atomic_fetch_add(&gRefs, 1) + 1;}
static ULONG Release(void *self) {(void)self; UInt32 r = atomic_load(&gRefs); if (r) r = atomic_fetch_sub(&gRefs, 1) - 1; return r;}

static void keepImageResident(void) {
    Dl_info info;
    if (!dladdr((const void *)&keepImageResident, &info) || !info.dli_fbase) return;
    const struct mach_header_64 *header = info.dli_fbase;
    if (header->magic != MH_MAGIC_64) return;
    intptr_t slide = 0;
    const struct load_command *command = (const struct load_command *)(header + 1);
    const struct load_command *first = command;
    for (uint32_t i = 0; i < header->ncmds; ++i, command = (const struct load_command *)((const uint8_t *)command + command->cmdsize)) {
        const struct segment_command_64 *segment = (const struct segment_command_64 *)command;
        if (command->cmd == LC_SEGMENT_64 && !strcmp(segment->segname, "__TEXT")) slide = (intptr_t)header - (intptr_t)segment->vmaddr;
    }
    command = first;
    for (uint32_t i = 0; i < header->ncmds; ++i, command = (const struct load_command *)((const uint8_t *)command + command->cmdsize)) {
        const struct segment_command_64 *segment = (const struct segment_command_64 *)command;
        if (command->cmd != LC_SEGMENT_64 || !segment->vmsize || !strcmp(segment->segname, "__LINKEDIT")) continue;
        (void)mlock((const void *)(uintptr_t)(segment->vmaddr + (uint64_t)slide), (size_t)segment->vmsize);
    }
}
static OSStatus Initialize(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef host) {
    keepImageResident();
    (void)d;
    gHost = host;
    pthread_mutex_lock(&gLock);
    const int connected = connectService();
    if (connected == 0 && gControl) {
        ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
        diag->loads += 1;
        diag->volume_milli = (UInt32)(gVolume * 1000.0f);
    }
    pthread_mutex_unlock(&gLock);
    os_log_error(OS_LOG_DEFAULT, "ShengAudio: loaded, service %{public}s", connected ? "not connected" : "connected");
    if (connected && atomic_exchange(&gWaitThreadStarted, 1u) == 0u) {
        pthread_t th;
        if (pthread_create(&th, NULL, waitForServiceThread, NULL) == 0) pthread_detach(th);
    }
    return 0;
}
static OSStatus CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo *c, AudioObjectID *o) {(void)d; (void)desc; (void)c; (void)o; return kAudioHardwareUnsupportedOperationError;}
static OSStatus DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID o) {(void)d; (void)o; return kAudioHardwareUnsupportedOperationError;}
static OSStatus AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) {(void)d; (void)o; (void)c; return 0;}
static OSStatus RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o, const AudioServerPlugInClientInfo *c) {(void)d; (void)o; (void)c; return 0;}
static OSStatus PerformDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) {(void)d; (void)o; (void)a; (void)i; return 0;}
static OSStatus AbortDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o, UInt64 a, void *i) {(void)d; (void)o; (void)a; (void)i; return 0;}

// ---- Properties ------------------------------------------------------------------------------------------------------------------
static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a);
static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *size);
static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 inDataSize, UInt32 *outDataSize, void *outData);

static void trace(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 kind, OSStatus r) {
    if (!gControl) return;
    ShengAudioTrace *tr = (ShengAudioTrace *)((uint8_t *)gControl + SHENG_AUDIO_TRACE_OFFSET);
    const UInt32 info = (UInt32)o << 24 | (a->mScope >> 24) << 16 | kind | (r ? 2u : 0u);
    const UInt32 n = tr->count < SHENG_AUDIO_TRACE_SLOTS ? tr->count : SHENG_AUDIO_TRACE_SLOTS;
    for (UInt32 i = 0; i < n; ++i) if (tr->entry[i][0] == a->mSelector && tr->entry[i][1] == info) return;
    if (n < SHENG_AUDIO_TRACE_SLOTS) {tr->entry[n][0] = a->mSelector; tr->entry[n][1] = info; tr->count = n + 1;}
}

static OSStatus IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, Boolean *out) {
    (void)d; (void)pid;
    *out = (o == kVolume && (a->mSelector == kAudioLevelControlPropertyScalarValue || a->mSelector == kAudioLevelControlPropertyDecibelValue)) ||
           (o == kMicDataSource && a->mSelector == kShengSelectorControlPropertyCurrentItem) ||
           (o == kMicMute && a->mSelector == kShengBooleanControlPropertyValue) ||
           (isStream(o) && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat ||
                            a->mSelector == kAudioStreamPropertyIsActive)) ||
           (isDevice(o) && a->mSelector == kAudioDevicePropertyNominalSampleRate) ||
           (o == kMicDevice && a->mSelector == kShengDevicePropertyDataSource && a->mScope != kAudioObjectPropertyScopeOutput);
    return HasProperty(d, o, pid, a) ? 0 : kAudioHardwareUnknownPropertyError;
}

// The output volume spans kMinDb..0 dB on a squared curve over the scalar (loud in the middle, fine steps near the bottom); scalar 0 mutes.
static const Float32 kMinDb = -36.0f;
static Float32 toDb(Float32 scalar) {const Float32 r = 1.0f - (scalar < 0 ? 0 : scalar > 1 ? 1 : scalar); return kMinDb * r * r;}
static Float32 toScalar(Float32 db) {return db <= kMinDb ? 0.0f : db >= 0 ? 1.0f : 1.0f - sqrtf(db / kMinDb);}
static Float32 gain(void) {return gVolume <= 0.0f ? 0.0f : powf(10.0f, toDb(gVolume) / 20.0f);}

static OSStatus setProperty(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 size, const void *data) {
    if (o == kVolume && size >= sizeof(Float32)) {
        Float32 v = *(const Float32 *)data;
        if (a->mSelector == kAudioLevelControlPropertyDecibelValue) v = toScalar(v);
        else if (a->mSelector != kAudioLevelControlPropertyScalarValue) return kAudioHardwareUnknownPropertyError;
        gVolume = v < 0 ? 0 : v > 1 ? 1 : v;
        if (gControl) {
            ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
            diag->volume_milli = (UInt32)(gVolume * 1000.0f);
            diag->volume_sets += 1;
        }
        AudioObjectPropertyAddress changed[2] = {{kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                                                 {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain}};
        if (gHost && gHost->PropertiesChanged) gHost->PropertiesChanged(gHost, kVolume, 2, changed);
        return 0;
    }
    if (isStream(o) && (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        const AudioStreamBasicDescription *f = data;
        return size >= sizeof *f && f->mSampleRate == kRate && f->mChannelsPerFrame == streamChannels(o) ? 0 : kAudioDeviceUnsupportedFormatError;
    }
    if (isDevice(o) && a->mSelector == kAudioDevicePropertyNominalSampleRate)
        return size >= sizeof(Float64) && *(const Float64 *)data == kRate ? 0 : kAudioDeviceUnsupportedFormatError;
    if ((o == kMicDataSource && a->mSelector == kShengSelectorControlPropertyCurrentItem) ||
        (o == kMicDevice && a->mSelector == kShengDevicePropertyDataSource && a->mScope != kAudioObjectPropertyScopeOutput)) {
        if ((size % sizeof(UInt32)) != 0 || size > sizeof(gMicDataSources)) return kAudioHardwareBadPropertySizeError;
        const UInt32 count = size / (UInt32)sizeof(UInt32);
        pthread_mutex_lock(&gLock);
        if (count > 0 && data) memcpy(gMicDataSources, data, size);
        gMicDataSourceCount = count;
        pthread_mutex_unlock(&gLock);
        AudioObjectPropertyAddress changed = {
            o == kMicDataSource ? kShengSelectorControlPropertyCurrentItem : kShengDevicePropertyDataSource,
            o == kMicDataSource ? kAudioObjectPropertyScopeGlobal : kAudioObjectPropertyScopeInput,
            kAudioObjectPropertyElementMain
        };
        if (gHost && gHost->PropertiesChanged) gHost->PropertiesChanged(gHost, o, 1, &changed);
        return 0;
    }
    if (o == kMicMute && a->mSelector == kShengBooleanControlPropertyValue) {
        if (size < sizeof(UInt32) || !data) return kAudioHardwareBadPropertySizeError;
        atomic_store(&gMicMute, (*(const UInt32 *)data) ? 1u : 0u);
        AudioObjectPropertyAddress changed = {kShengBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        if (gHost && gHost->PropertiesChanged) gHost->PropertiesChanged(gHost, kMicMute, 1, &changed);
        return 0;
    }
    if (isStream(o) && a->mSelector == kAudioStreamPropertyIsActive) return size >= sizeof(UInt32) ? 0 : kAudioHardwareBadPropertySizeError;
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus SetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 size, const void *data) {
    (void)d; (void)pid; (void)qs; (void)q;
    const OSStatus r = setProperty(o, a, size, data);
    trace(o, a, 1, r);
    return r;
}

static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a) {
    UInt32 size = 0;
    return GetPropertyDataSize(d, o, pid, a, 0, NULL, &size) == 0;
}

static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a,
                                    UInt32 qs, const void *q, UInt32 *size) {
    if (o == kMicDataSource && a->mSelector == kShengSelectorControlPropertyItemNameForIDCFString) {
        *size = (UInt32)sizeof(CFStringRef);
        return 0;
    }
    if (o == kMicDevice && a->mSelector == kShengDevicePropertyDataSourceNameForIDCFString &&
        a->mScope != kAudioObjectPropertyScopeOutput) {
        *size = (UInt32)sizeof(AudioValueTranslation);
        return 0;
    }
    UInt8 scratch[1024];
    UInt32 written = 0;
    OSStatus r = GetPropertyData(d, o, pid, a, qs, q, sizeof scratch, &written, scratch);
    if (r == 0) *size = written;
    return r;
}

static UInt32 objects(AudioObjectID o, AudioObjectPropertyScope scope, AudioObjectID *list) {
    UInt32 n = 0;
    if (o == kPlugIn) {
        list[n++] = kSpeakerDevice;
        list[n++] = kMicDevice;
        list[n++] = kActuatorDevice;
    } else if (o == kSpeakerDevice) {
        if (scope != kAudioObjectPropertyScopeInput) {
            list[n++] = kOutStream;
            list[n++] = kVolume;
        }
        if (scope != kAudioObjectPropertyScopeOutput) {
            list[n++] = kSpeakerTelemetryStream;
            list[n++] = kSpeakerTapStream;
        }
    } else if (o == kMicDevice) {
        if (scope != kAudioObjectPropertyScopeOutput) {
            list[n++] = kInStream;
            list[n++] = kMicDataSource;
            list[n++] = kMicMute;
        }
    } else if (o == kActuatorDevice) {
        if (scope != kAudioObjectPropertyScopeInput) list[n++] = kActuatorStream;
    }
    return n;
}

static OSStatus propertyData(AudioObjectID o, const AudioObjectPropertyAddress *a, UInt32 qs, const void *q, UInt32 inDataSize,
                             UInt32 *outDataSize, void *outData) {
    const AudioObjectPropertySelector s = a->mSelector;
    if (o <= kMaxObjectID && (s == kAudioObjectPropertyCustomPropertyInfoList || ((s == kAudioPlugInPropertyBoxList ||
        s == kAudioPlugInPropertyClockDeviceList) && o == kPlugIn) || ((s == 'taps') && isStream(o) && o != kSpeakerTapStream))) {
        *outDataSize = 0;
        return 0;
    }
    switch (o) {
    case kPlugIn:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kAudioObjectUnknown);
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: {
            AudioObjectID list[3];
            const UInt32 n = objects(kPlugIn, a->mScope, list);
            UInt32 out = 0;
            for (UInt32 i = 0; i < n && (out + 1) * sizeof(AudioObjectID) <= inDataSize; ++i)
                ((AudioObjectID *)outData)[out++] = list[i];
            *outDataSize = out * (UInt32)sizeof(AudioObjectID);
            return 0;
        }
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            CFStringRef uid = qs >= sizeof(CFStringRef) ? *(const CFStringRef *)q : NULL;
            AudioObjectID found = kAudioObjectUnknown;
            if (uid) {
                if (CFStringCompare(uid, CFSTR(kSpeakerUID), 0) == kCFCompareEqualTo) found = kSpeakerDevice;
                else if (CFStringCompare(uid, CFSTR(kMicUID), 0) == kCFCompareEqualTo) found = kMicDevice;
                else if (CFStringCompare(uid, CFSTR(kActuatorUID), 0) == kCFCompareEqualTo) found = kActuatorDevice;
            }
            REPLY(AudioObjectID, found);
        }
        case kAudioPlugInPropertyResourceBundle: REPLY_STR("");
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kSpeakerDevice:
    case kMicDevice:
    case kActuatorDevice: {
        const UInt32 devCh = (o == kSpeakerDevice) ? ((a->mScope == kAudioObjectPropertyScopeInput) ? 6u : 2u) :
                             (o == kMicDevice) ? kMicChannels : 1u;
        const bool running = (o == kSpeakerDevice) ? (gOutUsers > 0) : (o == kMicDevice) ? (gInUsers > 0) : (gActUsers > 0);
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kPlugIn);
        case kAudioObjectPropertyName:
            if (o == kSpeakerDevice) REPLY_STR(kSpeakerUID);
            if (o == kMicDevice) REPLY_STR(kMicUID);
            REPLY_STR(kActuatorUID);
        case kAudioObjectPropertyManufacturer: REPLY_STR("UniXNU");
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioObjectPropertyModelName:
            if (o == kSpeakerDevice) REPLY_STR(kSpeakerUID);
            if (o == kMicDevice) REPLY_STR(kMicUID);
            REPLY_STR(kActuatorUID);
        case kAudioObjectPropertySerialNumber:
            if (o == kSpeakerDevice) REPLY_STR("0001");
            if (o == kMicDevice) REPLY_STR("0002");
            REPLY_STR("0003");
        case kAudioObjectPropertyFirmwareVersion: REPLY_STR("1.0");
        case kAudioObjectPropertyIdentify: REPLY(UInt32, 0);
        case 'accs': REPLY(UInt32, 0);
        case 'auto': REPLY(UInt32, 0);
        case kAudioObjectPropertyElementName: REPLY_STR("");
        case kAudioDevicePropertyConfigurationApplication: REPLY_STR("com.apple.Preferences");
        // BuiltIn: D64AP AID8004 VirtualAudio matches Device_Speaker_Aspen ("Speaker"), Device_DigitalMic_Aspen ("DigitalMic"), and Actuator_Aspen ("Actuator").
        case kAudioDevicePropertyTransportType: REPLY(UInt32, kAudioDeviceTransportTypeBuiltIn);
        case kAudioDevicePropertyRelatedDevices: REPLY(AudioObjectID, o);
        case kAudioDevicePropertyClockDomain: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, running);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
            REPLY(UInt32, (o == kSpeakerDevice && a->mScope != kAudioObjectPropertyScopeInput) ||
                          (o == kMicDevice && a->mScope != kAudioObjectPropertyScopeOutput));
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            REPLY(UInt32, o == kSpeakerDevice && a->mScope != kAudioObjectPropertyScopeInput);
        case kAudioDevicePropertyLatency:
            if (o == kMicDevice && a->mScope == kAudioObjectPropertyScopeOutput) REPLY(UInt32, 0);
            REPLY(UInt32, o == kActuatorDevice ? 0u : latencyFrames());
        case kAudioDevicePropertySafetyOffset:
            if (o == kMicDevice && a->mScope == kAudioObjectPropertyScopeOutput) REPLY(UInt32, 0);
            REPLY(UInt32, o == kActuatorDevice ? SHENG_AUDIO_PERIOD_FRAMES : latencyFrames() + 2 * SHENG_AUDIO_PERIOD_FRAMES);
        case kAudioDevicePropertyNominalSampleRate: REPLY(Float64, kRate);
        case kAudioDevicePropertyAvailableNominalSampleRates: REPLY(AudioValueRange, ((AudioValueRange){kRate, kRate}));
        case kAudioDevicePropertyIsHidden: REPLY(UInt32, 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: REPLY(UInt32, kZeroPeriod);
        case kAudioDevicePropertyClockIsStable: REPLY(UInt32, 1);
        case kAudioDevicePropertyClockAlgorithm: REPLY(UInt32, kAudioDeviceClockAlgorithmRaw);
        case kShengDevicePropertyBufferFrameSizeRange:
            REPLY(AudioValueRange, ((AudioValueRange){o == kActuatorDevice ? 64.0 : 256.0, 1024.0}));
        case kShengDevicePropertyDataSources: {
            if (o != kMicDevice || a->mScope == kAudioObjectPropertyScopeOutput) return kAudioHardwareUnknownPropertyError;
            if (inDataSize < sizeof(kMicDataSourceIDs)) return kAudioHardwareBadPropertySizeError;
            memcpy(outData, kMicDataSourceIDs, sizeof(kMicDataSourceIDs));
            *outDataSize = (UInt32)sizeof(kMicDataSourceIDs);
            return 0;
        }
        case kShengDevicePropertyDataSource: {
            if (o != kMicDevice || a->mScope == kAudioObjectPropertyScopeOutput) return kAudioHardwareUnknownPropertyError;
            pthread_mutex_lock(&gLock);
            const UInt32 bytes = gMicDataSourceCount * (UInt32)sizeof(UInt32);
            if (inDataSize < bytes) {
                pthread_mutex_unlock(&gLock);
                return kAudioHardwareBadPropertySizeError;
            }
            if (bytes > 0) memcpy(outData, gMicDataSources, bytes);
            pthread_mutex_unlock(&gLock);
            *outDataSize = bytes;
            return 0;
        }
        case kShengDevicePropertyDataSourceNameForIDCFString: {
            if (o != kMicDevice || a->mScope == kAudioObjectPropertyScopeOutput) return kAudioHardwareUnknownPropertyError;
            if (inDataSize < sizeof(AudioValueTranslation)) return kAudioHardwareBadPropertySizeError;
            AudioValueTranslation *tr = (AudioValueTranslation *)outData;
            if (!tr->mInputData || tr->mInputDataSize != sizeof(UInt32) ||
                !tr->mOutputData || tr->mOutputDataSize != sizeof(CFStringRef))
                return kAudioHardwareBadPropertySizeError;
            *(CFStringRef *)tr->mOutputData = micDataSourceName(*(const UInt32 *)tr->mInputData);
            *outDataSize = (UInt32)sizeof(AudioValueTranslation);
            return 0;
        }
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32 *)outData)[0] = 1; ((UInt32 *)outData)[1] = devCh >= 2u ? 2u : 1u;
            *outDataSize = 2 * sizeof(UInt32); return 0;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            const UInt32 bytes = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + devCh * sizeof(AudioChannelDescription));
            if (inDataSize < bytes) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *l = outData;
            memset(l, 0, bytes);
            l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            l->mNumberChannelDescriptions = devCh;
            if (devCh == 1u) {
                l->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Mono;
            } else {
                for (UInt32 c = 0; c < devCh; ++c)
                    l->mChannelDescriptions[c].mChannelLabel = (c & 1u) ? kAudioChannelLabel_Right : kAudioChannelLabel_Left;
            }
            *outDataSize = bytes; return 0;
        }
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList: {
            AudioObjectID list[8];
            UInt32 n = objects(o, a->mScope, list), out = 0;
            for (UInt32 i = 0; i < n; ++i) {
                if (s == kAudioDevicePropertyStreams && isControl(list[i])) continue;
                if (s == kAudioObjectPropertyControlList && !isControl(list[i])) continue;
                if ((out + 1) * sizeof(AudioObjectID) > inDataSize) break;
                ((AudioObjectID *)outData)[out++] = list[i];
            }
            *outDataSize = out * (UInt32)sizeof(AudioObjectID); return 0;
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
    case kOutStream:
    case kInStream:
    case kActuatorStream:
    case kSpeakerTelemetryStream:
    case kSpeakerTapStream: {
        const UInt32 channels = streamChannels(o);
        const AudioObjectID owner = (o == kOutStream || o == kSpeakerTelemetryStream || o == kSpeakerTapStream) ? kSpeakerDevice :
                                    (o == kInStream) ? kMicDevice : kActuatorDevice;
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, owner);
        case kAudioObjectPropertyName:
            if (o == kOutStream) REPLY_STR("Speaker");
            if (o == kSpeakerTelemetryStream) REPLY_STR("SpeakerTelemetry");
            if (o == kSpeakerTapStream) REPLY_STR("SpeakerTap");
            if (o == kInStream) REPLY_STR("Microphone");
            REPLY_STR("Actuator");
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case 'taps': REPLY(UInt32, 1);
        case kAudioStreamPropertyIsActive: REPLY(UInt32, 1);
        case kAudioStreamPropertyDirection: REPLY(UInt32, isInputStream(o));
        case kAudioStreamPropertyTerminalType:
            REPLY(UInt32, o == kInStream ? kAudioStreamTerminalTypeMicrophone :
                          (o == kSpeakerTelemetryStream || o == kSpeakerTapStream) ? kAudioStreamTerminalTypeUnknown :
                          kAudioStreamTerminalTypeSpeaker);
        case kAudioStreamPropertyStartingChannel: REPLY(UInt32, o == kSpeakerTapStream ? 5u : 1u);
        case kAudioStreamPropertyLatency: REPLY(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: REPLY(AudioStreamBasicDescription, format(channels));
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription r = {format(channels), {kRate, kRate}};
            REPLY(AudioStreamRangedDescription, r);
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    }
    case kVolume:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioLevelControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioVolumeControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kSpeakerDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioLevelControlPropertyScalarValue: REPLY(Float32, gVolume);
        case kAudioLevelControlPropertyDecibelValue: REPLY(Float32, toDb(gVolume));
        case kAudioLevelControlPropertyDecibelRange: REPLY(AudioValueRange, ((AudioValueRange){kMinDb, 0.0}));
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = toDb(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = toScalar(*(Float32 *)outData); *outDataSize = sizeof(Float32); return 0;
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kMicDataSource:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kShengSelectorControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kShengDataSourceControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kMicDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeInput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kShengSelectorControlPropertyAvailableItems: {
            if (inDataSize < sizeof(kMicDataSourceIDs)) return kAudioHardwareBadPropertySizeError;
            memcpy(outData, kMicDataSourceIDs, sizeof(kMicDataSourceIDs));
            *outDataSize = (UInt32)sizeof(kMicDataSourceIDs);
            return 0;
        }
        case kShengSelectorControlPropertyCurrentItem: {
            pthread_mutex_lock(&gLock);
            const UInt32 bytes = gMicDataSourceCount * (UInt32)sizeof(UInt32);
            if (inDataSize < bytes) {
                pthread_mutex_unlock(&gLock);
                return kAudioHardwareBadPropertySizeError;
            }
            if (bytes > 0) memcpy(outData, gMicDataSources, bytes);
            pthread_mutex_unlock(&gLock);
            *outDataSize = bytes;
            return 0;
        }
        case kShengSelectorControlPropertyItemNameForIDCFString: {
            const UInt32 item = (qs >= sizeof(UInt32) && q) ? *(const UInt32 *)q : 'imic';
            REPLY(CFStringRef, micDataSourceName(item));
        }
        default: return kAudioHardwareUnknownPropertyError;
        }
    case kMicMute:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kShengBooleanControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kShengMuteControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kMicDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeInput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kShengBooleanControlPropertyValue: REPLY(UInt32, atomic_load(&gMicMute) ? 1u : 0u);
        default: return kAudioHardwareUnknownPropertyError;
        }
    default:
        return kAudioHardwareBadObjectError;
    }
}

static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid, const AudioObjectPropertyAddress *a, UInt32 qs,
                                const void *q, UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    (void)d;
    const OSStatus r = propertyData(o, a, qs, q, inDataSize, outDataSize, outData);
    trace(o, a, 0, r);
    if (r == kAudioHardwareUnknownPropertyError) {
        static UInt64 seen[128];
        static atomic_uint count;
        const UInt64 key = (UInt64)o << 56 ^ (UInt64)a->mSelector << 24 ^ a->mScope;
        unsigned n = atomic_load(&count);
        for (unsigned i = 0; i < n && i < 128; ++i) if (seen[i] == key) return r;
        n = atomic_fetch_add(&count, 1);
        if (n < 128) seen[n] = key;
        const UInt32 v = a->mSelector, sc = a->mScope;
        if (gControl && n < SHENG_AUDIO_DIAG_SLOTS) {
            ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
            diag->selector[n] = v;
            diag->where[n] = (UInt32)o << 24 | (sc >> 24);
            diag->count = n + 1;
        }
        os_log_error(OS_LOG_DEFAULT, "ShengAudio: unknown property object %u selector '%c%c%c%c' scope '%c%c%c%c' element %u pid %d", o,
               (char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v, (char)(sc >> 24), (char)(sc >> 16), (char)(sc >> 8), (char)sc,
               a->mElement, pid);
    }
    return r;
}

// ---- IO ----------------------------------------------------------------------------------------------------------------------------
static ShengAudioRoute *audioRoute(void) {
    return (ShengAudioRoute *)((uint8_t *)gControl + SHENG_AUDIO_ROUTE_OFFSET);
}

static void noteRoute(AudioObjectID device, UInt32 client, bool start) {
    if (!gControl) return;
    ShengAudioRoute *r = audioRoute();
    const unsigned index = device == kSpeakerDevice ? 0 : device == kMicDevice ? 1 : 2;
    __atomic_fetch_add(start ? &r->starts[index] : &r->stops[index], 1u, __ATOMIC_RELAXED);
    if (!start || device != kSpeakerDevice) return;
    // This page can be shared across plug-in instances. Zero is a valid client ID.
    const uint64_t tag = (uint64_t)client + 1u;
    for (unsigned i = 0; i < SHENG_AUDIO_CLIENT_SLOTS; ++i) {
        uint64_t empty = 0;
        if (__atomic_compare_exchange_n(&r->client_ids[i], &empty, tag, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            __atomic_fetch_add(&r->out_clients, 1u, __ATOMIC_RELAXED);
            return;
        }
        if (empty == tag) return;
    }
    r->clients_full = 1;
}

static OSStatus StartIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client) {
    (void)d;
    if (!isDevice(o)) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    OSStatus r = 0;
    if (connectService() || !gControl) {
        r = kAudioHardwareNotRunningError;
    } else if (o == kSpeakerDevice) {
        if (gOutUsers == 0) {
            setHostClock();
            if (call(ShengAudioStartOutput) != KERN_SUCCESS) r = kAudioHardwareNotRunningError;
            else {
                const uint64_t host = mach_absolute_time(), anchor = gControl->out_anchor_host;
                gOutZeroOrigin = host > anchor ? (uint64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
                gOutZeroSeed++;
            }
        }
        if (!r) gOutUsers++;
    } else if (o == kMicDevice) {
        if (gInUsers == 0) {
            setHostClock();
            if (call(ShengAudioStartInput) != KERN_SUCCESS) r = kAudioHardwareNotRunningError;
            else {
                const uint64_t host = mach_absolute_time(), anchor = gControl->in_anchor_host;
                gInZeroOrigin = host > anchor ? (uint64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
                gInZeroSeed++;
            }
            os_log_error(OS_LOG_DEFAULT, "ShengAudio: StartIO DigitalMic r=%d", (int)r);
        }
        if (!r) gInUsers++;
    } else {
        if (gActUsers == 0) {
            setHostClock();
            gActAnchorHost = mach_absolute_time();
            gActZeroOrigin = 0;
            gActZeroSeed++;
            gActStreaming = false;
            gActSilentFrames = 0u;
            os_log_error(OS_LOG_DEFAULT, "ShengAudio: StartIO Actuator");
        }
        gActUsers++;
    }
    if (!r) noteRoute(o, client, true);
    pthread_mutex_unlock(&gLock);
    return r;
}
static OSStatus StopIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client) {
    (void)d;
    if (!isDevice(o)) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    if (o == kSpeakerDevice && gOutUsers && --gOutUsers == 0) call(ShengAudioStopOutput);
    else if (o == kMicDevice && gInUsers && --gInUsers == 0) call(ShengAudioStopInput);
    else if (o == kActuatorDevice && gActUsers && --gActUsers == 0) {
        gActStreaming = false;
        gActSilentFrames = 0u;
        sendHaptic(0, 0);
    }
    noteRoute(o, client, false);
    pthread_mutex_unlock(&gLock);
    return 0;
}
static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, Float64 *sampleTime, UInt64 *hostTime, UInt64 *seed) {
    (void)d; (void)client;
    if (!gControl) return kAudioHardwareNotRunningError;
    uint32_t seq = 0;
    uint64_t anchor;
    if (o == kMicDevice) {
        do {seq = gControl->in_seq; anchor = gControl->in_anchor_host;} while ((seq & 1) || seq != gControl->in_seq);
    } else if (o == kActuatorDevice) {
        anchor = gActAnchorHost ? gActAnchorHost : mach_absolute_time();
    } else {
        do {seq = gControl->out_seq; anchor = gControl->out_anchor_host;} while ((seq & 1) || seq != gControl->out_seq);
    }
    const uint64_t zOrigin = (o == kMicDevice) ? gInZeroOrigin : (o == kActuatorDevice) ? gActZeroOrigin : gOutZeroOrigin;
    const uint64_t zSeed = (o == kMicDevice) ? gInZeroSeed : (o == kActuatorDevice) ? gActZeroSeed : gOutZeroSeed;
    const uint64_t now = mach_absolute_time();
    const Float64 period = gHostTicksPerFrame * kZeroPeriod;
    const uint64_t origin = anchor + (uint64_t)((Float64)zOrigin * gHostTicksPerFrame);
    const uint64_t wraps = now > origin ? (uint64_t)((Float64)(now - origin) / period) : 0;
    *sampleTime = (Float64)(zOrigin + wraps * kZeroPeriod);
    *hostTime = origin + (uint64_t)((Float64)wraps * period);
    *seed = 1 + seq / 2 + zSeed;
    return 0;
}
static OSStatus WillDoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, Boolean *will, Boolean *inPlace) {
    (void)d; (void)client;
    if (o == kMicDevice) *will = (op == kAudioServerPlugInIOOperationReadInput);
    else if (o == kSpeakerDevice) *will = (op == kAudioServerPlugInIOOperationWriteMix || op == kAudioServerPlugInIOOperationReadInput);
    else *will = (op == kAudioServerPlugInIOOperationWriteMix);
    *inPlace = true;
    return 0;
}
static OSStatus BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info; return 0;
}
static void noteThread(ShengAudioDiag *diag) {
    const thread_act_t self = mach_thread_self();
    thread_extended_info_data_t info;
    mach_msg_type_number_t count = THREAD_EXTENDED_INFO_COUNT;
    if (thread_info(self, THREAD_EXTENDED_INFO, (thread_info_t)&info, &count) == KERN_SUCCESS) {
        diag->io_pri = info.pth_curpri;
        diag->io_base = info.pth_priority;
        diag->io_policy = info.pth_policy;
        if (!diag->io_pri_min || info.pth_curpri < diag->io_pri_min) diag->io_pri_min = info.pth_curpri;
    }
    thread_time_constraint_policy_data_t tc;
    count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t def = false;
    if (thread_policy_get(self, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&tc, &count, &def) == KERN_SUCCESS) {
        diag->io_tc = def ? 0 : 1;
        diag->io_period = tc.period;
        diag->io_computation = tc.computation;
        diag->io_constraint = tc.constraint;
    } else diag->io_tc = -1;
    mach_port_deallocate(mach_task_self(), self);
}
static inline int16_t toS16(Float32 v) {
    if (!isfinite(v)) return 0;
    v *= 32767.0f;
    return (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : v);
}

// Distinguish exact silence from sub-LSB samples even with flush-to-zero enabled.
static UInt32 noteMix(const Float32 *src, UInt32 frames, UInt32 stream, UInt32 client, UInt32 index) {
    ShengAudioRoute *r = audioRoute();
    r->last_client = client;
    r->last_stream = stream;
    if (index < 8u) {
        uint32_t bits[8] = {0};
        const size_t count = frames < 4u ? frames * 2u : 8u;
        memcpy(bits, src, count * sizeof *bits);
        os_log_info(OS_LOG_DEFAULT, "ShengAudio: WriteMix #%u client=%u stream=%u frames=%u main=%{private}p bits=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x",
                    index, client, stream, frames, (const void *)src, bits[0], bits[1], bits[2], bits[3], bits[4], bits[5], bits[6], bits[7]);
    }
    uint32_t top = 0;
    bool invalid = false;
    for (size_t i = 0; i < (size_t)frames * 2u; ++i) {
        uint32_t bits;
        memcpy(&bits, src + i, sizeof bits);
        bits &= 0x7fffffffu;
        if (bits >= 0x7f800000u) invalid = true;
        else if (bits > top) top = bits;
    }
    Float32 peak;
    memcpy(&peak, &top, sizeof peak);
    const UInt32 scaled = (UInt32)(fminf(peak, 1.0f) * 32767.0f);
    if (top > r->peak_bits) r->peak_bits = top;
    if (invalid) r->invalid_writes++;
    else if (!top) r->silent_writes++;
    else if (!scaled) r->tiny_writes++;
    return scaled;
}
static OSStatus DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, AudioObjectID stream, UInt32 client, UInt32 op, UInt32 frames,
                              const AudioServerPlugInIOCycleInfo *info, void *main, void *secondary) {
    (void)d; (void)o; (void)secondary;
    if (!gControl || !frames) return 0;
    if (!main || !info) return kAudioHardwareIllegalOperationError;
    const uint64_t host = mach_absolute_time(), anchor = gControl->out_anchor_host;
    const int64_t nowFrames = host > anchor ? (int64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0;
    ShengAudioDiag *diag = (ShengAudioDiag *)((uint8_t *)gControl + SHENG_AUDIO_DIAG_OFFSET);
    if (op == kAudioServerPlugInIOOperationWriteMix && stream == kOutStream) {
        const int32_t ahead = (int32_t)((int64_t)info->mOutputTime.mSampleTime - nowFrames);
        const int32_t skew = (int32_t)((int64_t)info->mCurrentTime.mSampleTime - nowFrames);
        if (!diag->writes || skew < diag->skew_min) diag->skew_min = skew;
        if (!diag->writes || skew > diag->skew_max) diag->skew_max = skew;
        if (!diag->writes || ahead < diag->ahead_min) diag->ahead_min = ahead;
        if (!diag->writes || ahead > diag->ahead_max) diag->ahead_max = ahead;
        diag->io_frames = frames;
        if (diag->writes < 4u || (diag->writes & 4095u) == 0u) noteThread(diag);
        diag->writes += 1;
        const Float32 *src = main;
        uint64_t t = (uint64_t)info->mOutputTime.mSampleTime;
        const Float32 g = gain();
        if (gControl) {
            const Float32 clamped = g < 0.0f ? 0.0f : g > 1.0f ? 1.0f : g;
            gControl->volume_gain_q24 = (UInt32)(clamped * (Float32)(1u << 24));
        }
        const UInt32 p = noteMix(src, frames, stream, client, diag->writes - 1u);
        if (p > diag->mix_peak) diag->mix_peak = p;
        if (diag->last_host) {
            const Float64 ms = (Float64)(host - diag->last_host) / gHostTicksPerFrame / (kRate / 1000.0);
            diag->interval[ms < 15 ? 0 : ms < 25 ? 1 : ms < 40 ? 2 : ms < 80 ? 3 : ms < 160 ? 4 : 5] += 1;
            if (ms < 160 && t > diag->last_end) {diag->gaps += 1; diag->gap_frames += (uint32_t)(t - diag->last_end);}
        }
        diag->last_host = host;
        diag->last_end = t + frames;
        diag->frames_total += frames;
        const uint64_t written = gControl->out_written;
        if (t < written) {
            diag->overlaps += 1;
            if (written - t > diag->overlap_max) diag->overlap_max = (uint32_t)(written - t);
        }
        for (UInt32 i = 0; i < frames; ++i, ++t) {
            int16_t *dst = gOut + 2 * (t % SHENG_AUDIO_RING_FRAMES);
            dst[0] = toS16(dst[0] / 32767.0f + src[2 * i] * g);
            dst[1] = toS16(dst[1] / 32767.0f + src[2 * i + 1] * g);
        }
        if (t > gControl->out_written) gControl->out_written = t;
        gControl->out_written_host = host;
    } else if (op == kAudioServerPlugInIOOperationWriteMix && stream == kActuatorStream) {
        ShengAudioRoute *r = audioRoute();
        r->actuator_writes++;
        const Float32 *src = main;
        Float32 peak = 0.0f;
        bool hasSignal = false;
        for (UInt32 i = 0; i < frames; ++i) {
            if (!isfinite(src[i])) continue;
            const Float32 v = fabsf(src[i]);
            if (v > 0.0f) hasSignal = true;
            if (v > peak) peak = v;
        }
        if (hasSignal) r->actuator_signal++;
        if (peak > 0.015f) {
            gActSilentFrames = 0u;
            gActStreaming = true;
            const Float32 norm = sqrtf(fminf(peak, 1.0f));
            UInt32 amp = 36u + (UInt32)(norm * 91.0f + 0.5f);
            if (amp > 0x7fu) amp = 0x7fu;
            UInt32 dur_ms = (UInt32)(((uint64_t)frames * 1000ULL + SHENG_AUDIO_RATE - 1ULL) / SHENG_AUDIO_RATE) + 4u;
            if (dur_ms < 8u) dur_ms = 8u;
            static atomic_uint actLogCount = 0;
            const unsigned n = atomic_fetch_add(&actLogCount, 1u);
            if (n < 8u) {
                os_log_error(OS_LOG_DEFAULT, "ShengAudio: Actuator haptic #%u frames=%u amp=%u dur=%ums", n, (unsigned)frames, (unsigned)amp, (unsigned)dur_ms);
            }
            sendHaptic(amp, dur_ms);
        } else if (gActStreaming) {
            gActSilentFrames += frames;
            if (gActSilentFrames >= 192u) {
                gActStreaming = false;
                gActSilentFrames = 0u;
                sendHaptic(0, 0);
            }
        }
    } else if (op == kAudioServerPlugInIOOperationReadInput && (stream == kSpeakerTelemetryStream || stream == kSpeakerTapStream)) {
        memset(main, 0, (size_t)frames * streamChannels(stream) * sizeof(Float32));
    } else if (op == kAudioServerPlugInIOOperationReadInput && stream == kInStream) {
        const uint64_t inAnchor = gControl->in_anchor_host;
        const int64_t inNowFrames = host > inAnchor ? (int64_t)((Float64)(host - inAnchor) / gHostTicksPerFrame) : 0;
        const int32_t behind = (int32_t)(inNowFrames - (int64_t)info->mInputTime.mSampleTime);
        if (!diag->behind_max || behind < diag->behind_min) diag->behind_min = behind;
        if (behind > diag->behind_max) diag->behind_max = behind;
        Float32 *dst = main;
        uint64_t t = (uint64_t)info->mInputTime.mSampleTime;
        const uint64_t written = gControl->in_written;
        if (t + frames > written) diag->in_misses += 1;
        if (atomic_load(&gMicMute)) {
            memset(main, 0, (size_t)frames * kMicChannels * sizeof(Float32));
        } else {
            for (UInt32 i = 0; i < frames; ++i, ++t) {
                const Float32 s = t < written ? gIn[t % SHENG_AUDIO_RING_FRAMES] / 32768.0f : 0.0f;
                for (UInt32 c = 0; c < kMicChannels; ++c) dst[kMicChannels * i + c] = s;
            }
        }
    }
    return 0;
}
static OSStatus EndIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info; return 0;
}

static AudioServerPlugInDriverInterface gInterface = {
    NULL, QueryInterface, AddRef, Release, Initialize, CreateDevice, DestroyDevice, AddDeviceClient, RemoveDeviceClient,
    PerformDeviceConfigurationChange, AbortDeviceConfigurationChange, HasProperty, IsPropertySettable, GetPropertyDataSize,
    GetPropertyData, SetPropertyData, StartIO, StopIO, GetZeroTimeStamp, WillDoIOOperation, BeginIOOperation, DoIOOperation, EndIOOperation};
static AudioServerPlugInDriverInterface *gInterfacePtr = &gInterface;

static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out) {
    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, uuid);
    HRESULT r = E_NOINTERFACE;
    if (CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID)) {
        AddRef(self);
        *out = &gInterfacePtr;
        r = S_OK;
    }
    CFRelease(requested);
    return r;
}

__attribute__((visibility("default"))) void *ShengAudio_Create(CFAllocatorRef allocator, CFUUIDRef type) {
    (void)allocator;
    if (!CFEqual(type, kAudioServerPlugInTypeUUID)) return NULL;
    if (!gHostTicksPerFrame) {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        gHostTicksPerFrame = 1e9 / kRate * tb.denom / tb.numer;
    }
    return &gInterfacePtr;
}
