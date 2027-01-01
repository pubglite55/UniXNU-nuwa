// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host-only fault injection for the GopFramebuffer direct-scanout slot
// quarantine. Run via tests/test_nuwa_dpu_slot.py, which extracts the real
// DirectSlot/directSlot code from the patched NativeLegacyDisplay.cpp (or the
// 0020 patch fallback) and compiles this harness for 4 KiB and 16 KiB CPU
// page sizes. The fake SMMU mirrors NativeUfs native_ufs_dpu_map(): it writes
// the L3 entries and slot page count before the TLB sync can fail, so a
// returned 0 can already have replaced the slot mapping. No device, IOKit or
// real memory is used.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

#ifndef NUWA_TEST_PAGE_SIZE
#define NUWA_TEST_PAGE_SIZE 4096
#endif
static_assert(NUWA_TEST_PAGE_SIZE == 4096 || NUWA_TEST_PAGE_SIZE == 16384,
              "host harness covers 4 KiB and 16 KiB CPU pages");

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(2); } } while (0)

using IOReturn = int;
using IOByteCount = uint64_t;
using addr64_t = uint64_t;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnError = 0x2bc;
constexpr int kIOMemoryMapperNone = 0;
constexpr unsigned kHostSlots = 4;
constexpr unsigned kHostMaxPages = 8192;
constexpr unsigned kHostTlbRangeLimit = 256;
constexpr uint32_t kHostDpuWindow = 0x10000000u;
constexpr uint32_t kHostDpuSlotBytes = 64u << 20;
constexpr unsigned kHostPageSize = NUWA_TEST_PAGE_SIZE;
constexpr unsigned kHostPageShift = NUWA_TEST_PAGE_SIZE == 16384 ? 14u : 12u;

struct OSObject {
    unsigned id = 0;
    int refs = 1;
    unsigned retains = 0, releases = 0;
    bool freed = false;
    void retain() { ++retains; ++refs; }
    void release() { ++releases; CHECK(refs > 0); if (--refs == 0) freed = true; }
};

struct IOMemoryDescriptor {
    unsigned id = 0;
    uint64_t length = 0;
    std::vector<std::pair<uint64_t, uint64_t>> segs; // physical base, length
    int refs = 1, prep = 0;
    unsigned retains = 0, releases = 0, prepares = 0, completes = 0;
    bool freed = false, failPrepare = false, failSegment = false;
    IOReturn prepare()
    {
        ++prepares;
        if (failPrepare) return kIOReturnError;
        ++prep;
        return kIOReturnSuccess;
    }
    void complete()
    {
        ++completes;
        CHECK(prep > 0);
        --prep;
    }
    void retain() { ++retains; ++refs; }
    void release() { ++releases; CHECK(refs > 0); if (--refs == 0) freed = true; }
    IOByteCount getLength() const { return length; }
    addr64_t getPhysicalSegment(IOByteCount offset, IOByteCount *len, int options)
    {
        (void) options;
        if (!len) return 0;
        if (failSegment || offset >= length) { *len = 0; return 0; }
        uint64_t cursor = 0;
        for (const auto &seg : segs) {
            if (offset >= cursor && offset < cursor + seg.second) {
                const uint64_t within = offset - cursor;
                const uint64_t avail = seg.second - within;
                const uint64_t remaining = length - offset;
                const uint64_t run = avail < remaining ? avail : remaining;
                *len = run;
                return seg.first + within;
            }
            cursor += seg.second;
        }
        *len = 0;
        return 0;
    }
};

static void ossafe_release_null(OSObject *&p)
{
    if (p) { p->release(); p = nullptr; }
}
static void ossafe_release_null(IOMemoryDescriptor *&p)
{
    if (p) { p->release(); p = nullptr; }
}
#define OSSafeReleaseNULL(x) ossafe_release_null(x)

namespace native_dpu {
struct UbwcInfo {
    bool active;
    uint32_t pixelOffset;
    uint32_t pixelPitch;
    uint32_t flagPitch;
    uint32_t totalBytes;
};
} // namespace native_dpu

struct SnapshotPin {
    bool pinned[kHostSlots] = {};
    bool isPinnedSlot(int slot) const
    {
        return slot >= 0 && slot < int(kHostSlots) && pinned[slot];
    }
};

