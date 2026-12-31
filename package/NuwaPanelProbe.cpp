// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 Pro (nuwa, SM8550) Samsung E6 panel (m2_38_0c_0a_dsc_cmd) probe & 120Hz switcher.
// Boot args (disabled when omitted / =0):
//   nuwa-panel-hz=1   : read-only survey of DSI0 (0xae94000) & INTF_1_TE (0xae36000) registers + TE period.
//   nuwa-panel-hz=120 : send FIX TE ON + Manual 120Hz DCS sequence over DSI0 TPG FIFO (default via
//                       built-in boot args; stays locked 120Hz at all brightness levels; requires vsync >= 120).
//   nuwa-panel-hz=121 : send FIX TE ON + Auto 120-60Hz DCS sequence over DSI0 TPG FIFO (requires vsync >= 120).
//   nuwa-panel-hz=122 : brightness-gated peak refresh: starts in Auto 120-60Hz and switches to
//                       Manual 60Hz at DBV <= 328 (80 nit) / back to Auto 120-60Hz above it in
//                       nuwa_panel_level(); requires vsync >= 120.
//   nuwa-te-sync=1    : if DCS succeeds, also halve INTF_TEAR_SYNC_CONFIG_VSYNC low 19-bit VSYNC_COUNT
//                       while in 120Hz mode (restored in 60Hz mode).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include "NuwaPanelCore.h"

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));
extern "C" void nuwa_touch_on_display_sleep(void) __attribute__((weak_import));
extern "C" void nuwa_touch_on_display_wake(void) __attribute__((weak_import));

#define NUWA_PANEL_CONST __attribute__((section("__DATA_CONST,__const")))
static const char kVblankAttachLog[] NUWA_PANEL_CONST = "nuwa-vblank: attached GIC SPI %u (DPU 9.0 INTF_1_TEAR RD_PTR)\n";
static const char kVblankNonMdpLog[] NUWA_PANEL_CONST = "nuwa-vblank: non-MDP MDSS IRQ pending (0x%x), skipping SPI %u attach\n";
static const char kPanelSleepLog[] NUWA_PANEL_CONST = "nuwa-panel: DSI 0x28+0x10 standby enter rc=%d\n";
static const char kPanelWakeLog[] NUWA_PANEL_CONST = "nuwa-panel: wake#%u dark=%u try=%u st=%u rc=%d dt=%ums\n";
static const char kPanelAodLog[] NUWA_PANEL_CONST = "nuwa-panel: aod-%s rc=%d dbv=%u\n";

// Layout:
//   [0] stage (0 off, 1 surveyed, 2 DCS sent, 3 TE sync adjusted; negative: -1 map fail, -2 DSI0 off, -3 timeout)
//   [1] applied panel mode (0 until the 120/121/122 timing DCS sequence succeeds; 1 = survey)
//   [2] nuwa-te-sync
//   [3..7] DSI0 HW_VERSION, CTRL, COMMAND_MODE_DMA_CTRL, TRIG_CTRL, INT_CTRL
//   [8] packets sent, [9] packet timeouts, [10] longest packet (us)
//   [11] TE period before (us), [12] TE period after (us)
//   [13..20] INTF_1_TE before: MDP_VSYNC_SEL, TEAR_CHECK_EN, SYNC_CONFIG_VSYNC, SYNC_CONFIG_HEIGHT,
//                              SYNC_THRESH, START_POS, LINE_COUNT, AUTOREFRESH_CONFIG
//   [21] SYNC_CONFIG_VSYNC after, [22] INT_COUNT_VAL before, [23] INT_COUNT_VAL after,
//   [24] active peak refresh (120/60), [25] refresh DCS switches, [26] last DBV, [27] DBV threshold
extern "C" { volatile uint32_t nuwa_panel_stats[28] = {}; }

