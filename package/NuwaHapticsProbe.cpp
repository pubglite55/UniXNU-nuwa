// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Xiaomi 13 Pro (nuwa, SM8550) PM8550B High-Voltage Haptics (qcom,hv-haptics / HAP525_HV) kernel driver.
// Drives the 130 Hz / 2200 mV X-axis LRA over SM8550 SPMI PMIC Arbiter v7 (spmi@c400000, EE 0, SID 7: PPID 0x7f0/0x7f1/0x7f2).
// Default boot-arg: haptics=1 (probe + init ready for iOS CoreHaptics/Actuator, silent at boot; haptics=0 disables, haptics=2 runs boot confirmation taps).
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>

extern "C" {
#include "BootResetCore.h"
#include "NuwaHapticsCore.h"
}

// Shared SPMI PMIC-arbiter (EE 0) serialization with NuwaFlashProbe.cpp. Both probes issue
// commands through the same arbiter v7 windows; two commands in flight at once returned
// BR_STATUS_ERRORS (rc=2) at t=18 s on d202b9c. Every br_read8/br_write8 transaction takes
// this gate, so the haptics and flashlight probes can both initialize at 500 ms safely.
static IOLock *gSpmGate;

extern "C" void nuwa_spmi_arb_lock(void) {
    if (gSpmGate) IOLockLock(gSpmGate);
}

extern "C" void nuwa_spmi_arb_unlock(void) {
    if (gSpmGate) IOLockUnlock(gSpmGate);
}

// [0] stage (0 off, 1 mapped, 2 apids found, 3 hw ready, negative error step),
// [1] cfg APID, [2] ptn APID, [3] hbst APID, [4] cfg_rev2 << 8 | ptn_rev2,
// [5] is_hv | clamp_5v << 1 | fault << 8, [6] taps_ok, [7] pulses_ok, [8] errors, [9] last_rc
extern "C" { volatile int32_t native_haptics_stats[10]; }

namespace {
constexpr uint64_t kCore = 0xc400000, kObsrvr = 0xc440000, kChnls = 0xc500000, kCnfg = 0xc42d000;

struct Window { IOMemoryMap *map; volatile uint32_t *va; };
struct Request {
    uint8_t pending;
    uint8_t is_tap;
    uint8_t stream_pending;
    uint8_t stream_amp;
    uint8_t stop_req;
    uint32_t stream_dur_ms;
    uint32_t strength_milli;
    uint32_t duration_ms;
};

Window gCore, gCnfg, gObs, gChn;
br_arbiter gArb;
uint32_t gApids;
int gApid[3] = {-1, -1, -1};
int gOwner[3] = {-1, -1, -1};
nuwa_hap_dev_t gDev;
IOLock *gLock;
Request gReq;
uint64_t gStopDeadline;
int gMode = 1;

// 16 KiB CPU pages: every MMIO window must be mapped on PAGE_SIZE boundaries.
inline uint64_t mmioPageSize() {
    const uint64_t ps = static_cast<uint64_t>(PAGE_SIZE);
    return (ps > 0x4000ULL) ? ps : 0x4000ULL;
}

bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    const uint64_t pageMask = mmioPageSize() - 1ULL;
    const uint64_t alignedBase = base & ~pageMask;
    const uint64_t pageOff = base & pageMask;
    const uint64_t alignedSize = (pageOff + size + pageMask) & ~pageMask;
    IODeviceMemory *mem = IODeviceMemory::withRange(alignedBase, alignedSize);
    w.map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress() + pageOff) : nullptr;
    return w.va != nullptr;
}

int findPpid(uint32_t ppid, int *owner_out) {
    int best = -1, best_owner = -1;
    for (uint32_t i = 0; i < gApids; ++i) {
        const uint32_t map = gCore.va[(BR_APID_MAP + 4u * i) / 4u];
        if (!map || ((map >> 8) & 0xfffu) != ppid) continue;
        const int owner = static_cast<int>(gCnfg.va[(BR_CNFG_OWNER + 4u * i) / 4u] & 7u);
        if (best < 0 || owner == gArb.ee) {
            best = static_cast<int>(i);
            best_owner = owner;
        }
    }
    if (owner_out) *owner_out = best_owner;
    return best;
}