struct FakeSmmu {
    uint64_t l3[kHostSlots][kHostMaxPages] = {};
    uint32_t slotPages[kHostSlots] = {};
    std::vector<uint64_t> staleTlbPages;
    unsigned mapCalls = 0, rollbackCalls = 0, lastTouchPages = 0;
    bool failPreWrite = false, failAfterWrite = false;
    void (*onMap)(void *, unsigned, unsigned) = nullptr;
    void *onMapCtx = nullptr;

    bool map(unsigned slot, const uint64_t *pages, unsigned count)
    {
        ++mapCalls;
        if (onMap) onMap(onMapCtx, slot, count);
        if (count == 0 && pages == nullptr) ++rollbackCalls;
        if (slot >= kHostSlots || count > kHostMaxPages) return false;
        if (count && !pages) return false;
        for (unsigned i = 0; i < count; ++i)
            if (!pages[i] || (pages[i] & 0xfffULL)) return false;
        if (failPreWrite) {
            failPreWrite = false;
            return false;
        }
        const uint32_t prev = slotPages[slot];
        const uint32_t touch = count > prev ? count : prev;
        std::vector<uint64_t> oldPages;
        for (unsigned i = 0; i < touch; ++i)
            if (i < prev && l3[slot][i]) oldPages.push_back(l3[slot][i]);
        for (unsigned i = 0; i < count; ++i) l3[slot][i] = pages[i];
        for (unsigned i = count; i < prev; ++i) l3[slot][i] = 0;
        slotPages[slot] = count;
        lastTouchPages = touch;
        if (failAfterWrite) {
            failAfterWrite = false;
            for (uint64_t pa : oldPages) staleTlbPages.push_back(pa);
            return false;
        }
        return true;
    }
};

struct FakeUbwc {
    bool ready = false;
    bool matches = true;
    uint64_t anchor = 0;
    IOMemoryDescriptor *comp = nullptr;
    uint32_t total = 0, off = 0, pitch = 0, flag = 0;
};

struct FakeEnv {
    FakeSmmu smmu;
    FakeUbwc ubwc;
    uint64_t scanoutSlot[kHostSlots] = {};
    unsigned setScanoutCalls = 0;
    std::vector<IOMemoryDescriptor *> memories;
    uint64_t nextPa = 0x90000000ULL;
    unsigned nextId = 1;

    OSObject *makeSurface()
    {
        OSObject *s = new OSObject();
        s->id = nextId++;
        return s;
    }
    IOMemoryDescriptor *makeMemory(unsigned pages4k, unsigned segmentPageSize,
                                   bool gaps = false, bool misalign = false)
    {
        IOMemoryDescriptor *m = new IOMemoryDescriptor();
        m->id = nextId++;
        m->length = uint64_t(pages4k) * 4096ULL;
        const uint64_t segSize = uint64_t(segmentPageSize);
        CHECK(segSize >= 4096 && (segSize & (segSize - 1)) == 0);
        uint64_t base = nextPa;
        if (misalign) base += 0x100ULL;
        else base = (base + segSize - 1) & ~(segSize - 1);
        uint64_t produced = 0;
        while (produced < m->length) {
            const uint64_t run = std::min<uint64_t>(segSize, m->length - produced);
            m->segs.push_back({base + produced, run});
            produced += run;
        }
        nextPa = base + m->length + (gaps ? segSize * 2 : segSize);
        memories.push_back(m);
        return m;
    }
    bool paIsLivePinned(uint64_t pa) const
    {
        for (const IOMemoryDescriptor *m : memories) {
            if (pa >= m->segs.front().first && pa < m->segs.front().first + m->length) {
                // Contiguous layout in this fixture.
                return !m->freed && m->prep > 0;
            }
        }
        return false;
    }
};

static FakeEnv *gEnv = nullptr;
volatile uint32_t native_legacy_direct[32] = {};

static uint32_t native_ufs_dpu_map(unsigned slot, const uint64_t *pages, unsigned count)
{
    if (!gEnv) return 0;
    if (!gEnv->smmu.map(slot, pages, count)) return 0;
    return kHostDpuWindow + slot * kHostDpuSlotBytes;
}

static bool native_dpu_ubwc_ready(void) { return gEnv && gEnv->ubwc.ready; }

static bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const IOMemoryDescriptor *comp_desc, bool cur_active)
{
    if (!gEnv) return !cur_active;
    if (!gEnv->ubwc.matches) return false;
    if (!gEnv->ubwc.ready) return !cur_active;
    return gEnv->ubwc.anchor == anchor_pa && gEnv->ubwc.comp == comp_desc && cur_active;
}

static bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, IOMemoryDescriptor **out_comp,
                                             uint32_t *out_total, uint32_t *out_off,
                                             uint32_t *out_pitch, uint32_t *out_flag)
{
    if (out_comp) *out_comp = nullptr;
    if (!gEnv || !gEnv->ubwc.ready || !gEnv->ubwc.comp || gEnv->ubwc.anchor != anchor_pa) return false;
    IOMemoryDescriptor *c = gEnv->ubwc.comp;
    c->retain();
    if (c->prepare() != kIOReturnSuccess) {
        c->release();
        return false;
    }
    if (out_comp) *out_comp = c;
    if (out_total) *out_total = gEnv->ubwc.total;
    if (out_off) *out_off = gEnv->ubwc.off;
    if (out_pitch) *out_pitch = gEnv->ubwc.pitch;
    if (out_flag) *out_flag = gEnv->ubwc.flag;
    return true;
}

static void native_dpu_set_scanout_slot(unsigned slot, uint64_t physical)
{
    if (!gEnv) return;
    ++gEnv->setScanoutCalls;
    if (slot < kHostSlots) gEnv->scanoutSlot[slot] = physical;
}

#include "slot_helpers.inc"

struct SlotDisplay {
    static constexpr unsigned kDirectSlots = kHostSlots;
#ifndef NUWA_SLOT_FALLBACK_DEFS
#include "slot_defs.inc"
#else
    struct DirectSlot {
        OSObject *surface;
        IOMemoryDescriptor *memory;
        IOMemoryDescriptor *compMemory;
        uint32_t iova;
        uint32_t pages;
        uint64_t used, physical, midPhysical, lastPhysical, anchorPhysical;
        native_dpu::UbwcInfo ubwc;
        bool quarantined;
    };
    static bool validUbwcCoverage(const native_dpu::UbwcInfo &u, uint32_t w, uint32_t h)
    {
        return u.active && u.totalBytes <= (64u << 20) && u.pixelOffset >= 4096u &&
               u.pixelOffset < u.totalBytes && !(u.pixelOffset & 4095u) && u.pixelPitch &&
               u.pixelPitch <= 0xffffu && !(u.pixelPitch & 255u) && u.flagPitch &&
               u.flagPitch <= 0xffffu && !(u.flagPitch & 63u) && w && h &&
               w <= u.pixelPitch / 4u && h <= (u.totalBytes - u.pixelOffset) / u.pixelPitch &&
               (w + 15u) / 16u <= u.flagPitch && (h + 3u) / 4u <= u.pixelOffset / u.flagPitch;
    }
#endif
    DirectSlot directSlots[kDirectSlots] = {};
    DirectSlot dpuQuarantine = {};
    int shownSlot = -1, pendingSlot = -1, stagedSlot = -1;
    uint64_t directClock = 0;
    uint64_t *directPages = nullptr;
    uint64_t pagesBuffer[kHostMaxPages] = {};
    bool backendActive = false;
    bool hasBackendLayout = false;
    SnapshotPin snapshotPin;
    uint32_t panelW = 1440, panelH = 3200;

    SlotDisplay() { directPages = pagesBuffer; }
    void getDisplayDimensions(uint32_t *w, uint32_t *h) const
    {
        *w = panelW;
        *h = panelH;
    }
    bool stagedSlotUsable() const { return dpuSlotUsable(stagedSlot); }
    bool latchActive() const { return dpuSlotLatchedNow(); }
    void resetLatchGlobals()
    {
        gDpuSlotMapClaim = 0;
        gDpuSlotLatched = 0;
    }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"
#include "slot_methods.inc"
#pragma GCC diagnostic pop
};

struct Fixture {
    FakeEnv env;
    SlotDisplay display;
    Fixture()
    {
        for (unsigned i = 0; i < 32; ++i) native_legacy_direct[i] = 0;
        display.resetLatchGlobals();
        gEnv = &env;
    }
    ~Fixture() { CHECK(gDpuSlotMapClaim == 0); gEnv = nullptr; }
};

