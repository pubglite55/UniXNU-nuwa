// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// ADSP sensor protection domain (msm/adsp/sensor_pd) FastRPC reverse file service for the nuwa SM8550 port (S1.2).
// This is the kernel glue around drivers/QcomQshSensors/SensorsRpc.c + SensorsPack.c (UniXNU/QcomQshSensors c6d6e7a):
// the sensor PD reads its registry, configs, calibration and /sys/devices/soc0 from the AP through the GLINK channel
// "fastrpcglink-apps-dsp", which AudioProbe already owns for the static audiopd request. Rather than registering a
// second channel (AdspProbe kClients=4 is full and QcomGlink matches remote OPEN by name), this file chains an rx hook
// and a state hook onto audio's channel through the nuwa_fastrpc_* exports in AudioProbe.cpp.
// Lock-free on the GLINK thread: receive()/stateChanged() only store into the core's lock-free rings/atomics and wake
// the owner thread (QSH #3: no IOLock in the ADSP callback path). One dedicated kernel thread owns the RPC state machine.
// Default off: started only when the sensors= bitmask carries 0x100 (nuwa_sensors_probe_start). All device-only
// constants (arena PA, context bank, SMMU streams) are provisional; see porting.toml for the pending phone checks.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <mach/vm_param.h>
#include <sys/types.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <pexpert/pexpert.h>
#include "AppsSmmuLock.h"

extern "C" int vn_rdwr(enum uio_rw rw, struct vnode *vp, caddr_t base, int len, off_t offset, enum uio_seg segflg, int ioflg,
                       kauth_cred_t cred, int *aresid, proc_t p);
extern "C" {
#include "ShengAdsp.h"
#include "SmmuBypass.h"
#include "SensorsRpc.h"
#include "NuwaSensorsProbe.h"
/* AudioProbe.cpp: the shared fastrpcglink-apps-dsp channel, its rx/state hook chain and up state. */
ShengAdspChannel *nuwa_fastrpc_channel(void);
int nuwa_fastrpc_send(ShengAdspChannel *channel, const void *data, uint32_t length);
int nuwa_fastrpc_up(void);
void nuwa_fastrpc_set_rx(void (*fn)(void *, const uint8_t *, uint32_t));
void nuwa_fastrpc_set_state(void (*fn)(void *, int));
int nuwa_sensors_rpc_start(uint32_t log_level);
}

namespace {
/* FastRPC/SMMU page granularity: the wire protocol in SensorsRpc.c addresses 4 KiB pages (kPage = 0x1000), so the
 * arena, bounce buffer and SMMU window are checked at 4 KiB rather than the 16 KiB fuxi CPU page. */
constexpr uint64_t kFastRpcPage = 0x1000ULL;
constexpr uint64_t kPageMask = kFastRpcPage - 1ULL;

/* Provisional device facts (fuxi values carried over, to be confirmed on the phone; see porting.toml):
 * - kArenaPa 0xd0800000..0xd1000000 (8 MiB) sits in the low DRAM gap 0xCCF80000..0xD8000000 the audio buffer also
 *   uses; it does not overlap audio's 0xd0000000..0xd0010000. sensors-rpc-pa overrides it at boot without touching
 *   board.toml.
 * - kBank 4 (cb11) and kStreams {0x1004, 0x1084, 0x1064}: kalama.dtsi has 0x1004/0x1064; prepare() only requires the
 *   first stream's pass-through (mask bit 0).
 * - kSmmuPhys/kSmmuSize cover the apps SMMU MMIO window AudioProbe also maps (0x15000000, TB_APPS_SMMU_SIZE 0xd0000). */
constexpr uint64_t kArenaPa = 0xd0800000ULL;
constexpr uint32_t kBank = 4u;
constexpr uint64_t kSmmuPhys = 0x15000000ULL, kSmmuSize = 0xd0000ULL;
constexpr uint16_t kStreams[] = {0x1004u, 0x1084u, 0x1064u};
/* S1.3 stages the pack under the addon firmware directory (firmware_tools requires the firmware/ prefix); the second
 * path is a writable bring-up fallback. Both are opened read-only (FREAD | O_NOFOLLOW). */
const char kPackAddon[] = "/private/var/ngpu/firmware/sensors/pack.bin";
const char kPackFallback[] = "/private/var/db/nuwa-sensors/pack.bin";
const char *gActivePack = kPackAddon;
uint64_t gArenaPa = kArenaPa;
volatile int32_t gPackState = SsrPackNotYet;

static_assert((kArenaPa & kPageMask) == 0, "FastRPC arena PA must be 4 KiB aligned");
static_assert((SSR_ARENA_BYTES & (uint32_t)kPageMask) == 0, "FastRPC arena size must be 4 KiB aligned");
static_assert((SSR_BOUNCE & (uint32_t)kPageMask) == 0, "FastRPC bounce size must be 4 KiB aligned");
static_assert((kSmmuPhys & kPageMask) == 0 && (kSmmuSize & kPageMask) == 0, "SMMU MMIO must be 4 KiB aligned");

SsrCore *gCore;
IOMemoryMap *gArena;
volatile uint32_t gPending;

uint64_t nowMs(void *) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ull;
}

