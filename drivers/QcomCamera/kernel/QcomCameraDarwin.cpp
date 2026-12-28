/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCameraDarwin.cpp - XNU/IOKit kernel bridge for SM8550 cameras (nuwa 4-stream, sheng 2-stream).
 *
 * Uses:
 *   - IODeviceMemory for CAMSS/CAMCC/GCC/TLMM/APPS_RSC/APPS_SMMU/CMD_DB MMIO mappings.
 *   - IOBufferMemoryDescriptor with 16K-page-compatible 40-bit-safe (<=1 TiB, 256B-aligned)
 *     shared ping-pong DMA buffers (~11.2 MiB x 2).
 *   - AppsSmmuLock weak hooks to serialize APPS SMMU stream programming across drivers.
 *   - armcpu_spi_attach weak hook for CSID_LITE0 (SPI 605 -> INTID 637) and
 *     CSID_LITE1 (SPI 376 -> INTID 408) hardware interrupts (edge-rising).
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <kern/clock.h>
#include <string.h>

#include "QcomCameraDarwin.h"
#include "../../../package/NuwaMmRails.h"

extern "C" {
bool sm8550_apps_smmu_lock(void) __attribute__((weak_import));
void sm8550_apps_smmu_unlock(void) __attribute__((weak_import));
int  armcpu_spi_attach(uint32_t spi, bool level, void (*handler)(void *), void *ctx,
                       uint32_t *out_intid, uint64_t *out_flags) __attribute__((weak_import));
volatile int32_t native_camera_stats[QCOM_CAMERA_STATS_COUNT];
}

namespace {

constexpr uint64_t kDmaMask40      = 0x000000FFFFFFFF00ull; /* 40-bit PA, 256 B aligned */
constexpr uint32_t kDefaultTcsIdx  = 2u; /* Shared active TCS 2 (under AppsSmmuLock; TCS 1 is AdspProbe) */

struct MmioRegion {
    IOMemoryMap *map = nullptr;
    uintptr_t    va  = 0;
    size_t       sz  = 0;
};

struct DmaBuf {
    IOBufferMemoryDescriptor *desc  = nullptr;
    IOMemoryMap              *map   = nullptr;
    uint8_t                  *va    = nullptr;
    uint64_t                  pa    = 0;
    size_t                    bytes = 0;
};

struct CameraBridge {
    IOLock          *lock = nullptr;
    MmioRegion       reg[QCOM_CAM_REG_COUNT]{};
    MmioRegion       cmdDb{};
    DmaBuf           sharedDma[2]{};
    QcomCamPipeline  pipe{};
    uint32_t         irqIntid[QCOM_CAM_ACTIVE_STREAMS]{};
    bool             irqAttached[QCOM_CAM_ACTIVE_STREAMS]{};
    bool             initialized = false;
    volatile uint32_t frameSeq[QCOM_CAM_ACTIVE_STREAMS]{};
};

CameraBridge gCam;

/* Probe runs before publication; thereafter gCam.lock serializes all client
 * transitions. A second start that loses the shared DMA race must never
 * release another stream's vote. */
bool cameraRailsHeld;
bool cameraRailsGet()
{
    if (!cameraRailsHeld) cameraRailsHeld = nuwa_mm_rail_get(NUWA_MM_CLIENT_CAMERA) == 0;
    return cameraRailsHeld;
}

void cameraRailsPutIfIdle()
{
    if (!cameraRailsHeld) return;
    for (uint32_t i = 0; i < gCam.pipe.active_streams; ++i) {
        if (__atomic_load_n(&gCam.pipe.streams[i].streaming, __ATOMIC_ACQUIRE)) return;
    }
    nuwa_mm_rail_put(NUWA_MM_CLIENT_CAMERA);
    cameraRailsHeld = false;
}

void cameraIdle()
{
    qcom_cam_pipeline_idle(&gCam.pipe);
    cameraRailsPutIfIdle();
}

#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
inline size_t dcacheLineSize()
{
    uint64_t ctr = 0u;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15u);
    return line ? line : 64u;
}
#endif

inline void dcacheCleanInv(const void *addr, size_t len)
{
    if (!addr || len == 0u) return;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    const size_t line = dcacheLineSize();
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    for (; p < end; p += line) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)addr;
    (void)len;
#endif
}