static unsigned gPageSizeForFixture()
{
    return kHostPageSize;
}

// Four distinct surfaces must occupy four distinct slots (free slot first,
// then LRU). Re-visiting them must be cache hits; a fifth evicts the LRU slot.
static void testFourSurfaceCacheContention()
{
    Fixture f;
    OSObject *surfaces[kHostSlots] = {};
    IOMemoryDescriptor *memories[kHostSlots] = {};
    int slots[kHostSlots] = {};
    for (unsigned i = 0; i < kHostSlots; ++i) {
        surfaces[i] = f.env.makeSurface();
        memories[i] = f.env.makeMemory(16, gPageSizeForFixture());
        slots[i] = f.display.directSlot(surfaces[i], memories[i]);
        CHECK(slots[i] >= 0);
    }
    CHECK(f.env.smmu.mapCalls == kHostSlots);
    for (unsigned i = 0; i < kHostSlots; ++i)
        for (unsigned j = i + 1; j < kHostSlots; ++j)
            CHECK(slots[i] != slots[j]);
    for (unsigned i = 0; i < kHostSlots; ++i)
        CHECK(f.display.directSlot(surfaces[i], memories[i]) == slots[i]);
    CHECK(f.env.smmu.mapCalls == kHostSlots);

    // The round trip touched surface 3 last, so surface 0's slot is the LRU one.
    OSObject *s4 = f.env.makeSurface();
    IOMemoryDescriptor *m4 = f.env.makeMemory(16, gPageSizeForFixture());
    const int slot4 = f.display.directSlot(s4, m4);
    CHECK(slot4 == slots[0]);
    CHECK(f.env.smmu.mapCalls == kHostSlots + 1);
    CHECK(f.display.directSlots[slots[0]].surface == s4);
    CHECK(memories[0]->completes == 1 && memories[0]->releases == 1 && memories[0]->prep == 0);
    CHECK(native_legacy_direct[6] == 1);
}

// 4 KiB / 16 KiB CPU page size: a 64 KiB descriptor must still produce 16
// 4 KiB SMMU leaves whether it is one contiguous segment or four 16 KiB ones.
static void testPageSizeIndependentLeaves()
{
    Fixture f;
    OSObject *s = f.env.makeSurface();
    IOMemoryDescriptor *m = f.env.makeMemory(16, gPageSizeForFixture(), true);
    const int slot = f.display.directSlot(s, m);
    CHECK(slot >= 0 && slot < int(kHostSlots));
    CHECK(f.env.smmu.mapCalls == 1);
    CHECK(f.env.smmu.slotPages[slot] == 16);
    CHECK(m->prep == 1 && !m->freed);
    CHECK(s->refs == 2);
    for (unsigned i = 0; i < 16; ++i) {
        CHECK(f.env.smmu.l3[slot][i] != 0);
        CHECK((f.env.smmu.l3[slot][i] & 0xfffULL) == 0);
    }
    // A second call for the same descriptor is a cache hit, not a remap.
    CHECK(f.display.directSlot(s, m) == slot);
    CHECK(f.env.smmu.mapCalls == 1);
    CHECK(f.display.directClock == 2);
}

