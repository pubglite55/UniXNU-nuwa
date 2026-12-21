// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8550 DPU 9.0 synchronization primitives:
// - Per-page 4 KiB SMMU leaf audit + ProofCache + PageIndex
// - RecoveryDrain (generation-aware post-reset ring drain)
// - Live-scanout producer write-wait coordinator (scanout_busy / scanout_released)
// - Deferred lock-contention fence re-query helper
// - VFP-scheduled DSI DCS helper
#pragma once

#include <stdint.h>

namespace sm8550_dpu9 {

// 4 KiB SMMU leaf descriptor audit covers up to 64 MiB per display slot.
constexpr unsigned kMaxSlotPages = 16384u;

struct DpuSurface {
    uint64_t first, middle, last;
    uint32_t iova, pages;
    uint64_t mapping = 0u;
};

// Generation-aware post-recovery drain across GPU rings.
struct RecoveryDrain {
    uint32_t epoch = 0u;
    uint32_t through = 0u;
    bool pending = false;

    bool ready(uint32_t current, uint32_t issued, uint32_t retired) {
        if (current != epoch) {
            epoch = current;
            through = issued;
            pending = true;
        }
        if (pending && int32_t(retired - through) >= 0) pending = false;
        return !pending;
    }
};

// Cache of verified mapping serials. Any new GPU import invalidates all entries.
struct ProofCache {
    uint64_t serials[8]{};
    unsigned next = 0u;

    void invalidate() { for (auto &s : serials) s = 0u; }
    bool contains(uint64_t id) const {
        if (!id) return false;
        for (auto s : serials) if (s == id) return true;
        return false;
    }
    void remember(uint64_t id) {
        if (id) serials[next++ % 8u] = id;
    }
};

// Half-load open-addressed hash table of 4 KiB PFNs for overlap checks.
struct PageIndex {
    static constexpr unsigned mask = 32768u - 1u;
    uint32_t page[mask + 1u]{};
    uint64_t serial = 0u;

    static unsigned bucket(uint32_t pfn) {
        return (pfn * 2654435761u) >> 17;
    }

    bool build(const DpuSurface &s, const uint64_t *leaves) {
        if (!s.mapping || !leaves || !s.pages || s.pages > kMaxSlotPages) return false;
        if (serial == s.mapping) return true;
        serial = 0u;
        for (auto &p : page) p = 0u;
        for (unsigned i = 0; i < s.pages; ++i) {
            const uint64_t leaf = __atomic_load_n(leaves + i, __ATOMIC_ACQUIRE);
            const uint32_t pfn = uint32_t(leaf >> 12) & 0xffffffu;
            if (!pfn || (leaf & 3u) != 3u) return false;
            unsigned at = bucket(pfn);
            while (page[at] && page[at] != pfn) at = (at + 1u) & mask;
            page[at] = pfn;
        }
        serial = s.mapping;
        return true;
    }