// Lock-free wakeup: receive() and stateChanged() run synchronously on the high-priority ADSP GLINK pump thread
// (shared with audio) and must never acquire a blocking IOLock.
void wake() {
    __atomic_store_n(&gPending, 1u, __ATOMIC_SEQ_CST);
    thread_wakeup((event_t)&gPending);
}

void receive(void *, const uint8_t *data, uint32_t length) {
    SsrCore *core = gCore;
    if (!core || !data || length < 12 || data[0] != SSR_PD_SENSORS) return;
    ssr_core_receive(core, data, length);
    wake();
}

void stateChanged(void *, int up) {
    SsrCore *core = gCore;
    if (!core) return;
    ssr_core_channel(core, up);
    wake();
}

int send(void *, const uint8_t *m, uint32_t n) { return nuwa_fastrpc_send(nuwa_fastrpc_channel(), m, n) ? -1 : 0; }

void waitFor(void *, uint32_t ms) {
    if (__atomic_exchange_n(&gPending, 0u, __ATOMIC_SEQ_CST)) return;
    uint64_t deadline = 0;
    clock_interval_to_deadline(ms ? ms : 1u, kMillisecondScale, &deadline);
    assert_wait_deadline((event_t)&gPending, THREAD_UNINT, deadline);
    if (__atomic_exchange_n(&gPending, 0u, __ATOMIC_SEQ_CST)) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return;
    }
    (void)thread_block(THREAD_CONTINUE_NULL);
    (void)__atomic_exchange_n(&gPending, 0u, __ATOMIC_ACQ_REL);
}

void trace(void *, const char *line) { if (line) { IOLog("%s\n", line); } }
void publish(void *) { __asm__ volatile("dsb sy" ::: "memory"); }