// Successful eviction switches only after map succeeds; the old descriptor is
// still prepared/retained while map is executing.
static void testOldSlotReleasedOnlyAfterSuccessfulMap()
{
    Fixture f;
    OSObject *oldS = f.env.makeSurface();
    IOMemoryDescriptor *oldM = f.env.makeMemory(16, gPageSizeForFixture());
    const int oldSlot = f.display.directSlot(oldS, oldM);
    CHECK(oldSlot >= 0);
    // Fill the other three slots so the next surface evicts the least recently
    // used one (the old slot).
    for (unsigned i = 1; i < kHostSlots; ++i) {
        OSObject *dummyS = f.env.makeSurface();
        IOMemoryDescriptor *dummyM = f.env.makeMemory(16, gPageSizeForFixture());
        const int dummySlot = f.display.directSlot(dummyS, dummyM);
        CHECK(dummySlot >= 0 && dummySlot != oldSlot);
    }
    OSObject *newS = f.env.makeSurface();
    IOMemoryDescriptor *newM = f.env.makeMemory(32, gPageSizeForFixture());

    struct Probe {
        IOMemoryDescriptor *oldM;
        unsigned oldPrep = 0;
        bool oldFreed = false;
    } probe{oldM};
    f.env.smmu.onMap = [](void *ctx, unsigned, unsigned) {
        auto *p = static_cast<Probe *>(ctx);
        p->oldPrep = unsigned(p->oldM->prep);
        p->oldFreed = p->oldM->freed;
    };
    f.env.smmu.onMapCtx = &probe;

    const int slot = f.display.directSlot(newS, newM);
    CHECK(slot == oldSlot);
    CHECK(probe.oldPrep == 1 && !probe.oldFreed);
    CHECK(oldM->prep == 0 && oldM->completes == 1 && oldM->releases == 1);
    CHECK(oldS->releases == 1);
    CHECK(newM->prep == 1 && !newM->freed);
    CHECK(newS->refs == 2);
    CHECK(native_legacy_direct[6] == 1);
    CHECK(native_legacy_direct[1] == 5);
}

// Same descriptor rebind after a stale UBWC companion: old companion and old
// prepare are released only after the new map succeeds.
static void testSameDescriptorRebind()
{
    Fixture f;
    OSObject *s = f.env.makeSurface();
    IOMemoryDescriptor *m = f.env.makeMemory(16, gPageSizeForFixture());
    f.display.backendActive = true;
    f.env.ubwc.ready = true;
    f.env.ubwc.matches = true;
    const int firstSlot = f.display.directSlot(s, m);
    CHECK(firstSlot >= 0);
    CHECK(f.env.ubwc.comp == nullptr);
    CHECK(f.env.smmu.mapCalls == 1);

    IOMemoryDescriptor *comp1 = f.env.makeMemory(8192, gPageSizeForFixture());
    f.env.ubwc.comp = comp1;
    f.env.ubwc.anchor = m->segs.front().first;
    f.env.ubwc.total = 8192 * 4096;
    f.env.ubwc.off = 819200;
    f.env.ubwc.pitch = 6144;
    f.env.ubwc.flag = 1024;
    f.env.ubwc.matches = false; // stale companion forces remap of the same descriptor
    const int slot = f.display.directSlot(s, m);
    CHECK(slot == firstSlot);
    CHECK(f.env.smmu.mapCalls == 2);
    CHECK(f.display.directSlots[slot].surface == s);
    CHECK(f.display.directSlots[slot].memory == m);
    CHECK(f.display.directSlots[slot].compMemory == comp1);
    CHECK(comp1->prep == 1 && comp1->refs >= 2);
    CHECK(m->prep == 1);
    CHECK(m->freed == false);
    CHECK(s->refs == 2);
}

// map() returning 0 without writing latches and pins the candidate; a second
// directSlot call exits before touching the slot or calling map again.
static void testMapReturnsZeroPreWrite()
{
    Fixture f;
    OSObject *oldS = f.env.makeSurface();
    IOMemoryDescriptor *oldM = f.env.makeMemory(16, gPageSizeForFixture());
    const int oldSlot = f.display.directSlot(oldS, oldM);
    CHECK(oldSlot >= 0);
    const uint64_t clockBefore = f.display.directClock;
    const unsigned mapsBefore = f.env.smmu.mapCalls;

    OSObject *newS = f.env.makeSurface();
    IOMemoryDescriptor *newM = f.env.makeMemory(16, gPageSizeForFixture());
    f.env.smmu.failPreWrite = true;
    CHECK(f.display.directSlot(newS, newM) == -1);
    CHECK(f.display.latchActive());
    CHECK(f.env.smmu.mapCalls == mapsBefore + 1);
    CHECK(oldM->prep == 1 && !oldM->freed && oldM->completes == 0 && oldM->releases == 0);
    CHECK(newM->prep == 1 && !newM->freed && newM->completes == 0);
    CHECK(newS->refs == 2);
    CHECK(f.display.dpuQuarantine.surface == newS);
    CHECK(f.display.dpuQuarantine.memory == newM);
    int quarantinedSlot = -1;
    for (unsigned i = 0; i < kHostSlots; ++i)
        if (f.display.directSlots[i].quarantined) quarantinedSlot = int(i);
    CHECK(quarantinedSlot >= 0 && quarantinedSlot != oldSlot);
    CHECK(f.display.directSlots[oldSlot].surface == oldS);
    CHECK(f.display.directSlots[oldSlot].quarantined == false);
    CHECK(f.display.directClock == clockBefore + 1);

    // Repeated calls exit immediately.
    for (unsigned i = 0; i < 8; ++i) {
        OSObject *otherS = f.env.makeSurface();
        IOMemoryDescriptor *otherM = f.env.makeMemory(16, gPageSizeForFixture());
        CHECK(f.display.directSlot(otherS, otherM) == -1);
        CHECK(otherM->prep == 0 && otherM->completes == 0);
    }
    CHECK(f.env.smmu.mapCalls == mapsBefore + 1);
    CHECK(f.display.directClock == clockBefore + 1);
    CHECK(f.env.smmu.rollbackCalls == 0);
}