namespace {

constexpr uint32_t kTimeoutUs = 50000u;

inline uint32_t mmioRd(volatile uint32_t *base, uint32_t off) {
    return base[off / 4u];
}

inline void mmioWr(volatile uint32_t *base, uint32_t off, uint32_t value) {
    base[off / 4u] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t measureTePeriodUs(volatile uint32_t *intf) {
    const uint64_t began = mach_absolute_time();
    uint64_t lastWrap = 0;
    uint32_t best = 0;
    uint32_t prev = mmioRd(intf, nuwa_panel::kTearLineCount) & 0xffffu;
    for (;;) {
        const uint32_t line = mmioRd(intf, nuwa_panel::kTearLineCount) & 0xffffu;
        const uint64_t now = mach_absolute_time();
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now - began, &ns);
        if (ns > 100000000ull) break;
        if (prev > 16u && line < prev / 2u) {
            if (lastWrap) {
                uint64_t gap = 0;
                absolutetime_to_nanoseconds(now - lastWrap, &gap);
                const uint32_t us = uint32_t(gap / 1000ull);
                if (us > 1000u && (!best || us < best)) best = us;
            }
            lastWrap = now;
        }
        prev = line;
        IODelay(10);
    }
    return best;
}

int sendPacket(volatile uint32_t *dsi, const uint32_t *words, unsigned count) {
    const uint64_t began = mach_absolute_time();
    const uint32_t ctrl = mmioRd(dsi, nuwa_panel::kDsiCtrl);
    if ((ctrl & nuwa_panel::kDsiCtrlEnable) == 0u) {
        nuwa_panel_stats[9] = nuwa_panel_stats[9] + 1u;
        return -1;
    }
    uint32_t intCtrl = mmioRd(dsi, nuwa_panel::kDsiIntCtrl);
    if (nuwa_panel::dsiIntHasError(intCtrl)) {
        // Clear latched W1C status/error bits before retrying so one failed packet
        // cannot poison every later brightness/sleep/wake command.
        mmioWr(dsi, nuwa_panel::kDsiIntCtrl,
               nuwa_panel::dsiIntW1cAck(intCtrl) | nuwa_panel::kDsiIntDmaDone);
        IODelay(1);
        intCtrl = mmioRd(dsi, nuwa_panel::kDsiIntCtrl);
        if (nuwa_panel::dsiIntHasError(intCtrl)) {
            nuwa_panel_stats[9] = nuwa_panel_stats[9] + 1u;
            return -1;
        }
    }
    bool idle = false;
    for (uint32_t waited = 0; waited < 5000u; waited += 10u) {
        if ((mmioRd(dsi, nuwa_panel::kDsiStatus) & nuwa_panel::kDsiStatusDmaBusy) == 0u &&
            mmioRd(dsi, nuwa_panel::kDsiTpgCtrl) == 0u) {
            idle = true;
            break;
        }
        IODelay(10);
    }
    intCtrl = mmioRd(dsi, nuwa_panel::kDsiIntCtrl);
    if (!idle || nuwa_panel::dsiIntHasError(intCtrl)) {
        if (intCtrl & nuwa_panel::kDsiIntStatusBits) {
            mmioWr(dsi, nuwa_panel::kDsiIntCtrl,
                   nuwa_panel::dsiIntW1cAck(intCtrl) | nuwa_panel::kDsiIntDmaDone);
        }
        nuwa_panel_stats[9] = nuwa_panel_stats[9] + 1u;
        return -1;
    }
    const uint32_t savedTrig = mmioRd(dsi, nuwa_panel::kDsiTrigCtrl);
    const uint32_t savedDma = mmioRd(dsi, nuwa_panel::kDsiDmaCtrl);
    const uint32_t savedSchedule = mmioRd(dsi, nuwa_panel::kDsiDmaSchedule);
    const uint32_t savedLen = mmioRd(dsi, nuwa_panel::kDsiDmaLength);
    const uint32_t savedScheduleCtrl = mmioRd(dsi, nuwa_panel::kDsiScheduleCtrl);
    const uint32_t savedScheduleCtrl2 = mmioRd(dsi, nuwa_panel::kDsiScheduleCtrl2);
    const uint32_t targetTrig = (savedTrig & ~((1u << 16) | 0xfu)) | 0x4u;
    if (savedTrig != targetTrig) {
        mmioWr(dsi, nuwa_panel::kDsiTrigCtrl, targetTrig);
    }
    const bool video = (ctrl & nuwa_panel::kDsiCtrlVideo) != 0u;
    if (video) {
        const uint32_t activeV = (mmioRd(dsi, nuwa_panel::kDsiActiveV) >> 16) & 0xffffu;
        mmioWr(dsi, nuwa_panel::kDsiScheduleCtrl, (1u << 28) | (activeV + 1u));
    }
    if ((ctrl & nuwa_panel::kDsiCtrlCommand) == 0u) {
        mmioWr(dsi, nuwa_panel::kDsiCtrl, ctrl | nuwa_panel::kDsiCtrlCommand);
    }
    const uint32_t intCtrlPre = mmioRd(dsi, nuwa_panel::kDsiIntCtrl);
    mmioWr(dsi, nuwa_panel::kDsiIntCtrl,
           nuwa_panel::dsiIntW1cAck(intCtrlPre) | nuwa_panel::kDsiIntDmaDone);
    mmioWr(dsi, nuwa_panel::kDsiTpgCtrl, (1u << 1) | (1u << 2) | (3u << 16));
    for (unsigned i = 0; i < count; ++i) {
        mmioWr(dsi, nuwa_panel::kDsiTpgInit, words[i]);
    }
    if (count & 1u) {
        mmioWr(dsi, nuwa_panel::kDsiTpgInit, 0u);
    }
    const uint32_t dma = savedDma & ~((1u << 31) | (1u << 30) | (1u << 26));
    mmioWr(dsi, nuwa_panel::kDsiDmaCtrl, dma | (1u << 28));
    if (!video) {
        mmioWr(dsi, nuwa_panel::kDsiDmaSchedule, savedSchedule & ~2u);
    }
    mmioWr(dsi, nuwa_panel::kDsiDmaLength, count * 4u);
    mmioWr(dsi, nuwa_panel::kDsiSwTrigger, 1u);

    int rc = -1;
    uint32_t status = 0;
    for (uint32_t waited = 0; waited < kTimeoutUs; waited += 10u) {
        status = mmioRd(dsi, nuwa_panel::kDsiIntCtrl);
        if (status & nuwa_panel::kDsiIntError) {
            rc = -1;
            break;
        }
        if (status & nuwa_panel::kDsiIntDmaDone) {
            rc = 0;
            break;
        }
        IODelay(10);
    }

    mmioWr(dsi, nuwa_panel::kDsiIntCtrl,
           nuwa_panel::dsiIntW1cAck(status) | nuwa_panel::kDsiIntDmaDone);
    mmioWr(dsi, nuwa_panel::kDsiTpgCtrl, 0u);
    mmioWr(dsi, nuwa_panel::kDsiTpgFifoReset, 1u);
    IODelay(1);
    mmioWr(dsi, nuwa_panel::kDsiTpgFifoReset, 0u);
    mmioWr(dsi, nuwa_panel::kDsiDmaCtrl, savedDma);
    mmioWr(dsi, nuwa_panel::kDsiDmaSchedule, savedSchedule);
    mmioWr(dsi, nuwa_panel::kDsiDmaLength, savedLen);
    mmioWr(dsi, nuwa_panel::kDsiTrigCtrl, savedTrig);
    if (video) {
        mmioWr(dsi, nuwa_panel::kDsiScheduleCtrl2, savedScheduleCtrl2);
        mmioWr(dsi, nuwa_panel::kDsiScheduleCtrl, savedScheduleCtrl);
    }

    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
    const uint32_t us = uint32_t(ns / 1000ull);
    if (us > nuwa_panel_stats[10]) nuwa_panel_stats[10] = us;
    const uint32_t sent = nuwa_panel_stats[8] + 1u;
    nuwa_panel_stats[8] = sent;
    if (rc != 0) {
        const uint32_t tmo = nuwa_panel_stats[9] + 1u;
        nuwa_panel_stats[9] = tmo;
    }
    return rc;
}

int sendSequence(volatile uint32_t *dsi, const nuwa_panel::DcsCmd *cmds, size_t count) {
    uint32_t words[8] = {};
    for (size_t i = 0; i < count; ++i) {
        const unsigned wc = nuwa_panel::packDcsWords(cmds[i], words, sizeof(words) / sizeof(words[0]));
        if (!wc) return -1;
        if (sendPacket(dsi, words, wc) != 0) return -1;
    }
    return 0;
}

IOMemoryMap *mapMmio(uint64_t addr, uint32_t bytes) {
    IODeviceMemory *mem = IODeviceMemory::withRange(addr, bytes);
    IOMemoryMap *map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    return map;
}

IOLock *gDsiLock = nullptr;
IOMemoryMap *gDsiMap = nullptr;
volatile uint32_t *gDsi = nullptr;
uint32_t gLastLevel = 0xffffffffu;
IOMemoryMap *gMdssMap = nullptr;
volatile uint32_t *gMdss = nullptr;
IOMemoryMap *gIntf1Map = nullptr;
volatile uint32_t *gIntf1 = nullptr;
volatile uint32_t gVblankInitTried = 0;
volatile uint32_t gVblankEnabled = 0;
volatile uint32_t gVblankWanted = 0;
volatile uint32_t gVblankSuspended = 0;
volatile uint32_t gVblankFaulted = 0;
volatile uint32_t gVblankSpurious = 0;
volatile uint64_t gVblankIrqs = 0;
volatile uint64_t gLastVblankAbs = 0;
void (*volatile gVblankCb)(void *) = nullptr;
void *volatile gVblankCtx = nullptr;
volatile uint32_t gPanelSleeping = 0;
volatile uint32_t gPanelAod = 0; /* Samsung E6 doze-LBM AOD active (panel awake, low-power mode) */
volatile uint32_t gPanelAodDbv = nuwa_panel::kDozeLbmDbv; /* DBV last sent by nuwa_panel_aod_enter (under gDsiLock) */
volatile uint32_t gFixTeApplied = 0;
int gEm16PulseState = -1; /* protected by gDsiLock: -1 unknown, 0 = 3-pulse, 1 = 16-pulse */
volatile uint32_t gRequestedPanelMode = 0; /* nuwa-panel-hz after vsync gate; retried until applied */
volatile uint32_t gDisplayStandbyOff = 0;
volatile uint32_t gDisplayStandbyWakeWait = 0;

// Send FIX TE ON plus the Manual/Auto 120Hz timing sequence selected by mode.
// Marks gFixTeApplied on full success; callers publish nuwa_panel_stats[1] only afterwards.
int applyPanelTimingLocked(volatile uint32_t *dsi, uint32_t mode) {
    int rc = sendSequence(dsi, nuwa_panel::kFixTe120,
                          sizeof(nuwa_panel::kFixTe120) / sizeof(nuwa_panel::kFixTe120[0]));
    if (rc == 0) {
        if (mode == 120u) {
            rc = sendSequence(dsi, nuwa_panel::kManual120,
                              sizeof(nuwa_panel::kManual120) / sizeof(nuwa_panel::kManual120[0]));
        } else {
            rc = sendSequence(dsi, nuwa_panel::kAuto120,
                              sizeof(nuwa_panel::kAuto120) / sizeof(nuwa_panel::kAuto120[0]));
        }
    }
    if (rc == 0) __atomic_store_n(&gFixTeApplied, 1u, __ATOMIC_RELEASE);
    return rc == 0 ? 0 : -3;
}

// Program INTF_1 TEAR VSYNC_COUNT for the active timing mode (halved while 120Hz, restored at 60Hz).
bool updateTeSyncConfig(bool high) {
    if (!gIntf1 || nuwa_panel_stats[2] != 1u) return false;
    const uint32_t base = nuwa_panel_stats[15];
    const uint32_t updated = high ? nuwa_panel::halveVsyncCount(base) : base;
    if (!updated) return false;
    if (mmioRd(gIntf1, nuwa_panel::kTearSyncCfgVsync) != updated) {
        mmioWr(gIntf1, nuwa_panel::kTearSyncCfgVsync, updated);
        nuwa_panel_stats[21] = mmioRd(gIntf1, nuwa_panel::kTearSyncCfgVsync);
    }
    return updated != base;
}

int ensureDsi() {
    IOLock *lock = __atomic_load_n(&gDsiLock, __ATOMIC_ACQUIRE);
    if (!lock) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) return -1;
        IOLock *expected = nullptr;
        if (!__atomic_compare_exchange_n(&gDsiLock, &expected, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            IOLockFree(fresh);
            lock = expected;
        } else {
            lock = fresh;
        }
    }
    IOLockLock(lock);
    if (!gDsi) {
        IOMemoryMap *map = mapMmio(nuwa_panel::kDsi0Base, nuwa_panel::kDsi0Bytes);
        if (map) {
            gDsiMap = map;
            __atomic_store_n(&gDsi, reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()), __ATOMIC_RELEASE);
        }
    }
    volatile uint32_t *dsi = gDsi;
    int rc = dsi ? ((mmioRd(dsi, nuwa_panel::kDsiCtrl) & nuwa_panel::kDsiCtrlEnable) ? 0 : -2) : -1;
    IOLockUnlock(lock);
    return rc;
}