uint32_t smmuRd(void *ctx, unsigned o) { return *reinterpret_cast<volatile uint32_t *>(reinterpret_cast<uintptr_t>(ctx) + o); }
void smmuWr(void *ctx, unsigned o, uint32_t v) {
    *reinterpret_cast<volatile uint32_t *>(reinterpret_cast<uintptr_t>(ctx) + o) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

// Once before the first attach: put the sensor PD's streams in pass-through and return 0 when the first stream
// (0x1004, mask bit 0) is mapped. The SMMU planner has no lock; by now the boot's other users are long done.
int prepare(void *) {
    const uint64_t alignedPhys = kSmmuPhys & ~kPageMask;
    const uint64_t pageOff = kSmmuPhys & kPageMask;
    const uint64_t alignedSize = (pageOff + kSmmuSize + kPageMask) & ~kPageMask;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(alignedPhys, alignedSize, kIODirectionInOut);
    IOMemoryMap *map = md ? md->map(kIOMapInhibitCache) : nullptr;
    OSSafeReleaseNULL(md);
    if (!map) return -12;
    uint32_t mask = 0;
    const char *why = "";
    {
        AppsSmmuLock lock;
        if (!lock.ready()) {
            map->release();
            IOLog("[nuwa-sensors] rpc smmu lock busy\n");
            return -16;
        }
        struct smmu_io io = {reinterpret_cast<void *>(map->getVirtualAddress() + pageOff), smmuRd, smmuWr};
        for (unsigned i = 0; i < sizeof kStreams / sizeof *kStreams; ++i) {
            struct smmu_plan plan = smmu_plan_bypass(&io, kStreams[i], gArenaPa, SSR_ARENA_BYTES);
            const char *e = plan.error ? plan.error : smmu_configure_bypass(&io, &plan, kStreams[i]);
            if (!e) mask |= 1u << i; else why = e;
        }
    }
    map->release();
    IOLog("[nuwa-sensors] rpc smmu pass-through mask %#x %s\n", mask, why);
    return (mask & 1u) ? 0 : -5;
}

int packSize(void *, uint64_t *size) {
    vfs_context_t ctx = vfs_context_create(nullptr);
    if (!ctx) return SsrPackError;
    static const char *const kPaths[] = {kPackAddon, kPackFallback};
    vnode_t vp = nullptr;
    int err = ENOENT;
    for (unsigned i = 0; i < 2; ++i) {
        err = vnode_open(kPaths[i], FREAD | O_NOFOLLOW, 0, 0, &vp, ctx);
        if (!err) { gActivePack = kPaths[i]; break; }
        if (err != ENOENT) break;
    }
    int rc = err == ENOENT ? SsrPackNotYet : err ? SsrPackError : SsrPackOk;
    if (!err) {
        struct vnode_attr va;
        VATTR_INIT(&va);
        VATTR_WANTED(&va, va_data_size);
        if (vnode_getattr(vp, &va, ctx) || !VATTR_IS_SUPPORTED(&va, va_data_size)) rc = SsrPackError;
        else *size = va.va_data_size;
        vnode_close(vp, FREAD, ctx);
    }
    vfs_context_rele(ctx);
    gPackState = rc;
    return rc;
}

int packRead(void *, uint64_t offset, void *to, uint32_t length) {
    if (!length) return 0;
    vfs_context_t ctx = vfs_context_create(nullptr);
    if (!ctx) return -1;
    vnode_t vp = nullptr;
    int err = vnode_open(gActivePack, FREAD | O_NOFOLLOW, 0, 0, &vp, ctx);
    int resid = 0;
    if (!err) {
        err = vn_rdwr(UIO_READ, vp, (caddr_t)to, (int)length, (off_t)offset, UIO_SYSSPACE, IO_NOAUTH,
                      vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
        vnode_close(vp, FREAD, ctx);
    }
    vfs_context_rele(ctx);
    return (!err && !resid) ? 0 : -1;
}

void *alloc(void *, uint32_t bytes) { return bytes ? IOMallocZero(bytes) : nullptr; }

void publishStatus() {
    const SsrCore *core = gCore;
    if (!core) return;
    const SsrStatus &s = core->status;
    native_sensors_rpc[0] = s.stage;
    native_sensors_rpc[1] = s.error;
    native_sensors_rpc[2] = (int32_t)s.calls;
    native_sensors_rpc[3] = (int32_t)s.opens;
    native_sensors_rpc[4] = (int32_t)s.missing;
    native_sensors_rpc[5] = (int32_t)s.refused;
    native_sensors_rpc[6] = (int32_t)s.bytes;
    native_sensors_rpc[7] = (int32_t)s.heap_used;
    native_sensors_rpc[8] = gPackState;
    native_sensors_rpc[9] = nuwa_fastrpc_up();
}

void rpcThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nuwa-sensors-rpc");
    ShengAdspChannel *ch = nullptr;
    // AudioProbe opens fastrpcglink-apps-dsp in its audio thread (audio=5); wait up to 180 s like the fuxi glue.
    for (int i = 0; i < 1800 && !(ch = nuwa_fastrpc_channel()); ++i) IOSleep(100);
    if (!ch) {
        IOLog("[nuwa-sensors] rpc: no fastrpc channel after 180 s\n");
        native_sensors_rpc[0] = -1;
        native_sensors_rpc[1] = -2;
        thread_terminate(current_thread());
        return;
    }
    nuwa_fastrpc_set_rx(receive);
    nuwa_fastrpc_set_state(stateChanged);
    ssr_core_channel(gCore, nuwa_fastrpc_up() ? 1 : 0);
    wake();
    IOLog("[nuwa-sensors] rpc thread on fastrpcglink-apps-dsp (up %d)\n", nuwa_fastrpc_up());
    for (;;) {
        publishStatus();
        if (!ssr_core_step(gCore)) break;
        publishStatus();
    }
    IOLog("[nuwa-sensors] rpc stopped stage %d err %d calls %u opens %u missing %u refused %u note %s\n",
          (int)gCore->status.stage, (int)gCore->status.error, gCore->status.calls, gCore->status.opens,
          gCore->status.missing, gCore->status.refused, gCore->status.note);
    thread_terminate(current_thread());
}
}  // namespace