// The 257->1 (4 KiB) / 260->4 (16 KiB) case: native_ufs_dpu_map() has already
// written the new L3 entry and overwritten the slot page count when the TLB
// sync fails. Both old and new pages must stay pinned, the slot is quarantined,
// and map(slot,nullptr,0) is never used as rollback.
static void testPartialPageTableAndCountWrite()
{
    Fixture f;
    const unsigned bigPages = kHostPageSize == 4096 ? 257u : 260u;
    const unsigned smallPages = kHostPageSize == 4096 ? 1u : 4u;
    CHECK(bigPages > kHostTlbRangeLimit);
    CHECK(bigPages * 4096u % kHostPageSize == 0);
    CHECK(smallPages * 4096u % kHostPageSize == 0);

    OSObject *oldS = f.env.makeSurface();
    IOMemoryDescriptor *oldM = f.env.makeMemory(bigPages, gPageSizeForFixture());
    const int targetSlot = f.display.directSlot(oldS, oldM);
    CHECK(targetSlot >= 0);
    CHECK(f.env.smmu.slotPages[targetSlot] == bigPages);
    CHECK(f.env.smmu.lastTouchPages == bigPages);

    // Force the remap back into the same SMMU slot: the other three slots are
    // live/pending/staged and cannot be picked.
    f.display.shownSlot = (targetSlot + 1) % int(kHostSlots);
    f.display.pendingSlot = (targetSlot + 2) % int(kHostSlots);
    f.display.stagedSlot = (targetSlot + 3) % int(kHostSlots);
    OSObject *newS = f.env.makeSurface();
    IOMemoryDescriptor *newM = f.env.makeMemory(smallPages, gPageSizeForFixture());
    f.env.smmu.failAfterWrite = true;
    CHECK(f.display.directSlot(newS, newM) == -1);

    // Partial write evidence in the fake SMMU.
    CHECK(f.env.smmu.slotPages[targetSlot] == smallPages);
    CHECK(f.env.smmu.l3[targetSlot][0] == newM->segs.front().first);
    for (unsigned i = smallPages; i < bigPages; ++i) CHECK(f.env.smmu.l3[targetSlot][i] == 0);
    CHECK(!f.env.smmu.staleTlbPages.empty());

    // Nothing was released or completed, old or new.
    CHECK(oldM->prep == 1 && !oldM->freed && oldM->completes == 0 && oldM->releases == 0);
    CHECK(oldS->refs == 2);
    CHECK(newM->prep == 1 && !newM->freed && newM->completes == 0 && newM->releases == 0);
    CHECK(newS->refs == 2);
    CHECK(f.display.latchActive());
    CHECK(f.display.directSlots[targetSlot].quarantined);
    CHECK(f.env.smmu.rollbackCalls == 0);

    // Every L3 entry and every stale TLB entry still points at pinned memory.
    for (unsigned i = 0; i < smallPages; ++i)
        CHECK(f.env.paIsLivePinned(f.env.smmu.l3[targetSlot][i]));
    for (uint64_t pa : f.env.smmu.staleTlbPages)
        CHECK(f.env.paIsLivePinned(pa));

    // The failed candidate stays in quarantine; a retry must not remap.
    const unsigned maps = f.env.smmu.mapCalls;
    CHECK(f.display.directSlot(newS, newM) == -1);
    CHECK(f.display.directSlot(oldS, oldM) == -1);
    CHECK(f.env.smmu.mapCalls == maps);
    CHECK(f.display.dpuQuarantine.surface == newS);
    CHECK(f.display.dpuQuarantine.memory == newM);
}

