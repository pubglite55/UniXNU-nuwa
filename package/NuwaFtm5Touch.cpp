// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// STMicroelectronics FTM5 (st,fts / SALIXP) SPI4 touch driver for Xiaomi 13 Pro (nuwa, SM8550).
// Uses RPMh (ldob12 1.8V + ldom6 3.2V) and narrow TLMM Mode-0 bit-bang SPI on GPIO 44..47 / 24..25
// (matching hardware-verified B-track nuwa_input.c) and publishes to NativeHidInput via seqlock + sink.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>
#include "BootTime.h"
#include "NuwaFtm5Core.h"
#include "NuwaTapToWakeCore.h"
#include "AppsSmmuLock.h"

extern "C" {
volatile uint32_t native_touch_stage_req, native_touch_stage_done, native_touch_step, native_touch_frames,
    native_touch_valid, native_touch_contacts, native_touch_hid_reports;
volatile int native_touch_error;
volatile int native_touch_last_x = -1, native_touch_last_y = -1;
volatile uint32_t native_touch_seq, native_touch_count;
volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
volatile int32_t native_touch_strokes[16][7];
volatile uint32_t native_touch_stroke_count;
volatile int32_t native_touch_extent[4] = {0x7fffffff, -1, 0x7fffffff, -1};
volatile uint32_t native_touch_cost[9];
volatile uint32_t native_touch_irq_stats[4];
// Tap-to-wake diagnostics: [0] boot-arg enabled, [1] wake pulses, [2] suppressed sleep reports,
// [3] last wake panel coordinate (x << 16 | y).
volatile uint32_t native_touch_ttw[4];
}

// Wake hooks called on a completed tap-to-wake gesture (weak so host builds still resolve).
extern "C" void nuwa_cpufreq_display_power(bool on) __attribute__((weak_import));
extern "C" void nuwa_gpu_display_power(bool on) __attribute__((weak_import));
extern "C" void nuwa_thermal_display_power(bool on) __attribute__((weak_import));
extern "C" void nuwa_backlight_prewake(void) __attribute__((weak_import));
extern "C" void nuwa_cpufreq_wake(void) __attribute__((weak_import));
extern "C" void nuwa_gpu_dcvs_wake(void) __attribute__((weak_import));
extern "C" bool sheng_buttons_press(uint32_t mask, uint32_t ms) __attribute__((weak_import));

static void nuwaTtwOnDisplayPower();

static void (*volatile gTouchSink)(void *);
static void *volatile gTouchSinkContext;
static volatile uint32_t gTouchDisplayAsleep = 0;
static volatile uint32_t gTouchWakeKick = 0;

#define NUWA_TOUCH_CONST __attribute__((section("__DATA_CONST,__const")))
static const char kTouchRecoverLog[] NUWA_TOUCH_CONST = "NuwaFtm5Touch: recover tier=%u id=%02x:%02x ok=%u\n";

extern "C" void native_touch_set_sink(void (*sink)(void *), void *context) {
    gTouchSinkContext = context;
    __atomic_store_n(&gTouchSink, sink, __ATOMIC_RELEASE);
}

extern "C" void nuwa_touch_on_display_sleep(void) {
    __atomic_store_n(&gTouchDisplayAsleep, 1u, __ATOMIC_SEQ_CST);
    nuwaTtwOnDisplayPower();
}

extern "C" void nuwa_touch_on_display_wake(void) {
    __atomic_store_n(&gTouchDisplayAsleep, 0u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&gTouchWakeKick, 1u, __ATOMIC_RELEASE);
    nuwaTtwOnDisplayPower();
}

namespace {

constexpr uint64_t kCmdDbPa = 0x81c60000ULL;
constexpr uint64_t kCmdDbSize = 0x20000ULL;
constexpr uint32_t kCmdDbMagic = 0x0c0330dbu;
constexpr uint32_t kCmdDbHdr = 144u;
constexpr uint32_t kCmdDbEnt = 24u;

constexpr uint64_t kRscDrv2Pa = 0x17a20000ULL;
constexpr uint64_t kRscSize = 0x10000ULL;
constexpr uint32_t kRscTcsOff = 0x0d00u;
constexpr uint32_t kRscTcsStride = 672u;

// Narrow TLMM mappings covering ONLY GPIO 24..25 and GPIO 44..47 (never touches hypervisor-reserved 32..39).
constexpr uint64_t kTlmmPa = 0x0f100000ULL;
constexpr uint32_t kGpioStride = 0x1000u;
constexpr unsigned kPinRst = 24u;
constexpr unsigned kPinIrq = 25u;
constexpr unsigned kPinMiso = 44u;
constexpr unsigned kPinMosi = 45u;
constexpr unsigned kPinSck = 46u;
constexpr unsigned kPinCs = 47u;

// Tap-to-wake (boot argument tap-to-wake=1, default off): a completed stationary single-finger
// tap on the sleeping panel emits a synthetic Consumer Power pulse on the HID input device
// (report 2 bit 1, same report the physical power key uses) plus the display-power wake hooks.
constexpr uint32_t kTapWakePowerMask = 1u << 1;
constexpr uint32_t kTapWakePulseMs = 25u;

nuwa_ttw_state_t gTtw;
IOSimpleLock *gTtwLock = nullptr;  // Published once by the touch thread; never allocated in a display callback.

uint64_t ttwNowNs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

struct MmioRegion {
    IOMemoryMap *map = nullptr;
    uintptr_t va = 0;
};

bool mapRegion(uint64_t phys, uint64_t length, MmioRegion &r) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, length);
    r.map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    r.va = r.map ? static_cast<uintptr_t>(r.map->getVirtualAddress()) : 0;
    return r.va != 0;
}