inline void dcacheInval(const void *addr, size_t len)
{
    if (!addr || len == 0u) return;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    const size_t line = dcacheLineSize();
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~(line - 1u);
    const uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    for (; p < end; p += line) {
        __asm__ volatile("dc ivac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)addr;
    (void)len;
#endif
}

inline size_t frameInvalBytes(const QcomCamStreamState &s)
{
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s.sensor_id);
    if (d && d->raw_bytes > 0u && d->raw_bytes < s.dma_bytes) {
        return d->raw_bytes;
    }
    return s.dma_bytes;
}

uint32_t mmioRd32(void *ctx, uint32_t region, uint32_t off)
{
    auto *b = static_cast<CameraBridge *>(ctx);
    if (!b || region >= QCOM_CAM_REG_COUNT || !b->reg[region].va) return 0u;
    if (off + 4u > b->reg[region].sz) return 0u;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    const uint32_t v = *reinterpret_cast<volatile uint32_t *>(b->reg[region].va + off);
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    __asm__ volatile("dsb ld" ::: "memory");
#endif
    return v;
}

void mmioWr32(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    auto *b = static_cast<CameraBridge *>(ctx);
    if (!b || region >= QCOM_CAM_REG_COUNT || !b->reg[region].va) return;
    if (off + 4u > b->reg[region].sz) return;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    __asm__ volatile("dsb st" ::: "memory");
#endif
    *reinterpret_cast<volatile uint32_t *>(b->reg[region].va + off) = val;
#if defined(__aarch64__) && !defined(QCOM_CAM_HOST_STUB)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

void opsUdelay(void *, uint32_t us) { IODelay(us); }
void opsMsleep(void *, uint32_t ms) { IOSleep(ms); }

int opsSmmuLock(void *)
{
    if (&sm8550_apps_smmu_lock && &sm8550_apps_smmu_unlock) {
        return sm8550_apps_smmu_lock() ? 1 : 0;
    }
    return 1;
}

void opsSmmuUnlock(void *)
{
    if (&sm8550_apps_smmu_unlock) sm8550_apps_smmu_unlock();
}

bool mapRegion(MmioRegion &r, uint64_t pa, size_t sz)
{
    IODeviceMemory *mem = IODeviceMemory::withRange(pa, sz);
    if (!mem) return false;
    const IOOptionBits opts = static_cast<IOOptionBits>(kIOMapAnywhere) |
                              static_cast<IOOptionBits>(kIOMapInhibitCache);
    r.map = mem->map(opts);
    mem->release();
    if (!r.map) return false;
    r.va = static_cast<uintptr_t>(r.map->getVirtualAddress());
    r.sz = sz;
    return r.va != 0u;
}

void unmapRegion(MmioRegion &r)
{
    if (r.map) {
        r.map->release();
        r.map = nullptr;
    }
    r.va = 0u;
    r.sz = 0u;
}

bool allocSharedDma(DmaBuf &d, size_t bytes)
{
    const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                              static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    d.desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opts, bytes, kDmaMask40);
    if (!d.desc) return false;
    if (d.desc->prepare() != kIOReturnSuccess) {
        d.desc->release();
        d.desc = nullptr;
        return false;
    }
    IOByteCount segLen = 0u;
    const addr64_t pa = d.desc->getPhysicalSegment(0u, &segLen, static_cast<IOOptionBits>(kIOMemoryMapperNone));
    if (!pa || (pa & 0xFFull) != 0ull || segLen < bytes || pa + bytes > VFE780_MAX_PA) {
        d.desc->complete();
        d.desc->release();
        d.desc = nullptr;
        return false;
    }
    const IOOptionBits mopts = static_cast<IOOptionBits>(kIOMapAnywhere);
    d.map = d.desc->createMappingInTask(kernel_task, 0u, mopts);
    if (!d.map) {
        d.desc->complete();
        d.desc->release();
        d.desc = nullptr;
        return false;
    }
    d.va = reinterpret_cast<uint8_t *>(d.map->getVirtualAddress());
    d.pa = static_cast<uint64_t>(pa);
    d.bytes = bytes;
    if (!d.va) {
        d.map->release();
        d.map = nullptr;
        d.desc->complete();
        d.desc->release();
        d.desc = nullptr;
        d.pa = 0ull;
        d.bytes = 0u;
        return false;
    }
    memset(d.va, 0, bytes);
    dcacheCleanInv(d.va, bytes);
    return true;
}

void freeSharedDma(DmaBuf &d)
{
    if (d.map) {
        d.map->release();
        d.map = nullptr;
    }
    if (d.desc) {
        d.desc->complete();
        d.desc->release();
        d.desc = nullptr;
    }
    d.va = nullptr;
    d.pa = 0ull;
    d.bytes = 0u;
}

/* Ensure both ping-pong DMA buffers exist. Only missing slots are allocated (an
 * already-valid peer is never overwritten/leaked). If any allocation fails, the
 * whole pool is rolled back via freeSharedDma() so callers can retry cleanly. */
bool ensureSharedDma(size_t bytes)
{
    if (bytes == 0u) return false;
    for (uint32_t i = 0u; i < 2u; i++) {
        if (gCam.sharedDma[i].va) continue;
        if (!allocSharedDma(gCam.sharedDma[i], bytes)) {
            freeSharedDma(gCam.sharedDma[0]);
            freeSharedDma(gCam.sharedDma[1]);
            return false;
        }
    }
    return true;
}

inline int32_t statLoad32(volatile const uint32_t *p)
{
    return static_cast<int32_t>(__atomic_load_n(p, __ATOMIC_RELAXED));
}

inline int32_t statLoadI32(volatile const int32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}

inline void statStore(uint32_t idx, int32_t val)
{
    __atomic_store_n(&native_camera_stats[idx], val, __ATOMIC_RELAXED);
}

void syncStats()
{
    statStore(1, static_cast<int32_t>(gCam.pipe.bringup.rpmh_mask));
    statStore(2, static_cast<int32_t>(gCam.pipe.streams[0].probed));
    statStore(3, static_cast<int32_t>(gCam.pipe.streams[0].chip_id));
    statStore(4, static_cast<int32_t>(gCam.pipe.streams[0].probe_err));
    statStore(5, static_cast<int32_t>(gCam.pipe.streams[1].probed));
    statStore(6, static_cast<int32_t>(gCam.pipe.streams[1].chip_id));
    statStore(7, static_cast<int32_t>(gCam.pipe.streams[1].probe_err));
    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        statStore(8, static_cast<int32_t>(gCam.pipe.streams[2].probed));
        statStore(9, static_cast<int32_t>(gCam.pipe.streams[2].chip_id));
        statStore(16, static_cast<int32_t>(gCam.pipe.streams[2].probe_err));
        statStore(17, statLoad32(&gCam.pipe.streams[2].hw_frames));
        statStore(18, statLoad32(&gCam.pipe.streams[2].isr_count));
        statStore(19, static_cast<int32_t>(gCam.pipe.streams[3].probed));
        statStore(20, static_cast<int32_t>(gCam.pipe.streams[3].chip_id));
        statStore(21, static_cast<int32_t>(gCam.pipe.streams[3].probe_err));
        statStore(22, statLoad32(&gCam.pipe.streams[3].hw_frames));
        statStore(23, statLoad32(&gCam.pipe.streams[3].isr_count));
    } else {
        statStore(8, static_cast<int32_t>(gCam.pipe.depth_probed));
        statStore(9, static_cast<int32_t>(gCam.pipe.depth_chip_id));
        for (uint32_t i = 16U; i < QCOM_CAMERA_STATS_COUNT; i++) statStore(i, 0);
    }
    statStore(10, statLoad32(&gCam.pipe.streams[0].hw_frames));
    statStore(11, statLoad32(&gCam.pipe.streams[1].hw_frames));
    statStore(12, statLoad32(&gCam.pipe.streams[0].isr_count));
    statStore(13, statLoad32(&gCam.pipe.streams[1].isr_count));
    statStore(14, static_cast<int32_t>(gCam.pipe.smmu_cb));
    statStore(15, static_cast<int32_t>(gCam.pipe.cci0_ver));
}