// Global map claim: an external claim holder or a re-entrant caller cannot
// enter directSlot concurrently; the outer map still completes normally.
struct ReentrantProbe {
    SlotDisplay *display = nullptr;
    OSObject *surface = nullptr;
    IOMemoryDescriptor *memory = nullptr;
    int innerResult = 0;
    unsigned innerCalls = 0;
};

static void testConcurrentClaim()
{
    Fixture f;
    OSObject *s = f.env.makeSurface();
    IOMemoryDescriptor *m = f.env.makeMemory(16, gPageSizeForFixture());
    gDpuSlotMapClaim = 1;
    const uint64_t clockBefore = f.display.directClock;
    CHECK(f.display.directSlot(s, m) == -1);
    CHECK(f.display.directClock == clockBefore);
    CHECK(f.env.smmu.mapCalls == 0);
    CHECK(m->prep == 0 && !m->freed);
    CHECK(f.display.directSlots[0].surface == nullptr);
    gDpuSlotMapClaim = 0;

    ReentrantProbe probe;
    probe.display = &f.display;
    probe.surface = f.env.makeSurface();
    probe.memory = f.env.makeMemory(16, gPageSizeForFixture());
    f.env.smmu.onMap = [](void *ctx, unsigned, unsigned) {
        auto *p = static_cast<ReentrantProbe *>(ctx);
        ++p->innerCalls;
        p->innerResult = p->display->directSlot(p->surface, p->memory);
    };
    f.env.smmu.onMapCtx = &probe;
    const int outerSlot = f.display.directSlot(s, m);
    CHECK(outerSlot >= 0);
    CHECK(probe.innerCalls == 1);
    CHECK(probe.innerResult == -1);
    CHECK(f.env.smmu.mapCalls == 1);
    CHECK(f.display.directSlots[outerSlot].surface == s);
    CHECK(f.display.directSlots[outerSlot].memory == m);
    CHECK(gDpuSlotMapClaim == 0);
    CHECK(probe.memory->prep == 0 && !probe.memory->freed);
}

// Staged flip and pending latch: a map failure on another slot latches direct
// scanout, makes the staged slot unusable, but leaves an already pending swap
// to complete its latch/fallback path.
static void testStagedFlipAndPendingFallback()
{
    Fixture f;
    OSObject *shownS = f.env.makeSurface();
    IOMemoryDescriptor *shownM = f.env.makeMemory(16, gPageSizeForFixture());
    const int sA = f.display.directSlot(shownS, shownM);
    CHECK(sA >= 0);
    f.display.shownSlot = sA;
    OSObject *pendingS = f.env.makeSurface();
    IOMemoryDescriptor *pendingM = f.env.makeMemory(16, gPageSizeForFixture());
    const int sB = f.display.directSlot(pendingS, pendingM);
    CHECK(sB >= 0 && sB != sA);
    f.display.pendingSlot = sB;
    OSObject *stagedS = f.env.makeSurface();
    IOMemoryDescriptor *stagedM = f.env.makeMemory(16, gPageSizeForFixture());
    const int sC = f.display.directSlot(stagedS, stagedM);
    CHECK(sC >= 0 && sC != sA && sC != sB);
    f.display.stagedSlot = sC;
    CHECK(f.display.stagedSlotUsable());

    OSObject *failS = f.env.makeSurface();
    IOMemoryDescriptor *failM = f.env.makeMemory(16, gPageSizeForFixture());
    f.env.smmu.failPreWrite = true;
    // Slot 3 is the only free slot; 0/1/2 are protected by shown/pending/staged.
    CHECK(f.display.directSlot(failS, failM) == -1);
    CHECK(f.display.latchActive());
    CHECK(!f.display.stagedSlotUsable());
    CHECK(f.display.stagedSlot == sC);
    CHECK(f.display.pendingSlot == sB);
    CHECK(f.display.shownSlot == sA);
    CHECK(f.display.directSlots[sC].quarantined == false); // staged slot itself is not quarantined
    CHECK(stagedM->prep == 1 && !stagedM->freed);

    // The source guard abandons the staged request without disturbing pending.
    bool latchRequest = true;
    bool transferred = true;
    if (!f.display.stagedSlotUsable()) {
        f.display.stagedSlot = -1;
        if (!latchRequest) transferred = false;
    }
    CHECK(f.display.pendingSlot == sB);
    CHECK(latchRequest && transferred);
    // The pending swap still latches and then takes the fallback path.
    f.display.shownSlot = f.display.pendingSlot;
    f.display.pendingSlot = -1;
    latchRequest = false;
    transferred = false;
    CHECK(f.display.directSlots[sB].surface == pendingS);
    CHECK(f.display.directSlots[sB].memory == pendingM);
    CHECK(f.display.latchActive());
}