void ensureIntf1Map() {
    if (gIntf1) return;
    IOMemoryMap *map = mapMmio(nuwa_panel::kIntf1Base, nuwa_panel::kIntf1Bytes);
    if (map) {
        gIntf1Map = map;
        gIntf1 = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    }
}

void vblankApplyHw(bool enable) {
    if (!__atomic_load_n(&gVblankEnabled, __ATOMIC_ACQUIRE) || !gIntf1) return;
    if (__atomic_load_n(&gVblankFaulted, __ATOMIC_ACQUIRE) != 0u) return;
    const uint32_t cur = mmioRd(gIntf1, nuwa_panel::kIntf1TearIntrEn);
    if (enable) {
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrClear, nuwa_panel::kIntf1TearRdPtrBit);
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrEn,
               nuwa_panel::tearIrqEnableBits(cur, true));
    } else {
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrEn,
               nuwa_panel::tearIrqEnableBits(cur, false));
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrClear, nuwa_panel::kIntf1TearRdPtrBit);
    }
}

void vblankTripFault() {
    __atomic_store_n(&gVblankFaulted, 1u, __ATOMIC_RELEASE);
    if (gIntf1) {
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrEn,
               nuwa_panel::tearIrqEnableBits(mmioRd(gIntf1, nuwa_panel::kIntf1TearIntrEn), false));
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrClear, nuwa_panel::kIntf1TearRdPtrBit);
    }
    if (__atomic_load_n(&gVblankEnabled, __ATOMIC_ACQUIRE) != 0u && &armcpu_spi_mask) {
        (void)armcpu_spi_mask(nuwa_panel::kMdssGicIntid, true);
    }
}

void nuwaMdssVblankIrq(void *) {
    if (!gMdss || !gIntf1) return;
    if (__atomic_load_n(&gVblankSuspended, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&gVblankFaulted, __ATOMIC_ACQUIRE) != 0u) {
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrEn,
               nuwa_panel::tearIrqEnableBits(mmioRd(gIntf1, nuwa_panel::kIntf1TearIntrEn), false));
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrClear, nuwa_panel::kIntf1TearRdPtrBit);
        if (__atomic_load_n(&gVblankFaulted, __ATOMIC_ACQUIRE) != 0u && &armcpu_spi_mask) {
            (void)armcpu_spi_mask(nuwa_panel::kMdssGicIntid, true);
        }
        return;
    }
    const uint32_t mdssSt = mmioRd(gMdss, nuwa_panel::kMdssHwIntrStatus);
    if (!nuwa_panel::mdssStatusIsMdp(mdssSt)) {
        if (nuwa_panel::vblankSpuriousFault(__atomic_add_fetch(&gVblankSpurious, 1u, __ATOMIC_RELAXED))) {
            vblankTripFault();
        }
        return;
    }
    const uint32_t tearSt = mmioRd(gIntf1, nuwa_panel::kIntf1TearIntrStatus);
    if (nuwa_panel::tearStatusSawEvent(tearSt)) {
        mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrClear, nuwa_panel::kIntf1TearRdPtrBit);
        __atomic_store_n(&gLastVblankAbs, mach_absolute_time(), __ATOMIC_RELEASE);
        __atomic_add_fetch(&gVblankIrqs, 1ull, __ATOMIC_RELAXED);
        void (*cb)(void *) = __atomic_load_n(&gVblankCb, __ATOMIC_ACQUIRE);
        void *ctx = __atomic_load_n(&gVblankCtx, __ATOMIC_ACQUIRE);
        if (cb) cb(ctx);
    } else if (nuwa_panel::vblankSpuriousFault(__atomic_add_fetch(&gVblankSpurious, 1u, __ATOMIC_RELAXED))) {
        vblankTripFault();
    }
}