void csidIrqDispatch(uint32_t lite_idx)
{
    const uint32_t region = lite_idx ? QCOM_CAM_REG_CSID_LITE1 : QCOM_CAM_REG_CSID_LITE0;
    /* The shared ping-pong DMA pool allows only one stream to hold DMA at a time,
     * and wide+tele share CSID_LITE0 while front+ultra share CSID_LITE1, so at most
     * one streaming stream matches a region (non-streaming matches return early
     * without consuming hardware status). */
    for (uint32_t i = 0U; i < gCam.pipe.active_streams; i++) {
        const QcomCamSensorDesc *d = qcom_cam_sensor_desc(gCam.pipe.streams[i].sensor_id);
        if (!d || d->csid_region != region) continue;
        int frameReady = 0;
        if (qcom_cam_pipeline_isr(&gCam.pipe, i, &frameReady) && frameReady) {
            __atomic_fetch_add(&gCam.frameSeq[i], 1u, __ATOMIC_RELEASE);
            thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&gCam.frameSeq[i])));
        }
    }
    syncStats();
}

void csidLite0Isr(void *) { csidIrqDispatch(0u); }
void csidLite1Isr(void *) { csidIrqDispatch(1u); }

bool mapAllHardware()
{
    struct RegEntry { uint32_t id; uint64_t pa; size_t sz; };
    static const RegEntry kRegs[] = {
        { QCOM_CAM_REG_APPS_RSC,     SM8550_CAM_PA_APPS_RSC,     SM8550_CAM_SZ_APPS_RSC },
        { QCOM_CAM_REG_GCC,          SM8550_CAM_PA_GCC,          SM8550_CAM_SZ_GCC },
        { QCOM_CAM_REG_TLMM,         SM8550_CAM_PA_TLMM,         SM8550_CAM_SZ_TLMM },
        { QCOM_CAM_REG_CAMCC,        SM8550_CAM_PA_CAMCC,        SM8550_CAM_SZ_CAMCC },
        { QCOM_CAM_REG_CCI0,         SM8550_CAM_PA_CCI0,         SM8550_CAM_SZ_CCI },
        { QCOM_CAM_REG_CCI1,         SM8550_CAM_PA_CCI1,         SM8550_CAM_SZ_CCI },
        { QCOM_CAM_REG_CSIPHY2,      SM8550_CAM_PA_CSIPHY2,      SM8550_CAM_SZ_CSIPHY },
        { QCOM_CAM_REG_CSIPHY3,      SM8550_CAM_PA_CSIPHY3,      SM8550_CAM_SZ_CSIPHY },
        { QCOM_CAM_REG_CSIPHY4,      SM8550_CAM_PA_CSIPHY4,      SM8550_CAM_SZ_CSIPHY },
        { QCOM_CAM_REG_CSIPHY5,      SM8550_CAM_PA_CSIPHY5,      SM8550_CAM_SZ_CSIPHY },
        { QCOM_CAM_REG_CSID_LITE0,   SM8550_CAM_PA_CSID_LITE0,   SM8550_CAM_SZ_CSID_LITE },
        { QCOM_CAM_REG_CSID_LITE1,   SM8550_CAM_PA_CSID_LITE1,   SM8550_CAM_SZ_CSID_LITE },
        { QCOM_CAM_REG_VFE_LITE0,    SM8550_CAM_PA_VFE_LITE0,    SM8550_CAM_SZ_VFE_LITE },
        { QCOM_CAM_REG_VFE_LITE1,    SM8550_CAM_PA_VFE_LITE1,    SM8550_CAM_SZ_VFE_LITE },
        { QCOM_CAM_REG_APPS_SMMU,    SM8550_CAM_PA_APPS_SMMU,    SM8550_CAM_SZ_APPS_SMMU },
        { QCOM_CAM_REG_CSID_WRAPPER, SM8550_CAM_PA_CSID_WRAPPER, SM8550_CAM_SZ_CSID_WRAPPER },
    };
    for (const auto &e : kRegs) {
        if (!mapRegion(gCam.reg[e.id], e.pa, e.sz)) return false;
    }
    return mapRegion(gCam.cmdDb, SM8550_CAM_PA_CMD_DB, SM8550_CAM_SZ_CMD_DB);
}