extern "C" int nuwa_sensors_rpc_start(uint32_t log_level) {
    if (gCore) return 0;
    for (unsigned i = 0; i < 10; ++i) native_sensors_rpc[i] = 0;
    uint64_t pa = kArenaPa;
    if (PE_parse_boot_argn("sensors-rpc-pa", &pa, sizeof pa) && pa) gArenaPa = pa;
    else gArenaPa = kArenaPa;
    // SSR_ARENA_BYTES and SSR_BOUNCE 4 KiB alignment is statically enforced above; checking them in
    // a runtime logical '||' trips Apple Clang -Werror,-Wconstant-logical-operand.
    if ((gArenaPa & kPageMask) != 0 ||
        gArenaPa >= 0x100000000ULL || gArenaPa > 0x100000000ULL - SSR_ARENA_BYTES) {
        IOLog("[nuwa-sensors] rpc bad arena %#llx\n", gArenaPa);
        native_sensors_rpc[0] = -1;
        native_sensors_rpc[1] = -22;
        return -22;
    }
    IODeviceMemory *d = IODeviceMemory::withRange(gArenaPa, SSR_ARENA_BYTES);
    gArena = d ? d->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
    OSSafeReleaseNULL(d);
    gCore = static_cast<SsrCore *>(IOMallocZero(sizeof(SsrCore)));
    uint8_t *bounce = static_cast<uint8_t *>(IOMallocZero(SSR_BOUNCE));
    if (!gArena || !gCore || !bounce) {
        IOLog("[nuwa-sensors] rpc setup failed (arena %p core %p bounce %p)\n", gArena, gCore, bounce);
        gCore = nullptr;
        native_sensors_rpc[0] = -1;
        native_sensors_rpc[1] = -12;
        return -12;
    }
    volatile uint8_t *a = reinterpret_cast<volatile uint8_t *>(gArena->getVirtualAddress());
    for (uint32_t i = 0; i < SSR_ARENA_BYTES; ++i) a[i] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    static const SsrOps kOps = {nullptr, nowMs, send, waitFor, trace, publish, prepare, packSize, packRead, alloc};
    const SsrConfig cfg = {reinterpret_cast<uint8_t *>(gArena->getVirtualAddress()), gArenaPa, SSR_ARENA_BYTES, bounce,
                           4242, kBank, log_level};
    ssr_core_init(gCore, &kOps, &cfg);
    thread_t th = nullptr;
    if (kernel_thread_start(rpcThread, nullptr, &th) != KERN_SUCCESS) {
        IOLog("[nuwa-sensors] rpc thread start failed\n");
        gCore = nullptr;
        native_sensors_rpc[0] = -1;
        native_sensors_rpc[1] = -12;
        return -12;
    }
    thread_deallocate(th);
    IOLog("[nuwa-sensors] rpc service started (arena %#llx size %#x bank %u log %u)\n", gArenaPa, SSR_ARENA_BYTES,
          kBank, log_level);
    return 0;
}
