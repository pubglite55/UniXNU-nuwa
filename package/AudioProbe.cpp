// SPDX-License-Identifier: BSD-2-Clause-Patent
// Speaker playback on the sheng board (boot argument audio, bits: 1 serve, 2 play a test tone first, 4 bring up the microphone
// path, 8 press the power button once at 150 s for the lock sound; needs adsp=2). One kernel thread brings the path up in order:
//   1  pass-through stream mapping in the apps SMMU for the DSP's audio streams, and the DSP's period buffers
//   2  pins: secondary MI2S to the LPASS function, the two amplifier I2C buses, reset low 2 ms then released (nuwa settle wait: 10 ms)
//   3  QUP clocks and the two GENI I2C engines (QUP1 SE5, QUP2 SE0) at 400 kHz from the 19.2 MHz DFS level
//   4  the six CS35L43 amplifiers: identity and configuration (ShengCs35l43.c)
//   5  the audio DSP: "adsp_apps" packet router channel, framework readiness, speaker device and playback stream graphs
//      (ShengAudioReach.c), buffer mapping
//   6  the audio service (ShengAudioService.cpp) that iOS's audio server plug-in opens; with audio=2 a 750 Hz test tone plays first
//      for audio-tone-ms (default 1500), attenuated by audio-atten dB (default 30)
// Then the thread serves the plug-in: on start it powers the amplifiers up, prepares and starts both graphs and keeps four 10 ms
// periods queued at the DSP, each copied from the shared playback ring (ShengAudioAbi.h) as the previous one returns; on stop it stops
// the graphs and powers the amplifiers down. Once the microphone test passed, input requests start and stop the capture graphs the same
// way, and each returned capture period is copied into the shared capture ring. Waiting happens only on this thread: the DSP thread's
// callbacks copy each answer into a ring and wake it.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include "AppsSmmuLock.h"
#include <string.h>
extern "C" {
#include "ShengAdsp.h"
#include "ShengGpr.h"
#include "ShengAudioReach.h"
#include "NuwaMicRoute.h"
#include "ShengCs35l43.h"
#include "GeniI2c.h"
#include "AudioI2cDiag.h"
#ifdef NUWA_AUDIO_CS35L41
#include "NuwaAudioI2cClock.h"
#include "NuwaAudioPd.h"
#endif
#include "TouchBoard.h"
#include "SmmuBypass.h"
#include "QcomRpmh.h"
#include "ShengAudioAbi.h"
}
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>
#include "NuwaAudioRetry.h"
#include "NuwaAudioDsp.h"
#ifdef NUWA_AUDIO_CS35L41
#include "NuwaCs35l41.h"
#include "NuwaWcd938xMic.h"
#include "NuwaAmpRoute.h"
#endif

extern kmod_info_t g_kernel_kmod_info;
extern "C" void native_audio_service_static_init(void) __asm__("__GLOBAL__sub_I_ShengAudioService.cpp");
extern "C" void sheng_audio_service_start(void);
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t) __attribute__((weak_import));

extern "C" ShengAdspChannel *sheng_adsp_channel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) __attribute__((weak_import));
extern "C" int sheng_adsp_send(ShengAdspChannel *, const void *, uint32_t) __attribute__((weak_import));
// Local ringback mixer (NuwaVoiceCall.c); absent on builds without voice control.
extern "C" uint32_t nuwa_voice_mix_ringback(int16_t *, uint32_t) __attribute__((weak_import));
// [0] stage (see the list above, x10 for sub-steps, 60 serving; negative: the step that failed), [1] last DSP status, [2] DSP
// answers, [3] buffer map handle, [4] periods sent, [5] periods returned, [6] amplifiers identified (bit per amplifier),
// [7] amplifiers with the PLL locked, [8] amplifiers reporting errors, [9] SMMU result (bit per stream, or an error code << 8),
// [10] bus 0 engine (proto << 24 | clock config), [11] bus 1 engine, [12] last opcode received, [13] I2C failures,
// [14] output starts | stops << 16, [15] ms from start to serving
extern "C" {volatile int32_t native_audio_stats[16];}
extern "C" {volatile uint32_t native_audio_smmu[16];}  // see setupSmmu() diagnostics below
extern "C" {volatile uint32_t native_audio_i2c[16];}   // AudioI2cDiag.h: last failed transfer
extern "C" {volatile uint32_t native_audio_i2c_amp[CS35_AMPS][24];} // one failure record per amp
extern "C" {volatile uint32_t native_audio_i2c_first[CS35_AMPS];} // first CS35L41 DEVID read: valid | success | attempts
extern "C" {volatile uint32_t native_audio_i2c_clock[16];} // nuwa setup clock contract; valid in word0 bit31
extern "C" {volatile int32_t native_audio_pd[10];} // stage/up/rx/send/result/ignored/SMMU/PA-low/PA-high/ms
extern "C" {volatile int32_t native_audio_passed;}   // buffer answers command() passed on to handle()
// Per amplifier: device id, revision, EINT1, EINT2 while playing.
extern "C" {volatile uint32_t native_audio_amps[CS35_AMPS][4];}
// The microphone path (audio bit 2, after the speaker graphs): [0] stage (positive progress, negative the step that failed), [1] last PRM
// status, [2] codec rail (bit 0 found, bit 1 voted), [3] TX SoundWire master version, [4] its link status, [5] device status register
// (2 bits per device number), [6] device 1 id bytes 5..4 | 3..0 low word, [7] high word, [8] the codec's efuse register, [9] its chip
// id registers, [10] TX macro MCLK control, [11] VA macro MCLK control, [12] master interrupt status, [13] component parameters,
// [14] reads that timed out, [15] ms the stage took
extern "C" {volatile int32_t native_mic_stats[16];}
// After the TX master start: TX macro 0x0/0x4/0x8/0x90, VA macro 0x0/0x4/0x80, master 0x4/0x18/0x1044/0x104c/0x5060/0x5064/0x5000, the TX
// SoundWire clock pin configuration, the slew register
extern "C" {volatile uint32_t native_mic_regs[16];}
extern "C" {volatile uint64_t native_audio_pa;}   // the DSP period buffer

namespace {
constexpr uint32_t kIntentSize = 512, kIntentCount = 20, kRing = 16, kMessage = 128;
constexpr uint32_t kPort = 0x2001;                   // our GPR port; every answer comes back to it
constexpr uint32_t kRate = SHENG_AUDIO_RATE, kChannels = SHENG_AUDIO_OUT_CHANNELS, kPeriodFrames = SHENG_AUDIO_PERIOD_FRAMES;
constexpr uint32_t kPeriodBytes = kPeriodFrames * kChannels * 2, kSlots = 8, kBufferBytes = 64 * 1024, kRingFrames = SHENG_AUDIO_RING_FRAMES;
// kLeadFrames: the least lead the plug-in is given (300 ms), so the audio server writes that far ahead. Its IO cycles come up to 157 ms
// late (i539: write-ahead -734..6738 frames with a 120 ms safety offset), and each late cycle was a gap; a run raises it when the DSP's
// queue needs more (syncPlayback).
#ifdef NUWA_AUDIO_CS35L41
constexpr uint32_t kInFlight = 4, kLeadFrames = 6 * kPeriodFrames, kKeepMs = 5000, kAmpHealthMs = 1000;
#else
constexpr uint32_t kInFlight = 4, kLeadFrames = 30 * kPeriodFrames, kKeepMs = 5000;
#endif
// Capture periods (mono) live in the second half of the DSP buffer; the microphone graphs start in this order and stop in reverse.
constexpr uint32_t kCapBytes = kPeriodFrames * 2, kCapOffset = 32 * 1024, kCapSlots = 8;
constexpr uint32_t kCapChannelsMax = 2u, kCapBytesMax = kPeriodFrames * 2u * kCapChannelsMax;
static_assert(kCapSlots * kCapBytesMax <= kBufferBytes - kCapOffset, "capture slots exceed buffer second half");
const uint32_t kMicUp[2] = {AR_SG_MIC, AR_SG_CAPTURE}, kMicDown[2] = {AR_SG_CAPTURE, AR_SG_MIC};
constexpr uint64_t kGcc = 0x00100000ULL, kTlmm = 0x0f100000ULL, kSmmu = 0x15000000ULL;
#ifdef NUWA_AUDIO_CS35L41
constexpr unsigned kAmpCount = 2, kBusCount = 1;
constexpr uint64_t kSe[kBusCount] = {0x00880000ULL};
constexpr uint32_t kVote2 = 0x52010, kVote2Bits = 0x1fu;
constexpr uint32_t kHalts[] = {0x233cc, 0x233d0, 0x233d4, 0x23004, 0x1e004};
constexpr uint32_t kRcg[kBusCount] = {0x1e010};
// TLMM pins: secondary MI2S (function 1, 8 mA), I2C8 QUP2 SE0 mirb (function 2, pull-up), cs35l41_b/t resets.
constexpr unsigned kI2sPins[] = {121, 122, 123, 124}, kI2cPins[] = {0, 1}, kResetPins[] = {183, 182};
#else
constexpr unsigned kAmpCount = CS35_AMPS, kBusCount = 2;
constexpr uint64_t kSe[kBusCount] = {0x00a94000ULL, 0x00880000ULL};
// GCC (gcc-sm8550.c): vote registers and bits, branch halt registers, the engines' DFS clock sources.
constexpr uint32_t kVote1 = 0x52008, kVote1Bits = (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 27);
constexpr uint32_t kVote2 = 0x52010, kVote2Bits = 0x1fu;
constexpr uint32_t kHalts[] = {0x2327c, 0x23280, 0x23284, 0x23294, 0x1861c, 0x233cc, 0x233d0, 0x233d4, 0x23004, 0x1e004};
constexpr uint32_t kRcg[kBusCount] = {0x18628, 0x1e010};
// TLMM pins: secondary MI2S (function 1, 8 mA), I2C (function 2, pull-up), amplifier reset.
constexpr unsigned kI2sPins[] = {121, 122, 123, 124}, kI2cPins[] = {52, 53, 0, 1}, kResetPin = 90;
#endif
constexpr uint16_t kStreams[] = {0x1001, 0x1081, 0x1061};
#ifndef NUWA_AUDIO_CS35L41
// Preserve the legacy sheng timing; nuwa's checked 400 kHz contract is separate.
constexpr uint32_t kSclCounters = 5u << 20 | 11u << 10 | 22u, kClkCfg = 2u << 4 | 1u;
#endif
const int16_t kSine[64] = {0, 3212, 6393, 9512, 12539, 15446, 18204, 20787, 23170, 25329, 27245, 28898, 30273, 31356, 32137, 32609,
    32767, 32609, 32137, 31356, 30273, 28898, 27245, 25329, 23170, 20787, 18204, 15446, 12539, 9512, 6393, 3212, 0, -3212, -6393, -9512,
    -12539, -15446, -18204, -20787, -23170, -25329, -27245, -28898, -30273, -31356, -32137, -32609, -32767, -32609, -32137, -31356, -30273,
    -28898, -27245, -25329, -23170, -20787, -18204, -15446, -12539, -9512, -6393, -3212};

struct Region {OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0;};
inline uint64_t mmioPageSize() {
    const uint64_t ps = static_cast<uint64_t>(PAGE_SIZE);
    return (ps > 0x4000ULL) ? ps : 0x4000ULL;
}
bool mapRegion(uint64_t phys, uint64_t length, Region &region, IOOptionBits cache = kIOMapInhibitCache) {
    const uint64_t pageMask = mmioPageSize() - 1ULL;
    const uint64_t alignedPhys = phys & ~pageMask;
    const uint64_t pageOff = phys & pageMask;
    const uint64_t alignedLength = (pageOff + length + pageMask) & ~pageMask;
    IODeviceMemory *memory = IODeviceMemory::withRange(alignedPhys, alignedLength);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | cache), OSNoRetain);
    memory->release();
    region.va = region.keep ? (static_cast<uintptr_t>(region.keep->getVirtualAddress()) + static_cast<uintptr_t>(pageOff)) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
void cacheClean(const void *p, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15);
    for (uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), end = reinterpret_cast<uintptr_t>(p) + len; a < end; a += line)
        __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
// Use strictly aligned volatile stores on Write-Combine/Device-GRE DSP period buffers (never DC ZVA memset / unaligned memcpy).
void zeroDevice(volatile uint8_t *dst, size_t len) {
    for (; len && ((uintptr_t)dst & 7); --len) *dst++ = 0;
    for (; len >= 8; len -= 8, dst += 8) *reinterpret_cast<volatile uint64_t *>(dst) = 0;
    for (; len; --len) *dst++ = 0;
    __asm__ volatile("dsb sy" ::: "memory");
}
void copyToDevice(volatile uint8_t *dst, const void *srcPtr, size_t len) {
    const uint8_t *src = static_cast<const uint8_t *>(srcPtr);
    for (; len && ((uintptr_t)dst & 7); --len) *dst++ = *src++;
    for (; len >= 8; len -= 8, dst += 8, src += 8) {
        uint64_t word;
        memcpy(&word, src, sizeof word);
        *reinterpret_cast<volatile uint64_t *>(dst) = word;
    }
    for (; len; --len) *dst++ = *src++;
}
uint32_t ioRd(void *ctx, uint32_t reg) {return rd32(reinterpret_cast<uintptr_t>(ctx), reg);}
void ioWr(void *ctx, uint32_t reg, uint32_t value) {wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);}
uint32_t smmuRd(void *ctx, unsigned o) {return rd32(reinterpret_cast<uintptr_t>(ctx), o);}
void smmuWr(void *ctx, unsigned o, uint32_t v) {wr32(reinterpret_cast<uintptr_t>(ctx), o, v);}
int32_t smmuErrorCode(const char *e) {
    static const char *const names[] = {"SMMU AArch64 stage 1 unsupported", "DMA exceeds SMMU address width", "unsupported SMMU geometry",
        "conflicting stream mapping", "reserved context bank is not a bypass bank", "no free stream-match group",
        "SMMU bypass bank readback", "SMMU stream context readback", "SMMU stream mapping readback", "no free context bank", "bad window",
        "SMMU window bank readback", "SMMU window stream readback"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) if (strcmp(e, names[i]) == 0) return static_cast<int32_t>(i) + 1;
    return 99;
}
uint64_t nowMs() {uint64_t ns; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000;}
void fail(int step) {native_audio_stats[0] = -step;}
void stage(int step) {native_audio_stats[0] = step;}