void unmapRegion(MmioRegion &r) {
    if (r.map) {
        r.map->release();
        r.map = nullptr;
    }
    r.va = 0;
}

inline uint32_t rd32(uintptr_t base, uint32_t off) {
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(base + off);
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
}

inline void wr32(uintptr_t base, uint32_t off, uint32_t val) {
    __asm__ volatile("dmb oshst" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(base + off) = val;
    __asm__ volatile("dsb osh" ::: "memory");
}

void spinUs(unsigned us) {
    uint64_t freq = 0, start = 0, now = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(start));
    const uint64_t ticks = ((freq ? freq : 19200000ULL) * us) / 1000000ULL + 1ULL;
    do {
        __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));
    } while (now - start < ticks);
}

uint16_t cmdDbU16(uintptr_t db, uint32_t off) {
    const uint32_t v = rd32(db, off & ~3u);
    return static_cast<uint16_t>(v >> (8u * (off & 3u)));
}

bool cmdDbLookup(uintptr_t db, const char *name, uint32_t *addrOut) {
    uint32_t key[2] = {0, 0};
    for (unsigned i = 0; i < 8u && name[i]; ++i) {
        key[i / 4u] |= static_cast<uint32_t>(static_cast<uint8_t>(name[i])) << (8u * (i % 4u));
    }
    for (unsigned s = 0; s < 8u; ++s) {
        const uint32_t h = 8u + 16u * s;
        const uint16_t slave = cmdDbU16(db, h);
        if (!slave) break;
        const uint32_t heads = kCmdDbHdr + cmdDbU16(db, h + 2u);
        const uint16_t count = cmdDbU16(db, h + 6u);
        if (heads > kCmdDbSize || static_cast<uint32_t>(count) * kCmdDbEnt > kCmdDbSize - heads) return false;
        for (unsigned e = 0; e < count; ++e) {
            const uint32_t ent = heads + e * kCmdDbEnt;
            if (rd32(db, ent) == key[0] && rd32(db, ent + 4u) == key[1]) {
                const uint32_t addr = rd32(db, ent + 16u);
                if ((addr >> 16) != 4u || (addr & 0xfu) != 0u) return false;
                *addrOut = addr;
                return true;
            }
        }
    }
    return false;
}

bool rpmhSend1(uintptr_t tcsBase, uint32_t addr, uint32_t val) {
    if (!sm8550_apps_smmu_lock || !sm8550_apps_smmu_unlock) return false;
    AppsSmmuLock smmuLock;
    if (!smmuLock.ready()) return false;
    constexpr uint32_t b = kRscTcsStride * NUWA_FTM5_RPMH_TCS;
    constexpr uint32_t bit = 1u << NUWA_FTM5_RPMH_TCS;
    // Check ownership under the same guard as the IRQ mask and programming. Never fall back to TCS 0.
    if (!nuwa_ftm5_tcs_idle(rd32(tcsBase, b + 0x28u), rd32(tcsBase, b + 0x24u), rd32(tcsBase, b + 0x2cu))) return false;
    wr32(tcsBase, 0x00u, nuwa_ftm5_irq_enable(rd32(tcsBase, 0x00u)));
    wr32(tcsBase, b + 0x24u, 0);
    wr32(tcsBase, 0x08u, bit);
    wr32(tcsBase, b + 0x34u, 0x10108u);
    wr32(tcsBase, b + 0x38u, addr);
    wr32(tcsBase, b + 0x3cu, val);
    wr32(tcsBase, b + 0x20u, 1u);
    wr32(tcsBase, b + 0x2cu, 1u);
    wr32(tcsBase, b + 0x24u, 1u << 16);
    wr32(tcsBase, b + 0x24u, (1u << 16) | (1u << 24));
    IOSleep(3);
    wr32(tcsBase, 0x08u, bit);
    wr32(tcsBase, b + 0x24u, 0);
    wr32(tcsBase, b + 0x2cu, 0);
    wr32(tcsBase, b + 0x20u, 0);
    return true;
}

bool rpmhEnableRails() {
    MmioRegion db, rsc;
    if (!mapRegion(kCmdDbPa, kCmdDbSize, db) || !mapRegion(kRscDrv2Pa, kRscSize, rsc)) {
        unmapRegion(rsc);
        unmapRegion(db);
        IOLog("NuwaFtm5Touch: RPMh/cmd-db map failed\n");
        return false;
    }
    bool ok = false;
    const uint32_t magic = rd32(db.va, 4u);
    uint32_t ldob12 = 0, ldom6 = 0;
    const uint32_t drvId = rd32(rsc.va, 0u);
    if (magic == kCmdDbMagic && cmdDbLookup(db.va, "ldob12", &ldob12) && cmdDbLookup(db.va, "ldom6", &ldom6) &&
        ((drvId >> 16) & 0xffu) >= 3u && drvId != 0xffffffffu) {
        const uintptr_t tcsBase = rsc.va + kRscTcsOff;
        auto enableRail = [tcsBase](uint32_t ldo, uint32_t mv) {
            return rpmhSend1(tcsBase, ldo + 8u, 7u) && rpmhSend1(tcsBase, ldo, mv) && rpmhSend1(tcsBase, ldo + 4u, 1u);
        };
        // Enable VDD (ldob12 1.8V) then AVDD (ldom6 3.2V).
        if (enableRail(ldob12, 1800u)) {
            IOSleep(2);
            ok = enableRail(ldom6, 3200u);
            if (ok) IOSleep(15);
        }
    } else {
        IOLog("NuwaFtm5Touch: RPMh init skipped magic=%x drv=%x\n", magic, drvId);
    }
    unmapRegion(rsc);
    unmapRegion(db);
    return ok;
}