void ensureVblankInit() {
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&gVblankInitTried, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&gVblankInitTried, __ATOMIC_ACQUIRE) == 1u) IOSleep(1);
        return;
    }
    if (!&armcpu_spi_attach) {
        __atomic_store_n(&gVblankInitTried, 2u, __ATOMIC_RELEASE);
        return;
    }
    if (!gMdss) {
        gMdssMap = mapMmio(nuwa_panel::kMdssBase, nuwa_panel::kMdssSize);
        if (gMdssMap) gMdss = reinterpret_cast<volatile uint32_t *>(gMdssMap->getVirtualAddress());
    }
    ensureIntf1Map();
    if (!gMdss || !gIntf1) {
        if (gMdssMap) { gMdssMap->release(); gMdssMap = nullptr; gMdss = nullptr; }
        if (gIntf1Map) { gIntf1Map->release(); gIntf1Map = nullptr; gIntf1 = nullptr; }
        __atomic_store_n(&gVblankInitTried, 2u, __ATOMIC_RELEASE);
        return;
    }
    mmioWr(gMdss, nuwa_panel::kMdpIntrEnOff, 0u);
    mmioWr(gMdss, nuwa_panel::kMdpIntrClearOff, 0xffffffffu);
    mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrEn, 0u);
    mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrClear, 0xffffffffu);
    const uint32_t preSt = mmioRd(gMdss, nuwa_panel::kMdssHwIntrStatus);
    if ((preSt & ~nuwa_panel::kMdssIntrMdpBit) != 0u) {
        IOLog(kVblankNonMdpLog, preSt, nuwa_panel::kMdssGicIntid);
        __atomic_store_n(&gVblankInitTried, 2u, __ATOMIC_RELEASE);
        return;
    }
    int attachRc = -1;
    for (unsigned attempt = 0; attempt < 8u; ++attempt) {
        attachRc = armcpu_spi_attach(nuwa_panel::kMdssGicIntid, false, nuwaMdssVblankIrq, nullptr, nullptr, nullptr);
        if (attachRc == 0) break;
        /* GIC SPI sharing can return kIOReturnNotReady while early boot finishes; retry briefly. */
        IOSleep(1);
    }
    if (attachRc == 0) {
        __atomic_store_n(&gVblankEnabled, 1u, __ATOMIC_RELEASE);
        IOLog(kVblankAttachLog, nuwa_panel::kMdssGicIntid);
    }
    __atomic_store_n(&gVblankInitTried, 2u, __ATOMIC_RELEASE);
}

void vblankSuspendForDsi(bool suspend) {
    if (suspend) {
        __atomic_store_n(&gVblankSuspended, 1u, __ATOMIC_RELEASE);
        vblankApplyHw(false);
    } else {
        __atomic_store_n(&gVblankSuspended, 0u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&gVblankWanted, __ATOMIC_ACQUIRE) != 0u) vblankApplyHw(true);
    }
}

int panelSleepLocked() {
    if (__atomic_load_n(&gPanelSleeping, __ATOMIC_ACQUIRE) != 0u) return 0;
    if (!gDsi) return -1;
    if (__atomic_load_n(&gPanelAod, __ATOMIC_ACQUIRE) != 0u) {
        // Leaving doze-LBM straight to sleep: send the DTBO doze-lbm-nolp exit table first so the
        // panel returns to normal mode (16-pulse EM) before 0x51 0 / 0x28 / 0x10. Without it the
        // panel can stay in LBM and keep a purple top row visible while the display is off.
        (void)sendSequence(gDsi, nuwa_panel::kDozeLbmExit,
                           sizeof(nuwa_panel::kDozeLbmExit) / sizeof(nuwa_panel::kDozeLbmExit[0]));
        __atomic_store_n(&gPanelAod, 0u, __ATOMIC_RELEASE);
        gEm16PulseState = 1;
    }
    const nuwa_panel::DcsCmd b0 = nuwa_panel::makeBrightnessCmd(0u);
    const nuwa_panel::DcsCmd off = nuwa_panel::makeShortDcs(nuwa_panel::kDcsDisplayOff);
    const nuwa_panel::DcsCmd slp = nuwa_panel::makeShortDcs(nuwa_panel::kDcsSleepIn);
    int rc = sendSequence(gDsi, &b0, 1) == 0 ? 0 : -3;
    if (rc == 0) {
        IOSleep(10);
        rc = sendSequence(gDsi, &off, 1) == 0 ? 0 : -3;
    }
    if (rc == 0) {
        IOSleep(20);
        rc = sendSequence(gDsi, &slp, 1) == 0 ? 0 : -3;
    }
    if (rc == 0) {
        IOSleep(120);
        __atomic_store_n(&gVblankSuspended, 1u, __ATOMIC_RELEASE);
        vblankApplyHw(false);
        if (gIntf1) {
            const uint32_t base = nuwa_panel_stats[15];
            if (base && mmioRd(gIntf1, nuwa_panel::kTearSyncCfgVsync) != base) {
                mmioWr(gIntf1, nuwa_panel::kTearSyncCfgVsync, base);
                nuwa_panel_stats[21] = mmioRd(gIntf1, nuwa_panel::kTearSyncCfgVsync);
            }
        }
        if (__atomic_load_n(&gVblankEnabled, __ATOMIC_ACQUIRE) != 0u && &armcpu_spi_mask) {
            (void)armcpu_spi_mask(nuwa_panel::kMdssGicIntid, true);
        }
        nuwa_panel_stats[24] = 60u;
        nuwa_panel_stats[26] = 0u;
        __atomic_store_n(&gFixTeApplied, 0u, __ATOMIC_RELEASE);
        gEm16PulseState = -1;
        __atomic_store_n(&gPanelAod, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&gPanelSleeping, 1u, __ATOMIC_RELEASE);
        if (&nuwa_touch_on_display_sleep) nuwa_touch_on_display_sleep();
    }
    IOLog(kPanelSleepLog, rc);
    return rc;
}

