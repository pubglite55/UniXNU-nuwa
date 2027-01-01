// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Build with test_nuwa_adaptive_frame.py. The two .inc files are extracted
// from either the pre-change governor or the current one, not a replacement
// voting algorithm. Only synthetic clocks, thermal samples and LUTs are used.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "CpuFreqSnapshot.h"
#include "ThermalPolicy.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(2); } } while (0)
using thread_t = void *;
using event_t = const volatile void *;
using wait_result_t = int;
using IOLock = int;
struct IOMemoryMap {};
struct QcomRscLayout {};
constexpr int THREAD_UNINT = 0, THREAD_AWAKENED = 1, THREAD_CONTINUE_NULL = 0, KERN_SUCCESS = 0;
constexpr unsigned kMillisecondScale = 1000000;
#include "state.inc"

static uint64_t ticks = 192000000, idle[8], elapsedNs;
static uint32_t native_adreno_method_stats[20][4], native_hid_input_events[8], armcpu_cpu_init_completed = 1;
static int32_t native_thermal_now[8];
static ShengThermalBoostSnapshot thermal;
static bool haveThermal, locked;
static unsigned serial, mask = 255, vote[4], writes[4], request[3], pct, clearCount, cap;
static unsigned candidate, applied, samples;
static char signal[32];
static bool is(const char *key) { return !strcmp(signal, key); }

#if CURRENT
#include "NuwaAdaptiveFrame.h"
// Missing weak objects and resolved-but-zero data are separate test cases.
static volatile uint32_t swaps[16], sleeping, panelOff, lmh[3][8];
static volatile int32_t sleepStats[8], level;
static auto *swapPtr = &swaps;
static auto *sleepPtr = &sleeping, *panelPtr = &panelOff;
static auto *lmhPtr = &lmh;
static auto *statsPtr = &sleepStats;
static auto *levelPtr = &level;
#define native_legacy_swapstat (*swapPtr)
#define native_legacy_panel_off (*panelPtr)
#define sheng_system_sleeping (*sleepPtr)
#define sheng_sleep_stats (*statsPtr)
#define native_thermal_level_state (*levelPtr)
#define native_thermal_lmh (*lmhPtr)

namespace nuwa_frame {
// Record the real inputs and outputs, without changing step() or its consumers.
static Decision traced(State &state, const Input &in) {
    CHECK(++samples == 1 && in.dtNs == elapsedNs);
    if (in.valid) {
        CHECK(in.methods == native_adreno_method_stats[5][0] + native_adreno_method_stats[19][0]);
        CHECK(in.frames == swaps[10] && in.primePct == gPrimeFramePct && in.framePct == gFramePct);
    }
    auto out = step(state, in);
    candidate = out.candidatePct;
    applied = out.appliedPct;
    CHECK(candidate <= in.primePct && applied == (in.mode == 2 ? candidate : in.primePct));
    return out;
}
}