void unmapAllHardware()
{
    for (uint32_t i = 0; i < QCOM_CAM_REG_COUNT; i++) unmapRegion(gCam.reg[i]);
    unmapRegion(gCam.cmdDb);
}

} // namespace

extern "C" int qcom_camera_probe(void)
{
    if (gCam.initialized) return 0;
    gCam.lock = IOLockAlloc();
    if (!gCam.lock) {
        native_camera_stats[0] = -1;
        return -1;
    }
    if (!mapAllHardware()) {
        unmapAllHardware();
        IOLockFree(gCam.lock);
        gCam.lock = nullptr;
        native_camera_stats[0] = -2;
        return -2;
    }

    uint8_t *dbCopy = static_cast<uint8_t *>(IOMallocData(SM8550_CAM_SZ_CMD_DB));
    if (!dbCopy) {
        unmapAllHardware();
        IOLockFree(gCam.lock);
        gCam.lock = nullptr;
        native_camera_stats[0] = -3;
        return -3;
    }
    for (uint32_t off = 0u; off < SM8550_CAM_SZ_CMD_DB; off += 4u) {
        const uint32_t w = *reinterpret_cast<volatile uint32_t *>(gCam.cmdDb.va + off);
        memcpy(dbCopy + off, &w, 4u);
    }

    const QcomCamOps ops = {
        &gCam,
        mmioRd32,
        mmioWr32,
        opsUdelay,
        opsMsleep,
        nullptr,
        nullptr,
        opsSmmuLock,
        opsSmmuUnlock,
    };
    qcom_cam_pipeline_init(&gCam.pipe, &ops);

    const int rc = cameraRailsGet()
        ? qcom_cam_pipeline_bringup(&gCam.pipe, dbCopy, SM8550_CAM_SZ_CMD_DB, kDefaultTcsIdx) : -1;
    IOFreeData(dbCopy, SM8550_CAM_SZ_CMD_DB);
    if (rc != 0) {
        cameraRailsPutIfIdle();
        native_camera_stats[0] = -10 + rc;
        syncStats();
        unmapAllHardware();
        IOLockFree(gCam.lock);
        gCam.lock = nullptr;
        return rc;
    }
    native_camera_stats[0] = 1;

    /* Pre-allocate shared 40-bit ping-pong DMA pool (immune to runtime fragmentation).
     * Explicit non-fatal failure handling: ensureSharedDma() rolls back any partial
     * allocation (no leak) and leaves both slots empty; stage 3 records that the
     * pool is missing and qcom_camera_start() retries lazily (-2 if still failing). */
    const size_t dmaBytes = static_cast<size_t>(qcom_cam_sensor_dma_bytes());
    const bool dmaPreallocated = ensureSharedDma(dmaBytes);

    /* Attach hardware CSID_LITE interrupts (GIC INTID = SPI + 32, edge-rising per sm8550.dtsi). */
    if (&armcpu_spi_attach) {
        uint64_t flags = 0u;
        if (armcpu_spi_attach(32u + SM8550_CAM_SPI_CSID_LITE0, true, csidLite0Isr, nullptr,
                              &gCam.irqIntid[0], &flags) == 0) {
            gCam.irqAttached[0] = true;
        }
        if (armcpu_spi_attach(32u + SM8550_CAM_SPI_CSID_LITE1, true, csidLite1Isr, nullptr,
                              &gCam.irqIntid[1], &flags) == 0) {
            gCam.irqAttached[1] = true;
        }
    }

    /* Park both sensors safely in low-power reset with MCLK2/MCLK4 gated until streaming starts */
    cameraIdle();
    gCam.initialized = true;
    statStore(0, dmaPreallocated ? 2 : 3);
    syncStats();
    return 0;
}

