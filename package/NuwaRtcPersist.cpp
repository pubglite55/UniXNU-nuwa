// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// PMK8550 RTC wall-clock persistence for nuwa (22G100): the PMIC's seconds counter is read strictly
// through the SPMI v7 observer channel (PPID 0x061, control 0x46 bit 7, counter 0x48..0x4b), exactly
// like BoardClock.h, and is never written. Wall time is counter + offset; the offset is persisted in
// /private/var/db/unixnu-rtc-offset as a 32-byte NUWARTC1 record (CRC32, saved counter, [2023..2040]
// bounds). A kernel thread waits for the Data volume (native_data_persist_state 2/3), restores a saved
// wall only when it is not behind the current kernel calendar, and otherwise calibrates the offset from
// the current calendar without calling clock_set_calendar_microtime. The 2 s monitor persists later
// system clock sets and jumps >= 2 s. Failures only increment counters; nothing panics.
//
// The platform expert's read/set hooks are registered from the board probe list, after
// clock_initialize_calendar has already run; the thread does the boot restore directly through
// clock_set_calendar_microtime. Before the thread has an offset the read hook returns failure, so the
// platform expert keeps its build-date floor (no 1970 jump). The boot argument "nuwa-rtc=0" disables
// the feature; its default is on at compile time, so kernel_args stays unchanged (972 B).
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/mount.h>
#include <sys/uio.h>
#include <sys/vnode.h>

#include "BoardClock.h"
#include "NuwaRtcOffsetCore.h"

extern "C" {
// ArmDTPlatform. Either function may be null.
void armdt_platform_clock_register(int (*read)(uint64_t *seconds), void (*set)(uint64_t seconds)) __attribute__((weak_import));
// RamBlock's persistent Data state: 2 resumed, 3 fresh (Install), 6 resumed read-only, 7 kept.
extern volatile uint32_t native_data_persist_state __attribute__((weak_import));
void sheng_board_clock_probe(void);
unsigned sheng_board_clock_row(char *row, unsigned size);
}

namespace {

constexpr uint64_t kSpmiCore = 0xc400000, kSpmiObs = 0xc440000, kSpmiCnfg = 0xc42d000;
constexpr const char *kRtcOffsetPath = "/private/var/db/unixnu-rtc-offset";

struct Window {IOMemoryMap *map; volatile uint32_t *va;};
Window gCore, gCnfg, gObs;
br_arbiter gArbiter;
volatile int32_t gRtc = -1, gRtcOwner = -1;
volatile uint32_t gArbVersion, gApids;

volatile uint8_t gBusy;
volatile uint32_t gProbed, gEnabled, gRegistered, gThreadStarted, gReady;
volatile uint32_t gRawReads, gRawFails, gFileReads, gFileReadOk, gFileWrites, gFileWriteOk;
volatile uint32_t gRestored, gCalibrated, gStale, gSaves, gErrs;
volatile uint32_t gReadOk, gReadFails, gReadLastRaw, gReadLastWall;
volatile uint32_t gSetCalls, gSetSelf, gSetUpdates, gSetLastSec, gDataState, gLastRaw;
volatile int64_t gOffset;
volatile uint32_t gOffsetGen, gPersistedGen, gHasOffset, gSelfSet;

void releaseWindow(Window &w) {
    if (w.map) {w.map->release(); w.map = nullptr;}
    w.va = nullptr;
}

void releaseArbiterWindows() {
    releaseWindow(gCore);
    releaseWindow(gCnfg);
    releaseWindow(gObs);
    gArbiter.core = nullptr;
    gArbiter.cnfg = nullptr;
}

bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    if (w.va) return true;
    releaseWindow(w);
    return false;
}