struct Audio {
    Region gccLow, gcc18, gcc1e, gcc23, gccVote, smmu, se[2];
    Region pins[16];
    uintptr_t i2cDiagPins[4];  // already mapped GPIO 0/1/182/183, no mappings in failure path
    unsigned pinCount;
    GeniI2c bus[2];
    NuwaAudioDsp dsp;
    uint32_t effectsMode;
#ifdef NUWA_AUDIO_CS35L41
    NuwaAmpRoutePlan ampRoute;
    NuwaAmpFaultState ampFault[CS35_AMPS];
    uint64_t ampProgress;
    bool outputFault, ampBlocked;
#endif
    OSSharedPtr<IOBufferMemoryDescriptor> buffer;
    uint8_t *bufferVa;
    uint64_t bufferPa;
    Region low;
    uint64_t dspAddr;   // the buffer as the DSP takes it
    ShengAdspChannel *channel;
    IOLock *lock;
    IOSimpleLock *ringLock;
    struct {uint32_t length; uint8_t data[kMessage];} ring[kRing];
    uint32_t ringHead, ringCount, token, handle;
    volatile uint32_t up;
    uint32_t toneMs, atten, mode;
    uint32_t micMode = NUWA_MIC_MODE_DEFAULT, capChannels = 1u, capBytes = kCapBytes;
    // The shared memory of the service (ShengAudioAbi.h).
    OSSharedPtr<IOBufferMemoryDescriptor> control, outRing, inRing;
    ShengAudioControl *ctl;
    int16_t *out;
    volatile uint32_t want;            // ShengAudioOutputRunning / ShengAudioInputRunning as the plug-in asks
    volatile uint32_t serving;         // DSP graph service is running
    volatile uint32_t sharedReady;     // all shared pages and their ABI are initialized
    volatile uint32_t failed;          // initialization failed; reject new StartIO
    volatile uint32_t reqSeq;          // interrupt an idle receive wait on Start/Stop
    bool running, statusRead, tone;
    uint64_t next, done, first;        // playback periods: next to send, returned so far, the first of this run (all absolute)
    uint64_t stopAsked;                // ms when the plug-in stopped output; the path stays up kKeepMs longer
    uint32_t inFlight;
    // Capture for the plug-in's input stream, once the microphone test passed: periods read from the DSP land in the capture ring at
    // capPos, which advances by the frames each one carries (both directions share one clock); syncCapture moves it when the DSP's clock
    // drifts from the host's.
    int16_t *in;
    bool micReady, capturing;
    uint64_t capNext, capDone, capPos;   // capture periods asked and returned; the timeline frame the next captured sample goes to
    uint32_t capInFlight;
};
Audio gAudio;

// DSP thread: copy and wake, nothing else.
void dspState(void *, int up) {
    __atomic_store_n(&gAudio.up, up ? 1u : 0u, __ATOMIC_RELEASE);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
void dspReceive(void *, const uint8_t *data, uint32_t length) {
    IOSimpleLockLock(gAudio.ringLock);
    if (gAudio.ringCount < kRing) {
        auto &slot = gAudio.ring[(gAudio.ringHead + gAudio.ringCount) % kRing];
        slot.length = length < kMessage ? length : kMessage;
        memcpy(slot.data, data, slot.length);
        gAudio.ringCount++;
    }
    IOSimpleLockUnlock(gAudio.ringLock);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
// The next answer; a new Start/Stop interrupts only serve()'s idle wait, not a DSP command.
bool nextAnswer(ArAnswer &a, uint32_t ms, const uint32_t *seenReq = nullptr) {
    const uint64_t end = nowMs() + ms;
    for (;;) {
        uint8_t data[kMessage];
        uint32_t length = 0;
        IOSimpleLockLock(gAudio.ringLock);
        if (gAudio.ringCount) {
            auto &slot = gAudio.ring[gAudio.ringHead];
            length = slot.length;
            memcpy(data, slot.data, length);
            gAudio.ringHead = (gAudio.ringHead + 1) % kRing;
            gAudio.ringCount--;
        }
        IOSimpleLockUnlock(gAudio.ringLock);
        if (length) {
            if (ar_parse(data, length, &a) == ArBad) continue;
            native_audio_stats[2] = native_audio_stats[2] + 1;
            native_audio_stats[12] = (int32_t)a.opcode;
            return true;
        }
        if (seenReq && __atomic_load_n(&gAudio.reqSeq, __ATOMIC_ACQUIRE) != *seenReq) return false;
        const uint64_t now = nowMs();
        if (now >= end) return false;
        uint64_t deadline;
        clock_interval_to_deadline((uint32_t)(end - now), kMillisecondScale, &deadline);
        IOLockLock(gAudio.lock);
        if (!gAudio.ringCount && (!seenReq || __atomic_load_n(&gAudio.reqSeq, __ATOMIC_ACQUIRE) == *seenReq))
            IOLockSleepDeadline(gAudio.lock, &gAudio.ringCount, deadline, THREAD_UNINT);
        IOLockUnlock(gAudio.lock);
        if (seenReq && __atomic_load_n(&gAudio.reqSeq, __ATOMIC_ACQUIRE) != *seenReq) return false;
    }
}
bool send(const uint8_t *packet, uint32_t length) {return length && sheng_adsp_send(gAudio.channel, packet, length) == 0;}
// Sends an APM command and waits for its basic result (or, for the map, the handle).
// Buffer answers that arrive while a command waits for its result belong to the running streams: once the service runs they go to handle()
// ([audio-sync] passed=). Dropping them (until i537) left inFlight / capInFlight counting buffers the DSP had returned, so every graph
// command during playback or capture shrank the DSP's queue until the stream starved: the stutter of playback and recordings.
void handle(const ArAnswer &a);
bool command(uint32_t length, const uint8_t *packet, uint32_t opcode) {
    if (!send(packet, length)) return false;
    ArAnswer a;
    const uint64_t end = nowMs() + 2000;
    while (nowMs() < end) {
        if (!nextAnswer(a, 2000)) break;
        if (a.opcode == AR_OP_MEM_MAP_DONE && opcode == AR_OP_MEM_MAP) {gAudio.handle = a.handle; native_audio_stats[3] = (int32_t)a.handle; return true;}
        if (a.opcode == GPR_OP_BASIC_RESULT && a.result_opcode == opcode) {native_audio_stats[1] = (int32_t)a.status; return a.status == 0;}
        if ((a.opcode == AR_OP_PRM_REQUEST_DONE && opcode == AR_OP_PRM_REQUEST) || (a.opcode == AR_OP_PRM_RELEASE_DONE && opcode == AR_OP_PRM_RELEASE)) {
            native_mic_stats[1] = (int32_t)a.status;
            return a.status == 0;
        }
        if (gAudio.serving && (a.opcode == AR_OP_WRITE_DONE || a.opcode == AR_OP_READ_DONE)) {
            handle(a);
            native_audio_passed = native_audio_passed + 1;
        }
    }
    native_audio_stats[1] = -60;
    return false;
}

bool transferFailed(unsigned amp, unsigned b, unsigned path, const Cs35Action &act) {
    uint32_t words[24];
    audio_i2c_snapshot_ext(&gAudio.bus[b], b, path, gAudio.i2cDiagPins, rd32,
                         amp, act.bytes, act.length, act.read_length, words);
    audio_i2c_publish(words, amp, CS35_AMPS, native_audio_i2c, native_audio_i2c_amp);
    native_audio_stats[13] = native_audio_stats[13] + 1;
    return false;
}

// One I2C transfer on bus b, waiting by polling (20 us steps, 20 ms per stage of the timeout ladder).
bool transfer(unsigned amp, unsigned b, uint8_t address, const Cs35Action &act, uint32_t *value) {
    GeniI2c &g = gAudio.bus[b];
    g.address = address;
    const int started = act.read_length ? geni_i2c_start_read_bytes(&g, act.bytes, act.length, act.read_length)
                                        : geni_i2c_start_write_bytes(&g, act.bytes, act.length);
    if (started) return transferFailed(amp, b, 1, act);
    for (int stageLeft = 3; stageLeft > 0; ) {
        for (unsigned i = 0; i < 1000; ++i) {
            const int r = geni_i2c_poll(&g);
            if (r == GeniDone) {if (value) *value = cs35_wire_value(g.rx); return true;}
            if (r == GeniFailed) return transferFailed(amp, b, 2, act);
            IODelay(20);
        }
        const int r = geni_i2c_timeout(&g);
        if (r != GeniPending) break;
        --stageLeft;
    }
    return transferFailed(amp, b, 3, act);
}
// Runs a program on one amplifier; false on the first failed transfer.
bool runProgram(unsigned amp, const Cs35Step *steps, unsigned count, Cs35Run &run
#ifdef NUWA_AUDIO_CS35L41
                , bool retryFirstId = false
#endif
) {
#ifdef NUWA_AUDIO_CS35L41
    const unsigned b = 0;
    const uint8_t address = (uint8_t)(amp == 0 ? 0x40 : 0x42);
#else
    const unsigned b = amp / 3;
    const uint8_t address = (uint8_t)(0x40 + amp % 3);
#endif
    cs35_run_start(&run, steps, count);
#ifdef NUWA_AUDIO_CS35L41
    bool firstAction = true;
#endif
    for (;;) {
        Cs35Action act;
        const int k = cs35_run_next(&run, &act);
        if (k == Cs35Finished) return true;
        if (k == Cs35Wait) {IOSleep(act.delay_ms); continue;}
        uint32_t value = 0;
        bool ok = false;
#ifdef NUWA_AUDIO_CS35L41
        const bool firstId = retryFirstId && firstAction && act.length == 4 && act.read_length == 4 &&
            act.bytes[0] == 0 && act.bytes[1] == 0 && act.bytes[2] == 0 && act.bytes[3] == 0;
        if (firstId) {
            unsigned attempts = 0;
            ok = nuwa_cs35_first_read_retry([&] {return transfer(amp, b, address, act, &value);},
                                            [](uint32_t ms) {IOSleep(ms);}, &attempts);
            native_audio_i2c_first[amp] = 0x80000000u | (ok ? 0x40000000u : 0) | attempts;
        } else
#endif
        ok = transfer(amp, b, address, act, &value);
        if (!ok) return false;
        cs35_run_result(&run, value);
#ifdef NUWA_AUDIO_CS35L41
        firstAction = false;
#endif
    }
}

// The DSP's audio streams in pass-through (the bypass bank the storage and touch drivers share). Programming a translating context for
// them reset the board every time (i496 to i502, whatever bank or table): the hypervisor does not let the kernel translate them.
bool setupSmmu() {
    if (!mapRegion(kSmmu, TB_APPS_SMMU_SIZE, gAudio.smmu)) return false;
    struct smmu_io io = {reinterpret_cast<void *>(gAudio.smmu.va), smmuRd, smmuWr};
    AppsSmmuLock smmuGuard;
    if (!smmuGuard.ready()) return false;
    int32_t result = 0;
    // Per-stream bypass bank scan + diagnostics: record top-bank register state, sharers,
    // and chosen slot/bank so failures are observable even after msgbuf wraps.
    for (unsigned i = 0; i < sizeof kStreams / sizeof *kStreams; ++i) {
        struct smmu_bypass_diag diag;
        struct smmu_plan plan = smmu_plan_bypass_scan(&io, kStreams[i], gAudio.bufferPa, kBufferBytes, &diag);
        if (i == 0) {
            native_audio_smmu[0] = (diag.banks & 0xffu) | ((diag.pages & 0xffu) << 8);
            native_audio_smmu[1] = diag.top_sctlr;
            native_audio_smmu[2] = diag.top_cbar;
            native_audio_smmu[3] = diag.top_cba2r;
            native_audio_smmu[4] = diag.top_sharers;
        }
        native_audio_smmu[5 + i] = ((kStreams[i] & 0xffffu) << 16) |
            (plan.error ? (0x8000u | (static_cast<uint32_t>(smmuErrorCode(plan.error)) & 0x7fu)) :
             ((diag.chosen_slot & 0xffu) | ((diag.chosen_bank & 0xffu) << 8) | (plan.reuse ? 0x4000u : 0u) | (plan.bank_ready ? 0x2000u : 0u)));
        const char *e = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kStreams[i]);
        if (!e) result |= 1 << i;
        else if (!(result >> 8)) result |= smmuErrorCode(e) << 8;
    }
    native_audio_stats[9] = result;
    return (result & 1) != 0;
}

// The DSP takes 32-bit buffer addresses (its client hands it 32-bit IOVAs; i491 to i495: a buffer above 4 GiB was refused with status 1),
// and every page the kernel owns lies above 4 GiB. The buffer is 64 KiB of low DRAM the UEFI memory map leaves conventional and nothing
// uses after boot (the gap 0xCCF80000 to 0xD8000000; audio-pa moves it), mapped write-combined (normal non-cacheable: memset and
// memcpy need normal memory). The DSP takes it as address | stream index << 32: index 1 of the audio streams (0x1001 & 0xf), as its
// client sends it; i491 to i495 sent a 36-bit address, whose upper word the DSP read as stream 8 and refused with status 1.
constexpr uint64_t kLowBuffer = 0xd0000000ULL;
bool setupBuffer() {
    uint64_t pa = kLowBuffer;
    PE_parse_boot_argn("audio-pa", &pa, sizeof pa);
    if ((pa & 0xfff) || pa + kBufferBytes > 0x100000000ULL || !mapRegion(pa, kBufferBytes, gAudio.low, kIOMapWriteCombineCache)) return false;
    gAudio.bufferPa = pa;
    gAudio.dspAddr = pa | 1ull << 32;
    gAudio.bufferVa = reinterpret_cast<uint8_t *>(gAudio.low.va);
    native_audio_pa = gAudio.bufferPa;
    zeroDevice(gAudio.bufferVa, kBufferBytes);
    return true;
}

bool setupPins() {
    auto pin = [](unsigned gpio) -> uintptr_t {
        if (gAudio.pinCount >= 16 || !mapRegion(kTlmm + tb_tlmm_ctl(gpio), 0x1000, gAudio.pins[gAudio.pinCount])) return 0;
        const uintptr_t va = gAudio.pins[gAudio.pinCount++].va;
        const unsigned diagPins[] = {0, 1, 182, 183};
        for (unsigned i = 0; i < 4; ++i) if (gpio == diagPins[i]) gAudio.i2cDiagPins[i] = va;
        return va;
    };
    for (unsigned g : kI2sPins) {uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, 1u << 2 | 3u << 6);}
    // nuwa/aston both select qup2_se0_l0/l1_mirb with function 2 on GPIO0/1.
    // The observed 0xb control words therefore already match the target-board mux.
    for (unsigned g : kI2cPins) {uintptr_t p = pin(g); if (!p) return false; wr32(p, 0, 2u << 2 | 0u << 6 | 3u);}
#ifdef NUWA_AUDIO_CS35L41
    uintptr_t resets[2] = {};
    for (unsigned i = 0; i < 2; ++i) {
        resets[i] = pin(kResetPins[i]);
        if (!resets[i]) return false;
        wr32(resets[i], 4, 0);                 // output low
        wr32(resets[i], 0, 1u << 12 | 1u << 9 | 7u << 6); // nuwa DTB: EGPIO_ENABLE + GPIO output, 16 mA, no pull
    }
    IOSleep(2);
    for (unsigned i = 0; i < 2; ++i) wr32(resets[i], 4, 1u << 1);
    IOSleep(10); // let both CS35L41 parts settle after reset release
#else
    uintptr_t reset = pin(kResetPin);
    if (!reset) return false;
    wr32(reset, 4, 0);                       // output low
    wr32(reset, 0, 1u << 9);                 // GPIO, output enabled, 2 mA, no pull
    IOSleep(2);
    wr32(reset, 4, 1u << 1);                 // release
    IOSleep(3);
#endif
    return true;
}