static void pure() {
    using namespace nuwa_frame;
    const unsigned modes[] = {0u, 1u, 2u, 3u, 258u, UINT32_MAX};
    for (unsigned mode : modes) {
        CHECK(normalize(mode) == (mode <= 2 ? mode : 0));
        const uint64_t periods[] = {1000000, 8000000, 8333333, 11111111, 16666667, 33333333, 64000000};
        for (uint64_t dt : periods) {
            State state{};
            Input in{mode, 51, 100, 400, 149, dt, UINT32_MAX - 3, UINT32_MAX - 3, 0, 0, true};
            CHECK(step(state, in).candidatePct == 100);
            for (uint64_t elapsed = dt; elapsed <= 1200000000; elapsed += dt) {
                ++in.methods; ++in.frames; // valid small increments through uint32 wrap
                auto out = step(state, in);
                unsigned want = elapsed < 160000000 ? 100 : elapsed < 640000000 ? 76 : 51;
                CHECK(out.candidatePct == (mode == 1 || mode == 2 ? want : 100));
                CHECK(out.appliedPct == (mode == 2 ? want : 100));
            }
        }
    }
    // Establish a steady state, then perturb one input at a time.
    State steady{};
    Input in{2, 50, 100, 600, 85, 8000000, 0, 0, 0, 0, true};
    auto tick = [](State &s, Input &v) { ++v.frames; ++v.methods; return step(s, v).appliedPct; };
    for (int i = 0; i < 100; ++i) tick(steady, in);
    CHECK(tick(steady, in) == 50);
    for (int i = 0; i < 16; ++i) {
        auto s = steady;
        auto v = in;
        switch (i) {
            case 0: v.dtNs = 0; break;
            case 1: v.dtNs = 64000001; break;
            case 2: v.dtNs = UINT64_MAX; break;
            case 3: ++v.generation; break;
            case 4: ++v.hid; break;
            case 5: v.valid = false; break;
            case 6: v.d1Busy = 399; break;
            case 7: v.d2Busy = 300; break;
            case 8: v.d1Busy = 1001; break;
            case 9: v.d2Busy = UINT32_MAX; break;
            case 10: v.methods = 0; break;
            case 11: v.frames = 0; break;
            case 12: v.methods += 4096; break;
            case 13: v.frames += 64; break;
            case 14: v.mode = 0; break;
            case 15: v.mode = 1; break;
        }
        CHECK(tick(s, v) == 100);
        auto restored = in;
        CHECK(tick(s, restored) == 100); // no inherited window after a veto
    }
    in.d2Busy = 299;
    CHECK(tick(steady, in) == 50); // hysteresis after entry
    State cold{};
    in.d2Busy = 150;
    for (int i = 0; i < 100; ++i) CHECK(tick(cold, in) == 100);
    in.d2Busy = 80;
    for (int lane = 0; lane < 2; ++lane) {
        State s{};
        auto v = in;
        for (int i = 0; i < 100; ++i) tick(s, v);
        CHECK(tick(s, v) == 50);
        for (int i = 0; i < 9; ++i) {
            if (lane) ++v.methods; else ++v.frames;
            auto out = step(s, v);
            CHECK(out.appliedPct == (i == 8 ? 100u : 50u));
        }
    }
    // All valid percentage pairs, including no available headroom.
    for (unsigned prime = 0; prime <= 100; ++prime) {
        for (unsigned frame = 0; frame <= 100; ++frame) {
            State s{};
            Input v{2, frame, prime, 700, 100, 32000000, 0, 0, 0, 0, true};
            unsigned floor = prime;
            for (int i = 0; i < 24; ++i) {
                floor = tick(s, v);
                CHECK(floor <= prime && (frame > prime || floor >= frame));
            }
            CHECK(floor == (frame && frame < prime ? frame : prime));
        }
    }
    puts("policy: elapsed windows, hysteresis, vetoes, wrap, 10201 floor pairs");
}
#endif