    template <class Span>
    bool overlaps(const Span *spans, unsigned count, uint64_t offset, uint64_t bytes) const {
        if (!spans || !count || !bytes || offset > UINT64_MAX - bytes) return true;
        const uint64_t end = offset + bytes;
        for (unsigned i = 0; i < count && offset < end; ++i) {
            const auto &sp = spans[i];
            if (sp.offset > offset || !sp.physical || sp.physical >= (1ull << 36) ||
                sp.bytes > (1ull << 36) - sp.physical)
                return true;
            const uint64_t skip = offset - sp.offset;
            if (skip >= sp.bytes) continue;
            const uint64_t left = sp.bytes - skip;
            const uint64_t n = left < end - offset ? left : end - offset;
            const uint64_t first = sp.physical + skip;
            const uint32_t last = uint32_t((first + n - 1u) >> 12);
            for (uint32_t pfn = uint32_t(first >> 12); pfn <= last; ++pfn) {
                for (unsigned at = bucket(pfn); page[at]; at = (at + 1u) & mask)
                    if (page[at] == pfn) return true;
            }
            offset += n;
        }
        return offset != end;
    }
};

enum PageProof : unsigned { Disjoint = 0, Mixed, DifferentExtent, NoProof, Cached };

template <class Lookup>
PageProof checkSurfacePages(const DpuSurface &s, const uint64_t *ptes, Lookup lookup) {
    if (!ptes || !s.pages || s.pages > kMaxSlotPages || !s.first || !s.middle || !s.last)
        return NoProof;
    constexpr uint64_t kAddrMask = (1ull << 36) - 4096u;
    auto read = [&](unsigned i) { return __atomic_load_n(ptes + i, __ATOMIC_ACQUIRE); };
    if ((read(0u) & kAddrMask) != s.first ||
        (read(s.pages / 2u) & kAddrMask) != s.middle ||
        (read(s.pages - 1u) & kAddrMask) != s.last ||
        (s.pages < kMaxSlotPages && (read(s.pages) & 1u)))
        return NoProof;
    bool different = false;
    for (unsigned i = 0; i < s.pages; ++i) {
        const uint64_t leaf = read(i), pa = leaf & kAddrMask;
        if (!pa || (leaf & 3u) != 3u) return NoProof;
        const PageProof proof = lookup(pa >> 12);
        if (proof == Mixed || proof == NoProof) return proof;
        different |= (proof == DifferentExtent);
    }
    return different ? DifferentExtent : Disjoint;
}

// ---------------------------------------------------------------------------
// Live-scanout producer write-wait coordinator (scanout_busy / scanout_released)
// ---------------------------------------------------------------------------
struct ScanoutWaitCoordinator {
    static constexpr unsigned kMaxSlots = 4u;
    uint64_t liveKeys[kMaxSlots]{};
    uint32_t waiters = 0u;
    uint32_t wakeups = 0u;

    void setLiveSlot(unsigned slot, uint64_t key) {
        if (slot < kMaxSlots) __atomic_store_n(&liveKeys[slot], key, __ATOMIC_RELEASE);
    }
    bool scanoutBusy(uint64_t key) const {
        if (!key) return false;
        for (unsigned i = 0; i < kMaxSlots; ++i)
            if (__atomic_load_n(&liveKeys[i], __ATOMIC_ACQUIRE) == key) return true;
        return false;
    }
    void enterWait() { __atomic_fetch_add(&waiters, 1u, __ATOMIC_SEQ_CST); }
    void leaveWait() { __atomic_fetch_sub(&waiters, 1u, __ATOMIC_SEQ_CST); }
    // Returns true if a wake broadcast should be issued on the platform wake lock.
    bool scanoutReleased() {
        if (!__atomic_load_n(&waiters, __ATOMIC_SEQ_CST)) return false;
        __atomic_fetch_add(&wakeups, 1u, __ATOMIC_RELAXED);
        return true;
    }
};

// ---------------------------------------------------------------------------
// Deferred lock-contention fence re-query helper
// ---------------------------------------------------------------------------
struct DeferredFenceQuery {
    static constexpr uint32_t kDefaultMaxRetries = 8u;
    uint32_t retries = 0u;
    uint32_t maxRetries = kDefaultMaxRetries;
    uint64_t nextRetryNs = 0u;
    bool pending = false;

    void reset() { retries = 0u; nextRetryNs = 0u; pending = false; }

    // Record lock contention; returns false if retries are exhausted.
    bool defer(uint64_t nowNs, uint64_t backoffNs = 250000ull) {
        if (retries >= maxRetries) { pending = false; return false; }
        ++retries;
        pending = true;
        nextRetryNs = nowNs + backoffNs;
        return true;
    }
    bool due(uint64_t nowNs) const { return pending && nowNs >= nextRetryNs; }
};

// ---------------------------------------------------------------------------
// VFP-scheduled DSI DCS helper (DSI_DMA_SCHEDULE_CTRL @ DSI + 0x100)
// ---------------------------------------------------------------------------
// Schedules command DMA at VFP line 1 while video mode timing is active so
// interleaved DCS writes never contend with active scanout pixels.
constexpr uint32_t kDsiDmaScheduleEnable = 1u << 28;

constexpr uint32_t computeVfpDcsSchedule(uint32_t vpw, uint32_t vbp,
                                         uint32_t activeHeight, bool videoActive) {
    if (!videoActive || !activeHeight) return 0u;
    const uint32_t vfpLine1 = (vpw + vbp + activeHeight + 1u) & 0xffffu;
    return kDsiDmaScheduleEnable | vfpLine1;
}

} // namespace sm8550_dpu9