volatile uint32_t gPanelWakeSeq = 0;

uint32_t panelElapsedMs(uint64_t beganAbs) {
    uint64_t ns = 0ull;
    absolutetime_to_nanoseconds(mach_absolute_time() - beganAbs, &ns);
    return static_cast<uint32_t>(ns / 1000000ull);
}

int panelWakeLocked(uint32_t levelHint, bool keepDark) {
    if (__atomic_load_n(&gPanelSleeping, __ATOMIC_ACQUIRE) == 0u) return 0;
    if (!gDsi) return -1;
    const uint32_t seq = __atomic_add_fetch(&gPanelWakeSeq, 1u, __ATOMIC_RELAXED);
    const uint64_t t0 = mach_absolute_time();
    const nuwa_panel::DcsCmd out = nuwa_panel::makeShortDcs(nuwa_panel::kDcsSleepOut);
    const nuwa_panel::DcsCmd cmdZero = nuwa_panel::makeBrightnessCmd(0u);
    const nuwa_panel::DcsCmd on = nuwa_panel::makeShortDcs(nuwa_panel::kDcsDisplayOn);
    int rc = -1;
    unsigned stage = 0u;
    unsigned attempt = 0u;
    for (; attempt < 3u; ++attempt) {
        stage = 1u;
        rc = sendSequence(gDsi, &out, 1) == 0 ? 0 : -3;
        if (rc == 0) {
            IOSleep(120);
            // Force DBV=0 before 0x29 DISPON so the panel never flashes the prior brightness.
            stage = 2u;
            rc = sendSequence(gDsi, &cmdZero, 1) == 0 ? 0 : -3;
        }
        if (rc == 0) {
            stage = 3u;
            rc = sendSequence(gDsi, &on, 1) == 0 ? 0 : -3;
        }
        if (rc == 0) break;
        if (attempt + 1u < 3u) IOSleep(10);
    }
    if (rc == 0) {
        IOSleep(20);
        const uint32_t mode = nuwa_panel_stats[1];
        const uint32_t lvl = levelHint ? levelHint
                          : (gLastLevel != 0xffffffffu ? gLastLevel : nuwa_panel::kPanelDefaultLevel);
        if (mode == 120u || mode == 121u || mode == 122u) {
            stage = 4u;
            const bool high = (mode == 120u || mode == 121u) ? true : nuwa_panel::wantsPeakRefresh(lvl);
            if (high) {
                rc = sendSequence(gDsi, nuwa_panel::kFixTe120,
                                  sizeof(nuwa_panel::kFixTe120) / sizeof(nuwa_panel::kFixTe120[0])) == 0 ? 0 : -3;
            } else {
                __atomic_store_n(&gFixTeApplied, 0u, __ATOMIC_RELEASE);
            }
            if (rc == 0) {
                const nuwa_panel::DcsCmd *seqCmd = (mode == 120u) ? nuwa_panel::kManual120
                                                 : (high ? nuwa_panel::kAuto120 : nuwa_panel::kManual60);
                const size_t count = (seqCmd == nuwa_panel::kManual60)
                    ? sizeof(nuwa_panel::kManual60) / sizeof(nuwa_panel::kManual60[0])
                    : (seqCmd == nuwa_panel::kManual120)
                        ? sizeof(nuwa_panel::kManual120) / sizeof(nuwa_panel::kManual120[0])
                        : sizeof(nuwa_panel::kAuto120) / sizeof(nuwa_panel::kAuto120[0]);
                rc = sendSequence(gDsi, seqCmd, count) == 0 ? 0 : -3;
                if (rc == 0) __atomic_store_n(&gFixTeApplied, high ? 1u : 0u, __ATOMIC_RELEASE);
            }
            if (rc == 0) {
                nuwa_panel_stats[24] = high ? 120u : 60u;
                nuwa_panel_stats[25] = nuwa_panel_stats[25] + 1u;
                (void)updateTeSyncConfig(high);
            }
        }
        if (rc == 0 && !keepDark) {
            stage = 5u;
            // Write the wake brightness after 0x29/timing switch and record the EM pulse
            // state that was actually sent so nuwa_panel_level stays consistent.
            const uint32_t wakeLevel = nuwa_panel::sanitizeAwakeDbv(lvl);
            if (nuwa_panel::panelModeUsesEm16(mode)) {
                if (nuwa_panel::em16PulseStateAfterWake(mode, wakeLevel) == 1) {
                    nuwa_panel::DcsCmd emCmds[12] = {};
                    const unsigned emCount = nuwa_panel::buildEmCycle16PulseCmds(true, mode == 120u, wakeLevel, emCmds);
                    rc = sendSequence(gDsi, emCmds, emCount) == 0 ? 0 : -3;
                    if (rc == 0) {
                        gEm16PulseState = 1;
                        nuwa_panel_stats[25] = nuwa_panel_stats[25] + 1u;
                    }
                } else {
                    const nuwa_panel::DcsCmd cmd = nuwa_panel::makeBrightnessCmd(wakeLevel);
                    rc = sendSequence(gDsi, &cmd, 1) == 0 ? 0 : -3;
                    if (rc == 0) gEm16PulseState = 0;
                }
            } else {
                const nuwa_panel::DcsCmd cmd = nuwa_panel::makeBrightnessCmd(wakeLevel);
                rc = sendSequence(gDsi, &cmd, 1) == 0 ? 0 : -3;
                if (rc == 0) gEm16PulseState = -1;
            }
        } else if (rc == 0 && keepDark) {
            gEm16PulseState = -1;
        }
        if (rc == 0) {
            if (!keepDark) {
                gLastLevel = lvl;
                nuwa_panel_stats[26] = lvl;
            } else {
                nuwa_panel_stats[26] = 0u;
            }
            __atomic_store_n(&gPanelSleeping, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&gPanelAod, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&gVblankSuspended, 0u, __ATOMIC_RELEASE);
            if (__atomic_load_n(&gVblankEnabled, __ATOMIC_ACQUIRE) != 0u) {
                if (gIntf1) mmioWr(gIntf1, nuwa_panel::kIntf1TearIntrClear, nuwa_panel::kIntf1TearRdPtrBit);
                if (__atomic_load_n(&gVblankWanted, __ATOMIC_ACQUIRE) != 0u) vblankApplyHw(true);
                else vblankApplyHw(false);
                if (__atomic_load_n(&gVblankFaulted, __ATOMIC_ACQUIRE) == 0u && &armcpu_spi_mask) {
                    (void)armcpu_spi_mask(nuwa_panel::kMdssGicIntid, false);
                }
            }
            if (&nuwa_touch_on_display_wake) nuwa_touch_on_display_wake();
        }
    }
    IOLog(kPanelWakeLog, seq, keepDark ? 1u : 0u, attempt + 1u, stage, rc, panelElapsedMs(t0));
    return rc;
}

}  // namespace