// Host service adapters. One wait consumes one sample on stdin. A tick is
// 1/19.2 MHz, deliberately NOT a nanosecond. No real delay or thread creation.
static int argc_;
static char **argv_;
static const char *option(const char *key) {
    size_t n = strlen(key);
    // XNU's ordinary key=value scan retains the last match. A bare key
    // presented to PE_parse_boot_arg_str is reported as the string "1".
    for (int i = argc_ - 1; i > 0; --i) {
        if (!strcmp(argv_[i], key)) return "1";
        if (!strncmp(argv_[i], key, n) && argv_[i][n] == '=') return argv_[i] + n + 1;
    }
    return nullptr;
}
static bool PE_parse_boot_argn(const char *key, void *value, int bytes) {
    const char *s = option(key);
    if (!s) return false;
    CHECK(bytes == 4);
    uint32_t v = uint32_t(strtoull(s, nullptr, 0));
    memcpy(value, &v, sizeof(v));
    return true;
}
#if CURRENT
static bool PE_parse_boot_arg_str(const char *key, char *value, int size) {
    const char *s = option(key);
    if (!s) return false;
    CHECK(size > 0);
    snprintf(value, size_t(size), "%s", s);
    return true;
}
#endif
static uint64_t mach_absolute_time() { return ticks; }
static uint64_t sheng_cpu_idle_mach(int cpu) { CHECK(cpu >= 0 && cpu < 8); return idle[cpu]; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *t) { *t = ns * 12 / 625; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t * 625 / 12; }
static IOLock *IOLockAlloc() { static IOLock object; return &object; }
static void IOLockLock(IOLock *) { CHECK(!locked); locked = true; }
static void IOLockUnlock(IOLock *) { CHECK(locked); locked = false; }
static bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *s) { *s = thermal; return haveThermal; }
static void sched_perfcontrol_update_recommended_cores(uint32_t m) { CHECK(!locked); mask = m; }
static void (*nuwa_wifi_display_power)(bool);
static void advance();
static void IOSleep(unsigned) { advance(); }
static void assert_wait_timeout(event_t, int, unsigned, unsigned) {}
static thread_t current_thread() { return nullptr; }
static void clear_wait(thread_t, int) { CHECK(false); }
static void thread_block(int) { advance(); }
static void thread_wakeup(event_t) {}
static void thread_deallocate(thread_t) {}
static void (*entry)(void *, wait_result_t);
static int kernel_thread_start(void (*fn)(void *, wait_result_t), void *arg, thread_t *out) {
    CHECK(!entry && !arg); entry = fn; *out = nullptr; return KERN_SUCCESS;
}

// Four integer tokens select synthetic d0/d1/d2/L3 tables. Never dereference
// the addresses in the production mapping table or touch physical registers.
static bool mapWindow(Window &w, uint64_t base) {
    for (unsigned i = 0; i < 3; i++) if (base == kDomainBase[i]) w.va = i + 1;
    if (base == kL3Base) w.va = 4;
    w.voted = -1;
    CHECK(w.va != 0);
    return true;
}
static bool table(const char *name) {
    const char *variant = option("host-lut");
    return variant && !strcmp(variant, name);
}
static uint32_t rd32(uintptr_t id, uint32_t reg) {
    CHECK(id >= 1 && id <= 4);
    unsigned d = unsigned(id - 1), count = d == 1 ? 7 : d == 2 ? 8 : 5;
    if (d == 2 && table("percent")) count = 5; // nominal 100 ticks for exact 98/102 boundaries
    if (reg == kRegEnable) return !(d == 2 && is("disabled"));
    if (reg == kRegDcvsCtrl) return 1;
    if (reg == kRegPerfState) return vote[d];
    if (reg == kRegDomainState) {
        if (signal[0] == 'r' && signal[1] == char('0' + d) && signal[2] == ':') {
            unsigned raw = unsigned(strtoul(signal + 3, nullptr, 10));
            CHECK(raw <= 255);
            return raw;
        }
        if (d == 0 && (table("gpll") || table("empty"))) return 16;
        if (d == 2 && table("onePrime")) return 100;
        if (d == 0 && table("unsorted")) return 110;
        if (is("track") && d < 3 && gDomain[d].voted >= 0) return gDomain[d].votedKHz / kXoKHz;
        if (d == 2 && is("halfState")) return 80;
        if (d == 2 && is("sub98")) return 155; // above the 88% cutoff, below 98% of non-turbo max
        if (d == 2 && is("unknownState")) return 0;
        if ((d == 2 && is("clip")) || (d == 1 && is("goldClip"))) return 10;
        return count * 20;
    }
    CHECK(reg >= kRegFreqLut && reg < kRegFreqLut + 4 * kLutEntries);
    unsigned at = (reg - kRegFreqLut) / 4;
    if (d == 2 && table("onePrime")) return (1u << 30) | (at ? (1u << 16) | 108u : 100u);
    if (d == 0) {
        if (table("dirtyTail") && at >= count) return UINT32_MAX;
        if (table("midTurbo") && at == 1) return (1u << 30) | (1u << 16) | 125u;
        if (table("gpll")) return 2u << 16; // valid nonzero 300 MHz row
        if (table("empty")) return 0;
        if (table("zeroXO") && at == 2) return 1u << 30;
        if (table("dirty") && at == 2) return UINT32_MAX;
        if (table("unsorted")) return (1u << 30) | (at == 0 ? 60u : at == 1 ? 110u : 80u);
        // Small-core rows bracketing the d0 framing floor: 960000, 1036800, 1152000 kHz.
        if (table("d0near")) return (1u << 30) | (at == 0 ? 50u : at == 1 ? 54u : 60u);
    }
    // Data beyond the first adjacent duplicate cannot raise or invalidate the peak.
    if (at > count + 1) return UINT32_MAX;
    // Increasing non-turbo levels followed by one turbo code and a terminator.
    return (1u << 30) | (at < count ? (at + 1) * 20 : ((1u << 16) | (count * 20 + 8)));
}
static void wr32(uintptr_t id, uint32_t reg, uint32_t value) {
    CHECK(locked && id >= 1 && id <= 4);
    if (reg == kRegIntrClr) { CHECK(value == kIntrClrLmh); ++clearCount; return; }
    CHECK(id == 4 ? reg == kRegL3Vote : reg >= kRegPerfState && reg < kRegPerfState + 4 * kDomainCpus[id-1]);
    vote[id-1] = value;
    ++writes[id-1];
}
static void initMemBcm() { gMemBcm.ready = gMemBcmEnabled; }
static void reclaimMemBcmInFlight() {}
static bool applyMemBcmTier(uint32_t tier) { CHECK(!locked); gMemBcm.tier = tier; return true; }
#include "governor.inc"