struct TouchPins {
    MmioRegion touch; // GPIO 24..25
    MmioRegion spi;   // GPIO 44..47

    uint32_t ctlOff(unsigned pin) const {
        if (pin >= kPinMiso) return (pin - kPinMiso) * kGpioStride;
        return (pin - kPinRst) * kGpioStride;
    }
    uintptr_t win(unsigned pin) const { return (pin >= kPinMiso) ? spi.va : touch.va; }

    void cfg(unsigned pin, unsigned pull, unsigned drive, bool out, bool high) const {
        const uintptr_t base = win(pin);
        const uint32_t ctl = ctlOff(pin);
        if (out) {
            const uint32_t io = rd32(base, ctl + 4u);
            wr32(base, ctl + 4u, (io & ~2u) | (high ? 2u : 0u));
        }
        wr32(base, ctl, (pull & 3u) | ((drive & 7u) << 6) | (out ? 0x200u : 0u));
    }

    inline void set(unsigned pin, bool high) const {
        *reinterpret_cast<volatile uint32_t *>(win(pin) + ctlOff(pin) + 4u) = high ? 2u : 0u;
        __asm__ volatile("dsb osh" ::: "memory");
    }

    inline unsigned get(unsigned pin) const {
        const uint32_t v = *reinterpret_cast<volatile uint32_t *>(win(pin) + ctlOff(pin) + 4u);
        __asm__ volatile("dmb oshld" ::: "memory");
        return v & 1u;
    }

    uint8_t spiByte(uint8_t tx) const {
        uint8_t rx = 0;
        for (int bit = 7; bit >= 0; --bit) {
            set(kPinMosi, ((tx >> bit) & 1u) != 0u);
            spinUs(1);
            set(kPinSck, true);
            spinUs(1);
            rx = static_cast<uint8_t>((rx << 1) | get(kPinMiso));
            set(kPinSck, false);
        }
        return rx;
    }

    void spiWrite(const uint8_t *tx, unsigned nt) const {
        set(kPinSck, false);
        set(kPinCs, false);
        spinUs(2);
        for (unsigned i = 0; i < nt; ++i) (void)spiByte(tx[i]);
        spinUs(10);
        set(kPinCs, true);
        set(kPinMosi, false);
        spinUs(10);
    }

    void spiWriteRead(const uint8_t *tx, unsigned nt, uint8_t *rx, unsigned nr, bool hasDummy, uint8_t *dummyOut) const {
        set(kPinSck, false);
        set(kPinCs, false);
        spinUs(2);
        for (unsigned i = 0; i < nt; ++i) (void)spiByte(tx[i]);
        uint8_t dummy = 0;
        if (hasDummy) dummy = spiByte(0x00u);
        if (dummyOut) *dummyOut = dummy;
        for (unsigned i = 0; i < nr; ++i) rx[i] = spiByte(0x00u);
        spinUs(10);
        set(kPinCs, true);
        set(kPinMosi, false);
        spinUs(10);
    }
};

void hwregWrite(const TouchPins &pins, uint32_t addr, uint8_t val) {
    const uint8_t cmd[6] = {
        0xfau, static_cast<uint8_t>(addr >> 24), static_cast<uint8_t>(addr >> 16),
        static_cast<uint8_t>(addr >> 8), static_cast<uint8_t>(addr), val,
    };
    pins.spiWrite(cmd, sizeof(cmd));
}

void hwregRead(const TouchPins &pins, uint32_t addr, uint8_t *rx, unsigned nr, uint8_t *dummyOut) {
    const uint8_t cmd[5] = {
        0xfbu, static_cast<uint8_t>(addr >> 24), static_cast<uint8_t>(addr >> 16),
        static_cast<uint8_t>(addr >> 8), static_cast<uint8_t>(addr),
    };
    pins.spiWriteRead(cmd, sizeof(cmd), rx, nr, true, dummyOut);
}

void spi4ModeSet(const TouchPins &pins) {
    hwregWrite(pins, 0x20000032u, 0x10u);
    hwregWrite(pins, 0x20000034u, 0x02u);
    hwregWrite(pins, 0x2000003eu, 0x07u);
    hwregWrite(pins, 0x2000003du, 0x30u);
    hwregWrite(pins, 0x2000002du, 0x02u);
}

void ftsDrain(const TouchPins &pins, unsigned maxEvents) {
    const uint8_t cmd[1] = {0x87u};
    uint8_t evt[8];
    for (unsigned i = 0; i < maxEvents; ++i) {
        pins.spiWriteRead(cmd, 1, evt, 8, true, nullptr);
        if (evt[0] == 0x00u || evt[0] == 0xffu) break;
    }
}

