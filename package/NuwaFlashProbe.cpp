// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Xiaomi 13 Pro (nuwa, SM8550) PM8550 dual-LED flashlight kernel driver.
// Drives qcom,flash_led@ee00 (SPMI SID 1 page 0xee, PPID 0x1ee, 4-channel PM8350C-compatible
// flash LED, flash/torch channels 0+1 + switch_2 mask 0x03) through SPMI arbiter v7 (EE 0).
// Boot args: nuwa-flash=1 (default: init + ready, torch off), 0 disables, 2 runs a 500 ms boot pulse.
// Runtime control: sysctl kern.nuwa_flash (0 = off, 1..500 = torch current in mA).
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

extern "C" {
#include "BootResetCore.h"
#include "NuwaFlashCore.h"
}

// Shared with NuwaHapticsProbe.cpp: one SPMI PMIC-arbiter (EE 0) transaction at a time.
// The two probes collided with BR_STATUS_ERRORS (rc=2) at t=18 s on d202b9c before this
// gate; with it, both probes can initialize at 500 ms without interleaving commands.
extern "C" void nuwa_spmi_arb_lock(void);
extern "C" void nuwa_spmi_arb_unlock(void);

// [0] stage (0 off, 1 mapped, 2 hw ready, negative error step), [1] APID, [2] owner,
// [3] revision << 16 | type << 8 | subtype, [4] torch_on, [5] torch_ma,
// [6] status1 << 16 | status2 << 8 | status3, [7] errors, [8] last_rc,
// [9] sysctl writes, [10] boot-test result
extern "C" { volatile int32_t native_flash_stats[16]; }

namespace {

constexpr uint64_t kCore = 0xc400000, kCnfg = 0xc42d000, kObsrvr = 0xc440000, kChnls = 0xc500000;

struct Window { IOMemoryMap *map; volatile uint32_t *va; };

Window gCore, gCnfg, gObs, gChn;
br_arbiter gArb;
uint32_t gApids;
int gApid = -1, gOwner = -1;
nuwa_flash_dev_t gDev;
IOLock *gLock = nullptr;
IONotifier *gSleepNotifier = nullptr;
bool gSleeping, gAllowPulse;
uint64_t gPulseEnd;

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

int flashRead8(void *, uint8_t reg, uint8_t *val) {
    if (gApid < 0) return -19;
    nuwa_spmi_arb_lock();
    int rc = br_read8(gObs.va, &gArb, gApid, reg, val);
    for (unsigned retry = 0; rc == 2 && retry < 3u; ++retry) {
        IODelay(50);
        rc = br_read8(gObs.va, &gArb, gApid, reg, val);
    }
    nuwa_spmi_arb_unlock();
    return rc;
}

int flashWrite8(void *, uint8_t reg, uint8_t val) {
    if (gApid < 0 || gOwner != gArb.ee) return -13;
    nuwa_spmi_arb_lock();
    int rc = br_write8(gChn.va, gApid, reg, val);
    for (unsigned retry = 0; rc == 2 && retry < 3u; ++retry) {
        IODelay(50);
        rc = br_write8(gChn.va, gApid, reg, val);
    }
    nuwa_spmi_arb_unlock();
    return rc;
}

void flashSleepUs(void *, uint32_t us) {
    if (us >= 2000u) IOSleep((us + 999u) / 1000u);
    else IODelay(us);
}

void syncStats(int rc) {
    native_flash_stats[3] = (static_cast<int32_t>(gDev.revision) << 16) |
                            (static_cast<int32_t>(gDev.type) << 8) | gDev.subtype;
    native_flash_stats[11] = gDev.strobe_on;
    native_flash_stats[12] = gDev.strobe_ma;
    native_flash_stats[13] = gDev.strobe_duration_ms;
    native_flash_stats[14] = gDev.off_pending;
    native_flash_stats[4] = gDev.torch_on;
    native_flash_stats[5] = gDev.torch_ma;
    native_flash_stats[6] = (static_cast<int32_t>(gDev.status1) << 16) |
                            (static_cast<int32_t>(gDev.status2) << 8) | gDev.status3;
    if (rc) {
        native_flash_stats[7] = native_flash_stats[7] + 1;
        native_flash_stats[8] = rc;
    }
}

void fail(int step, int rc) {
    native_flash_stats[8] = rc;
    __atomic_store_n(&native_flash_stats[0], -step, __ATOMIC_RELEASE);
    printf("[nuwa-flash] init failed step=%d rc=%d apid=%d owner=%d rev/type/sub=%#x\n",
           step, rc, gApid, gOwner, static_cast<unsigned>(gDev.revision) << 16 |
           static_cast<unsigned>(gDev.type) << 8 | gDev.subtype);
}

int setTorch(uint32_t ma) {
    if (!gLock) return -19;
    IOLockLock(gLock);
    if (__atomic_load_n(&native_flash_stats[0], __ATOMIC_ACQUIRE) != 2) {
        IOLockUnlock(gLock);
        return -19;
    }
    const int rc = (gSleeping && ma) ? -16 : nuwa_flash_torch_set(&gDev, ma);
    if (gDev.off_pending) IOLockWakeup(gLock, &gPulseEnd, false);
    syncStats(rc);
    IOLockUnlock(gLock);
    return rc;
}

// Force the torch off before platform sleep / power-off so the LED cannot stay
// lit with no software to service the 2 s fault watchdog.
IOReturn flashSleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t) {
    switch (message) {
    case kIOMessageSystemWillSleep:
    case kIOMessageSystemWillPowerOff:
        if (gLock) {
            IOLockLock(gLock);
            gSleeping = true;
            if (gDev.torch_on || gDev.strobe_on || gDev.off_pending) {
                const int rc = nuwa_flash_shutdown(&gDev);
                syncStats(rc);
            }
            IOLockUnlock(gLock);
        }
        break;
    case kIOMessageSystemHasPoweredOn:
        IOLockLock(gLock);
        gSleeping = false;
        IOLockWakeup(gLock, &gPulseEnd, false);
        IOLockUnlock(gLock);
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}

// PMIC timers are the primary cutoff. Wake on each pulse and retry incomplete shutdowns.
void monitorThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nuwa-flash-mon");
    for (;;) {
        IOLockLock(gLock);
        const bool needNotifier = !gSleepNotifier;
        IOLockUnlock(gLock);
        IONotifier *note = needNotifier && IOService::getPMRootDomain()
            ? registerSleepWakeInterest(flashSleepWake, nullptr, nullptr) : nullptr;
        IOLockLock(gLock);
        if (note) gSleepNotifier = note;
        uint64_t next;
        clock_interval_to_deadline(gDev.off_pending ? 100u : (gDev.strobe_on ? 20u : 2000u), kMillisecondScale, &next);
        if (gDev.strobe_on && !gDev.off_pending && gPulseEnd < next) next = gPulseEnd;
        if (next > mach_absolute_time()) IOLockSleepDeadline(gLock, &gPulseEnd, next, THREAD_UNINT);
        if (gDev.off_pending) syncStats(nuwa_flash_shutdown(&gDev));
        else if (gDev.strobe_on) {
            const int rc = mach_absolute_time() >= gPulseEnd ? nuwa_flash_strobe_complete(&gDev, !gSleeping)
                                                             : nuwa_flash_strobe_monitor(&gDev);
            syncStats(rc);
        } else if (gDev.torch_on) {
            const int rc = nuwa_flash_torch_monitor(&gDev);
            if (rc) {
                syncStats(rc);
                printf("[nuwa-flash] watchdog shutoff rc=%d flags=%#x status=%02x/%02x/%02x\n",
                       rc, gDev.fault_flags, gDev.status1, gDev.status2, gDev.status3);
            }
        }
        IOLockUnlock(gLock);
    }
}

int flashSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req) {
    int value = gDev.torch_on ? gDev.torch_ma : 0;
    (void)oidp;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (value < 0 || static_cast<uint32_t>(value) > NUWA_FLASH_TORCH_MAX_MA) return EINVAL;
    native_flash_stats[9] = native_flash_stats[9] + 1;
    return setTorch(static_cast<uint32_t>(value)) ? EIO : 0;
}

struct sysctl_oid flashOid;

void flashThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nuwa-flash");
    // 500 ms (was 21000 ms): the shared nuwa_spmi_arb_lock now serializes every SPMI
    // transaction with NuwaHapticsProbe.cpp, so the flashlight no longer waits out the
    // haptics delay to avoid the arbiter collision.
    IOSleep(500);
    gArb.ee = 0;
    if (!mapWindow(gCore, kCore, 0x3000) || !mapWindow(gCnfg, kCnfg, 0x4000)) { fail(1, -12); return; }
    gArb.core = gCore.va; gArb.cnfg = gCnfg.va;
    const uint32_t version = gCore.va[0];
    gApids = gCore.va[BR_FEATURES / 4u] & BR_FEATURES_APIDS_MASK;
    if (version < BR_VERSION_V7_MIN || version >= BR_VERSION_V8_MIN || !gApids || gApids > 1024u) {
        fail(2, static_cast<int>(version)); return;
    }
    if (!mapWindow(gObs, kObsrvr, ((uint64_t)BR_OBS_APID_STRIDE * gApids + 0xfffu) & ~0xfffu) ||
        !mapWindow(gChn, kChnls, (uint64_t)BR_CHNL_APID_STRIDE * gApids)) {
        fail(3, -12); return;
    }
    native_flash_stats[0] = 1;
    gApid = findPpid(NUWA_FLASH_PPID, &gOwner);
    native_flash_stats[1] = gApid;
    native_flash_stats[2] = gOwner;
    if (gApid < 0 || gOwner != gArb.ee) { fail(4, -13); return; }

    gDev = {};
    gDev.bus.read8 = flashRead8;
    gDev.bus.write8 = flashWrite8;
    gDev.bus.sleep_us = flashSleepUs;
    int rc = nuwa_flash_probe_and_init(&gDev);
    for (unsigned retry = 0; rc && retry < 3u; ++retry) {
        IOSleep(200);
        rc = nuwa_flash_probe_and_init(&gDev);
    }
    syncStats(rc);
    if (rc) { fail(5, rc); return; }
    unsigned allow = 0;
    PE_parse_boot_argn("nuwa-strobe", &allow, sizeof(allow));
    gAllowPulse = allow == 1u;
    thread_t mon = nullptr;
    if (kernel_thread_start(monitorThread, nullptr, &mon) != KERN_SUCCESS || !mon) { fail(6, -12); return; }
    thread_deallocate(mon);
    __atomic_store_n(&native_flash_stats[0], 2, __ATOMIC_RELEASE);
    printf("[nuwa-flash] PM8550 dual-LED ready: apid=%d owner=%d rev=%u type=%#x sub=%#x clamp=%u status=%02x/%02x/%02x\n",
           gApid, gOwner, gDev.revision, gDev.type, gDev.subtype, NUWA_FLASH_TORCH_CLAMP,
           gDev.status1, gDev.status2, gDev.status3);

    flashOid.oid_parent = &sysctl__kern_children;
    flashOid.oid_number = OID_AUTO;
    flashOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    flashOid.oid_name = "nuwa_flash";
    flashOid.oid_handler = flashSysctl;
    flashOid.oid_fmt = "I";
    flashOid.oid_descr = "nuwa PM8550 dual-LED torch current (0=off, 1..500 mA)";
    flashOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&flashOid);

    unsigned mode = 1;
    PE_parse_boot_argn("nuwa-flash", &mode, sizeof(mode));
    if (mode >= 2u) {
        rc = setTorch(NUWA_FLASH_TORCH_MAX_MA);
        native_flash_stats[10] = rc;
        printf("[nuwa-flash] boot test torch=500mA rc=%d\n", rc);
        if (!rc) {
            IOSleep(500);
            rc = setTorch(0);
            printf("[nuwa-flash] boot test off rc=%d\n", rc);
        }
    }
}

}  // namespace