extern "C" int nuwa_panel_open(void) {
    const int err = ensureDsi();
    if (err != 0) return err;
    IOLockLock(gDsiLock);
    const int rc = sendSequence(gDsi, &nuwa_panel::kWrctrldOn, 1) == 0 ? 0 : -3;
    IOLockUnlock(gDsiLock);
    return rc;
}

extern "C" int nuwa_panel_level(uint32_t level) {
    const int err = ensureDsi();
    if (err != 0) return err;
    const uint32_t clamped = nuwa_panel::sanitizeDbv(level);
    ensureIntf1Map();
    IOLockLock(gDsiLock);
    if (clamped != 0u && __atomic_load_n(&gPanelAod, __ATOMIC_ACQUIRE) != 0u) {
        // Native AOD active: the panel is in Samsung E6 doze-LBM low-power mode at
        // kDozeLbmDbv. AppleARMBacklight owns the AOD exit restore; keep the panel here
        // until nuwa_panel_aod_exit() (or a real sleep) arrives.
        IOLockUnlock(gDsiLock);
        return 0;
    }
    if (clamped == 0u) {
        const int rc = panelSleepLocked();
        IOLockUnlock(gDsiLock);
        return rc;
    }
    const bool waking = __atomic_load_n(&gPanelSleeping, __ATOMIC_ACQUIRE) != 0u;
    if (waking) {
        const int wrc = panelWakeLocked(clamped, false);
        if (wrc != 0) {
            IOLockUnlock(gDsiLock);
            return wrc;
        }
    }
    int rc = 0;
    const uint32_t appliedMode = nuwa_panel_stats[1];
    const uint32_t requestedMode = gRequestedPanelMode;
    if (nuwa_panel::shouldRetryPanelTiming(appliedMode, requestedMode,
            __atomic_load_n(&gFixTeApplied, __ATOMIC_ACQUIRE) != 0u)) {
        // Probe or an earlier wake failed to apply FIX TE + Manual/Auto 120Hz; retry now
        // and publish the applied mode only after the DCS timing sequence succeeds.
        rc = applyPanelTimingLocked(gDsi, requestedMode);
        if (rc == 0) {
            nuwa_panel_stats[1] = requestedMode;
            nuwa_panel_stats[24] = 120u;
            nuwa_panel_stats[25] = nuwa_panel_stats[25] + 1u;
            const bool teChanged = updateTeSyncConfig(true);
            nuwa_panel_stats[0] = teChanged ? 3u : 2u;
            gEm16PulseState = nuwa_panel::panelModeUsesEm16(requestedMode) ? 0 : -1;
        }
    }
    const uint32_t mode = nuwa_panel_stats[1];
    bool sentBrightness = false;
    if (rc == 0 && nuwa_panel::panelModeUsesEm16(mode)) {
        const bool want16 = nuwa_panel::wantsEm16Pulse(gEm16PulseState, clamped);
        if (gEm16PulseState < 0 || (want16 ? 1 : 0) != gEm16PulseState) {
            nuwa_panel::DcsCmd emCmds[12] = {};
            const unsigned emCount = nuwa_panel::buildEmCycle16PulseCmds(want16, mode == 120u, clamped, emCmds);
            rc = sendSequence(gDsi, emCmds, emCount) == 0 ? 0 : -3;
            if (rc == 0) {
                IOSleep(8);
                gEm16PulseState = want16 ? 1 : 0;
                nuwa_panel_stats[25] = nuwa_panel_stats[25] + 1u;
                sentBrightness = true;
            }
        }
    }
    if (rc == 0 && !sentBrightness) {
        const nuwa_panel::DcsCmd cmd = nuwa_panel::makeBrightnessCmd(clamped);
        rc = sendSequence(gDsi, &cmd, 1) == 0 ? 0 : -3;
    }
    if (rc == 0) {
        if (!waking && mode == 122u) {
            const bool first = (gLastLevel == 0xffffffffu);
            const bool wasHigh = first ? true : nuwa_panel::wantsPeakRefresh(gLastLevel);
            const bool wantHigh = nuwa_panel::wantsPeakRefresh(clamped);
            if (wantHigh != wasHigh) {
                const nuwa_panel::DcsCmd *seq = wantHigh ? nuwa_panel::kAuto120 : nuwa_panel::kManual60;
                const size_t count = wantHigh ? sizeof(nuwa_panel::kAuto120) / sizeof(nuwa_panel::kAuto120[0])
                                              : sizeof(nuwa_panel::kManual60) / sizeof(nuwa_panel::kManual60[0]);
                vblankSuspendForDsi(true);
                int swRc = 0;
                if (wantHigh && __atomic_load_n(&gFixTeApplied, __ATOMIC_ACQUIRE) == 0u) {
                    swRc = sendSequence(gDsi, nuwa_panel::kFixTe120,
                                        sizeof(nuwa_panel::kFixTe120) / sizeof(nuwa_panel::kFixTe120[0]));
                    if (swRc == 0) __atomic_store_n(&gFixTeApplied, 1u, __ATOMIC_RELEASE);
                }
                if (swRc == 0) {
                    swRc = sendSequence(gDsi, seq, count);
                    if (swRc == 0) {
                        if (!wantHigh) __atomic_store_n(&gFixTeApplied, 0u, __ATOMIC_RELEASE);
                        nuwa_panel_stats[24] = wantHigh ? 120u : 60u;
                        nuwa_panel_stats[25] = nuwa_panel_stats[25] + 1u;
                        (void)updateTeSyncConfig(wantHigh);
                    }
                }
                vblankSuspendForDsi(false);
            }
        }
        gLastLevel = clamped;
        nuwa_panel_stats[26] = clamped;
        nuwa_panel_stats[27] = nuwa_panel::kPeakRefreshDbvThreshold;
    }
    IOLockUnlock(gDsiLock);
    return rc;
}

extern "C" int nuwa_panel_sleep(void) {
    const int err = ensureDsi();
    if (err != 0) return err;
    ensureIntf1Map();
    IOLockLock(gDsiLock);
    const int rc = panelSleepLocked();
    IOLockUnlock(gDsiLock);
    return rc;
}

extern "C" bool nuwa_panel_is_sleeping(void) {
    return __atomic_load_n(&gPanelSleeping, __ATOMIC_ACQUIRE) != 0u;
}

extern "C" int nuwa_panel_prewake(void) {
    const int err = ensureDsi();
    if (err != 0) return err;
    ensureIntf1Map();
    IOLockLock(gDsiLock);
    const int rc = panelWakeLocked(gLastLevel != 0xffffffffu ? gLastLevel : nuwa_panel::kPanelDefaultLevel, true);
    IOLockUnlock(gDsiLock);
    return rc;
}