bool setupClocks() {
    if (!mapRegion(kGcc, 0x1000, gAudio.gccLow) || !mapRegion(kGcc + 0x18000, 0x1000, gAudio.gcc18) ||
        !mapRegion(kGcc + 0x1e000, 0x1000, gAudio.gcc1e) || !mapRegion(kGcc + 0x23000, 0x1000, gAudio.gcc23) ||
        !mapRegion(kGcc + 0x52000, 0x1000, gAudio.gccVote)) return false;
    if (sm8550_gcc_update32) {
        if (!sm8550_gcc_update32(reinterpret_cast<volatile uint32_t *>(gAudio.gccVote.va + (TB_GCC_GPLL0_ENABLE & 0xfff)), 0, 1u)) return false;
    } else wr32(gAudio.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, rd32(gAudio.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(gAudio.gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
#ifndef NUWA_AUDIO_CS35L41
    wr32(gAudio.gccVote.va, kVote1 & 0xfff, rd32(gAudio.gccVote.va, kVote1 & 0xfff) | kVote1Bits);
#endif
    if (sm8550_gcc_update32) {
        if (!sm8550_gcc_update32(reinterpret_cast<volatile uint32_t *>(gAudio.gccVote.va + (kVote2 & 0xfff)),0,kVote2Bits)) return false;
    } else wr32(gAudio.gccVote.va, kVote2 & 0xfff, rd32(gAudio.gccVote.va, kVote2 & 0xfff) | kVote2Bits);
    auto halt = [](uint32_t reg) -> uint32_t {
        const uintptr_t page = (reg >> 12) == 0x18 ? gAudio.gcc18.va : (reg >> 12) == 0x1e ? gAudio.gcc1e.va : gAudio.gcc23.va;
        return rd32(page, reg & 0xfff);
    };
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = true;
        for (uint32_t reg : kHalts) {const uint32_t v = halt(reg); if ((v & TB_CBCR_CLK_OFF) && !(v & 2u)) ok = false;}
        if (!ok) IODelay(10);
    }
    return ok;   // never touch an engine without running clocks
}

// Brings one engine to I2C at 400 kHz if the boot loader left it unconfigured, then hands it to the transfer core.
bool setupBus(unsigned b) {
    if (!mapRegion(kSe[b], TB_SE_SIZE, gAudio.se[b])) return false;
    const uintptr_t se = gAudio.se[b].va;
#ifdef NUWA_AUDIO_CS35L41
    const uintptr_t rcg = gAudio.gcc1e.va + (kRcg[b] & 0xfff);
#else
    const uintptr_t rcg = (b == 0 ? gAudio.gcc18.va : gAudio.gcc1e.va) + (kRcg[b] & 0xfff);
#endif
    const GeniIo io = {ioRd, ioWr, reinterpret_cast<void *>(se)};
#ifdef NUWA_AUDIO_CS35L41
    const GeniIo rcgIo = {ioRd, nullptr, reinterpret_cast<void *>(rcg)};
    uint32_t words[16];
    const int result = nuwa_audio_i2c_clock(&io, &rcgIo, words);
    for (unsigned i = 1; i < 16; ++i) native_audio_i2c_clock[i] = words[i];
    __atomic_store_n(&native_audio_i2c_clock[0], 0x80000000u | words[0], __ATOMIC_RELEASE);
    if (result) return false;
#else
    unsigned level = 0xff;
    for (unsigned l = 0; l < TB_DFS_LEVELS && level == 0xff; ++l) {
        const uint64_t hz = tb_dfs_level_hz(rd32(rcg, TB_RCG_PERF_CFG(l)), rd32(rcg, TB_RCG_PERF_M(l)), rd32(rcg, TB_RCG_PERF_N(l)));
        if (hz == 19200000ULL) level = l;
    }
    const uint32_t proto = (rd32(se, GENI_FW_REVISION) >> 8) & 0xff;
    native_audio_stats[10 + b] = (int32_t)(proto << 24 | (rd32(se, GENI_CLK_CFG) & 0xffffff));
    if (proto != GENI_PROTO_I2C) return false;
    if (!(rd32(se, GENI_CLK_CFG) & 1u) || !rd32(se, GENI_SCL_COUNTERS)) {
        if (level == 0xff) return false;
        wr32(se, 0x28, rd32(se, 0x28) | 0x7fu);             // clock gating controls on
        wr32(se, 0xe30, rd32(se, 0xe30) | 0xfu);            // DMA clock gating controls on
        wr32(se, 0x24, 0x7fu);                              // default output control
        wr32(se, 0x20, 1u);                                 // force default
        wr32(se, 0xe18, 0);                                 // no GSI events
        wr32(se, 0x7c, level);
        wr32(se, GENI_CLK_CFG, kClkCfg);
        wr32(se, GENI_SCL_COUNTERS, kSclCounters);
    }
#endif
    uint32_t config = 0;
    if (geni_i2c_prepare(&gAudio.bus[b], &io, 0x40, &config)) return false;
    native_audio_stats[10 + b] = (int32_t)config;
    return true;
}

bool setupAmps() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    int32_t found = 0;
#ifdef NUWA_AUDIO_CS35L41
    static_assert(kAmpCount == NUWA_AMP_ROUTE_COUNT, "nuwa amplifier map");
    unsigned route = NUWA_AMP_ROUTE_DEFAULT;
    PE_parse_boot_argn("audio-route", &route, sizeof route);
    native_audio_stats[6] = 0;
    // No HALO fast-switch loader yet. Never play speaker-level audio for a handset request.
    if (!nuwa_amp_route_plan(route, &gAudio.ampRoute) ||
        !nuwa_amp_route_activate(&gAudio.ampRoute, 0, route == NUWA_AMP_ROUTE_TOP_HANDSET)) {
        IOLog("[audio] route=%u unavailable: handset firmware not loaded\n", route);
        return false;
    }
    for (unsigned amp = 0; amp < kAmpCount; ++amp)
        nuwa_amp_route_fault_init(&gAudio.ampRoute, amp, &gAudio.ampFault[amp]);
#endif
    for (unsigned amp = 0; amp < kAmpCount; ++amp) {
#ifdef NUWA_AUDIO_CS35L41
        // nuwa-sm8550.dtsi: 0x40 (amp 0, B/bottom) carries cirrus,right-channel-amp -> I2S slot 1 (Right);
        //                   0x42 (amp 1, T/top) is the left-channel amp -> I2S slot 0 (Left).
        if (!(gAudio.ampRoute.active_mask & (1u << amp))) continue;
        const unsigned slot = amp == 0 ? 1u : 0u;
        if (gAudio.ampRoute.slot[amp] != slot) return false;
#else
        const unsigned slot = cs35_slot(amp);
#endif
        const unsigned n = cs35_init_program(steps, slot);
#ifdef NUWA_AUDIO_CS35L41
        if (!runProgram(amp, steps, n, run, true)) continue;
#else
        if (!runProgram(amp, steps, n, run)) continue;
#endif
        native_audio_amps[amp][0] = run.reads[0];
        native_audio_amps[amp][1] = run.reads[1];
        found |= 1 << amp;
    }
    native_audio_stats[6] = found;
    return found != 0;
}

#ifdef NUWA_AUDIO_CS35L41
bool readAmpStatus() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    int32_t locked = 0, errors = 0;
    bool fault = false;
    for (unsigned amp = 0; amp < kAmpCount; ++amp) {
        if (!(native_audio_stats[6] & (1 << amp))) continue;
        const unsigned n = cs35_status_program(steps);
        if (!runProgram(amp, steps, n, run)) continue;
        native_audio_amps[amp][2] = run.reads[0];
        native_audio_amps[amp][3] = run.reads[1];
        if (run.reads[1] & NUWA_CS35L41_PLL_LOCK) locked |= 1 << amp;
        if (run.reads[0] & NUWA_CS35L41_ERROR_MASK) errors |= 1 << amp;
        const uint32_t action = nuwa_amp_fault_update(&gAudio.ampFault[amp], run.reads[0]);
        if (action == NuwaAmpFaultStepDown || action == NuwaAmpFaultRecover) {
            const unsigned gain = nuwa_amp_route_gain_program(&gAudio.ampRoute, amp, gAudio.ampFault[amp].gainDb, steps);
            const bool written = gain && runProgram(amp, steps, gain, run);
            if (!written) fault = true;
            IOLog("[audio-fault] amp=%u action=%u gain_db=%u ok=%u\n", amp, action,
                  gAudio.ampFault[amp].gainDb, written ? 1u : 0u);
        } else if (action == NuwaAmpFaultStop) {
            fault = true;
            IOLog("[audio-fault] amp=%u action=stop gain_db=%u status1=0x%x\n", amp,
                  gAudio.ampFault[amp].gainDb, run.reads[0]);
        }
    }
    native_audio_stats[7] = locked;
    native_audio_stats[8] = errors;
    if (fault) gAudio.outputFault = true;
    return !fault;
}
#else
void readAmpStatus() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    int32_t locked = 0, errors = 0;
    for (unsigned amp = 0; amp < kAmpCount; ++amp) {
        if (!(native_audio_stats[6] & (1 << amp))) continue;
        const unsigned n = cs35_status_program(steps);
        if (!runProgram(amp, steps, n, run)) continue;
        native_audio_amps[amp][2] = run.reads[0];
        native_audio_amps[amp][3] = run.reads[1];
        if (run.reads[1] & CS35_EINT2_PLL_LOCK) locked |= 1 << amp;
        if (run.reads[0] & CS35_EINT1_ERRORS) errors |= 1 << amp;
    }
    native_audio_stats[7] = locked;
    native_audio_stats[8] = errors;
}
#endif

void powerDownAmps() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    for (unsigned amp = 0; amp < kAmpCount; ++amp) {
        if (!(native_audio_stats[6] & (1 << amp))) continue;
        // A route's power_down_mask parks inactive channels on entry. On stop,
        // shut down every detected amp, even after a partially failed start.
        runProgram(amp, steps, cs35_power_down_program(steps), run);
    }
}

bool waitUp(uint32_t ms) {
    const uint64_t end = nowMs() + ms;
    while (!__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE)) {
        if (nowMs() >= end) return false;
        IOSleep(10);
    }
    return true;
}

// Asks until the framework manager says ready (status 1), 100 ms apart, at most 100 times.
bool dspReady() {
    uint8_t b[GPR_MAX_PACKET];
    for (unsigned query = 0; query < 100; ++query) {
        const GprPacket q = {.dst_domain = GPR_DOMAIN_ADSP, .src_domain = GPR_DOMAIN_APPS, .src_port = kPort, .dst_port = GPR_PORT_APM,
                             .token = ++gAudio.token, .opcode = GPR_OP_APM_GET_SPF_STATE};
        if (send(b, gpr_encode(b, sizeof b, &q, nullptr, 0))) {
            const uint64_t end = nowMs() + 1000;
            ArAnswer a;
            while (nowMs() < end && nextAnswer(a, 1000)) {
                if (a.opcode == GPR_OP_APM_SPF_STATE) {native_audio_stats[1] = (int32_t)a.status; if (a.status == 1) return true; break;}
                if (a.opcode == GPR_OP_BASIC_RESULT && a.result_opcode == GPR_OP_APM_GET_SPF_STATE) {native_audio_stats[1] = (int32_t)a.status; break;}
            }
        }
        IOSleep(100);
    }
    fail(51);
    return false;
}