extern "C" void qcom_camera_shutdown(void)
{
    if (!gCam.initialized && !gCam.lock) return;
    if (gCam.lock) IOLockLock(gCam.lock);
    cameraIdle();
    freeSharedDma(gCam.sharedDma[0]);
    freeSharedDma(gCam.sharedDma[1]);
    unmapAllHardware();
    gCam.initialized = false;
    IOLock *lk = gCam.lock;
    gCam.lock = nullptr;
    if (lk) {
        IOLockUnlock(lk);
        IOLockFree(lk);
    }
    native_camera_stats[0] = 0;
}

extern "C" int qcom_camera_start(uint32_t idx)
{
    if (!gCam.initialized || idx >= gCam.pipe.active_streams) return -1;
    const size_t dmaBytes = static_cast<size_t>(qcom_cam_sensor_dma_bytes());
    IOLockLock(gCam.lock);
    if (__atomic_load_n(&gCam.pipe.streams[idx].streaming, __ATOMIC_ACQUIRE) != 0) {
        /* Already streaming: idempotent success without re-attaching or zeroing
         * the live ping-pong DMA buffers / resetting frame state. */
        IOLockUnlock(gCam.lock);
        return 0;
    }
    if (!ensureSharedDma(dmaBytes)) {
        IOLockUnlock(gCam.lock);
        return -2;
    }
    if (statLoadI32(&native_camera_stats[0]) == 3) statStore(0, 2); /* lazy DMA retry succeeded */
    if (!cameraRailsGet()) {
        IOLockUnlock(gCam.lock);
        return -1;
    }
    const int arc = qcom_cam_pipeline_attach_dma(
        &gCam.pipe, idx,
        gCam.sharedDma[0].va, gCam.sharedDma[0].pa,
        gCam.sharedDma[1].va, gCam.sharedDma[1].pa,
        static_cast<uint32_t>(dmaBytes), 1);
    if (arc != 0) {
        cameraRailsPutIfIdle();
        IOLockUnlock(gCam.lock);
        return arc;
    }
    memset(gCam.sharedDma[0].va, 0, dmaBytes);
    memset(gCam.sharedDma[1].va, 0, dmaBytes);
    dcacheCleanInv(gCam.sharedDma[0].va, dmaBytes);
    dcacheCleanInv(gCam.sharedDma[1].va, dmaBytes);
    const int rc = qcom_cam_pipeline_start(&gCam.pipe, idx);
    if (rc != 0) cameraRailsPutIfIdle();
    syncStats();
    IOLockUnlock(gCam.lock);
    return rc;
}