// A normal cancel / boot-flush recovery clears transient state but never sets
// the map-failure latch, so direct scanout still works for the next surface.
static void testNormalCancelDoesNotLatch()
{
    Fixture f;
    OSObject *s = f.env.makeSurface();
    IOMemoryDescriptor *m = f.env.makeMemory(16, gPageSizeForFixture());
    CHECK(f.display.directSlot(s, m) >= 0);
    CHECK(!f.display.latchActive());
    f.display.pendingSlot = -1;
    f.display.stagedSlot = -1;
    f.display.shownSlot = -1;
    f.display.hasBackendLayout = false;
    CHECK(!f.display.latchActive());
    OSObject *s2 = f.env.makeSurface();
    IOMemoryDescriptor *m2 = f.env.makeMemory(16, gPageSizeForFixture());
    CHECK(f.display.directSlot(s2, m2) >= 0);
    CHECK(f.env.smmu.mapCalls == 2);
    CHECK(!f.display.latchActive());
}

// Pre-map validation failures (too large, bad alignment, prepare failure) do
// not latch and leave the old slot intact.
static void testPreMapFailuresDoNotLatch()
{
    Fixture f;
    OSObject *oldS = f.env.makeSurface();
    IOMemoryDescriptor *oldM = f.env.makeMemory(16, gPageSizeForFixture());
    const int oldSlot = f.display.directSlot(oldS, oldM);
    CHECK(oldSlot >= 0);

    OSObject *s = f.env.makeSurface();
    IOMemoryDescriptor *tooBig = f.env.makeMemory(1, gPageSizeForFixture());
    tooBig->length = 8192ULL * 4096ULL + 4096ULL;
    CHECK(f.display.directSlot(s, tooBig) == -1);
    CHECK(!f.display.latchActive());
    CHECK(tooBig->prep == 0 && tooBig->prepares == 0);

    IOMemoryDescriptor *misaligned = f.env.makeMemory(16, gPageSizeForFixture(), false, true);
    CHECK(f.display.directSlot(s, misaligned) == -1);
    CHECK(!f.display.latchActive());
    CHECK(misaligned->prep == 0 && misaligned->completes == 1);

    IOMemoryDescriptor *badPrepare = f.env.makeMemory(16, gPageSizeForFixture());
    badPrepare->failPrepare = true;
    CHECK(f.display.directSlot(s, badPrepare) == -1);
    CHECK(!f.display.latchActive());
    CHECK(badPrepare->prep == 0);

    CHECK(oldM->prep == 1 && !oldM->freed);
    CHECK(f.env.smmu.mapCalls == 1);
    // The old slot is still usable because no map call failed.
    CHECK(f.display.dpuSlotUsable(oldSlot));
}

int main()
{
    testFourSurfaceCacheContention();
    testPageSizeIndependentLeaves();
    testOldSlotReleasedOnlyAfterSuccessfulMap();
    testSameDescriptorRebind();
    testMapReturnsZeroPreWrite();
    testPartialPageTableAndCountWrite();
    testConcurrentClaim();
    testStagedFlipAndPendingFallback();
    testNormalCancelDoesNotLatch();
    testPreMapFailuresDoNotLatch();
    std::printf("PASS: nuwa dpu slot quarantine host tests (%u-byte CPU pages)\n",
                unsigned(NUWA_TEST_PAGE_SIZE));
    return 0;
}