extern "C" int nuwa_panel_wake(void) {
    const int err = ensureDsi();
    if (err != 0) return err;
    ensureIntf1Map();
    IOLockLock(gDsiLock);
    const int rc = panelWakeLocked(gLastLevel != 0xffffffffu ? gLastLevel : nuwa_panel::kPanelDefaultLevel, false);
    IOLockUnlock(gDsiLock);
    return rc;
}

// Native AOD (Samsung E6 M2 doze LBM, DTBO timing@wqhd_120hz_index_01).
// Enter: send the 57-byte mi,mdss-dsi-doze-lbm-command table, then program the AOD
// brightness (mi,doze-lbm-dbv-level = 20, ~5 nits). Refuses while the panel is asleep;
// on a mid-sequence failure it sends the exit table so the panel is left in normal mode.
extern "C" int nuwa_panel_aod_enter(uint32_t dbv) {
    const uint32_t level = nuwa_panel::sanitizeDbv(dbv);
    const int err = ensureDsi();
    if (err != 0) return err;
    IOLockLock(gDsiLock);
    if (__atomic_load_n(&gPanelSleeping, __ATOMIC_ACQUIRE) != 0u) {
        IOLockUnlock(gDsiLock);
        return -2;
    }
    if (__atomic_load_n(&gPanelAod, __ATOMIC_ACQUIRE) != 0u) {
        IOLockUnlock(gDsiLock);
        return 0;
    }
    int rc = sendSequence(gDsi, nuwa_panel::kDozeLbmEnter,
                          sizeof(nuwa_panel::kDozeLbmEnter) / sizeof(nuwa_panel::kDozeLbmEnter[0])) == 0 ? 0 : -3;
    if (rc == 0) {
        const nuwa_panel::DcsCmd cmd = nuwa_panel::makeBrightnessCmd(level);
        rc = sendSequence(gDsi, &cmd, 1) == 0 ? 0 : -3;
    }
    if (rc == 0) {
        __atomic_store_n(&gPanelAod, 1u, __ATOMIC_RELEASE);
        gPanelAodDbv = level;
        gLastLevel = level;
        nuwa_panel_stats[26] = level;
    } else {
        (void)sendSequence(gDsi, nuwa_panel::kDozeLbmExit,
                           sizeof(nuwa_panel::kDozeLbmExit) / sizeof(nuwa_panel::kDozeLbmExit[0]));
    }
    IOLockUnlock(gDsiLock);
    IOLog(kPanelAodLog, "enter", rc, level);
    return rc;
}

// Exit: send the 141-byte mi,mdss-dsi-doze-lbm-nolp-command table (which returns the
// panel to normal mode and restores the 16-pulse EM pattern for low DBV), then re-apply
// restoreLevel through the normal brightness path (EM16 hysteresis / timing retry).
extern "C" int nuwa_panel_aod_exit(uint32_t restoreLevel) {
    const int err = ensureDsi();
    if (err != 0) return err;
    ensureIntf1Map();
    IOLockLock(gDsiLock);
    if (__atomic_load_n(&gPanelAod, __ATOMIC_ACQUIRE) == 0u) {
        IOLockUnlock(gDsiLock);
        return 0;
    }
    int rc = sendSequence(gDsi, nuwa_panel::kDozeLbmExit,
                          sizeof(nuwa_panel::kDozeLbmExit) / sizeof(nuwa_panel::kDozeLbmExit[0])) == 0 ? 0 : -3;
    if (rc == 0) {
        __atomic_store_n(&gPanelAod, 0u, __ATOMIC_RELEASE);
        gEm16PulseState = 1; /* the exit table leaves the 16-pulse EM pattern at the AOD DBV */
        const uint32_t aodDbv = gPanelAodDbv;
        gLastLevel = aodDbv;
        nuwa_panel_stats[26] = aodDbv;
    }
    IOLockUnlock(gDsiLock);
    if (rc == 0 && restoreLevel != 0u) rc = nuwa_panel_level(restoreLevel);
    IOLog(kPanelAodLog, "exit", rc, restoreLevel);
    return rc;
}

// Strong display-standby fence hooks for GopFramebuffer patches 0011+: track Gop's
// panel off/on transitions and give flip paths a bounded one-shot wait for the
// AppleARMBacklight-owned nuwa_panel_wake() to clear gPanelSleeping. No DSI I/O is
// issued here so the backlight sleep/wake state machine stays authoritative.
extern "C" void sheng_display_standby_notify(bool off) {
    const uint32_t prev = __atomic_exchange_n(&gDisplayStandbyOff, off ? 1u : 0u, __ATOMIC_ACQ_REL);
    if (prev != 0u && !off) __atomic_store_n(&gDisplayStandbyWakeWait, 1u, __ATOMIC_RELEASE);
}

extern "C" void sheng_display_standby_wait_awake(void) {
    if (__atomic_exchange_n(&gDisplayStandbyWakeWait, 0u, __ATOMIC_ACQ_REL) == 0u) return;
    for (unsigned i = 0; i < 250u && __atomic_load_n(&gPanelSleeping, __ATOMIC_ACQUIRE) != 0u; ++i) {
        IOSleep(1);
    }
}

extern "C" int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) {
    if (!cb) {
        __atomic_store_n(&gVblankCb, nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&gVblankCtx, nullptr, __ATOMIC_RELEASE);
        return 0;
    }
    ensureVblankInit();
    if (__atomic_load_n(&gVblankEnabled, __ATOMIC_ACQUIRE) == 0u) return -1;
    __atomic_store_n(&gVblankCtx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&gVblankCb, cb, __ATOMIC_RELEASE);
    return 0;
}

extern "C" void sheng_dpu_vblank_arm(bool enable) {
    if (__atomic_load_n(&gVblankEnabled, __ATOMIC_ACQUIRE) == 0u) return;
    const uint32_t want = enable ? 1u : 0u;
    const uint32_t prev = __atomic_exchange_n(&gVblankWanted, want, __ATOMIC_ACQ_REL);
    if (prev != want && __atomic_load_n(&gVblankSuspended, __ATOMIC_ACQUIRE) == 0u) {
        vblankApplyHw(enable);
    }
}

extern "C" uint64_t sheng_dpu_vblank_last_abs(void) {
    return __atomic_load_n(&gLastVblankAbs, __ATOMIC_ACQUIRE);
}