extern "C" int qcom_camera_phase2_open(uint32_t idx, int32_t *out_probe, int32_t *out_start,
                                       uint32_t *out_probe_err, uint32_t *out_sensor_err)
{
    const int pr = gCam.initialized ? 0 : qcom_camera_probe();
    if (out_probe) *out_probe = pr;
    if (pr != 0 || !gCam.initialized) {
        const int fail = (pr != 0) ? pr : -1;
        if (out_start) *out_start = fail;
        if (out_probe_err) *out_probe_err = 0u;
        if (out_sensor_err) *out_sensor_err = 0u;
        return fail;
    }
    const int sr = qcom_camera_start(idx);
    if (out_start) *out_start = sr;
    uint32_t pe = 0u;
    uint32_t se = 0u;
    if (gCam.lock && idx < gCam.pipe.active_streams) {
        IOLockLock(gCam.lock);
        pe = gCam.pipe.streams[idx].probe_err;
        se = gCam.pipe.streams[idx].sensor_wr_err;
        IOLockUnlock(gCam.lock);
    }
    if (out_probe_err) *out_probe_err = pe;
    if (out_sensor_err) *out_sensor_err = se;
    return sr;
}

extern "C" void qcom_camera_stop(uint32_t idx)
{
    if (!gCam.initialized || idx >= gCam.pipe.active_streams) return;
    IOLockLock(gCam.lock);
    qcom_cam_pipeline_stop(&gCam.pipe, idx);
    cameraRailsPutIfIdle();
    syncStats();
    IOLockUnlock(gCam.lock);
}

extern "C" void qcom_camera_idle(void)
{
    if (!gCam.initialized) return;
    IOLockLock(gCam.lock);
    cameraIdle();
    syncStats();
    IOLockUnlock(gCam.lock);
}

extern "C" int qcom_camera_copy_nv12(uint32_t idx, uint8_t *nv12_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!gCam.initialized || idx >= gCam.pipe.active_streams || !nv12_dst) return -1;
    IOLockLock(gCam.lock);
    uint32_t bufIdx = 0u;
    const int snap = qcom_cam_pipeline_ready_buf(&gCam.pipe, idx, &bufIdx);
    if (snap != 0) {
        IOLockUnlock(gCam.lock);
        return snap;
    }
    const QcomCamStreamState &s = gCam.pipe.streams[idx];
    uint8_t *const src = s.dma_va[bufIdx & 1u];
    if (!src) {
        IOLockUnlock(gCam.lock);
        return -2;
    }
    /* Invalidate/copy the same snapshotted buffer index; the ISR may still publish
     * a newer ready frame concurrently (atomics guarantee a coherent index pair;
     * a two-buffer overwrite during a long copy remains a documented limitation). */
    dcacheInval(src, frameInvalBytes(s));
    const int rc = qcom_cam_pipeline_copy_nv12_idx(&gCam.pipe, idx, bufIdx, nv12_dst, dst_w, dst_h);
    IOLockUnlock(gCam.lock);
    return rc;
}

extern "C" int qcom_camera_copy_yuy2(uint32_t idx, uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!gCam.initialized || idx >= gCam.pipe.active_streams || !yuy2_dst) return -1;
    IOLockLock(gCam.lock);
    uint32_t bufIdx = 0u;
    const int snap = qcom_cam_pipeline_ready_buf(&gCam.pipe, idx, &bufIdx);
    if (snap != 0) {
        IOLockUnlock(gCam.lock);
        return snap;
    }
    const QcomCamStreamState &s = gCam.pipe.streams[idx];
    uint8_t *const src = s.dma_va[bufIdx & 1u];
    if (!src) {
        IOLockUnlock(gCam.lock);
        return -2;
    }
    dcacheInval(src, frameInvalBytes(s));
    const int rc = qcom_cam_pipeline_copy_yuy2_idx(&gCam.pipe, idx, bufIdx, yuy2_dst, dst_w, dst_h);
    IOLockUnlock(gCam.lock);
    return rc;
}