bool setupShared() {
    const IOOptionBits shared = static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
    const vm_size_t pageBytes = PAGE_SIZE > 4096u ? static_cast<vm_size_t>(PAGE_SIZE) : 4096u;
    gAudio.control = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared, pageBytes, pageBytes), OSNoRetain);
    gAudio.outRing = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared,
        kRingFrames * SHENG_AUDIO_OUT_CHANNELS * 2, pageBytes), OSNoRetain);
    gAudio.inRing = OSSharedPtr<IOBufferMemoryDescriptor>(IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, shared,
        kRingFrames * SHENG_AUDIO_IN_CHANNELS * 2, pageBytes), OSNoRetain);
    if (!gAudio.control || !gAudio.outRing || !gAudio.inRing) return false;
    gAudio.ctl = static_cast<ShengAudioControl *>(gAudio.control->getBytesNoCopy());
    gAudio.out = static_cast<int16_t *>(gAudio.outRing->getBytesNoCopy());
    gAudio.in = static_cast<int16_t *>(gAudio.inRing->getBytesNoCopy());
    memset(gAudio.ctl, 0, pageBytes);
    memset(gAudio.out, 0, kRingFrames * SHENG_AUDIO_OUT_CHANNELS * 2);
    memset(gAudio.inRing->getBytesNoCopy(), 0, kRingFrames * SHENG_AUDIO_IN_CHANNELS * 2);
    mach_timebase_info_data_t tb;
    clock_timebase_info(&tb);
    ShengAudioControl *c = gAudio.ctl;
    c->rate = kRate; c->out_channels = SHENG_AUDIO_OUT_CHANNELS; c->in_channels = SHENG_AUDIO_IN_CHANNELS;
    c->period_frames = kPeriodFrames; c->ring_frames = kRingFrames; c->lead_frames = kLeadFrames;
    c->effects_mode = 0;
    c->volume_gain_q24 = 1u << 24;
    nuwa_dsp_reset(&gAudio.dsp);
    // 128-bit: with the 19.2 MHz timer (timebase 625/12) 1e9 * 12 << 32 overflows 64 bits, which made the shared timeline run 3.5 times
    // too fast for the plug-in and the audio server (113.7 ticks per frame instead of 400): choppy playback and capture until i535.
    c->ticks_per_frame_q32 = (uint64_t)(((__uint128_t)1000000000ULL * tb.denom << 32) / ((uint64_t)kRate * tb.numer));
    c->out_anchor_host = mach_absolute_time();
    c->in_anchor_host = c->out_anchor_host;
    c->version = SHENG_AUDIO_VERSION;
    __atomic_store_n(&c->magic, SHENG_AUDIO_MAGIC, __ATOMIC_RELEASE);
    __atomic_store_n(&gAudio.sharedReady, 1u, __ATOMIC_RELEASE);
    return true;
}

// [audio-service] peak=: the largest sample magnitude the plug-in's playback (low half) and capture (high half) carried; the boot's test
// tone is not counted.
extern "C" volatile int32_t native_audio_service[8];
void notePeak(const int16_t *p, uint32_t count, unsigned shift) {
    int32_t peak = 0;
    for (uint32_t i = 0; i < count; ++i) {const int32_t v = p[i] < 0 ? -p[i] : p[i]; if (v > peak) peak = v;}
    if (peak > 0x7fff) peak = 0x7fff;
    const uint32_t now = (uint32_t)native_audio_service[7], mine = (now >> shift) & 0xffffu;
    if ((uint32_t)peak > mine) native_audio_service[7] = (int32_t)((now & ~(0xffffu << shift)) | (uint32_t)peak << shift);
}

// The frame of the shared timeline that plays now.
uint64_t framesNow() {
    const uint64_t now = mach_absolute_time(), anchor = gAudio.ctl->out_anchor_host;
    return now > anchor ? (uint64_t)(((__uint128_t)(now - anchor) << 32) / gAudio.ctl->ticks_per_frame_q32) : 0;
}

// [audio-sync]: playback resyncs, the least and most drift of playback from its steady lead (frames), capture resyncs.
extern "C" {volatile int32_t native_audio_sync[5] = {0, 0x7fffffff, -0x7fffffff, 0, 0};}
// The DSP answers a buffer once it has copied it into its own queue, so the steady distance between the next period and the play position
// is whatever the run settles at (i534: 200 to 870 frames, not kInFlight periods). Each run takes it once the queue has filled; when the
// DSP's clock and the host's have drifted three periods from it, the next period is set back to it (one click).
constexpr int64_t kDriftLimit = 3 * kPeriodFrames;
int64_t gBaseLead, gBaseCapture;
void syncPlayback() {
    const uint64_t now = framesNow(), played = gAudio.done - gAudio.first;
    const int64_t lead = (int64_t)(gAudio.next * kPeriodFrames) - (int64_t)now;
    if (played < 2 * kInFlight) return;
    if (played == 2 * kInFlight) {
        // The DSP takes buffers into a queue of its own before it answers, so a period is taken about gBaseLead before it plays. The
        // audio server must have written it by then: the published lead (the plug-in's latency and safety offset follow it) is that
        // plus two periods (i537: with a fixed 3360-frame safety offset 2233 periods were taken before they were written).
        gBaseLead = lead;
        native_audio_sync[4] = (int32_t)lead;
        const int64_t want = lead + 2 * (int64_t)kPeriodFrames;
        gAudio.ctl->lead_frames = (uint32_t)(want < (int64_t)kLeadFrames ? kLeadFrames : want > 24000 ? 24000 : want);
        return;
    }
    const int64_t drift = lead - gBaseLead;
    if (drift < native_audio_sync[1]) native_audio_sync[1] = (int32_t)drift;
    if (drift > native_audio_sync[2]) native_audio_sync[2] = (int32_t)drift;
    if (drift > kDriftLimit || drift < -kDriftLimit) {
        gAudio.next = (uint64_t)((int64_t)now + gBaseLead + kPeriodFrames / 2) / kPeriodFrames;
        native_audio_sync[0] = native_audio_sync[0] + 1;
    }
}
// The same for capture: the distance between the capture position and the play position settles once per run; capPos follows when it
// drifts three periods from that.
void syncCapture() {
    const int64_t gap = (int64_t)framesNow() - (int64_t)gAudio.capPos;
    if (gAudio.capDone < 2 * kInFlight) return;
    if (gAudio.capDone == 2 * kInFlight) {gBaseCapture = gap; return;}
    if (gap - gBaseCapture > kDriftLimit || gBaseCapture - gap > kDriftLimit) {
        gAudio.capPos = (uint64_t)((int64_t)gAudio.capPos + gap - gBaseCapture);
        native_audio_sync[3] = native_audio_sync[3] + 1;
    }
}

// Sends period n (timeline frames n * kPeriodFrames on) from the playback ring through DSP slot n % kSlots. The ring is not a multiple
// of the period, so a period can wrap; outside the test tone the frames taken are cleared, so a frame the plug-in did not write in time
// plays as silence instead of what the ring held one turn earlier (i531: periods past the ring's end read beyond it).
bool submit(uint64_t n) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t slot = (uint32_t)(n % kSlots);
    volatile uint8_t *dst = gAudio.bufferVa + slot * kPeriodBytes;
    int16_t period[kPeriodFrames * kChannels];
    const uint32_t at = (uint32_t)((n * kPeriodFrames) % kRingFrames), head = kRingFrames - at < kPeriodFrames ? kRingFrames - at : kPeriodFrames;
    memcpy(period, gAudio.out + at * kChannels, head * kChannels * 2);
    if (head < kPeriodFrames) memcpy(period + head * kChannels, gAudio.out, (kPeriodFrames - head) * kChannels * 2);
    if (!gAudio.tone) {
        if (nuwa_voice_mix_ringback) nuwa_voice_mix_ringback(period, kPeriodFrames);
        const uint32_t volume = gAudio.ctl ? __atomic_load_n(&gAudio.ctl->volume_gain_q24, __ATOMIC_RELAXED) : (1u << 24);
        nuwa_dsp_process(&gAudio.dsp, period, kPeriodFrames, n, gAudio.effectsMode, volume);
    }
    if (!gAudio.tone) {
        memset(gAudio.out + at * kChannels, 0, head * kChannels * 2);
        if (head < kPeriodFrames) memset(gAudio.out, 0, (kPeriodFrames - head) * kChannels * 2);
        // Late: the audio server is running and had not written the period yet (the five seconds kept after a stop do not count).
        uint64_t recent = 0;
        nanoseconds_to_absolutetime(100000000ULL, &recent);
        if ((gAudio.want & ShengAudioOutputRunning) && mach_absolute_time() - gAudio.ctl->out_written_host < recent &&
            gAudio.ctl->out_written < (n + 1) * kPeriodFrames) {
            gAudio.ctl->out_late = gAudio.ctl->out_late + 1;
        }
        // A hole: a period the plug-in had written past that still holds 64 silent frames in a row while sound was playing.
        else if ((gAudio.want & ShengAudioOutputRunning) && gAudio.ctl->out_written >= (n + 1) * kPeriodFrames) {
            uint32_t run = 0, longest = 0, loud = 0;
            for (uint32_t i = 0; i < kPeriodFrames; ++i) {
                const bool quiet = period[2 * i] == 0 && period[2 * i + 1] == 0;
                run = quiet ? run + 1 : 0;
                if (run > longest) longest = run;
                if (!quiet) loud++;
            }
            if (longest >= 64 && loud) gAudio.ctl->out_holes = gAudio.ctl->out_holes + 1;
        }
        notePeak(period, kPeriodFrames * kChannels, 0);
    }
    copyToDevice(dst, period, kPeriodBytes);
    cacheClean(const_cast<const uint8_t *>(gAudio.bufferVa + slot * kPeriodBytes), kPeriodBytes);
    if (!send(b, ar_write(b, sizeof b, kPort, (uint32_t)n, gAudio.dspAddr + slot * kPeriodBytes, gAudio.handle, kPeriodBytes))) return false;
    native_audio_stats[4] = native_audio_stats[4] + 1;
    gAudio.inFlight++;
    return true;
}

bool graphs(uint32_t opcode) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t first = opcode == AR_OP_GRAPH_STOP ? AR_SG_PLAY : AR_SG_SPEAKER, second = first == AR_SG_PLAY ? AR_SG_SPEAKER : AR_SG_PLAY;
    const bool a = command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, opcode, first), b, opcode);
    const bool c = command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, opcode, second), b, opcode);
    return a && c;
}

bool powerUpAmps() {
    Cs35Step steps[CS35_MAX_STEPS];
    Cs35Run run;
    bool any = false;
    for (unsigned amp = 0; amp < kAmpCount; ++amp) {
        if (!(native_audio_stats[6] & (1 << amp))) continue;
#ifdef NUWA_AUDIO_CS35L41
        const unsigned n = nuwa_amp_route_power_program(&gAudio.ampRoute, amp, 0, steps);
#else
        const unsigned n = cs35_power_up_program(steps);
#endif
        if (!n || !runProgram(amp, steps, n, run)) {
            powerDownAmps();
            return false;
        }
        any = true;
    }
    return any;
}

void startOutput() {
    if (gAudio.running) return;
#ifdef NUWA_AUDIO_CS35L41
    if (gAudio.ampBlocked) return;
    gAudio.outputFault = false;
#endif
    if (!powerUpAmps()) {
#ifdef NUWA_AUDIO_CS35L41
        gAudio.ampBlocked = true;
#endif
        return;
    }
    if (!graphs(AR_OP_GRAPH_PREPARE) || !graphs(AR_OP_GRAPH_START)) {powerDownAmps(); return;}
    // The DSP plays the first period at once, so it is the period of the timeline that plays now; the ones queued behind it follow in
    // order. (i533 labelled it kLeadFrames later, so every period was taken before the audio server wrote it: gaps, stutter and pops.)
    ShengAudioControl *c = gAudio.ctl;
    // The ring is cleared on init, after each consumed period in submit(), and in stopOutput(),
    // so do not wipe gAudio.out here (clearing on start races with short UI clicks written ahead of Start).
    gAudio.next = gAudio.done = gAudio.first = (framesNow() + kPeriodFrames - 1) / kPeriodFrames;
    c->out_frames = 0;
    gAudio.inFlight = 0;
    gAudio.statusRead = false;
    gAudio.running = true;
#ifdef NUWA_AUDIO_CS35L41
    gAudio.ampProgress = nowMs();
#endif
    while (gAudio.inFlight < kInFlight && submit(gAudio.next)) gAudio.next++;
    __atomic_or_fetch(&c->state, ShengAudioOutputRunning, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + 1;
}

void stopOutput() {
    if (!gAudio.running) return;
    gAudio.running = false;
#ifdef NUWA_AUDIO_CS35L41
    gAudio.outputFault = false;
    gAudio.ampProgress = 0;
#endif
    nuwa_dsp_reset(&gAudio.dsp);
    graphs(AR_OP_GRAPH_STOP);
    powerDownAmps();
    if (!gAudio.tone) memset(gAudio.out, 0, kRingFrames * kChannels * 2);
    __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioOutputRunning, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 16);
}

extern "C" {extern volatile int32_t native_mic_capture[8];}
// Asks the DSP to fill capture period n.
bool askCapture(uint64_t n) {
    uint8_t b[GPR_MAX_PACKET];
    const uint32_t capBytes = gAudio.capBytes ? gAudio.capBytes : kCapBytes;
    const uint32_t slot = (uint32_t)(n % kCapSlots);
    if (!send(b, ar_read(b, sizeof b, kPort, (uint32_t)n, gAudio.dspAddr + kCapOffset + slot * capBytes, gAudio.handle, capBytes))) return false;
    gAudio.capInFlight++;
    return true;
}