extern "C" void nuwa_vblank_get_stats(uint32_t *enabled, uint32_t *armed, uint64_t *irqs,
                                      uint32_t *spurious, uint32_t *faulted, uint32_t *suspended) {
    if (enabled) *enabled = __atomic_load_n(&gVblankEnabled, __ATOMIC_RELAXED);
    if (armed) *armed = __atomic_load_n(&gVblankWanted, __ATOMIC_RELAXED);
    if (irqs) *irqs = __atomic_load_n(&gVblankIrqs, __ATOMIC_RELAXED);
    if (spurious) *spurious = __atomic_load_n(&gVblankSpurious, __ATOMIC_RELAXED);
    if (faulted) *faulted = __atomic_load_n(&gVblankFaulted, __ATOMIC_RELAXED);
    if (suspended) *suspended = __atomic_load_n(&gVblankSuspended, __ATOMIC_RELAXED);
}

extern "C" void sheng_dpu_probe(void) {
    unsigned mode = 0;
    PE_parse_boot_argn("nuwa-panel-hz", &mode, sizeof(mode));
    if (mode == 0u) return;

    unsigned teSync = 0;
    PE_parse_boot_argn("nuwa-te-sync", &teSync, sizeof(teSync));
    if (mode == 120u || mode == 121u || mode == 122u) {
        unsigned vsync = 0;
        if (!PE_parse_boot_argn("vsync", &vsync, sizeof(vsync)) || vsync < 120u) {
            /* 120Hz panel modes need the display driver's 120Hz refresh timer (ios27 override uses vsync=60). */
            mode = 1u;
        }
    }
    gRequestedPanelMode = mode;
    nuwa_panel_stats[2] = teSync;
    nuwa_panel_stats[27] = nuwa_panel::kPeakRefreshDbvThreshold;

    const int dsiErr = ensureDsi();
    volatile uint32_t *dsi = (dsiErr == 0 || dsiErr == -2) ? __atomic_load_n(&gDsi, __ATOMIC_ACQUIRE) : nullptr;
    IOMemoryMap *intfMap = mapMmio(nuwa_panel::kIntf1Base, nuwa_panel::kIntf1Bytes);
    volatile uint32_t *intf = intfMap ? reinterpret_cast<volatile uint32_t *>(intfMap->getVirtualAddress()) : nullptr;
    if (!dsi || !intf) {
        nuwa_panel_stats[0] = uint32_t(int32_t(-1));
        if (intfMap) intfMap->release();
        IOLog("nuwa-panel: mmio map failed (dsi=%p intf=%p)\n", dsi, intf);
        return;
    }

    nuwa_panel_stats[3] = mmioRd(dsi, nuwa_panel::kDsiHwVersion);
    nuwa_panel_stats[4] = mmioRd(dsi, nuwa_panel::kDsiCtrl);
    nuwa_panel_stats[5] = mmioRd(dsi, nuwa_panel::kDsiDmaCtrl);
    nuwa_panel_stats[6] = mmioRd(dsi, nuwa_panel::kDsiTrigCtrl);
    nuwa_panel_stats[7] = mmioRd(dsi, nuwa_panel::kDsiIntCtrl);

    nuwa_panel_stats[13] = mmioRd(intf, nuwa_panel::kTearVsyncSel);
    nuwa_panel_stats[14] = mmioRd(intf, nuwa_panel::kTearCheckEn);
    nuwa_panel_stats[15] = mmioRd(intf, nuwa_panel::kTearSyncCfgVsync);
    nuwa_panel_stats[16] = mmioRd(intf, nuwa_panel::kTearSyncCfgHeight);
    nuwa_panel_stats[17] = mmioRd(intf, nuwa_panel::kTearSyncThresh);
    nuwa_panel_stats[18] = mmioRd(intf, nuwa_panel::kTearStartPos);
    nuwa_panel_stats[19] = mmioRd(intf, nuwa_panel::kTearLineCount);
    nuwa_panel_stats[20] = mmioRd(intf, nuwa_panel::kTearAutorefresh);
    nuwa_panel_stats[21] = nuwa_panel_stats[15];
    nuwa_panel_stats[22] = mmioRd(intf, nuwa_panel::kTearIntCountVal);

    if (!(nuwa_panel_stats[4] & nuwa_panel::kDsiCtrlEnable)) {
        nuwa_panel_stats[0] = uint32_t(int32_t(-2));
        intfMap->release();
        IOLog("nuwa-panel: DSI0 disabled (ctrl=%#x)\n", nuwa_panel_stats[4]);
        return;
    }

    nuwa_panel_stats[11] = measureTePeriodUs(intf);

    if (mode == 1u) {
        nuwa_panel_stats[1] = 1u;
        nuwa_panel_stats[0] = 1u;
        IOLog("nuwa-panel: survey hw=%#x ctrl=%#x dma=%#x trig=%#x te_en=%#x vsync=%#x auto=%#x period=%uus\n",
              nuwa_panel_stats[3], nuwa_panel_stats[4], nuwa_panel_stats[5], nuwa_panel_stats[6],
              nuwa_panel_stats[14], nuwa_panel_stats[15], nuwa_panel_stats[20], nuwa_panel_stats[11]);
        intfMap->release();
        return;
    }

    if (mode == 120u || mode == 121u || mode == 122u) {
        IOLockLock(gDsiLock);
        const int rc = applyPanelTimingLocked(dsi, mode);
        if (rc == 0) {
            nuwa_panel_stats[1] = mode;
            gEm16PulseState = 0;
        }
        IOLockUnlock(gDsiLock);
        if (rc != 0) {
            nuwa_panel_stats[0] = uint32_t(int32_t(-3));
            intfMap->release();
            IOLog("nuwa-panel: DCS switch mode=%u failed (sent=%u tmo=%u)\n",
                  mode, nuwa_panel_stats[8], nuwa_panel_stats[9]);
            return;
        }
        uint32_t stage = 2u;
        if (teSync == 1u) {
            const uint32_t updated = nuwa_panel::halveVsyncCount(nuwa_panel_stats[15]);
            if (updated != nuwa_panel_stats[15]) {
                mmioWr(intf, nuwa_panel::kTearSyncCfgVsync, updated);
                nuwa_panel_stats[21] = mmioRd(intf, nuwa_panel::kTearSyncCfgVsync);
                stage = 3u;
            }
        }
        IOSleep(50);
        nuwa_panel_stats[12] = measureTePeriodUs(intf);
        nuwa_panel_stats[23] = mmioRd(intf, nuwa_panel::kTearIntCountVal);
        nuwa_panel_stats[24] = 120u;
        nuwa_panel_stats[0] = stage;
        IOLog("nuwa-panel: mode=%u st=%u sent=%u te_before=%uus te_after=%uus vsync=%#x->%#x\n",
              mode, stage, nuwa_panel_stats[8], nuwa_panel_stats[11], nuwa_panel_stats[12],
              nuwa_panel_stats[15], nuwa_panel_stats[21]);
    } else {
        nuwa_panel_stats[1] = mode;
        nuwa_panel_stats[0] = 1u;
    }

    intfMap->release();
}