extern "C" int qcom_camera_copy_raw_new(uint32_t idx, uint8_t *dst, uint32_t dst_cap,
                                   uint32_t *out_width, uint32_t *out_height,
                                   uint32_t *out_stride, uint32_t *out_bayer,
                                   uint32_t *out_bytes, uint64_t *seq)
{
    if (!gCam.initialized || idx >= gCam.pipe.active_streams || !dst) return -1;
    IOLockLock(gCam.lock);
    const QcomCamStreamState &s = gCam.pipe.streams[idx];
    const uint64_t stamp = __atomic_load_n(&s.ready_token, __ATOMIC_ACQUIRE);
    const uint32_t bufIdx = static_cast<uint32_t>(stamp & 1ULL);
    if (!stamp || (seq && *seq >= (stamp >> 1)) ||
        !__atomic_load_n(&s.streaming, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&s.capture_armed, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(gCam.lock);
        return -2;
    }
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s.sensor_id);
    uint8_t *const src = s.dma_va[bufIdx & 1u];
    if (!d || !src || s.dma_bytes < d->raw_bytes || dst_cap < d->raw_bytes) {
        IOLockUnlock(gCam.lock);
        return -3;
    }
    dcacheInval(src, d->raw_bytes);
    memcpy(dst, src, d->raw_bytes);
    /* The ISR does not take gCam.lock. Never publish a copy that raced a flip. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (stamp != __atomic_load_n(&s.ready_token, __ATOMIC_ACQUIRE)) {
        IOLockUnlock(gCam.lock);
        return -2;
    }
    if (seq) *seq = stamp >> 1;
    if (out_width) *out_width = d->raw_width;
    if (out_height) *out_height = d->raw_height;
    if (out_stride) *out_stride = d->raw_stride;
    if (out_bayer) *out_bayer = static_cast<uint32_t>(d->bayer_fmt);
    if (out_bytes) *out_bytes = d->raw_bytes;
    IOLockUnlock(gCam.lock);
    return 0;
}

extern "C" int qcom_camera_copy_raw(uint32_t idx, uint8_t *dst, uint32_t dst_cap,
                                   uint32_t *out_width, uint32_t *out_height,
                                   uint32_t *out_stride, uint32_t *out_bayer,
                                   uint32_t *out_bytes)
{
    return qcom_camera_copy_raw_new(idx, dst, dst_cap, out_width, out_height, out_stride,
                                    out_bayer, out_bytes, nullptr);
}

extern "C" int qcom_camera_grab_yuy2(uint32_t idx, uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h,
                                     uint32_t *last_seq, uint32_t timeout_ms)
{
    if (!gCam.initialized || idx >= gCam.pipe.active_streams || !yuy2_dst) return -1;
    const uint32_t prev = last_seq ? *last_seq : 0u;
    uint32_t cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);

    if (last_seq && cur == prev && timeout_ms > 0u) {
        event_t ev = reinterpret_cast<event_t>(const_cast<uint32_t *>(&gCam.frameSeq[idx]));
        (void)assert_wait_timeout(ev, THREAD_UNINT, timeout_ms, 1000000u);
        cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
        if (cur != prev) {
            (void)thread_wakeup_thread(ev, current_thread());
        }
        (void)thread_block(THREAD_CONTINUE_NULL);
        cur = __atomic_load_n(&gCam.frameSeq[idx], __ATOMIC_ACQUIRE);
    }

    const int rc = qcom_camera_copy_yuy2(idx, yuy2_dst, dst_w, dst_h);
    if (rc != 0) return rc;
    const bool fresh = (cur != prev);
    if (last_seq) *last_seq = cur;
    return fresh ? 1 : 0;
}

extern "C" int qcom_camera_set_exposure(uint32_t idx, uint32_t lines)
{
    if (!gCam.initialized || idx >= gCam.pipe.active_streams) return -1;
    IOLockLock(gCam.lock);
    const uint32_t err = qcom_cam_sensor_set_exposure(&gCam.pipe.ops, gCam.pipe.streams[idx].sensor_id, lines);
    IOLockUnlock(gCam.lock);
    return err == 0u ? 0 : -2;
}

extern "C" int qcom_camera_set_gain(uint32_t idx, uint16_t gain_reg)
{
    if (!gCam.initialized || idx >= gCam.pipe.active_streams) return -1;
    IOLockLock(gCam.lock);
    const uint32_t err = qcom_cam_sensor_set_gain(&gCam.pipe.ops, gCam.pipe.streams[idx].sensor_id, gain_reg);
    IOLockUnlock(gCam.lock);
    return err == 0u ? 0 : -2;
}

extern "C" void qcom_camera_get_info(QcomCameraInfo *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->powered_up      = gCam.pipe.powered_up;
    out->sensors_awake   = gCam.pipe.sensors_awake;
    out->smmu_cb         = gCam.pipe.smmu_cb;
    out->cci0_ver        = gCam.pipe.cci0_ver;
    out->cci1_ver        = gCam.pipe.cci1_ver;
    out->rear_probed     = gCam.pipe.streams[0].probed;
    out->rear_chip_id    = gCam.pipe.streams[0].chip_id;
    out->rear_probe_err  = gCam.pipe.streams[0].probe_err;
    out->front_probed    = gCam.pipe.streams[1].probed;
    out->front_chip_id   = gCam.pipe.streams[1].chip_id;
    out->front_probe_err = gCam.pipe.streams[1].probe_err;
    out->depth_probed    = gCam.pipe.depth_probed;
    out->depth_chip_id   = gCam.pipe.depth_chip_id;
    out->rear_frames     = static_cast<uint32_t>(statLoad32(&gCam.pipe.streams[0].hw_frames));
    out->front_frames    = static_cast<uint32_t>(statLoad32(&gCam.pipe.streams[1].hw_frames));
    out->rear_isr_count  = static_cast<uint32_t>(statLoad32(&gCam.pipe.streams[0].isr_count));
    out->front_isr_count = static_cast<uint32_t>(statLoad32(&gCam.pipe.streams[1].isr_count));
    out->rear_streaming  = static_cast<uint32_t>(statLoadI32(&gCam.pipe.streams[0].streaming));
    out->front_streaming = static_cast<uint32_t>(statLoadI32(&gCam.pipe.streams[1].streaming));
    out->bringup_error   = gCam.pipe.bringup.error;
    out->board_id        = static_cast<uint32_t>(qcom_cam_board_current());
    out->active_streams  = gCam.pipe.active_streams;
    out->tele_probed     = gCam.pipe.streams[2].probed;
    out->tele_chip_id    = gCam.pipe.streams[2].chip_id;
    out->tele_probe_err  = gCam.pipe.streams[2].probe_err;
    out->tele_frames     = static_cast<uint32_t>(statLoad32(&gCam.pipe.streams[2].hw_frames));
    out->tele_isr_count  = static_cast<uint32_t>(statLoad32(&gCam.pipe.streams[2].isr_count));
    out->tele_streaming  = static_cast<uint32_t>(statLoadI32(&gCam.pipe.streams[2].streaming));
    out->ultra_probed    = gCam.pipe.streams[3].probed;
    out->ultra_chip_id   = gCam.pipe.streams[3].chip_id;
    out->ultra_probe_err = gCam.pipe.streams[3].probe_err;
    out->ultra_frames    = static_cast<uint32_t>(statLoad32(&gCam.pipe.streams[3].hw_frames));
    out->ultra_isr_count = static_cast<uint32_t>(statLoad32(&gCam.pipe.streams[3].isr_count));
    out->ultra_streaming = static_cast<uint32_t>(statLoadI32(&gCam.pipe.streams[3].streaming));
    for (uint32_t i = 0U; i < gCam.pipe.active_streams && i < QCOM_CAM_MAX_STREAMS; i++) {
        const QcomCamSensorDesc *d = qcom_cam_sensor_desc(gCam.pipe.streams[i].sensor_id);
        if (!d) continue;
        out->stream_port_type[i]   = d->stream_port_type;
        out->stream_raw_width[i]   = d->raw_width;
        out->stream_raw_height[i]  = d->raw_height;
        out->stream_raw_stride[i]  = d->raw_stride;
        out->stream_raw_bytes[i]   = d->raw_bytes;
        out->stream_csiphy_id[i]   = d->csiphy_id;
        out->stream_csid_lite[i]   = (d->csid_region == QCOM_CAM_REG_CSID_LITE1) ? 1U : 0U;
    }
}