void startInput() {
    if (gAudio.capturing || !gAudio.micReady) return;
    uint8_t b[GPR_MAX_PACKET];
    for (uint32_t sg : kMicUp) command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, AR_OP_GRAPH_PREPARE, sg), b, AR_OP_GRAPH_PREPARE);
    for (uint32_t sg : kMicUp)
        if (!command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, AR_OP_GRAPH_START, sg), b, AR_OP_GRAPH_START)) return;
    ShengAudioControl *c = gAudio.ctl;
    gAudio.capPos = framesNow();
    c->in_written = gAudio.capPos;
    c->in_frames = 0;
    memset(gAudio.in, 0, kRingFrames * 2);
    gAudio.capNext = gAudio.capDone = 0;
    gAudio.capInFlight = 0;
    gAudio.capturing = true;
    while (gAudio.capInFlight < kInFlight && askCapture(gAudio.capNext)) gAudio.capNext++;
    __atomic_or_fetch(&c->state, ShengAudioInputRunning, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 8);
}

void stopInput() {
    if (!gAudio.capturing) return;
    gAudio.capturing = false;
    uint8_t b[GPR_MAX_PACKET];
    for (uint32_t sg : kMicDown) command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, AR_OP_GRAPH_STOP, sg), b, AR_OP_GRAPH_STOP);
    __atomic_and_fetch(&gAudio.ctl->state, ~ShengAudioInputRunning, __ATOMIC_ACQ_REL);
    native_audio_stats[14] = native_audio_stats[14] + (1 << 24);
}

// A returned capture buffer goes to the capture ring at the capture position. The DSP fills a buffer with whole frames of its own and may
// return fewer bytes than asked; READ_DONE timestamp words are not an offset (offset stays 0), and only the returned samples are taken.
// Copying whole periods put a few stale samples into every short one: the clicks of the recordings.
void captured(const ArAnswer &a) {
    if (gAudio.capInFlight) gAudio.capInFlight--;
    const uint32_t capBytes = gAudio.capBytes ? gAudio.capBytes : kCapBytes;
    const unsigned capChannels = gAudio.capChannels ? gAudio.capChannels : 1u;
    const uint32_t slot = (uint32_t)((a.address - (gAudio.dspAddr + kCapOffset)) / capBytes) % kCapSlots;
    const uint32_t offset = nuwa_mic_align_offset(a.offset, capChannels, capBytes);
    const uint32_t bytes = a.data_bytes < capBytes - offset ? a.data_bytes : capBytes - offset;
    const int16_t *src = reinterpret_cast<const int16_t *>(gAudio.bufferVa + kCapOffset + slot * capBytes + offset);
    const uint32_t total = bytes / 2, count = capChannels > 1u ? total / capChannels : total;
    syncCapture();
    const uint64_t t = gAudio.capPos;
    // The shared input ring is mono. For the opt-in 2-channel capture source, copy channel 0 (AMIC1); do not interleave or synthesize samples.
    for (uint32_t i = 0; i < count; ++i) gAudio.in[(t + i) % kRingFrames] = src[i * capChannels];
    if (total) notePeak(src, total, 16);
    gAudio.capPos = t + count;
    gAudio.ctl->in_written = gAudio.capPos;
    if (count < kPeriodFrames) native_audio_sync[3] = native_audio_sync[3] + (1 << 16);
    gAudio.capDone++;
    gAudio.ctl->in_frames = gAudio.ctl->in_frames + count;
    native_mic_capture[3] = native_mic_capture[3] + 1;
    if (gAudio.capturing) while (gAudio.capInFlight < kInFlight && askCapture(gAudio.capNext)) gAudio.capNext++;
}

void handle(const ArAnswer &a) {
    if (a.opcode == AR_OP_WRITE_DONE) {
        native_audio_stats[5] = native_audio_stats[5] + 1;
        if (a.status) native_audio_stats[1] = (int32_t)a.status;
        if (gAudio.inFlight) gAudio.inFlight--;
        gAudio.done++;
        gAudio.ctl->out_frames = (gAudio.done - gAudio.first) * kPeriodFrames;
        if (gAudio.running) {
            if (!gAudio.tone) syncPlayback();
            while (gAudio.inFlight < kInFlight && submit(gAudio.next)) gAudio.next++;
        }
        if (gAudio.running && !gAudio.statusRead && gAudio.done - gAudio.first == 10) {readAmpStatus(); gAudio.statusRead = true;}
    } else if (a.opcode == AR_OP_READ_DONE) {
        captured(a);
    } else if (a.opcode == GPR_OP_BASIC_RESULT && a.status) {
        native_audio_stats[1] = (int32_t)a.status;
    }
}

// Serves requests and answers until the end of time; with ms > 0 it returns after ms (the test tone).
void serve(uint32_t ms) {
    const uint64_t end = ms ? nowMs() + ms : 0;
    for (;;) {
        const uint32_t seenReq = __atomic_load_n(&gAudio.reqSeq, __ATOMIC_ACQUIRE);
        const uint32_t want = __atomic_load_n(&gAudio.want, __ATOMIC_ACQUIRE);
        if (!ms) {
#ifdef NUWA_AUDIO_CS35L41
            if (gAudio.running && nowMs() - gAudio.ampProgress >= kAmpHealthMs) {
                (void)readAmpStatus();
                gAudio.ampProgress = nowMs();
            }
            if (gAudio.running && gAudio.outputFault) {
                stopOutput();
                gAudio.ampBlocked = true;
            }
#endif
            // The path stays up kKeepMs after the plug-in stops: the amplifiers' power-up would cut the start of the next sound.
            if (want & ShengAudioOutputRunning) {gAudio.stopAsked = 0; if (!gAudio.running) startOutput();}
            else {
#ifdef NUWA_AUDIO_CS35L41
                gAudio.ampBlocked = false;
#endif
                if (gAudio.running && !gAudio.stopAsked) gAudio.stopAsked = nowMs();
                else if (gAudio.running && nowMs() - gAudio.stopAsked >= kKeepMs) {gAudio.stopAsked = 0; stopOutput();}
            }
            if ((want & ShengAudioInputRunning) && !gAudio.capturing) startInput();
            if (!(want & ShengAudioInputRunning) && gAudio.capturing) stopInput();
        }
        ArAnswer a;
        if (nextAnswer(a, gAudio.running || gAudio.capturing ? 100 : 1000, &seenReq)) handle(a);
        if (end && nowMs() >= end) return;
    }
}

void playTone() {
    const unsigned shift = gAudio.atten / 6 > 15 ? 15 : gAudio.atten / 6;
    for (uint32_t i = 0; i < kRingFrames; ++i) gAudio.out[2 * i] = gAudio.out[2 * i + 1] = (int16_t)(kSine[i % 64] >> shift);
    gAudio.tone = true;
    startOutput();
    serve(gAudio.toneMs);
    // Silence through the DSP's queue before the amplifiers power down, so the tone does not end in a click.
    memset(gAudio.out, 0, kRingFrames * kChannels * 2);
    serve(80);
    stopOutput();
    gAudio.tone = false;
    memset(gAudio.out, 0, kRingFrames * kChannels * 2);
    native_audio_service[7] = 0;
    stage(57);
}

// audio bit 8: an unattended check of the iOS output path. At 150 s of uptime one synthetic power button press locks the screen,
// and SpringBoard plays its lock sound through the audio server, the plug-in and this service; [audio-service] then counts the requests.
extern "C" bool sheng_buttons_press(uint32_t mask, uint32_t ms) __attribute__((weak_import));
void lockSoundThread(void *, wait_result_t) {
    uint64_t up = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &up);
    const uint64_t at = 150ull * 1000000000ull;
    if (up < at) IOSleep((uint32_t)((at - up) / 1000000ull));
    native_audio_service[6] = sheng_buttons_press && sheng_buttons_press(1u << 1, 150) ? 1 : -1;
}