int spmiRead8(void *, nuwa_hap_block_t blk, uint8_t reg, uint8_t *val) {
    const unsigned idx = static_cast<unsigned>(blk);
    if (idx >= 3u || gApid[idx] < 0) return -19;
    nuwa_spmi_arb_lock();
    int rc = br_read8(gObs.va, &gArb, gApid[idx], reg, val);
    for (unsigned retry = 0; rc == 2 && retry < 3u; ++retry) {
        IODelay(50);
        rc = br_read8(gObs.va, &gArb, gApid[idx], reg, val);
    }
    nuwa_spmi_arb_unlock();
    return rc;
}

int spmiWrite8(void *, nuwa_hap_block_t blk, uint8_t reg, uint8_t val) {
    const unsigned idx = static_cast<unsigned>(blk);
    if (idx >= 3u || gApid[idx] < 0 || gOwner[idx] != gArb.ee) return -13;
    nuwa_spmi_arb_lock();
    int rc = br_write8(gChn.va, gApid[idx], reg, val);
    for (unsigned retry = 0; rc == 2 && retry < 3u; ++retry) {
        IODelay(50);
        rc = br_write8(gChn.va, gApid[idx], reg, val);
    }
    nuwa_spmi_arb_unlock();
    return rc;
}

void spmiSleepUs(void *, uint32_t us) {
    if (us >= 2000u) IOSleep((us + 999u) / 1000u);
    else IODelay(us);
}

void syncStats(int last_rc) {
    native_haptics_stats[4] = (static_cast<int32_t>(gDev.cfg_rev2) << 8) | gDev.ptn_rev2;
    native_haptics_stats[5] = static_cast<int32_t>(gDev.is_hv | (gDev.clamp_5v << 1) | (static_cast<uint32_t>(gDev.last_fault) << 8));
    native_haptics_stats[6] = static_cast<int32_t>(gDev.taps_ok);
    native_haptics_stats[7] = static_cast<int32_t>(gDev.pulses_ok);
    native_haptics_stats[8] = static_cast<int32_t>(gDev.errors);
    native_haptics_stats[9] = last_rc;
}

void fail(int step, int rc) {
    native_haptics_stats[9] = rc;
    native_haptics_stats[0] = -step;
    printf("[nuwa-haptics] init failed step=%d rc=%d apid=(%d/%d,%d/%d,%d/%d) rev=(%#x,%#x)\n",
           step, rc, gApid[0], gOwner[0], gApid[1], gOwner[1], gApid[2], gOwner[2],
           gDev.cfg_rev2, gDev.ptn_rev2);
}

void workerThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nuwa-haptics");
    // 500 ms: the SPMI arbiter v7 MMIO is initialized by UEFI; this makes the PM8550B
    // HAP525_HV ready well before VirtualAudio's ~5.4 s startup window (fuxi
    // QcomPmicHaptics@f215329 parity; was 18000 ms, which missed the window).
    IOSleep(500);

    gArb.ee = 0;
    if (!mapWindow(gCore, kCore, 0x3000) || !mapWindow(gCnfg, kCnfg, 0x4000)) { fail(1, -12); return; }
    gArb.core = gCore.va; gArb.cnfg = gCnfg.va;
    const uint32_t version = gCore.va[0];
    gApids = gCore.va[BR_FEATURES / 4u] & BR_FEATURES_APIDS_MASK;
    if (version < BR_VERSION_V7_MIN || version >= BR_VERSION_V8_MIN || !gApids || gApids > 1024u) {
        fail(2, static_cast<int>(version)); return;
    }
    if (!mapWindow(gObs, kObsrvr, static_cast<uint64_t>(BR_OBS_APID_STRIDE) * gApids) ||
        !mapWindow(gChn, kChnls, static_cast<uint64_t>(BR_CHNL_APID_STRIDE) * gApids)) {
        fail(3, -12); return;
    }
    native_haptics_stats[0] = 1;

    gApid[NUWA_HAP_BLK_CFG] = findPpid(NUWA_HAP_PPID_CFG, &gOwner[NUWA_HAP_BLK_CFG]);
    gApid[NUWA_HAP_BLK_PTN] = findPpid(NUWA_HAP_PPID_PTN, &gOwner[NUWA_HAP_BLK_PTN]);
    gApid[NUWA_HAP_BLK_HBST] = findPpid(NUWA_HAP_PPID_HBST, &gOwner[NUWA_HAP_BLK_HBST]);
    native_haptics_stats[1] = gApid[0];
    native_haptics_stats[2] = gApid[1];
    native_haptics_stats[3] = gApid[2];
    if (gApid[0] < 0 || gApid[1] < 0 || gOwner[0] != 0 || gOwner[1] != 0) { fail(4, -13); return; }
    native_haptics_stats[0] = 2;

    gDev = {};
    gDev.bus.read8 = spmiRead8;
    gDev.bus.write8 = spmiWrite8;
    gDev.bus.sleep_us = spmiSleepUs;
    gDev.has_hbst = (gApid[2] >= 0) ? 1u : 0u;

    int rc = nuwa_hap_probe_and_init(&gDev);
    for (unsigned retry = 0; rc && retry < 3u; ++retry) {
        IOSleep(200);
        rc = nuwa_hap_probe_and_init(&gDev);
    }
    syncStats(rc);
    if (rc) { fail(5, rc); return; }

    __atomic_store_n(&native_haptics_stats[0], 3, __ATOMIC_RELEASE);
    printf("[nuwa-haptics] PM8550B HAP525_HV ready (130Hz/2200mV): apid=(%d,%d,%d) rev=(%u.%u,ptn=%u,hbst=%#x) hv=%u clamp5v=%u fault=%#x\n",
           gApid[0], gApid[1], gApid[2], gDev.cfg_rev2, gDev.cfg_rev1, gDev.ptn_rev2,
           gDev.hbst_rev, gDev.is_hv, gDev.clamp_5v, gDev.last_fault);

    if (gMode >= 2) {
        nuwa_hap_diag_t pre = {}, mid = {};
        nuwa_hap_read_diag(&gDev, &pre);
        const int rc_dir = nuwa_hap_play_direct_diag(&gDev, 1000u, 80u, &mid);
        syncStats(rc_dir);
        int rc_tap = 0;
        if (rc_dir == 0) {
            IOSleep(200);
            rc_tap = nuwa_hap_play_tap(&gDev, 1000u);
            syncStats(rc_tap);
        }
        printf("[nuwa-haptics] boot test rc=%d/%d hpwr=%#x->%#x hbst=(fol=%#x en=%#x st4=%#x) cfg=(en=%#x play=%#x vmax=%#x wf=%#x amp=%#x) fault=%#x\n",
               rc_dir, rc_tap, pre.hpwr_intf, mid.hpwr_intf,
               mid.hbst_follow, mid.hbst_vreg_en, mid.hbst_status4,
               mid.en_ctl, mid.spmi_play, mid.vmax, mid.drv_wf, mid.ptn_direct,
               gDev.last_fault);
    }

    IOLockLock(gLock);
    for (;;) {
        if (gReq.stream_pending) {
            const uint8_t amp = gReq.stream_amp;
            const uint32_t dur_ms = gReq.stream_dur_ms;
            gReq.stream_pending = 0;
            gReq.stop_req = 0;
            clock_interval_to_deadline(dur_ms, kMillisecondScale, &gStopDeadline);
            IOLockUnlock(gLock);
            rc = nuwa_hap_stream_start_or_update(&gDev, amp);
            syncStats(rc);
            IOLockLock(gLock);
            continue;
        }
        if (gReq.stop_req) {
            gReq.stop_req = 0;
            gStopDeadline = 0;
            IOLockUnlock(gLock);
            rc = nuwa_hap_stream_stop(&gDev);
            syncStats(rc);
            IOLockLock(gLock);
            continue;
        }
        if (gReq.pending) {
            const Request r = gReq;
            gReq.pending = 0;
            gStopDeadline = 0;
            IOLockUnlock(gLock);
            if (gDev.streaming) (void)nuwa_hap_stream_stop(&gDev);
            rc = r.is_tap ? nuwa_hap_play_tap(&gDev, r.strength_milli)
                          : nuwa_hap_play_direct(&gDev, r.strength_milli, r.duration_ms);
            syncStats(rc);
            IOLockLock(gLock);
            continue;
        }
        if (gDev.streaming && gStopDeadline != 0) {
            const uint64_t now = mach_absolute_time();
            if (now >= gStopDeadline) {
                gStopDeadline = 0;
                IOLockUnlock(gLock);
                rc = nuwa_hap_stream_stop(&gDev);
                syncStats(rc);
                IOLockLock(gLock);
                continue;
            }
            IOLockSleepDeadline(gLock, &gStopDeadline, gStopDeadline, THREAD_UNINT);
            continue;
        }
        IOLockSleep(gLock, &gStopDeadline, THREAD_UNINT);
    }
}
} // namespace