// The arbiter is mapped once from the probe/thread context. Hooks never allocate; they only use the
// observer window after gReady is published, so a failed or in-progress mapping cannot be dereferenced.
bool openArbiter() {
    if (__atomic_load_n(&gReady, __ATOMIC_ACQUIRE) != 0u) return true;
    releaseArbiterWindows();
    gRtc = -1;
    gRtcOwner = -1;
    gArbiter.ee = 0;
    if (!mapWindow(gCore, kSpmiCore, 0x3000u) || !mapWindow(gCnfg, kSpmiCnfg, 0x4000u)) {
        releaseArbiterWindows();
        return false;
    }
    gArbiter.core = gCore.va;
    gArbiter.cnfg = gCnfg.va;
    const uint32_t version = gCore.va[0];
    const uint32_t apids = gCore.va[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
    gArbVersion = version;
    gApids = apids;
    if (version < BR_VERSION_V7_MIN || version >= BR_VERSION_V8_MIN || !apids || apids > 1024u) {
        releaseArbiterWindows();
        return false;
    }
    const uint64_t obs_size = (((uint64_t)BR_OBS_APID_STRIDE * (uint64_t)apids) + 0xfffu) & ~0xfffull;
    if (!mapWindow(gObs, kSpmiObs, obs_size)) {
        releaseArbiterWindows();
        return false;
    }
    int owner = -1;
    const int rtc = bc_find(&gArbiter, apids, BC_RTC_PPID, &owner);
    if (rtc < 0) {
        releaseArbiterWindows();
        return false;
    }
    gRtc = rtc;
    gRtcOwner = owner;
    __atomic_store_n(&gReady, 1u, __ATOMIC_RELEASE);
    return true;
}

// The hooks are rare and short; one waits briefly for the other instead of sleeping, and gives up
// rather than block the caller. This is the same bounded spin BoardClock.cpp uses on the arbiter.
bool enter() {
    for (unsigned i = 0; i < 2000; ++i) {
        if (!__atomic_test_and_set(&gBusy, __ATOMIC_ACQUIRE)) return true;
        IODelay(10);
    }
    return false;
}
void leave() {__atomic_clear(&gBusy, __ATOMIC_RELEASE);}

int readRaw(uint32_t *raw) {
    if (!raw || __atomic_load_n(&gReady, __ATOMIC_ACQUIRE) == 0u) return 1;
    if (!enter()) return 2;
    uint32_t value = 0;
    const int rc = bc_counter(gObs.va, &gArbiter, gRtc, &value);
    leave();
    __atomic_fetch_add(&gRawReads, 1u, __ATOMIC_RELAXED);
    if (rc != 0) {
        __atomic_fetch_add(&gRawFails, 1u, __ATOMIC_RELAXED);
        return rc;
    }
    *raw = value;
    __atomic_store_n(&gLastRaw, value, __ATOMIC_RELAXED);
    return 0;
}

void adoptOffset(int64_t offset) {
    __atomic_store_n(&gOffset, offset, __ATOMIC_RELEASE);
    __atomic_fetch_add(&gOffsetGen, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&gHasOffset, 1u, __ATOMIC_RELEASE);
}

bool dataVolumeReady() {
    char dir[24];
    size_t n = 0;
    for (; n + 1u < sizeof dir && kRtcOffsetPath[n]; ++n) dir[n] = kRtcOffsetPath[n];
    dir[n] = '\0';
    while (n > 0u && dir[n - 1u] != '/') --n;
    if (n == 0u) return false;
    dir[n - 1u] = '\0';
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t vp = NULLVP;
    const int error = vnode_open(dir, FREAD, 0, 0, &vp, ctx);
    if (error != 0 || vp == NULLVP) return false;
    mount_t mp = vnode_mount(vp);
    bool ready = false;
    if (mp) {
        struct vfsstatfs *sb = vfs_statfs(mp);
        ready = (vfs_flags(mp) & MNT_RDONLY) == 0 && sb != nullptr && strcmp(sb->f_mntonname, "/") != 0;
    }
    (void)vnode_close(vp, FREAD, ctx);
    return ready;
}

bool readOffsetFile(uint8_t out[NUWA_RTC_RECORD_BYTES]) {
    __atomic_fetch_add(&gFileReads, 1u, __ATOMIC_RELAXED);
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t vp = NULLVP;
    int error = vnode_open(kRtcOffsetPath, FREAD, 0, 0, &vp, ctx);
    if (error != 0 || vp == NULLVP) return false;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    error = vnode_getattr(vp, &va, ctx);
    if (error != 0 || !VATTR_IS_SUPPORTED(&va, va_data_size) ||
        va.va_data_size != (uint64_t)NUWA_RTC_RECORD_BYTES) {
        (void)vnode_close(vp, FREAD, ctx);
        return false;
    }
    int resid = 0;
    error = vn_rdwr(UIO_READ, vp, reinterpret_cast<caddr_t>(out), (int)NUWA_RTC_RECORD_BYTES, 0,
                    UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
    (void)vnode_close(vp, FREAD, ctx);
    if (error != 0 || resid != 0) return false;
    __atomic_fetch_add(&gFileReadOk, 1u, __ATOMIC_RELAXED);
    return true;
}

bool writeOffsetFile(const uint8_t in[NUWA_RTC_RECORD_BYTES]) {
    __atomic_fetch_add(&gFileWrites, 1u, __ATOMIC_RELAXED);
    if (!dataVolumeReady()) return false;
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t vp = NULLVP;
    int error = vnode_open(kRtcOffsetPath, O_CREAT | FWRITE | O_NOFOLLOW, 0644, 0, &vp, ctx);
    if (error != 0 || vp == NULLVP) return false;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_SET(&va, va_data_size, (uint64_t)NUWA_RTC_RECORD_BYTES);
    error = vnode_setattr(vp, &va, ctx);
    if (error != 0) {
        (void)vnode_close(vp, FWRITE, ctx);
        return false;
    }
    int resid = 0;
    error = vn_rdwr(UIO_WRITE, vp, reinterpret_cast<caddr_t>(const_cast<uint8_t *>(in)),
                    (int)NUWA_RTC_RECORD_BYTES, 0, UIO_SYSSPACE, IO_NOAUTH,
                    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
    if (error == 0 && resid == 0) error = VNOP_FSYNC(vp, MNT_WAIT, ctx);
    (void)vnode_close(vp, FWRITE, ctx);
    if (error != 0 || resid != 0) return false;
    __atomic_fetch_add(&gFileWriteOk, 1u, __ATOMIC_RELAXED);
    return true;
}

bool persistOffset(uint32_t raw, int64_t offset, uint32_t generation) {
    uint8_t rec[NUWA_RTC_RECORD_BYTES];
    if (!nuwa_rtc_encode_record(rec, raw, offset)) return false;
    if (!writeOffsetFile(rec)) return false;
    __atomic_store_n(&gPersistedGen, generation, __ATOMIC_RELEASE);
    __atomic_fetch_add(&gSaves, 1u, __ATOMIC_RELAXED);
    return true;
}

// The platform expert asks for the wall clock here (boot/wake). A failure keeps its build-date floor.
int clockRead(uint64_t *seconds) {
    if (!seconds || __atomic_load_n(&gEnabled, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&gHasOffset, __ATOMIC_ACQUIRE) == 0u) {
        __atomic_fetch_add(&gReadFails, 1u, __ATOMIC_RELAXED);
        return 1;
    }
    const int64_t offset = __atomic_load_n(&gOffset, __ATOMIC_ACQUIRE);
    uint32_t raw = 0;
    if (readRaw(&raw) != 0) {
        __atomic_fetch_add(&gReadFails, 1u, __ATOMIC_RELAXED);
        return 1;
    }
    const int64_t wall = (int64_t)raw + offset;
    if (!nuwa_rtc_wall_plausible(wall)) {
        __atomic_fetch_add(&gReadFails, 1u, __ATOMIC_RELAXED);
        return 1;
    }
    *seconds = (uint64_t)wall;
    __atomic_store_n(&gReadLastRaw, raw, __ATOMIC_RELAXED);
    __atomic_store_n(&gReadLastWall, (uint32_t)wall, __ATOMIC_RELAXED);
    __atomic_fetch_add(&gReadOk, 1u, __ATOMIC_RELAXED);
    return 0;
}

// The system set the time. This can run under the clock lock: only the in-memory offset is updated;
// the monitor thread writes the file after it returns. Our own restore is marked and ignored.
void clockSet(uint64_t seconds) {
    if (__atomic_load_n(&gEnabled, __ATOMIC_ACQUIRE) == 0u) return;
    __atomic_fetch_add(&gSetCalls, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&gSetLastSec, seconds > UINT32_MAX ? UINT32_MAX : (uint32_t)seconds, __ATOMIC_RELAXED);
    if (__atomic_load_n(&gSelfSet, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_fetch_add(&gSetSelf, 1u, __ATOMIC_RELAXED);
        return;
    }
    if (seconds < (uint64_t)NUWA_RTC_WALL_MIN_SEC || seconds > (uint64_t)NUWA_RTC_WALL_MAX_SEC) return;
    uint32_t raw = 0;
    if (readRaw(&raw) != 0) return;
    const int64_t offset = (int64_t)seconds - (int64_t)raw;
    if (!nuwa_rtc_offset_in_range(offset)) return;
    adoptOffset(offset);
    __atomic_fetch_add(&gSetUpdates, 1u, __ATOMIC_RELAXED);
}

void registerClock() {
    if (__atomic_load_n(&gRegistered, __ATOMIC_ACQUIRE) != 0u || !armdt_platform_clock_register) return;
    armdt_platform_clock_register(clockRead, clockSet);
    __atomic_store_n(&gRegistered, 1u, __ATOMIC_RELEASE);
}

void rtcPersistThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nuwa-rtc-persist");

    // Wait for the persistent Data volume, a writable /private/var/db mount and a valid read-only
    // counter. native_data_persist_state 2/3 is set before APFS mounts Data, so it is only a
    // precondition: the mount itself is checked through vnode_mount/vfs_statfs below.
    bool data_ready = false;
    for (unsigned i = 0; i < 600u; ++i) {
        bool state_ready;
        if (&native_data_persist_state != nullptr) {
            const uint32_t state = __atomic_load_n(&native_data_persist_state, __ATOMIC_RELAXED);
            __atomic_store_n(&gDataState, state, __ATOMIC_RELAXED);
            if (state == 4u || state == 5u || state == 6u || state == 7u) {
                __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
                return;
            }
            state_ready = state == 2u || state == 3u;
        } else {
            state_ready = i >= 15u;
        }
        if (__atomic_load_n(&gReady, __ATOMIC_ACQUIRE) == 0u && (i & 15u) == 0u) (void)openArbiter();
        uint32_t probe = 0;
        const bool raw_ready = readRaw(&probe) == 0;
        data_ready = state_ready && raw_ready && dataVolumeReady();
        if (data_ready) break;
        IOSleep(100);
    }
    if (!data_ready) {
        __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
        return;
    }
    if (__atomic_load_n(&gReady, __ATOMIC_ACQUIRE) == 0u) return;

    uint32_t raw = 0;
    if (readRaw(&raw) != 0) {
        __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
        return;
    }
    clock_sec_t now_sec = 0;
    clock_usec_t now_usec = 0;
    clock_get_calendar_microtime(&now_sec, &now_usec);
    const int64_t now_wall = (int64_t)now_sec;
    uint8_t rec[NUWA_RTC_RECORD_BYTES];
    const bool have_record = readOffsetFile(rec);
    int64_t offset = 0, wall = 0;
    const nuwa_rtc_plan_t plan = nuwa_rtc_boot_plan(have_record, rec, raw, now_wall, &offset, &wall);

    unsigned write_fail = 0;
    if (plan == NUWA_RTC_PLAN_RESTORE || plan == NUWA_RTC_PLAN_RESTORE_REBASE) {
        if (wall > now_wall) {
            __atomic_fetch_add(&gSelfSet, 1u, __ATOMIC_ACQ_REL);
            clock_set_calendar_microtime((clock_sec_t)wall, 0);
            __atomic_fetch_sub(&gSelfSet, 1u, __ATOMIC_ACQ_REL);
        }
        adoptOffset(offset);
        __atomic_store_n(&gPersistedGen, __atomic_load_n(&gOffsetGen, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
        __atomic_store_n(&gRestored, 1u, __ATOMIC_RELEASE);
        if (plan == NUWA_RTC_PLAN_RESTORE_REBASE) {
            __atomic_store_n(&gStale, 1u, __ATOMIC_RELEASE);
            const uint32_t generation = __atomic_load_n(&gOffsetGen, __ATOMIC_ACQUIRE);
            if (!persistOffset(raw, offset, generation)) {
                __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
                write_fail = 1;
            }
        }
    } else if (plan == NUWA_RTC_PLAN_CALIBRATE) {
        if (have_record) __atomic_store_n(&gStale, 1u, __ATOMIC_RELEASE);
        adoptOffset(offset);
        __atomic_store_n(&gCalibrated, 1u, __ATOMIC_RELEASE);
        const uint32_t generation = __atomic_load_n(&gOffsetGen, __ATOMIC_ACQUIRE);
        if (!persistOffset(raw, offset, generation)) {
            __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
            write_fail = 1;
        }
    }

    for (;;) {
        const uint32_t sleep_ms = write_fail >= 5u ? 64000u : (2000u << write_fail);
        IOSleep(sleep_ms);
        uint32_t current_raw = 0;
        if (readRaw(&current_raw) != 0) {
            __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
            continue;
        }
        clock_sec_t current_sec = 0;
        clock_usec_t current_usec = 0;
        clock_get_calendar_microtime(&current_sec, &current_usec);
        const int64_t current_wall = (int64_t)current_sec;

        if (__atomic_load_n(&gHasOffset, __ATOMIC_ACQUIRE) == 0u) {
            if (!nuwa_rtc_wall_plausible(current_wall)) continue;
            const int64_t next_offset = current_wall - (int64_t)current_raw;
            if (!nuwa_rtc_offset_in_range(next_offset)) continue;
            uint8_t check[NUWA_RTC_RECORD_BYTES];
            if (!nuwa_rtc_encode_record(check, current_raw, next_offset)) continue;
            adoptOffset(next_offset);
            __atomic_store_n(&gCalibrated, 1u, __ATOMIC_RELAXED);
            const uint32_t generation = __atomic_load_n(&gOffsetGen, __ATOMIC_ACQUIRE);
            if (!persistOffset(current_raw, next_offset, generation)) {
                __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
                ++write_fail;
            } else {
                write_fail = 0;
            }
            continue;
        }

        const int64_t current_offset = __atomic_load_n(&gOffset, __ATOMIC_ACQUIRE);
        const uint32_t current_generation = __atomic_load_n(&gOffsetGen, __ATOMIC_ACQUIRE);
        int64_t next_offset = current_offset;
        bool save = false;
        if (nuwa_rtc_should_save(current_wall, current_raw, current_offset, true, &next_offset) &&
            nuwa_rtc_offset_in_range(next_offset) &&
            nuwa_rtc_wall_plausible(next_offset + (int64_t)current_raw)) {
            adoptOffset(next_offset);
            save = true;
        }
        const uint32_t persisted_generation = __atomic_load_n(&gPersistedGen, __ATOMIC_ACQUIRE);
        if (save || persisted_generation != current_generation) {
            const int64_t offset_now = __atomic_load_n(&gOffset, __ATOMIC_ACQUIRE);
            const uint32_t generation_now = __atomic_load_n(&gOffsetGen, __ATOMIC_ACQUIRE);
            if (!nuwa_rtc_wall_plausible(offset_now + (int64_t)current_raw) ||
                !persistOffset(current_raw, offset_now, generation_now)) {
                __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
                ++write_fail;
            } else {
                write_fail = 0;
            }
        } else {
            write_fail = 0;
        }
    }
}

void startPersistThread() {
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gThreadStarted, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(rtcPersistThread, nullptr, &thread) == KERN_SUCCESS && thread) {
        thread_deallocate(thread);
    } else {
        __atomic_fetch_add(&gErrs, 1u, __ATOMIC_RELAXED);
    }
}

}  // namespace

extern "C" void sheng_board_clock_probe(void) {
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gProbed, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    uint32_t enabled = 1;
    PE_parse_boot_argn("nuwa-rtc", &enabled, (int)sizeof(enabled));
    if (enabled == 0u) {
        __atomic_store_n(&gEnabled, 0u, __ATOMIC_RELEASE);
        return;
    }
    __atomic_store_n(&gEnabled, 1u, __ATOMIC_RELEASE);
    (void)openArbiter();
    registerClock();
    startPersistThread();
}

// The boot log's existing weak sheng_board_clock_row call prints this row without a BootLog.c edit.
extern "C" unsigned sheng_board_clock_row(char *row, unsigned size) {
    if (!row || size < 2u) return 0u;
    uint32_t state = 0;
    if (__atomic_load_n(&gEnabled, __ATOMIC_ACQUIRE) != 0u) state |= 1u;
    if (__atomic_load_n(&gRegistered, __ATOMIC_ACQUIRE) != 0u) state |= 2u;
    if (__atomic_load_n(&gReady, __ATOMIC_ACQUIRE) != 0u) state |= 4u;
    if (__atomic_load_n(&gThreadStarted, __ATOMIC_ACQUIRE) != 0u) state |= 8u;
    if (__atomic_load_n(&gRestored, __ATOMIC_ACQUIRE) != 0u) state |= 0x10u;
    if (__atomic_load_n(&gCalibrated, __ATOMIC_ACQUIRE) != 0u) state |= 0x20u;
    if (__atomic_load_n(&gStale, __ATOMIC_ACQUIRE) != 0u) state |= 0x40u;
    if (__atomic_load_n(&gHasOffset, __ATOMIC_ACQUIRE) != 0u) state |= 0x80u;
    const int written = snprintf(row, size,
        "[nuwa rtc] st=%x en=%u v=%x apids=%u rtc=%d/%d d=%u raw=%u rdraw=%u off=%lld has=%u gen=%u/%u restored=%u cal=%u stale=%u saves=%u errs=%u "
        "rd=%u/%u fr=%u/%u wr=%u/%u set=%u/%u/%u setlast=%u wall=%u rdw=%u",
        state, (unsigned)__atomic_load_n(&gEnabled, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gArbVersion, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gApids, __ATOMIC_RELAXED),
        (int)__atomic_load_n(&gRtc, __ATOMIC_RELAXED), (int)__atomic_load_n(&gRtcOwner, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gDataState, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gLastRaw, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gReadLastRaw, __ATOMIC_RELAXED),
        (long long)__atomic_load_n(&gOffset, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gHasOffset, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gPersistedGen, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gOffsetGen, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gRestored, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gCalibrated, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gStale, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gSaves, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gErrs, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gReadOk, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gReadFails, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gFileReadOk, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gFileReads, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gFileWriteOk, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gFileWrites, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gSetCalls, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gSetUpdates, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gSetSelf, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gSetLastSec, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gReadLastWall, __ATOMIC_RELAXED),
        (unsigned)__atomic_load_n(&gRawReads, __ATOMIC_RELAXED));
    if (written <= 0) {
        row[0] = '\0';
        return 0u;
    }
    const unsigned length = (unsigned)written;
    return length >= size ? size - 1u : length;
}