void ftsStartSensing(const TouchPins &pins, bool thpOff) {
    const uint8_t scanOff[3] = {0xa0u, 0x00u, 0x00u};
    const uint8_t cmdThpOff[3] = {0xc0u, 0x21u, 0x01u};
    const uint8_t scanOn[3] = {0xa0u, 0x00u, 0x01u};
    pins.spiWrite(scanOff, sizeof(scanOff));
    IOSleep(20);
    if (thpOff) {
        pins.spiWrite(cmdThpOff, sizeof(cmdThpOff));
        IOSleep(10);
    }
    hwregWrite(pins, 0x20000029u, 0x02u);
    IOSleep(10);
    pins.spiWrite(scanOn, sizeof(scanOn));
    IOSleep(20);
}

void ftsHardwareReset(const TouchPins &pins) {
    pins.set(kPinRst, false);
    IOSleep(10);
    pins.set(kPinRst, true);
    IOSleep(50);
    const uint8_t fifoCmd[1] = {0x87u};
    uint8_t evt[8] = {};
    for (unsigned i = 0; i < 30u; ++i) {
        pins.spiWriteRead(fifoCmd, 1, evt, 8, true, nullptr);
        if (evt[0] == 0x03u) break;
        IOSleep(10);
    }
}

bool ftsRecoverController(const TouchPins &pins, bool useRpmh, bool thpOff, bool forceRearm, uint32_t *tierOut) {
    uint8_t id[2] = {}, dummy = 0;
    hwregRead(pins, 0x20000000u, id, 2, &dummy);
    uint32_t tier = NUWA_FTM5_TIER_REARM;
    if (!nuwa_ftm5_chip_id_ok(id[0])) {
        tier = NUWA_FTM5_TIER_SPI4;
        spi4ModeSet(pins);
        IOSleep(15);
        hwregRead(pins, 0x20000000u, id, 2, &dummy);
    }
    if (!nuwa_ftm5_chip_id_ok(id[0])) {
        tier = NUWA_FTM5_TIER_RESET;
        ftsHardwareReset(pins);
        spi4ModeSet(pins);
        IOSleep(15);
        hwregRead(pins, 0x20000000u, id, 2, &dummy);
    }
    if (!nuwa_ftm5_chip_id_ok(id[0]) && useRpmh) {
        tier = NUWA_FTM5_TIER_RPMH_RESET;
        (void)rpmhEnableRails();
        ftsHardwareReset(pins);
        spi4ModeSet(pins);
        IOSleep(15);
        hwregRead(pins, 0x20000000u, id, 2, &dummy);
    }
    const bool ok = nuwa_ftm5_chip_id_ok(id[0]);
    if (tierOut) *tierOut = ok ? tier : static_cast<uint32_t>(NUWA_FTM5_TIER_FAILED);
    if (ok && (forceRearm || tier != NUWA_FTM5_TIER_REARM)) {
        ftsDrain(pins, 32u);
        ftsStartSensing(pins, thpOff);
        ftsDrain(pins, 16u);
    }
    if (tier != NUWA_FTM5_TIER_REARM || !ok) {
        IOLog(kTouchRecoverLog, ok ? tier : static_cast<uint32_t>(NUWA_FTM5_TIER_FAILED), id[0], id[1], ok ? 1u : 0u);
    }
    return ok;
}

struct Stroke {
    int id, x0, y0, x1, y1, frames;
    uint32_t t0Ms;
};
Stroke gStrokes[NUWA_FTM5_MAX_SLOTS];
unsigned gStrokeCount;

void trackStrokes(unsigned count, const int *ids, const int *xs, const int *ys) {
    const uint32_t now = static_cast<uint32_t>(boot_mach_ms(mach_absolute_time()));
    for (unsigned i = 0; i < count; ++i) {
        if (xs[i] < native_touch_extent[0]) native_touch_extent[0] = xs[i];
        if (xs[i] > native_touch_extent[1]) native_touch_extent[1] = xs[i];
        if (ys[i] < native_touch_extent[2]) native_touch_extent[2] = ys[i];
        if (ys[i] > native_touch_extent[3]) native_touch_extent[3] = ys[i];
        unsigned k = 0;
        while (k < gStrokeCount && gStrokes[k].id != ids[i]) ++k;
        if (k == gStrokeCount) {
            if (gStrokeCount == NUWA_FTM5_MAX_SLOTS) continue;
            gStrokes[gStrokeCount++] = {ids[i], xs[i], ys[i], xs[i], ys[i], 0, now};
        }
        gStrokes[k].x1 = xs[i];
        gStrokes[k].y1 = ys[i];
        ++gStrokes[k].frames;
    }
    for (unsigned k = 0; k < gStrokeCount;) {
        bool live = false;
        for (unsigned i = 0; i < count && !live; ++i) live = (ids[i] == gStrokes[k].id);
        if (live) {
            ++k;
            continue;
        }
        volatile int32_t *r = native_touch_strokes[native_touch_stroke_count & 15u];
        r[0] = static_cast<int32_t>(gStrokes[k].t0Ms);
        r[1] = static_cast<int32_t>(now - gStrokes[k].t0Ms);
        r[2] = gStrokes[k].x0;
        r[3] = gStrokes[k].y0;
        r[4] = gStrokes[k].x1;
        r[5] = gStrokes[k].y1;
        r[6] = gStrokes[k].frames;
        native_touch_stroke_count = native_touch_stroke_count + 1u;
        gStrokes[k] = gStrokes[--gStrokeCount];
    }
}