extern "C" void nuwa_flash_probe(void) {
    static bool started = false;
    if (__atomic_exchange_n(&started, true, __ATOMIC_ACQ_REL)) return;
    unsigned mode = 1;
    PE_parse_boot_argn("nuwa-flash", &mode, sizeof(mode));
    if (mode == 0u) { __atomic_store_n(&native_flash_stats[0], 0, __ATOMIC_RELEASE); return; }
    gLock = IOLockAlloc();
    if (!gLock) { native_flash_stats[0] = -1; return; }
    thread_t th = nullptr;
    if (kernel_thread_start(flashThread, nullptr, &th) == KERN_SUCCESS && th) thread_deallocate(th);
    else native_flash_stats[0] = -2;
}

extern "C" bool nuwa_flash_available(void) {
    return __atomic_load_n(&native_flash_stats[0], __ATOMIC_ACQUIRE) == 2;
}

extern "C" int nuwa_flash_torch_set(uint32_t current_ma) {
    return setTorch(current_ma);
}

extern "C" bool nuwa_flash_strobe_available(void) {
    if (!nuwa_flash_available() || !gAllowPulse) return false;
    IOLockLock(gLock);
    const bool ready = gSleepNotifier && !gSleeping && !gDev.off_pending;
    IOLockUnlock(gLock);
    return ready;
}

// Until nuwa's overlay and thermal limits are verified, never exceed the torch ceiling.
extern "C" int nuwa_flash_strobe(uint32_t ma, uint32_t ms) {
    if (!nuwa_flash_available() || !gAllowPulse) return -19;
    if (ma > NUWA_FLASH_TORCH_MAX_MA || ms > NUWA_FLASH_DEFAULT_MS) return -22;
    IOLockLock(gLock);
    int rc = -16;
    if (!ma) rc = nuwa_flash_strobe_complete(&gDev, 0);
    else if (gSleepNotifier && !gSleeping) {
        rc = nuwa_flash_strobe_begin(&gDev, ma, ms);
        if (!rc) clock_interval_to_deadline(gDev.strobe_duration_ms, kMillisecondScale, &gPulseEnd);
    }
    syncStats(rc);
    IOLockWakeup(gLock, &gPulseEnd, false);
    IOLockUnlock(gLock);
    return rc;
}

extern "C" int nuwa_flash_torch_off(void) {
    return setTorch(0);
}