static void emit() {
    CHECK(!locked && gSnapshot.busyValid && gSnapshot.intervalNs == elapsedNs);
    printf("R %u %u %u %u %u %u", serial, gSnapshot.flags, mask, gL3.votedKHz, gMemBcm.tier, clearCount);
    for (unsigned d = 0; d < 3; ++d) {
        const auto &dom = gDomain[d];
        CHECK(dom.voted < 0 || vote[d] == unsigned(dom.voted));
        CHECK(!cap || (request[d] <= cap && dom.votedKHz <= cap));
        printf(" %u %u %u", request[d], dom.votedKHz, writes[d]);
    }
    printf(" %u %u %u %u\n", pct, candidate, applied, samples);
}
static void advance() {
    if (serial) emit();
    unsigned us, d1, d2, methods, frames;
    int n = scanf("%u%u%u%u%u%31s", &us, &d1, &d2, &methods, &frames, signal);
    if (n == EOF) exit(0);
    CHECK(n == 6 && us >= 100 && us < 5000000 && d1 <= 1000 && d2 <= 1000);
    ++serial;
    pct = samples = 0;
    applied = candidate = gPrimeFramePct;
    memset(request, 0, sizeof(request));
    uint64_t delta = uint64_t(us) * 96 / 5;
    ticks += delta;
    absolutetime_to_nanoseconds(delta, &elapsedNs);
    unsigned d0 = 200;
    if (sscanf(signal, "d0:%u", &d0) != 1) d0 = 200;
    CHECK(d0 <= 1000);
    for (unsigned c = 0; c < 8; c++) {
        unsigned busy = c == 7 ? d2 : c == 3 ? d1 : c < 3 ? d0 : (is("multi") ? d1 : 100);
        idle[c] += delta - (delta * busy + 999) / 1000;
    }
    if (is("idleReset")) idle[4] = 0;
    if (is("idleJump")) idle[4] += delta * 3;
    native_adreno_method_stats[is("manifest") ? 19 : 5][0] += methods;
    ++native_adreno_method_stats[7][0]; // other methods must not count as render activity
    native_hid_input_events[1] = 1; // attach alone is not proof of any user interaction
    native_hid_input_events[7] = is("failedHid");
    if (is("hid")) ++native_hid_input_events[6];
    if (is("key")) ++native_hid_input_events[4];
    if (is("pointer")) ++native_hid_input_events[5];
    if (is("bounce")) nuwa_cpufreq_display_power(false);
    const bool wantedOn = !is("off");
    if (gDisplayPowered != wantedOn) nuwa_cpufreq_display_power(wantedOn);
    armcpu_cpu_init_completed = !is("early");
    thermal = {};
    haveThermal = !is("missing");
    absolutetime_to_nanoseconds(ticks, &thermal.sample_ns);
    thermal.period_ms = is("oneShot") ? 0 : 200;
    thermal.sample_count = is("empty") ? 0 : serial;
    if (is("aged")) thermal.sample_ns -= 650000000ull;
    if (is("skew")) thermal.sample_ns += 10000000ull;
    if (is("stale")) thermal.sample_ns -= 3000000000ull;
    if (is("future")) thermal.sample_ns += 500000000ull;
    for (unsigned d = 0; d < 3; ++d) thermal.cpu_mc[d] = 45000;
    if (is("warm")) thermal.cpu_mc[2] = 68000;
    if (is("cool")) thermal.cpu_mc[2] = 55000;
    if (is("goldHot")) thermal.cpu_mc[1] = 71000;
    if (is("effHot")) thermal.cpu_mc[0] = 72000;
    if (is("hot")) thermal.cpu_mc[2] = 97000;
    if (is("sensor")) thermal.cpu_mc[1] = THERMAL_NONE;
    if (is("zeroCPU")) thermal.cpu_mc[0] = 0;
    thermal.pressure_level = is("trap") ? 3 : is("critical") ? 4 : 0;
    thermal.over_any = is("over");
    thermal.mem_mc = is("ddr") ? 84000 : is("noMem") ? THERMAL_NONE : 40000;
    thermal.gpu_mc = is("gpuHot") ? 80000 : is("noGPU") ? THERMAL_NONE : 45000;
    if (is("zeroMem")) thermal.mem_mc = 0;
    if (is("zeroGPU")) thermal.gpu_mc = 0;
    thermal.lmh_pending[0] = is("effUnknown") ? 2 : 0;
    thermal.lmh_pending[1] = is("goldPending") ? 1 : 0;
    thermal.lmh_pending[2] = is("pending") ? 1 : is("unknown") ? 2 : 0;
#if CURRENT
    swaps[7] = swaps[7] + 1;
    if (is("blank")) swaps[8] = swaps[8] + 1;
    swaps[9] = swaps[9] + 1;
    swaps[10] = swaps[10] + frames;
    sleeping = is("sleep"); panelOff = is("panel");
    level = is("noLevel") ? 0 : is("published") ? 1 : 2;
    sleepStats[0] = is("noSleep") ? 0 : 2;
    if (is("epoch")) sleepStats[6] = sleepStats[6] + 1;
    for (unsigned d = 0; d < 3; ++d) {
        lmh[d][2] = !is("unmapped");
        lmh[d][7] = thermal.lmh_pending[d];
    }
    swapPtr = is("weakSwap") ? nullptr : &swaps;
    sleepPtr = is("weakSleep") ? nullptr : &sleeping;
    panelPtr = is("weakPanel") ? nullptr : &panelOff;
    statsPtr = is("weakStats") ? nullptr : &sleepStats;
    levelPtr = is("weakLevel") ? nullptr : &level;
    lmhPtr = is("weakLmh") ? nullptr : &lmh;
#endif
}
int main(int argc, char **argv) {
#if CURRENT
    if (argc == 1) { pure(); return 0; }
#endif
    argc_ = argc;
    argv_ = argv;
    sheng_cpufreq_probe();
    cap = gCapKHz;
    CHECK((entry != nullptr) == (gMode >= 4));
    if (entry) entry(nullptr, 0);
    return 0;
}