extern "C" void nuwa_haptics_probe(void) {
    static bool started = false;
    if (started) return;
    if (!gSpmGate) gSpmGate = IOLockAlloc();
    int mode = 1;
    PE_parse_boot_argn("haptics", &mode, sizeof(mode));
    if (mode <= 0) {
        native_haptics_stats[0] = 0;
        return;
    }
    started = true;
    gMode = mode;
    gLock = IOLockAlloc();
    if (!gLock) { native_haptics_stats[0] = -1; return; }
    thread_t th = nullptr;
    if (kernel_thread_start(workerThread, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
    } else {
        native_haptics_stats[0] = -2;
    }
}

extern "C" int nuwa_haptics_tap(uint32_t strength_milli) {
    if (__atomic_load_n(&native_haptics_stats[0], __ATOMIC_ACQUIRE) < 3 || !gLock) return -19;
    IOLockLock(gLock);
    gReq.pending = 1;
    gReq.is_tap = 1;
    gReq.strength_milli = strength_milli;
    gReq.duration_ms = 0;
    IOLockWakeup(gLock, &gStopDeadline, false);
    IOLockUnlock(gLock);
    return 0;
}

extern "C" int nuwa_haptics_pulse(uint32_t strength_milli, uint32_t duration_ms) {
    if (__atomic_load_n(&native_haptics_stats[0], __ATOMIC_ACQUIRE) < 3 || !gLock) return -19;
    IOLockLock(gLock);
    gReq.pending = 1;
    gReq.is_tap = 0;
    gReq.strength_milli = strength_milli;
    gReq.duration_ms = duration_ms;
    IOLockWakeup(gLock, &gStopDeadline, false);
    IOLockUnlock(gLock);
    return 0;
}

extern "C" int nuwa_haptics_set(uint32_t amp, uint32_t duration_ms) {
    if (__atomic_load_n(&native_haptics_stats[0], __ATOMIC_ACQUIRE) < 3 || !gLock) return -19;
    if (amp == 0u || duration_ms == 0u) {
        IOLockLock(gLock);
        gReq.stream_pending = 0;
        gReq.stop_req = 1;
        IOLockWakeup(gLock, &gStopDeadline, false);
        IOLockUnlock(gLock);
        return 0;
    }
    if (amp > NUWA_HAP_MAX_SINE_AMP) amp = NUWA_HAP_MAX_SINE_AMP;
    if (duration_ms < 12u) duration_ms = 12u;
    if (duration_ms > 500u) duration_ms = 500u;
    static volatile uint32_t gSetCalls = 0;
    const uint32_t n = __atomic_fetch_add(&gSetCalls, 1u, __ATOMIC_RELAXED);
    if (n < 16u) {
        printf("[nuwa-haptics] stream #%u amp=%#x dur=%ums\n", n, amp, duration_ms);
    }
    IOLockLock(gLock);
    gReq.stream_pending = 1;
    gReq.stop_req = 0;
    gReq.stream_amp = (uint8_t)amp;
    gReq.stream_dur_ms = duration_ms;
    IOLockWakeup(gLock, &gStopDeadline, false);
    IOLockUnlock(gLock);
    return 0;
}