static struct {
    uint32_t keepalives;
    uint64_t lastPublishAbs, keepaliveIntervalAbs;
    uint8_t ditherPhase;
} gKeepalive;

void publishContacts(unsigned count, const int *ids, const int *xs, const int *ys, bool dither = false) {
    trackStrokes(count, ids, xs, ys);
    native_touch_contacts = count;
    if (count > 0u) {
        native_touch_last_x = xs[0];
        native_touch_last_y = ys[0];
    }
    native_touch_seq = native_touch_seq + 1u;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_count = count;
    for (unsigned i = 0; i < count && i < 12u; ++i) {
        int x = xs[i];
        if (x >= NUWA_FTM5_HID_MAX_X) x = NUWA_FTM5_HID_MAX_X - 1;
        if (dither) x = (x + 1 < NUWA_FTM5_HID_MAX_X) ? (x + 1) : (x - 1);
        native_touch_ids[i] = ids[i];
        native_touch_xs[i] = x;
        native_touch_ys[i] = ys[i];
    }
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = native_touch_seq + 1u;
    gKeepalive.lastPublishAbs = mach_absolute_time();
    if (void (*sink)(void *) = __atomic_load_n(&gTouchSink, __ATOMIC_ACQUIRE)) {
        sink(gTouchSinkContext);
    }
}

// Toggle X by 1 HID unit (~0.035 px, zero cumulative drift) at ~60 Hz while contacts stay held stationary
// so IOHIDElementPrivate / AppleUserHIDEventDriver keep dispatching continuous reports to SpringBoard.
void maybeKeepalive(const nuwa_ftm5_state &st) {
    if (!native_touch_contacts || !gKeepalive.keepaliveIntervalAbs) return;
    if (mach_absolute_time() - gKeepalive.lastPublishAbs < gKeepalive.keepaliveIntervalAbs) return;
    int ids[NUWA_FTM5_MAX_SLOTS], xs[NUWA_FTM5_MAX_SLOTS], ys[NUWA_FTM5_MAX_SLOTS];
    const unsigned n = nuwa_ftm5_pack(&st, ids, xs, ys, NUWA_FTM5_MAX_SLOTS);
    if (!n) return;
    gKeepalive.ditherPhase ^= 1u;
    ++gKeepalive.keepalives;
    publishContacts(n, ids, xs, ys, gKeepalive.ditherPhase != 0u);
}

// Publish one tap-to-wake state change. A sleep poll can return several FIFO events (down and up
// in the same batch); feed each contact transition separately so a short tap is not coalesced away.
nuwa_ttw_action_t updateSleepTouch(IOSimpleLock *ttwLock, int *ids, int *xs, int *ys,
                      unsigned &ttwContacts, int &ttwLastX, int &ttwLastY, nuwa_ftm5_state &st) {
    const unsigned packed = nuwa_ftm5_pack(&st, ids, xs, ys, NUWA_FTM5_MAX_SLOTS);
    int rx = ttwLastX, ry = ttwLastY;
    if (packed) {
        int rawX[NUWA_FTM5_MAX_SLOTS] = {}, rawY[NUWA_FTM5_MAX_SLOTS] = {};
        (void)nuwa_ftm5_pack_raw(&st, rawX, rawY, NUWA_FTM5_MAX_SLOTS);
        rx = rawX[0];
        ry = rawY[0];
        ttwLastX = rx;
        ttwLastY = ry;
    }
    const IOInterruptState irqState = IOSimpleLockLockDisableInterrupt(ttwLock);
    const nuwa_ttw_action_t ttwAct = nuwa_ttw_on_touch_xy(&gTtw, ttwContacts, packed, rx, ry, ttwNowNs());
    const uint32_t wakeCount = gTtw.wake_pulses;
    native_touch_ttw[2] = gTtw.suppressed_reports;
    IOSimpleLockUnlockEnableInterrupt(ttwLock, irqState);
    ttwContacts = packed;
    if (ttwAct == NUWA_TTW_WAKE) {
        native_touch_ttw[1] = native_touch_ttw[1] + 1u;
        native_touch_ttw[3] = (static_cast<uint32_t>(rx) << 16) | (static_cast<uint32_t>(ry) & 0xffffu);
        IOLog("NuwaFtm5Touch: tap-to-wake #%u at panel=(%d,%d)\n", wakeCount, rx, ry);
        if (&nuwa_backlight_prewake) nuwa_backlight_prewake();
        if (&nuwa_cpufreq_display_power) nuwa_cpufreq_display_power(true);
        if (&nuwa_gpu_display_power) nuwa_gpu_display_power(true);
        if (&nuwa_thermal_display_power) nuwa_thermal_display_power(true);
        if (&nuwa_cpufreq_wake) nuwa_cpufreq_wake();
        if (&nuwa_gpu_dcvs_wake) nuwa_gpu_dcvs_wake();
    }
    return ttwAct;
}

void touchThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nuwa_touch");
    unsigned delayMs = 2000u, useRpmh = 1u, superRes = 1u, thpOff = 1u, flipX = 0u, flipY = 0u;
    unsigned ttwMode = 2u;      // tap-to-wake=0 off, 1 single tap, 2 double tap (default)
    (void)PE_parse_boot_argn("touch-delay-ms", &delayMs, sizeof(delayMs));
    (void)PE_parse_boot_argn("touch-rpmh", &useRpmh, sizeof(useRpmh));
    (void)PE_parse_boot_argn("touch-super", &superRes, sizeof(superRes));
    (void)PE_parse_boot_argn("touch-thp-off", &thpOff, sizeof(thpOff));
    (void)PE_parse_boot_argn("touch-flip-x", &flipX, sizeof(flipX));
    (void)PE_parse_boot_argn("touch-flip-y", &flipY, sizeof(flipY));
    (void)PE_parse_boot_argn("tap-to-wake", &ttwMode, sizeof(ttwMode));
    if (ttwMode > 2u) ttwMode = 2u;
    if (delayMs) IOSleep(delayMs);

    TouchPins pins;
    native_touch_step = 1u;
    if (!mapRegion(kTlmmPa + kPinRst * kGpioStride, 2u * kGpioStride, pins.touch) ||
        !mapRegion(kTlmmPa + kPinMiso * kGpioStride, 4u * kGpioStride, pins.spi)) {
        unmapRegion(pins.spi);
        unmapRegion(pins.touch);
        native_touch_error = -12;
        return;
    }

    native_touch_step = 2u;
    pins.cfg(kPinCs, 0u, 2u, true, true);
    pins.cfg(kPinSck, 0u, 2u, true, false);
    pins.cfg(kPinMosi, 0u, 2u, true, false);
    pins.cfg(kPinMiso, 0u, 2u, false, false);
    pins.cfg(kPinIrq, 3u, 3u, false, false);
    pins.cfg(kPinRst, 3u, 3u, true, false);
    if (useRpmh) (void)rpmhEnableRails();
    native_touch_stage_done = 1u;

    pins.set(kPinRst, false);
    IOSleep(10);
    pins.set(kPinRst, true);
    IOSleep(50);

    const uint8_t fifoCmd[1] = {0x87u};
    uint8_t dummy = 0, evt[8] = {};
    for (unsigned i = 0; i < 40u; ++i) {
        pins.spiWriteRead(fifoCmd, 1, evt, 8, true, &dummy);
        if (evt[0] == 0x03u) break;
        IOSleep(10);
    }
    native_touch_stage_done = 2u;

    native_touch_step = 3u;
    uint8_t id[2] = {}, fw[2] = {}, d1 = 0, d2 = 0;
    hwregRead(pins, 0x20000000u, id, 2, &d1);
    hwregRead(pins, 0x20000004u, fw, 2, &d2);
    if (id[0] != 0x36u) {
        spi4ModeSet(pins);
        IOSleep(15);
        hwregRead(pins, 0x20000000u, id, 2, &d1);
        hwregRead(pins, 0x20000004u, fw, 2, &d2);
    }
    if (id[0] != 0x36u) {
        IOLog("NuwaFtm5Touch: ST FTS not detected id=%02x:%02x\n", id[0], id[1]);
        native_touch_error = -19;
        return;
    }
    native_touch_stage_done = 3u;

    native_touch_step = 4u;
    const uint8_t loadSys[3] = {0xa4u, 0x06u, 0x01u};
    const uint8_t fbCmd[3] = {0xa7u, 0x00u, 0x00u};
    uint8_t sys[96] = {};
    pins.spiWrite(loadSys, sizeof(loadSys));
    IOSleep(20);
    pins.spiWriteRead(fbCmd, sizeof(fbCmd), sys, sizeof(sys), true, nullptr);
    const uint16_t sysFw = static_cast<uint16_t>(sys[16]) | (static_cast<uint16_t>(sys[17]) << 8);
    const uint16_t sysCfg = static_cast<uint16_t>(sys[20]) | (static_cast<uint16_t>(sys[21]) << 8);
    ftsDrain(pins, 32u);
    ftsStartSensing(pins, thpOff != 0u);
    ftsDrain(pins, 16u);
    IOLog("NuwaFtm5Touch: active id=%02x:%02x hwfw=%02x:%02x fw=%04x cfg=%04x super=%u thp-off=%u flip=%u/%u\n",
          id[0], id[1], fw[0], fw[1], sysFw, sysCfg, superRes, thpOff, flipX, flipY);
    native_touch_stage_done = 4u;
    native_touch_step = 5u;

    nuwa_ftm5_state st;
    nuwa_ftm5_init(&st, static_cast<int>(superRes), static_cast<int>(flipX), static_cast<int>(flipY));
    IOSimpleLock *const ttwLock = ttwMode ? IOSimpleLockAlloc() : nullptr;
    if (ttwLock) {
        nuwa_ttw_init(&gTtw, static_cast<uint8_t>(ttwMode));
        // Pair publication with the display callbacks' store/load so neither side can miss an early sleep.
        __atomic_store_n(&gTtwLock, ttwLock, __ATOMIC_SEQ_CST);
        nuwaTtwOnDisplayPower();
        native_touch_ttw[0] = ttwMode;
    }
    nuwa_ftm5_watchdog wd = {};
    nanoseconds_to_absolutetime(16000000ULL, &gKeepalive.keepaliveIntervalAbs);
    uint8_t fifo[NUWA_FTM5_MAX_EVENTS * 8];
    int ids[NUWA_FTM5_MAX_SLOTS], xs[NUWA_FTM5_MAX_SLOTS], ys[NUWA_FTM5_MAX_SLOTS];
    unsigned idleTicks = 0, enterLogs = 0, miscLogs = 0;
    unsigned ttwContacts = 0, sleepIdleTicks = 0;
    int ttwLastX = 0, ttwLastY = 0;
    bool wasAsleep = false;

    for (;;) {
        if (__atomic_exchange_n(&gTouchWakeKick, 0u, __ATOMIC_ACQ_REL) != 0u) {
            native_touch_irq_stats[0] = native_touch_irq_stats[0] + 1u;
            if (nuwa_ftm5_clear_contacts(&st)) publishContacts(0u, ids, xs, ys);
            uint32_t tier = NUWA_FTM5_TIER_FAILED;
            if (ftsRecoverController(pins, useRpmh != 0u, thpOff != 0u, true, &tier)) {
                native_touch_irq_stats[1] = native_touch_irq_stats[1] + 1u;
            }
            native_touch_irq_stats[2] = tier;
            nuwa_ftm5_watchdog_reset(&wd, NUWA_FTM5_RECOVER_COOLDOWN);
            idleTicks = 0;
            wasAsleep = false;
            ttwContacts = 0u;
            sleepIdleTicks = 0u;
        }
        if (__atomic_load_n(&gTouchDisplayAsleep, __ATOMIC_ACQUIRE) != 0u) {
            if (!wasAsleep) {
                wasAsleep = true;
                nuwa_ftm5_watchdog_reset(&wd, 0u);
                sleepIdleTicks = 0u;
                if (!ttwLock) {
                    if (nuwa_ftm5_clear_contacts(&st)) publishContacts(0u, ids, xs, ys);
                    ttwContacts = 0u;
                } else {
                    // Release any held contact from HID once on sleep entry, but retain st.active_mask
                    // so the state machine observes the eventual finger lift and arms tap-to-wake.
                    ttwContacts = nuwa_ftm5_pack(&st, ids, xs, ys, NUWA_FTM5_MAX_SLOTS);
                    if (ttwContacts != 0u) publishContacts(0u, ids, xs, ys);
                    const IOInterruptState syncIrq = IOSimpleLockLockDisableInterrupt(ttwLock);
                    nuwa_ttw_sync_contacts_at_sleep(&gTtw, ttwContacts);
                    IOSimpleLockUnlockEnableInterrupt(ttwLock, syncIrq);
                }
            }
            if (!ttwLock) {
                IOSleep(20u);
                continue;
            }
            // Tap-to-wake: the FTM5 rails stay voted (rpmhEnableRails) after the panel enters DSI
            // sleep, so keep reading the FIFO on IRQ (or a slow poll) while suppressing every HID
            // publish; only a completed stationary single-finger tap emits a wake pulse.
            const bool sleepIrqLow = (pins.get(kPinIrq) == 0u);
            if (!sleepIrqLow && (++sleepIdleTicks % 8u) != 0u) {
                IOSleep(4u);
                continue;
            }
            pins.spiWriteRead(fifoCmd, 1, fifo, 8, true, nullptr);
            if (fifo[0] == 0x00u || fifo[0] == 0xffu) {
                IOSleep(4u);
                continue;
            }
            unsigned rem = fifo[7] & 0x1fu;
            if (rem > NUWA_FTM5_MAX_EVENTS - 1u) rem = NUWA_FTM5_MAX_EVENTS - 1u;
            if (rem > 0u) pins.spiWriteRead(fifoCmd, 1, &fifo[8], rem * 8u, true, nullptr);
            int needReset = 0;
            bool wakePulsePending = false;
            for (unsigned i = 0; i < rem + 1u; ++i) {
                const uint8_t *e = &fifo[i * 8u];
                if (e[0] == 0x00u || e[0] == 0xffu) break;
                native_touch_frames = native_touch_frames + 1u;
                if (nuwa_ftm5_process_event(&st, e, &needReset) &&
                    updateSleepTouch(ttwLock, ids, xs, ys, ttwContacts, ttwLastX, ttwLastY, st) == NUWA_TTW_WAKE)
                    wakePulsePending = true;
            }
            if (needReset) {
                IOLog("NuwaFtm5Touch: controller reset while asleep, re-arming\n");
                ftsStartSensing(pins, thpOff != 0u);
                const IOInterruptState rstIrq = IOSimpleLockLockDisableInterrupt(ttwLock);
                nuwa_ttw_on_controller_reset(&gTtw);
                IOSimpleLockUnlockEnableInterrupt(ttwLock, rstIrq);
            }
            // Inject the wake key only after the whole FIFO batch is consumed, so its 25 ms
            // synchronous hold cannot make the still-sleeping loop miss a later tap or reset.
            if (wakePulsePending && &sheng_buttons_press)
                (void)sheng_buttons_press(kTapWakePowerMask, kTapWakePulseMs);
            IOSleep(4u);
            continue;
        }
        if (wasAsleep) {
            wasAsleep = false;
            (void)nuwa_ftm5_clear_contacts(&st);
            ttwContacts = 0u;
            sleepIdleTicks = 0u;
        }
        const bool irqLow = (pins.get(kPinIrq) == 0u);
        bool gotEvent = false;
        bool irqLowEmpty = false;
        if (irqLow || st.active_mask != 0u || (++idleTicks % 12u) == 0u) {
            native_touch_cost[0] = native_touch_cost[0] + 1u;
            native_touch_cost[1] = native_touch_cost[1] + 1u;
            const uint64_t readAt = mach_absolute_time();
            pins.spiWriteRead(fifoCmd, 1, fifo, 8, true, nullptr);
            if (fifo[0] != 0x00u && fifo[0] != 0xffu) {
                gotEvent = true;
                unsigned rem = fifo[7] & 0x1fu;
                if (rem > NUWA_FTM5_MAX_EVENTS - 1u) rem = NUWA_FTM5_MAX_EVENTS - 1u;
                if (rem > 0u) pins.spiWriteRead(fifoCmd, 1, &fifo[8], rem * 8u, true, nullptr);
                native_touch_cost[4] = native_touch_cost[4] + 1u;
                native_touch_cost[7] = native_touch_cost[7] + static_cast<uint32_t>(boot_mach_us(mach_absolute_time() - readAt));
                const uint64_t procAt = mach_absolute_time();
                int dirty = 0, needReset = 0;
                for (unsigned i = 0; i < rem + 1u; ++i) {
                    const uint8_t *e = &fifo[i * 8u];
                    if (e[0] == 0x00u || e[0] == 0xffu) break;
                    native_touch_frames = native_touch_frames + 1u;
                    const uint8_t hi = static_cast<uint8_t>(e[0] & 0xf0u);
                    if (hi != 0x10u && hi != 0x20u && hi != 0x30u && e[0] != 0x03u && miscLogs < 16u) {
                        ++miscLogs;
                        IOLog("NuwaFtm5Touch: evt#%u [%02x %02x %02x %02x %02x %02x %02x %02x]\n",
                              miscLogs, e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]);
                    }
                    if (hi == 0x10u && enterLogs < 16u) {
                        ++enterLogs;
                        IOLog("NuwaFtm5Touch: enter#%u [%02x %02x %02x %02x %02x %02x %02x %02x]\n",
                              enterLogs, e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7]);
                    }
                    if (nuwa_ftm5_process_event(&st, e, &needReset)) {
                        dirty = 1;
                        native_touch_valid = native_touch_valid + 1u;
                    }
                }
                if (needReset) {
                    IOLog("NuwaFtm5Touch: controller reset detected, re-arming\n");
                    ftsStartSensing(pins, thpOff != 0u);
                }
                if (dirty) {
                    const unsigned packed = nuwa_ftm5_pack(&st, ids, xs, ys, NUWA_FTM5_MAX_SLOTS);
                    publishContacts(packed, ids, xs, ys);
                }
                native_touch_cost[5] = native_touch_cost[5] + 1u;
                native_touch_cost[8] = native_touch_cost[8] + static_cast<uint32_t>(boot_mach_us(mach_absolute_time() - procAt));
            } else if (irqLow) {
                irqLowEmpty = true;
            }
        }
        const int wdAction = nuwa_ftm5_watchdog_tick(&wd, st.active_mask != 0u ? 1 : 0, gotEvent ? 1 : 0, irqLowEmpty ? 1 : 0);
        if (wdAction != 0) {
            uint32_t tier = NUWA_FTM5_TIER_FAILED;
            const bool forceRearm = (wdAction == 2);
            const bool ok = ftsRecoverController(pins, useRpmh != 0u, thpOff != 0u, forceRearm, &tier);
            if (forceRearm || tier != NUWA_FTM5_TIER_REARM || !ok) {
                native_touch_irq_stats[3] = native_touch_irq_stats[3] + 1u;
                native_touch_irq_stats[2] = tier;
                if (ok) native_touch_irq_stats[1] = native_touch_irq_stats[1] + 1u;
                nuwa_ftm5_watchdog_reset(&wd, NUWA_FTM5_RECOVER_COOLDOWN);
            }
        }
        maybeKeepalive(st);
        IOSleep(st.active_mask != 0u ? 2u : 4u);
    }
}

}  // namespace

static void nuwaTtwOnDisplayPower() {
    IOSimpleLock *const lock = __atomic_load_n(&gTtwLock, __ATOMIC_SEQ_CST);
    if (!lock) return;
    const IOInterruptState irqState = IOSimpleLockLockDisableInterrupt(lock);
    const bool asleep = __atomic_load_n(&gTouchDisplayAsleep, __ATOMIC_SEQ_CST) != 0u;
    nuwa_ttw_on_display_power(&gTtw, asleep ? 0u : 1u, ttwNowNs(), native_touch_contacts);
    IOSimpleLockUnlockEnableInterrupt(lock, irqState);
}

extern "C" void native_touch_probe(void) {
    unsigned stage = 0;
    if (!PE_parse_boot_argn("touch", &stage, sizeof(stage)) || stage < 1u || native_touch_stage_req) return;
    native_touch_stage_req = stage > 4u ? 4u : stage;
    thread_t thread = nullptr;
    if (kernel_thread_start(touchThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else native_touch_error = -12;
}