bool openGraphs() {
    uint8_t b[GPR_MAX_PACKET];
    const ArFormat f = {kRate, 16, kChannels};
    if (!command(ar_open_speaker_device(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {fail(54); return false;}
    if (!command(ar_config_speaker_device(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(55); return false;}
    if (!command(ar_open_playback_stream(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {fail(56); return false;}
    if (!command(ar_config_playback_stream(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(57); return false;}
    if (!command(ar_config_playback_shmem(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {fail(58); return false;}
    if (!command(ar_map(b, sizeof b, kPort, ++gAudio.token, gAudio.dspAddr, kBufferBytes), b, AR_OP_MEM_MAP)) {fail(53); return false;}
    return true;
}

// ---- the microphones (audio bit 2) ----
// The codec (WCD938x) sits on the TX SoundWire master of the low power audio subsystem. Every LPASS register below (pins, VA and TX
// macros, SoundWire) is unclocked until the DSP's PRM grants the macro and digital codec votes: they are touched only after those succeed.
constexpr uint64_t kLpassTlmm = 0x06e80000ULL, kLpassSlew = 0x07250000ULL + 0xa000, kTxMacro = 0x06ae0000ULL, kVaMacro = 0x06d44000ULL,
    kSwrTx = 0x06d30000ULL;
constexpr unsigned kWcdResetPin = 108;
void micStage(int s) {native_mic_stats[0] = s;}
void micFail(int s) {native_mic_stats[0] = -s;}

// The codec's 1.8 V rail (vreg_l15b_1p8) through active TCS 2 of the apps RSC (0: the WiFi bring-up, 1: the DSP's proxy votes).
bool micRail() {
    // A copy of the command database, held only while the rail is voted (a static copy would sit in the kernel's __DATA).
    constexpr size_t kDbSize = 0x20000;
    struct CmdDbCopy {uint8_t *bytes = static_cast<uint8_t *>(IOMallocData(kDbSize)); ~CmdDbCopy() {if (bytes) IOFreeData(bytes, kDbSize);}} copy;
    uint8_t *const db = copy.bytes;
    if (!db) return false;
    Region dbw, rsc;
    if (!mapRegion(0x81c60000ULL, kDbSize, dbw)) return false;
    for (size_t i = 0; i < kDbSize; i += 4) {const uint32_t w = rd32(dbw.va, (uint32_t)i); memcpy(db + i, &w, 4);}
    QcomRpmhResource res;
    if (qcom_cmd_db_find(db, kDbSize, "ldob15", &res)) return false;
    native_mic_stats[2] = 1;
    if (!mapRegion(0x17a20000ULL, 0x10000, rsc)) return false;
    const QcomRscLayout layout = qcom_rsc_layout(rd32(rsc.va, 0));
    AppsSmmuLock tcsOwner;   // TCS 2 is shared with the USB rails
    auto send = [&](uint32_t address, uint32_t value) {
        QcomRpmhWrite writes[16];
        const unsigned n = qcom_rpmh_active_request(&layout, 2, &address, &value, 1, writes, 16);
        for (unsigned i = 0; i < n; ++i) wr32(rsc.va, 0xd00 + writes[i].offset, writes[i].value);
        IOSleep(2);
        const unsigned m = qcom_rpmh_finish(&layout, 2, writes, 16);
        for (unsigned i = 0; i < m; ++i) wr32(rsc.va, 0xd00 + writes[i].offset, writes[i].value);
    };
    send(res.address + 8, 7);       // high power mode
    send(res.address, 1800);
    send(res.address + 4, 1);
    native_mic_stats[2] = 3;
#ifdef NUWA_AUDIO_CS35L41
    // Xiaomi 13 Pro (nuwa) DTBO routes BOB1 (bobb1, 3.30..3.96 V) to wcd938x-codec:cdc-vdd-mic-bias-supply.
    // Without bobb1 enabled, WCD9385 MICBIAS1..4 have no input supply and ADC capture only returns noise floor.
    QcomRpmhResource bob;
    if (!qcom_cmd_db_find(db, kDbSize, "bobb1", &bob)) {
        send(bob.address + 8, 6);   // PMIC5_BOB_MODE_AUTO = 6 (PASS=2, PFM=4, AUTO=6, PWM=7)
        send(bob.address, 3300);    // 3.30 V
        send(bob.address + 4, 1);   // enable
        native_mic_stats[2] = 7;
    }
#endif
    return true;
}

// The PRM commands go out from the PRM's own port, as its client sends them (i504: from our port the first vote was refused with status 1).
// [1] the three results: status of the macro vote | digital codec vote << 8 | clock request << 16 (0xff: no answer).
bool micPrm() {
    uint8_t b[GPR_MAX_PACKET];
    uint32_t statuses = 0;
    auto run = [&](uint32_t n) {
        native_mic_stats[1] = -1;
        const bool done = command(n, b, AR_OP_PRM_REQUEST);
        return done ? 0u : native_mic_stats[1] == -1 ? 0xffu : ((uint32_t)native_mic_stats[1] & 0xffu ? (uint32_t)native_mic_stats[1] & 0xffu : 0xfeu);
    };
    statuses |= run(ar_prm_vote(b, sizeof b, AR_PRM_IID, ++gAudio.token, AR_HW_MACRO, 1));
    statuses |= run(ar_prm_vote(b, sizeof b, AR_PRM_IID, ++gAudio.token, AR_HW_DCODEC, 1)) << 8;
    // The TX core clock: 19.2 MHz "couple no" as the macro drivers ask, else 9.6 MHz, else attribute 0 (i505 refused the first with 1).
    // [1] bits 31:24 say which one the DSP took (1 to 3, 0 none).
    static const struct {uint32_t hz, attribute;} clocks[] = {{19200000, 1}, {9600000, 1}, {19200000, 0}};
    uint32_t taken = 0, clock = 0;
    for (unsigned i = 0; i < 3 && !taken; ++i) {
        clock = run(ar_prm_clock_attr(b, sizeof b, AR_PRM_IID, ++gAudio.token, AR_CLK_TX_CORE_MCLK, clocks[i].hz, clocks[i].attribute));
        if (!clock) taken = i + 1;
    }
    statuses |= clock << 16 | taken << 24;
    native_mic_stats[1] = (int32_t)statuses;
    return (statuses & 0xffffu) == 0;   // register access needs the two votes; the clock only drives the bus
}

// SoundWire command FIFO of the TX master (v2.0 layout).
struct Swr {Region r; uint8_t id;};
Swr gSwr;
uint32_t swrPack(uint8_t data, uint8_t dev, uint8_t id, uint16_t reg) {return reg | (uint32_t)id << 16 | (uint32_t)dev << 20 | (uint32_t)data << 24;}
uint8_t nextId() {gSwr.id = gSwr.id < 14 ? gSwr.id + 1 : 0; return gSwr.id;}
bool swrWrite(uint8_t dev, uint16_t reg, uint8_t value) {
    for (unsigned i = 0; i < 100 && ((rd32(gSwr.r.va, 0x5050) >> 8) & 0x1f) >= 8; ++i) IODelay(50);
    wr32(gSwr.r.va, 0x5020, swrPack(value, dev, nextId(), reg));
    return true;
}
bool swrRead(uint8_t dev, uint16_t reg, uint8_t *value) {
    const uint8_t id = nextId();
    wr32(gSwr.r.va, 0x5024, swrPack(1, dev, id, reg));
    for (unsigned i = 0; i < 200; ++i) {
        if ((rd32(gSwr.r.va, 0x5050) >> 16) & 0x1f) {
            const uint32_t v = rd32(gSwr.r.va, 0x5040);
            if (((v >> 8) & 0xf) == id) {*value = (uint8_t)v; return true;}
            wr32(gSwr.r.va, 0x308, 1);   // flush and give up on a stale answer
            break;
        }
        IODelay(50);
    }
    native_mic_stats[14] = native_mic_stats[14] + 1;
    return false;
}

// The capture stream of one microphone (the board's "Mic1" route: AMIC3 on micbias 3 into ADC2, slave data port 1 channel 2, master
// port 2, TX decimator 0 from SWR_MIC1, codec DMA TX3) for audio bit 2, run for about two seconds: [0] stage (positive progress,
// negative the failing step), [1] last DSP status, [2] periods asked, [3] periods returned, [4] bytes, [5] peak, [6] mean absolute value,
// [7] non-zero samples
extern "C" {volatile int32_t native_mic_capture[8];}
bool swrUpdate(uint8_t dev, uint16_t reg, uint8_t mask, uint8_t value) {
    uint8_t v = 0;
    if (!swrRead(dev, reg, &v)) return false;
    return swrWrite(dev, reg, (uint8_t)((v & ~mask) | (value & mask)));
}
void capStage(int s) {native_mic_capture[0] = s;}
bool micStream(uint8_t dev, uintptr_t tx, uintptr_t m) {
    capStage(1);
    // Codec start (the codec driver's io_init), with the hardware's 1 ms and 10 ms waits.
    bool ok = swrUpdate(dev, 0x3103, 0x0e, 0x0e) && swrUpdate(dev, 0x3103, 0x80, 0x80);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x3103, 0x40, 0x40);
    IOSleep(1);
    ok = ok && swrUpdate(dev, 0x312a, 0x10, 0) && swrUpdate(dev, 0x3029, 0xf0, 0x80) && swrUpdate(dev, 0x3001, 0x80, 0x80) &&
         swrUpdate(dev, 0x3001, 0x40, 0x40);
    IOSleep(10);
    ok = ok && swrUpdate(dev, 0x3001, 0x40, 0) && swrUpdate(dev, 0x345b, 0x02, 0x02) && swrUpdate(dev, 0x31e1, 0xff, 0x14) &&
         swrUpdate(dev, 0x31df, 0x1f, 0x08);
    static const uint8_t fb[5] = {0x55, 0x44, 0x11, 0, 0};
    for (unsigned i = 0; i < 5 && ok; ++i) ok = swrWrite(dev, (uint16_t)(0x34d0 + i), fb[i]);
    for (uint16_t r : (const uint16_t[]){0x306b, 0x306e, 0x3071, 0x3074}) ok = ok && swrUpdate(dev, r, 0xe0, 0xe0);
    ok = ok && swrUpdate(dev, 0x308f, 0x01, 0);
    if (!ok) {capStage(-1); return false;}
    capStage(2);
    uint32_t decimatorEnable = 1u;
#ifdef NUWA_AUDIO_CS35L41
    if (nuwa_mic_mode_sanitize(gAudio.micMode) == NUWA_MIC_MODE_DEFAULT) {
    // Xiaomi 13 Pro (nuwa) bottom main microphone (identical WCD9385 routing to fuxi per nuwa-audio-mtp.dtsi):
    // MICBIAS1 (0x3022) at 2.75 V (0x23, matching qcom,cdc-micbias1-mv = 2750), then enabled (0x40);
    // AMIC1 analog select (0x345a bit 0 = 1: 1=AMIC, 0=DMIC); TX analog & div2 clocks (0x3408);
    // ADC1 normal mode (0x3457 FS_RATE_4P8, 0x300f bit 6 HPF1_INIT pulse, 0x3410 bits 3:0 TXD0_MODE = 3,
    // 0x3409 bit 4 TXD0_CLK_EN); ADC1 gain 16 (+24 dB) in ANA_TX_CH1 (0x300e).
    ok = swrUpdate(dev, 0x3022, 0x3f, 0x23) && swrUpdate(dev, 0x3409, 0xf0, 0xf0) && swrUpdate(dev, 0x3408, 0x10, 0x10) &&
         swrUpdate(dev, 0x3417, 0x01, 0x01) && swrUpdate(dev, 0x3022, 0xc0, 0x40) && swrUpdate(dev, 0x345a, 0x01, 0x01) &&
         swrUpdate(dev, 0x3408, 0x18, 0x18) && swrUpdate(dev, 0x3457, 0x03, 0x02) && swrUpdate(dev, 0x300f, 0x40, 0x40) &&
         swrUpdate(dev, 0x3410, 0x0f, 0x03) && swrUpdate(dev, 0x3409, 0x10, 0x10) && swrUpdate(dev, 0x300f, 0x40, 0) &&
         swrUpdate(dev, 0x300e, 0x1f, 16);
    if (!ok) {capStage(-2); return false;}
    capStage(3);
    // Slave data port 1 (ADC1/ADC2), channel 1 (BIT(0) = ADC1), both banks: lane 2, sample interval 2, horizontal 0..15.
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
        ok = swrWrite(dev, (uint16_t)(0x122 + bank), 1) && swrWrite(dev, (uint16_t)(0x123 + bank), 0) && swrWrite(dev, (uint16_t)(0x124 + bank), 0) &&
             swrWrite(dev, (uint16_t)(0x125 + bank), 0) && swrWrite(dev, (uint16_t)(0x126 + bank), 0xff) && swrWrite(dev, (uint16_t)(0x128 + bank), 2);
    ok = ok && swrWrite(dev, 0x102, 0) && swrWrite(dev, 0x103, 0) && swrWrite(dev, 0x105, 0x01);
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10) ok = swrWrite(dev, (uint16_t)(0x120 + bank), 0x01);
    if (!ok) {capStage(-3); return false;}
    // Master data port 2 in both banks: sample interval 1, channel 1 enabled (BIT(0) << 24), lane 2, horizontal 0..15.
    for (uint32_t bank = 0; bank < 2; ++bank) {
        wr32(m, 0x1224 + 0x40 * bank, 0x01u | 0x01u << 24);
        wr32(m, 0x1228 + 0x40 * bank, 0x02);
        wr32(m, 0x1234 + 0x40 * bank, 0xf0);
    }
    wr32(m, 0x122c, 0);
    capStage(4);
    // TX macro decimator 0: SWR_MIC0 (index 1, Master DP2 CH1) through SWR_MIC, 48 kHz, 150 Hz high-pass, clock on, muted until settling.
    wr32(tx, 0x100, (rd32(tx, 0x100) & ~0xfu) | 1);
    } else {
        // Opt-in scaffold modes 1 (AMIC5/ADC4 mono) and 2 (AMIC1+AMIC5 2ch); see NuwaMicRoute.h/NuwaWcd938xMic.h.
        NuwaWcd938xMicPlan plan;
        if (!nuwa_wcd938x_mic_plan(gAudio.micMode, &plan) || !plan.count) {capStage(-2); return false;}
        for (unsigned i = 0; i < plan.count && ok; ++i) {
            const NuwaWcdStep &s = plan.steps[i];
            if (s.op == NuwaWcdWrite) ok = swrWrite(dev, s.reg, s.value);
            else if (s.op == NuwaWcdUpdate) ok = swrUpdate(dev, s.reg, s.mask, s.value);
            else if (s.op == NuwaWcdDelayMs) IOSleep(s.delay_ms);
            else ok = false;
        }
        if (!ok) {capStage(-2); return false;}
        capStage(3);
        for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
            ok = swrWrite(dev, (uint16_t)(0x122 + bank), 1) && swrWrite(dev, (uint16_t)(0x123 + bank), 0) &&
                 swrWrite(dev, (uint16_t)(0x124 + bank), 0) && swrWrite(dev, (uint16_t)(0x125 + bank), 0) &&
                 swrWrite(dev, (uint16_t)(0x126 + bank), 0xff) && swrWrite(dev, (uint16_t)(0x128 + bank), 2);
        ok = ok && swrWrite(dev, 0x102, 0) && swrWrite(dev, 0x103, 0) &&
             swrWrite(dev, 0x105, plan.slave_channel_mask);
        for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
            ok = swrWrite(dev, (uint16_t)(0x120 + bank), plan.slave_channel_mask);
        if (!ok) {capStage(-3); return false;}
        for (uint32_t bank = 0; bank < 2; ++bank) {
            wr32(m, 0x1224 + 0x40 * bank, 0x01u | (uint32_t)plan.master_dp2_channel_mask << 24);
            wr32(m, 0x1228 + 0x40 * bank, 0x02);
            wr32(m, 0x1234 + 0x40 * bank, 0xf0);
        }
        wr32(m, 0x122c, 0);
        capStage(4);
        wr32(tx, 0x100, (rd32(tx, 0x100) & ~0xfu) | plan.decimator0_source);
        decimatorEnable = plan.decimator_enable_mask;
    }
#else
    // Micbias 3 at 2.75 V, then on; ADC2 from INP3 (AMIC3); the ADC clocks; ADC2 request in normal mode; ADC2 gain 18 (of 20; recordings
    // at 10 were quiet, i533).
    ok = swrUpdate(dev, 0x3025, 0x3f, 0x23) && swrUpdate(dev, 0x3409, 0xf0, 0xf0) && swrUpdate(dev, 0x3408, 0x10, 0x10) &&
         swrUpdate(dev, 0x3417, 0x01, 0x01) && swrUpdate(dev, 0x3025, 0xc0, 0x40) && swrUpdate(dev, 0x3127, 0x80, 0x80) &&
         swrUpdate(dev, 0x3408, 0x18, 0x18) && swrUpdate(dev, 0x3457, 0x03, 0x02) && swrUpdate(dev, 0x300f, 0x20, 0x20) &&
         swrUpdate(dev, 0x3410, 0xf0, 0x30) && swrUpdate(dev, 0x3409, 0x20, 0x20) && swrUpdate(dev, 0x300f, 0x20, 0) &&
         swrUpdate(dev, 0x300f, 0x1f, 18);
    if (!ok) {capStage(-2); return false;}
    capStage(3);
    // Slave data port 1 (ADC1/ADC2), channel 2, both banks: isochronous normal mode, 1 bit per sample, sample interval 2, offsets 0,
    // horizontal start and stop 15, lane 2; then prepare and enable the channel.
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10)
        ok = swrWrite(dev, (uint16_t)(0x122 + bank), 1) && swrWrite(dev, (uint16_t)(0x123 + bank), 0) && swrWrite(dev, (uint16_t)(0x124 + bank), 0) &&
             swrWrite(dev, (uint16_t)(0x125 + bank), 0) && swrWrite(dev, (uint16_t)(0x126 + bank), 0xff) && swrWrite(dev, (uint16_t)(0x128 + bank), 2);
    ok = ok && swrWrite(dev, 0x102, 0) && swrWrite(dev, 0x103, 0) && swrWrite(dev, 0x105, 0x02);
    for (uint16_t bank = 0; bank <= 0x10 && ok; bank += 0x10) ok = swrWrite(dev, (uint16_t)(0x120 + bank), 0x02);
    if (!ok) {capStage(-3); return false;}
    // Master data port 2 in both banks: sample interval 1 (the device tree's value), offsets 0, lane 2, horizontal 0 to 15, word length 1,
    // channel 2 enabled.
    for (uint32_t bank = 0; bank < 2; ++bank) {
        wr32(m, 0x1224 + 0x40 * bank, 0x01u | 0x02u << 24);
        wr32(m, 0x1228 + 0x40 * bank, 0x02);
        wr32(m, 0x1234 + 0x40 * bank, 0xf0);
    }
    wr32(m, 0x122c, 0);
    capStage(4);
    // TX macro decimator 0: SWR_MIC1 through SWR_MIC, 48 kHz, 150 Hz high-pass, clock on, muted until the analog path settles.
    wr32(tx, 0x100, (rd32(tx, 0x100) & ~0xfu) | 2);
#endif
    wr32(tx, 0x104, (rd32(tx, 0x104) & ~3u) | decimatorEnable);
    wr32(tx, 0x404, (rd32(tx, 0x404) & ~(3u << 5 | 3u << 1)) | 2u << 5);
    wr32(tx, 0x400, (rd32(tx, 0x400) & ~0x3fu) | 4 | 0x10);
    wr32(tx, 0x400, rd32(tx, 0x400) | 0x20);
    capStage(5);
    // The DSP's capture graphs (mode 0 keeps the unchanged mono format and channel mask).
    uint8_t b[GPR_MAX_PACKET];
    const unsigned micMode = nuwa_mic_mode_sanitize(gAudio.micMode);
    const ArFormat f = nuwa_mic_format(micMode);
    const uint32_t channelMask = nuwa_mic_channel_mask(micMode);
    const uint32_t capBytes = nuwa_mic_period_bytes(micMode, kPeriodFrames);
    const unsigned capChannels = nuwa_mic_channels(micMode);
    if (!command(ar_open_mic_device(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {capStage(-6); return false;}
    if (!command(ar_config_mic_device(b, sizeof b, kPort, ++gAudio.token, &f, channelMask), b, AR_OP_SET_CFG)) {capStage(-7); return false;}
    if (!command(ar_open_capture_stream(b, sizeof b, kPort, ++gAudio.token), b, AR_OP_GRAPH_OPEN)) {capStage(-8); return false;}
    if (!command(ar_config_capture_stream(b, sizeof b, kPort, ++gAudio.token, &f), b, AR_OP_SET_CFG)) {capStage(-9); return false;}
    for (uint32_t sg : kMicUp)
        if (!command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, AR_OP_GRAPH_PREPARE, sg), b, AR_OP_GRAPH_PREPARE)) {capStage(-10); return false;}
    for (uint32_t sg : kMicUp)
        if (!command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, AR_OP_GRAPH_START, sg), b, AR_OP_GRAPH_START)) {capStage(-11); return false;}
    capStage(6);
    IOSleep(300);
    wr32(tx, 0x400, rd32(tx, 0x400) & ~0x10u);   // unmute after the analog path's settling time
    // Read 200 periods (2 s) through four buffers in the second half of the DSP buffer.
    uint64_t sum = 0, samples = 0;
    int32_t peak = 0, nonzero = 0;
    uint32_t asked = 0, back = 0;
    auto ask = [&](uint32_t n) {
        const uint32_t slot = n % kCapSlots;
        if (send(b, ar_read(b, sizeof b, kPort, n, gAudio.dspAddr + kCapOffset + slot * capBytes, gAudio.handle, capBytes))) {++asked; native_mic_capture[2] = (int32_t)asked;}
    };
    for (uint32_t n = 0; n < 4; ++n) ask(n);
    while (back < 200) {
        ArAnswer a;
        if (!nextAnswer(a, 1000)) {capStage(-12); break;}
        if (a.opcode == AR_OP_READ_DONE) {
            native_mic_capture[1] = (int32_t)a.status;
            const uint32_t slot = (uint32_t)((a.address - (gAudio.dspAddr + kCapOffset)) / capBytes) % kCapSlots;
            const int16_t *p = reinterpret_cast<const int16_t *>(gAudio.bufferVa + kCapOffset + slot * capBytes);
            const uint32_t totalSamples = (a.data_bytes ? a.data_bytes : capBytes) / 2;
            const uint32_t frames = totalSamples / capChannels;
            for (uint32_t fr = 0; fr < frames && fr < kPeriodFrames; ++fr) {
                for (unsigned ch = 0; ch < capChannels; ++ch) {
                    const int32_t raw = p[fr * capChannels + ch];
                    const int32_t v = raw < 0 ? -raw : raw;
                    sum += (uint32_t)v; ++samples;
                    if (v > peak) peak = v;
                    if (v) ++nonzero;
                }
            }
            native_mic_capture[3] = (int32_t)++back;
            native_mic_capture[4] = native_mic_capture[4] + (int32_t)a.data_bytes;
            native_mic_capture[5] = peak;
            native_mic_capture[6] = samples ? (int32_t)(sum / samples) : 0;
            native_mic_capture[7] = nonzero;
            if (asked < 200) ask(asked);
        } else if (a.opcode == GPR_OP_BASIC_RESULT && a.status) {
            native_mic_capture[1] = (int32_t)a.status;
        }
    }
    for (uint32_t sg : kMicDown) command(ar_graph_command(b, sizeof b, kPort, ++gAudio.token, AR_OP_GRAPH_STOP, sg), b, AR_OP_GRAPH_STOP);
    if (native_mic_capture[0] > 0) capStage(7);
    gAudio.micReady = native_mic_capture[0] == 7;
    return gAudio.micReady;
}

bool micBringUp() {
    const uint64_t t0 = nowMs();
    micStage(1);
    if (!micRail()) {micFail(1); return false;}
    // The codec out of reset (active low).
    Region reset;
    if (!mapRegion(kTlmm + tb_tlmm_ctl(kWcdResetPin), 0x1000, reset)) {micFail(2); return false;}
    wr32(reset.va, 4, 0);
    wr32(reset.va, 0, 1u << 9 | 7u << 6);   // GPIO, output, 16 mA
    IOSleep(20);
    wr32(reset.va, 4, 1u << 1);
    IOSleep(20);
    micStage(3);
    if (!micPrm()) {micFail(3); return false;}
    micStage(4);
    // TX SoundWire pins: clock gpio0, data gpio1/2/14 (function 1, 2 mA, data with bus hold), slew rate 1.
    Region lpi, slew;
    if (!mapRegion(kLpassTlmm, 0xf000, lpi) || !mapRegion(kLpassSlew & ~0xfffULL, 0x1000, slew)) {micFail(4); return false;}
    static const struct {unsigned pin, slew; uint32_t pull;} pins[] = {{0, 0, 0}, {1, 2, 2}, {2, 4, 2}, {14, 6, 2}};
    uint32_t sv = rd32(slew.va, (uint32_t)(kLpassSlew & 0xfff));
    for (auto &p : pins) {
        wr32(lpi.va, p.pin * 0x1000, 1u << 2 | p.pull);
        sv = (sv & ~(3u << p.slew)) | 1u << p.slew;
    }
    wr32(slew.va, (uint32_t)(kLpassSlew & 0xfff), sv);
    micStage(5);
    // VA macro frame sync generator (the TX macro's fsgen), then the TX macro MCLK and its SoundWire clock with a reset pulse.
    Region va, tx;
    if (!mapRegion(kVaMacro, 0x1000, va) || !mapRegion(kTxMacro, 0x1000, tx)) {micFail(5); return false;}
    wr32(va.va, 0x0, rd32(va.va, 0x0) | 1);
    wr32(va.va, 0x4, rd32(va.va, 0x4) | 3);
    wr32(va.va, 0x4, (rd32(va.va, 0x4) & ~2u) | 1);
    wr32(va.va, 0x80, rd32(va.va, 0x80) | 2);
    // On SM8550 the VA macro also gates the SoundWire master clock (its SWR control, reset pulse around the enable) and sets the mic
    // clock dividers to 1; i508 started the master with only the TX macro's gate and the master took no writes.
    for (uint32_t r = 0xd0; r <= 0xd8; r += 4) wr32(va.va, r, (rd32(va.va, r) & ~0xeeu) | 0xccu);
    wr32(va.va, 0x8, rd32(va.va, 0x8) | 2);
    wr32(va.va, 0x8, rd32(va.va, 0x8) | 1);
    wr32(va.va, 0x8, rd32(va.va, 0x8) & ~2u);
    wr32(tx.va, 0x90, rd32(tx.va, 0x90) | 1);
    wr32(tx.va, 0x0, rd32(tx.va, 0x0) | 1);
    wr32(tx.va, 0x4, rd32(tx.va, 0x4) | 1);
    wr32(tx.va, 0x8, rd32(tx.va, 0x8) | 2);
    wr32(tx.va, 0x8, rd32(tx.va, 0x8) | 1);
    wr32(tx.va, 0x8, rd32(tx.va, 0x8) & ~2u);
    native_mic_stats[10] = (int32_t)rd32(tx.va, 0x0);
    native_mic_stats[11] = (int32_t)rd32(va.va, 0x0);
    micStage(6);
    // The TX SoundWire master as the bus driver starts it: 50 rows x 16 columns, auto enumeration, no-ping limit, CPU execution
    // environment, clock start, 7 command retries, enable, pulse interrupts.
    if (!mapRegion(kSwrTx, 0x10000, gSwr.r)) {micFail(6); return false;}
    const uintptr_t m = gSwr.r.va;
    native_mic_stats[3] = (int32_t)rd32(m, 0x00);
    if ((rd32(m, 0x00) >> 24) != 2) {micFail(7); return false;}
    wr32(m, 0x008, 1);          // soft reset, as the bus driver does before it starts the master again
    IOSleep(1);
    wr32(m, 0x101c, 1u << 3 | 7u);
    wr32(m, 0x500, 1);
    wr32(m, 0x1048, (rd32(m, 0x1048) & ~(0x1fu << 17)) | 0x1fu << 17);
    wr32(m, 0x018, 1);
    wr32(m, 0x5060, 1);
    wr32(m, 0x314, 7u | 1u << 31);
    wr32(m, 0x004, 1);
    wr32(m, 0x004, 2);
    wr32(m, 0x5008, 0xffffffffu);
    wr32(m, 0x5004, 0x1ffff);
    wr32(m, 0x004, 3);
    for (unsigned i = 0; i < 500 && !(rd32(m, 0x5064) & 1); ++i) IOSleep(1);
    {
        const uint32_t txr[4] = {0x0, 0x4, 0x8, 0x90}, var[3] = {0x0, 0x8, 0x80}, mr[7] = {0x4, 0x18, 0x1044, 0x104c, 0x5060, 0x5064, 0x5000};
        unsigned k = 0;
        for (uint32_t r : txr) native_mic_regs[k++] = rd32(tx.va, r);
        for (uint32_t r : var) native_mic_regs[k++] = rd32(va.va, r);
        for (uint32_t r : mr) native_mic_regs[k++] = rd32(m, r);
        native_mic_regs[k++] = rd32(lpi.va, 0);
        native_mic_regs[k++] = rd32(slew.va, (uint32_t)(kLpassSlew & 0xfff));
    }
    native_mic_stats[4] = (int32_t)rd32(m, 0x5064);
    native_mic_stats[13] = (int32_t)rd32(m, 0x100);
    micStage(7);
    // The codec attaches and is enumerated (device number 1).
    uint32_t slaves = 0;
    for (unsigned i = 0; i < 200 && !((slaves = rd32(m, 0x1090)) & 0x3fffcu); ++i) IOSleep(5);
    native_mic_stats[5] = (int32_t)slaves;
    native_mic_stats[12] = (int32_t)rd32(m, 0x5000);
    native_mic_stats[6] = (int32_t)rd32(m, 0x530 + 8);
    native_mic_stats[7] = (int32_t)rd32(m, 0x534 + 8);
    if (!(slaves & 0x3fffcu)) {micFail(8); return false;}
    unsigned dev = 1;
    while (dev < 11 && ((slaves >> (2 * dev)) & 3) == 0) ++dev;
    micStage(8);
    uint8_t efuse = 0, id0 = 0, id1 = 0;
    if (swrRead((uint8_t)dev, 0x34b0, &efuse)) native_mic_stats[8] = efuse;
    if (swrRead((uint8_t)dev, 0x50, &id0) && swrRead((uint8_t)dev, 0x51, &id1)) native_mic_stats[9] = id0 | id1 << 8;   // SCP_DevId_0/1
    native_mic_stats[15] = (int32_t)(nowMs() - t0);
    micStage(9);
    micStream((uint8_t)dev, tx.va, m);
    return true;
}

bool publishService() {
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    native_audio_service_static_init();
    if (OSMetaClass::postModLoad(handle)) return false;
    sheng_audio_service_start();
    return native_audio_service[0] == 1;
}

// NUWA_AUDIO_PD_BEGIN: protocol/transport are tested with host substitutes.
#ifdef NUWA_AUDIO_CS35L41
static_assert(kSlots * kPeriodBytes <= NUWA_AUDIO_PD_OFFSET, "RPC page overlaps playback slots");
static_assert(NUWA_AUDIO_PD_OFFSET + NUWA_AUDIO_PD_BYTES <= kCapOffset, "RPC page overlaps capture slots");
static_assert(NUWA_AUDIO_PD_OFFSET + NUWA_AUDIO_PD_BYTES <= kBufferBytes, "RPC page outside retained buffer");
volatile int32_t gPdUp, gPdReply, gPdResult;
// S1.2: the ADSP sensor PD's FastRPC reverse file service (NuwaSensorsFastRpc.cpp) rides this same
// fastrpcglink-apps-dsp channel. The sensor thread arms these hooks once; audioPdReceive calls the rx hook first
// and then parses its own reply, and audioPdState forwards the channel up/down transitions. Lock-free: the hooks
// run on the ADSP GLINK thread and only do atomics plus thread_wakeup.
// Sensor replies use ctx = id<<8 | SSR_PD_SENSORS (SensorsRpc.h, low byte 2). An audiopd reply's context is
// NUWA_AUDIO_PD_CONTEXT (0x3a3, low byte 0xa3), so a sensor frame must not enter nuwa_audio_pd_result: that
// path rejects it (native_audio_pd[5]++) and would latch gPdReply if a context ever collided.
volatile uintptr_t gFastRpc;
void (*gFastRpcRx)(void *, const uint8_t *, uint32_t);
void (*gFastRpcState)(void *, int);
volatile int32_t gFastRpcRxOn, gFastRpcStateOn;
void fastRpcRxHook(const uint8_t *data, uint32_t length) {
    if (!__atomic_load_n(&gFastRpcRxOn, __ATOMIC_ACQUIRE)) return;
    void (*fn)(void *, const uint8_t *, uint32_t) = gFastRpcRx;
    if (fn) fn(nullptr, data, length);
}
void fastRpcStateHook(int up) {
    if (!__atomic_load_n(&gFastRpcStateOn, __ATOMIC_ACQUIRE)) return;
    void (*fn)(void *, int) = gFastRpcState;
    if (fn) fn(nullptr, up);
}
void audioPdState(void *, int up) {
    __atomic_store_n(&gPdUp, up ? 1 : 0, __ATOMIC_RELEASE);
    native_audio_pd[1] = up ? 1 : 0;
    fastRpcStateHook(up);
}
void audioPdReceive(void *, const uint8_t *data, uint32_t length) {
    fastRpcRxHook(data, length);
    // SSR_PD_SENSORS is 2 (SensorsRpc.h). Audiopd replies start with 0xa3, so this does not drop them.
    if (data && length && data[0] == 2u) return;
    __atomic_fetch_add(&native_audio_pd[2], 1, __ATOMIC_RELAXED);
    int32_t result = 0;
    if (!nuwa_audio_pd_result(data, length, &result)) {
        __atomic_fetch_add(&native_audio_pd[5], 1, __ATOMIC_RELAXED);
        return;
    }
    __atomic_store_n(&gPdResult, result, __ATOMIC_RELAXED);
    native_audio_pd[4] = result;
    __atomic_store_n(&gPdReply, 1, __ATOMIC_RELEASE);
}
bool startAudioPd() {
    const uint64_t began = nowMs();
    native_audio_pd[0] = 1;
    if (__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE)) { native_audio_pd[0] = 6; return true; }
    if (!nuwa_audio_pd_window(gAudio.bufferPa, kBufferBytes, kSlots * kPeriodBytes, kCapOffset)) {
        native_audio_pd[0] = -1; return false;
    }
    static const ShengAdspClient client = {audioPdState, audioPdReceive};
    ShengAdspChannel *channel = sheng_adsp_channel("fastrpcglink-apps-dsp", 2048, 4, 0, &client, nullptr);
    if (!channel) { native_audio_pd[0] = -2; return false; }
    __atomic_store_n(&gFastRpc, reinterpret_cast<uintptr_t>(channel), __ATOMIC_RELEASE);
    native_audio_pd[0] = 2;
    while (!__atomic_load_n(&gPdUp, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&gAudio.up, __ATOMIC_ACQUIRE)) { native_audio_pd[0] = 6; return true; }
        if (nowMs() - began >= 60000) { native_audio_pd[0] = -3; return false; }
        IOSleep(10);
    }
    const uint64_t pa = gAudio.bufferPa + NUWA_AUDIO_PD_OFFSET;
    native_audio_pd[7] = (int32_t)pa;
    native_audio_pd[8] = (int32_t)(pa >> 32);
    native_audio_pd[0] = 3;
    {
        AppsSmmuLock guard;
        if (!guard.ready()) { native_audio_pd[0] = -4; return false; }
        struct smmu_io io = {reinterpret_cast<void *>(gAudio.smmu.va), smmuRd, smmuWr};
        static const uint16_t streams[] = {0x1005, 0x1085, 0x1065};
        for (unsigned i = 0; i < 3; ++i) {
            struct smmu_bypass_diag diag;
            struct smmu_plan plan = smmu_plan_bypass_scan(&io, streams[i], pa, NUWA_AUDIO_PD_BYTES, &diag);
            const char *error = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, streams[i]);
            if (error) {
                native_audio_pd[6] = native_audio_pd[6] | (smmuErrorCode(error) << 8);
                native_audio_pd[0] = -5; return false;
            }
            native_audio_pd[6] = native_audio_pd[6] | (1 << i);
        }
    }
    uint8_t *page = static_cast<uint8_t *>(IOMallocData(NUWA_AUDIO_PD_BYTES));
    if (!page) { native_audio_pd[0] = -6; return false; }
    NuwaAudioPdMessage message{};
    const bool encoded = nuwa_audio_pd_encode(page, NUWA_AUDIO_PD_BYTES, pa, &message) != 0;
    if (encoded) {
        copyToDevice(reinterpret_cast<volatile uint8_t *>(gAudio.bufferVa + NUWA_AUDIO_PD_OFFSET), page, NUWA_AUDIO_PD_BYTES);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    IOFreeData(page, NUWA_AUDIO_PD_BYTES);
    if (!encoded) { native_audio_pd[0] = -7; return false; }
    // The DMA page belongs to gAudio.low for the boot's lifetime, including timeout/late replies.
    native_audio_pd[0] = 4;
    const int result = sheng_adsp_send(channel, &message, sizeof message);
    native_audio_pd[3] = result;
    if (result) { native_audio_pd[0] = -8; return false; }
    const uint64_t sent = nowMs();
    while (!__atomic_load_n(&gPdReply, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&gPdUp, __ATOMIC_ACQUIRE)) { native_audio_pd[0] = -9; return false; }
        if (nowMs() - sent >= 10000) { native_audio_pd[0] = -10; return false; }
        IOSleep(10);
    }
    native_audio_pd[9] = (int32_t)(nowMs() - began);
    if (__atomic_load_n(&gPdResult, __ATOMIC_ACQUIRE)) { native_audio_pd[0] = -11; return false; }
    native_audio_pd[0] = 5;
    return true;
}
#endif
// NUWA_AUDIO_PD_END

void audioThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "audio");
    const uint64_t start = nowMs();
    stage(10);
    // Any initialization exit is visible to the early service; it must not accept Start forever.
    struct InitGuard { ~InitGuard() {
        if (!__atomic_load_n(&gAudio.serving, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&gAudio.failed, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&gAudio.want, 0u, __ATOMIC_RELEASE);
        }
    }} initGuard;
    if (!setupBuffer() || !setupShared()) {fail(10); return;}
#ifdef NUWA_AUDIO_CS35L41
    if (!publishService()) {fail(58); return;}
#endif
    if (!setupSmmu()) {fail(11); return;}
    stage(20);
    if (!setupPins()) {fail(20); return;}
    stage(30);
    if (!setupClocks()) {fail(30); return;}
    for (unsigned b = 0; b < kBusCount; ++b) if (!setupBus(b)) {fail(31); return;}
    stage(40);
    if (!setupAmps()) {fail(40); return;}
    stage(50);
    static const ShengAdspClient client = {dspState, dspReceive};
    gAudio.channel = sheng_adsp_channel("adsp_apps", kIntentSize, kIntentCount, 0, &client, nullptr);
    if (!gAudio.channel) {fail(50); return;}
#ifdef NUWA_AUDIO_CS35L41
    // A local channel handle does not prove remote readiness. If the optional
    // audiopd RPC fails (observed result: 0x80000484), retain its exact stage and
    // result, then test adsp_apps independently. waitUp/dspReady/openGraphs below
    // still gate OutputReady; this fallback alone is not evidence of playback.
    if (!startAudioPd()) {
        const int32_t pdStage = native_audio_pd[0];
        const int32_t pdResult = native_audio_pd[4];
        IOLog("[nuwa-audio] audiopd stage %d result %#x; testing adsp_apps readiness\n",
              (int)pdStage, (unsigned)pdResult);
    }
#endif
    if (!waitUp(60000)) {fail(51); return;}
    stage(51);
    if (!dspReady()) return;
    stage(52);
    if (!openGraphs()) return;
    stage(56);
    if (gAudio.toneMs) playTone();
    if (gAudio.mode & 4) micBringUp();
#ifndef NUWA_AUDIO_CS35L41
    if (!publishService()) {fail(58); return;}
#endif
    __atomic_store_n(&gAudio.ctl->state, gAudio.ctl->state | ShengAudioOutputReady, __ATOMIC_RELEASE);
    __atomic_store_n(&gAudio.serving, 1u, __ATOMIC_RELEASE);
    native_audio_stats[15] = (int32_t)(nowMs() - start);
    stage(60);
    if (gAudio.mode & 8) {
        thread_t thread;
        if (kernel_thread_start(lockSoundThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    }
    serve(0);
}
}  // namespace

#ifdef NUWA_AUDIO_CS35L41
// Shared fastrpcglink-apps-dsp channel for the sensor PD's reverse file service (NuwaSensorsFastRpc.cpp, S1.2). The
// channel, its four 2048-byte intents and the audiopd request stay audio's; the sensor side only chains an rx hook,
// sends 40-byte invokes on the same channel and follows its up/down state.
extern "C" ShengAdspChannel *nuwa_fastrpc_channel(void) {
    return reinterpret_cast<ShengAdspChannel *>(__atomic_load_n(&gFastRpc, __ATOMIC_ACQUIRE));
}
extern "C" int nuwa_fastrpc_send(ShengAdspChannel *channel, const void *data, uint32_t length) {
    return (channel && sheng_adsp_send) ? sheng_adsp_send(channel, data, length) : -1;
}
extern "C" int nuwa_fastrpc_up(void) { return __atomic_load_n(&gPdUp, __ATOMIC_ACQUIRE) ? 1 : 0; }
extern "C" void nuwa_fastrpc_set_rx(void (*fn)(void *, const uint8_t *, uint32_t)) {
    gFastRpcRx = fn;
    __atomic_store_n(&gFastRpcRxOn, fn ? 1 : 0, __ATOMIC_RELEASE);
}
extern "C" void nuwa_fastrpc_set_state(void (*fn)(void *, int)) {
    gFastRpcState = fn;
    __atomic_store_n(&gFastRpcStateOn, fn ? 1 : 0, __ATOMIC_RELEASE);
}
#endif

// The plug-in's record of unanswered properties (ShengAudioDiag in the control page), for the log.
extern "C" const ShengAudioDiag *sheng_audio_diag(void) {
    return gAudio.ctl ? reinterpret_cast<const ShengAudioDiag *>(reinterpret_cast<const uint8_t *>(gAudio.ctl) + SHENG_AUDIO_DIAG_OFFSET) : nullptr;
}

extern "C" IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type) {
    if (!__atomic_load_n(&gAudio.sharedReady, __ATOMIC_ACQUIRE)) return nullptr;
    IOBufferMemoryDescriptor *m = type == ShengAudioMemoryControl ? gAudio.control.get() : type == ShengAudioMemoryOutput ? gAudio.outRing.get() :
                                  type == ShengAudioMemoryInput ? gAudio.inRing.get() : nullptr;
    if (m) m->retain();
    return m;
}

// [audio-requests]: the plug-in's last 16 requests, each ms since boot << 4 | selector, oldest first from [16] (the next slot).
extern "C" {volatile uint64_t native_audio_requests[17];}
// gAudio.lock serializes each connection's directions with the shared counts.
// The HAL already coalesces multiple StartIO calls on one connection.
static constexpr uint32_t kAudioClientClosed = 1u << 31;
static void audioDirectionLocked(uint32_t selector, uint32_t &active) {
    static unsigned users[2];
    const bool input = selector == ShengAudioStartInput || selector == ShengAudioStopInput;
    const bool start = selector == ShengAudioStartOutput || selector == ShengAudioStartInput;
    const uint32_t bit = input ? ShengAudioInputRunning : ShengAudioOutputRunning;
    if (start == ((active & bit) != 0)) return;
    unsigned &count = users[input ? 1 : 0];
    if (start) {
        active |= bit;
        if (++count != 1) return;
        __atomic_or_fetch(&gAudio.want, bit, __ATOMIC_ACQ_REL);
    } else {
        active &= ~bit;
        if (--count != 0) return;
        __atomic_and_fetch(&gAudio.want, ~bit, __ATOMIC_ACQ_REL);
    }
    const uint64_t slot = __atomic_fetch_add(&native_audio_requests[16], 1, __ATOMIC_RELAXED) % 16;
    native_audio_requests[slot] = nowMs() << 4 | selector;
    __atomic_fetch_add(&gAudio.reqSeq, 1u, __ATOMIC_ACQ_REL);
    IOLockWakeup(gAudio.lock, &gAudio.ringCount, false);
}
extern "C" int sheng_audio_request(uint32_t selector, uint32_t *active) {
    if (selector > ShengAudioStopInput || !__atomic_load_n(&gAudio.sharedReady, __ATOMIC_ACQUIRE)) return -1;
    IOLockLock(gAudio.lock);
    const bool ready = !(*active & kAudioClientClosed) && !__atomic_load_n(&gAudio.failed, __ATOMIC_ACQUIRE);
    if (ready) audioDirectionLocked(selector, *active);
    IOLockUnlock(gAudio.lock);
    return ready ? 0 : -1;
}
extern "C" void sheng_audio_release_client(uint32_t *active) {
    // The service is published only after setupShared and lock initialization.
    IOLockLock(gAudio.lock);
    audioDirectionLocked(ShengAudioStopOutput, *active);
    audioDirectionLocked(ShengAudioStopInput, *active);
    *active = kAudioClientClosed;
    IOLockUnlock(gAudio.lock);
}

extern "C" void sheng_audio_probe(void) {
    unsigned mode = 0;
    if (!PE_parse_boot_argn("audio", &mode, sizeof mode) || !mode || mode > 15 || native_audio_stats[0]) return;
    gAudio.mode = mode;
    gAudio.toneMs = (mode & 2) ? 1500 : 0;
    gAudio.atten = 30;
    PE_parse_boot_argn("audio-tone-ms", &gAudio.toneMs, sizeof gAudio.toneMs);
    PE_parse_boot_argn("audio-atten", &gAudio.atten, sizeof gAudio.atten);
#ifdef NUWA_AUDIO_CS35L41
    unsigned mic = NUWA_MIC_MODE_DEFAULT;
    if (PE_parse_boot_argn("audio-mic", &mic, sizeof mic)) gAudio.micMode = nuwa_mic_mode_sanitize(mic);
    else gAudio.micMode = NUWA_MIC_MODE_DEFAULT;
#else
    gAudio.micMode = NUWA_MIC_MODE_DEFAULT;
#endif
    gAudio.capChannels = nuwa_mic_channels(gAudio.micMode);
    gAudio.capBytes = nuwa_mic_period_bytes(gAudio.micMode, kPeriodFrames);
    unsigned eq = 0;
    if (PE_parse_boot_argn("audio-eq", &eq, sizeof eq) && eq < NUWA_DSP_MODES) gAudio.effectsMode = eq;
    native_audio_stats[0] = 1;
    if (!sheng_adsp_channel || !sheng_adsp_send) {fail(1); return;}
    gAudio.lock = IOLockAlloc();
    gAudio.ringLock = IOSimpleLockAlloc();
    if (!gAudio.lock || !gAudio.ringLock) {fail(2); return;}
    thread_t thread;
    if (kernel_thread_start(audioThread, nullptr, &thread) != KERN_SUCCESS) {fail(3); return;}
    thread_deallocate(thread);
}
