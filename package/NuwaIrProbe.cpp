// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Xiaomi 13 Pro (nuwa, SM8550) IR blaster kernel driver: pure-kernel GENI SPI (drivers/QcomGeniSpi)
// plus the carrier/pulse encoder core (NuwaIrCore.h). No vendor blob or GPI DMA is used.
//
// Board facts (xiaomi-sm8550-common.dtsi, kalama-qupv3.dtsi, kalama-pinctrl.dtsi, gcc-sm8550.c):
//   - qupv3_se9_spi: spi@884000 (0x4000), GIC_SPI 583 (XNU vector 615, kept masked in polled mode),
//     clock GCC_QUPV3_WRAP2_S1_CLK, parent QUPv3_2 wrapper qcom,qupv3_2_geni_se@8c0000 (0x2000).
//   - pins GPIO60..63 = qup2_se1_l0..l3 (TLMM function index 1), drive-strength 6 mA, bias-disable.
//   - GCC wrap2 vote register 0x52010 bits 0/1/2/3/5, halt registers 0x233d4/0x233d0/0x233cc/0x23004/0x1e13c,
//     gcc_qupv3_wrap2_s1_clk_src cmd_rcgr 0x1e148 (DFS table, 19.2 MHz level from BI_TCXO).
//   - ir-spi@0: spi-max-frequency = <19200000>; at 38 kHz carrier the encoder requests 608 kHz SPI and
//     the 19.2 MHz SE clock divider 32 gives 600 kHz -> 37.5 kHz actual carrier (-1.3%).
//
// Runtime control (registered after init):
//   sysctl kern.nuwa_ir                       string RW: off | nec <addr> <cmd> | repeat | raw <us...> | burst <us>
//   sysctl kern.nuwa_ir_carrier               int RW: 20000..60000 Hz (default 38000)
//   sysctl kern.nuwa_ir_duty                  int RW: 1..100 % (default 50)
//   Requests are validated before enqueue against the current carrier's 4096-word cap;
//   over-cap or invalid commands return EINVAL (sysctl) / -22 (C API), never clamped.
// Boot args:
//   nuwa-ir=1 (default) probe + sysctl ready; 0 disables; 2 sends NEC 0x00/0x00 boot test;
//   3 sends a 100 ms 38 kHz burst boot test. Hardware carrier/range must be validated on device.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <string.h>

extern "C" {
#include "GeniSpi.h"
#include "NuwaIrCore.h"
#include "TouchBoard.h"
}

// [0] stage (0 off, 1 pins+clocks ready, 2 SPI ready, 3 sysctls registered, negative: failed step),
// [1] last init/SPI rc, [2] GENI_FW_REVISION_RO, [3] frames sent, [4] send errors,
// [5] last word count, [6] last byte count, [7] requested carrier Hz, [8] actual carrier Hz,
// [9] divider, [10] DFS level (SE_GENI_CLK_SEL), [11] SE_HW_PARAM_0, [12] QUP wrapper hw version,
// [13] fifo_disabled | poll_only << 1, [14] last requested duration us, [15] last transmit/geni_spi_transfer rc.
extern "C" { volatile int32_t native_ir_stats[16]; }
extern "C" bool sm8550_gcc_update32(volatile uint32_t *reg, uint32_t clear, uint32_t set) __attribute__((weak_import));

namespace {

constexpr uint64_t kGcc = NUWA_IR_GCC_BASE;
constexpr uint64_t kTlmm = NUWA_IR_TLMM_BASE;
constexpr uint64_t kSe = NUWA_IR_SE_BASE;
constexpr uint64_t kWrapper = NUWA_IR_WRAPPER_BASE;
constexpr uint32_t kGccVote = 0x52010u;
constexpr uint32_t kGccPllEnable = 0x52018u;
constexpr uint32_t kVoteBits = NUWA_IR_GCC_WRAP2_VOTE_BITS;
constexpr uint32_t kHalts[5] = {0x233d4u, 0x233d0u, 0x233ccu, 0x23004u, 0x1e13cu};
constexpr uint32_t kRcg = NUWA_IR_GCC_WRAP2_S1_RCG;
constexpr uint32_t kTlmmSpan = 0x4000u;                  // GPIO60..63 pages are contiguous
constexpr uint32_t kPinFuncQup2Se1 = 1u << 2;            // pinctrl-sm8550.c: qup2_se1 is function index 1 on GPIO60..63
constexpr uint32_t kPinDrive6mA = 2u << 6;               // drive-strength <6>: (6 / 2) - 1 = 2
constexpr uint32_t kInitDelayMs = 20000u;                // deferred: after haptics (18 s), 1 s before flash (21 s)
constexpr unsigned kLogTxLimit = 8u;

struct Window {
    IOMemoryMap *map;
    volatile uint32_t *va;
};

struct RequestSlot {
    uint8_t pending;
    nuwa_ir_request_t request;
};

Window gGccLow, gGcc1e, gGcc23, gGccVote, gTlmm, gSe, gWrapper;
struct geni_spi gSpi;
IOLock *gLock = nullptr;
RequestSlot gSlot;
char gIrCommand[NUWA_IR_CMD_MAX];
uint16_t *gWords = nullptr;
uint8_t *gBytes = nullptr;
uint32_t gCarrierHz = NUWA_IR_CARRIER_DEFAULT_HZ;
uint32_t gDutyPercent = NUWA_IR_DUTY_DEFAULT_PERCENT;
uint32_t gClockLevel = 0u;
uint32_t gClockSourceHz = 0u;
bool gClockDfs = false;
uint32_t gLastDivider = 0u;
uint32_t gLastActualCarrier = 0u;
uint32_t gTxCount = 0u;
uint32_t gTxErrors = 0u;
unsigned gMode = 1u;
bool gReady = false;
bool gWrap2Voted = false;
uint32_t gProbeStarted = 0u;

bool mapWindow(Window &w, uint64_t base, uint64_t size) {
    if (w.map) {
        w.map->release();
        w.map = nullptr;
        w.va = nullptr;
    }
    IODeviceMemory *mem = IODeviceMemory::withRange(base, size);
    w.map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    w.va = w.map ? reinterpret_cast<volatile uint32_t *>(w.map->getVirtualAddress()) : nullptr;
    return w.va != nullptr;
}

uint32_t rd(volatile uint32_t *va, uint32_t reg) { return va[reg >> 2]; }
void wr(volatile uint32_t *va, uint32_t reg, uint32_t value) {
    va[reg >> 2] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t ioRd(void *ctx, uint32_t reg) { return reinterpret_cast<volatile uint32_t *>(ctx)[reg >> 2]; }
void ioWr(void *ctx, uint32_t reg, uint32_t value) {
    reinterpret_cast<volatile uint32_t *>(ctx)[reg >> 2] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
void delayUs(void *, unsigned us) {
    if (us >= 2000u) IOSleep((us + 999u) / 1000u);
    else IODelay(us);
}

void syncStats(int rc) {
    native_ir_stats[1] = rc;
    native_ir_stats[2] = static_cast<int32_t>(gSpi.info.fw_revision);
    native_ir_stats[3] = static_cast<int32_t>(gTxCount);
    native_ir_stats[4] = static_cast<int32_t>(gTxErrors);
    native_ir_stats[7] = static_cast<int32_t>(gCarrierHz);
    native_ir_stats[8] = static_cast<int32_t>(gLastActualCarrier);
    native_ir_stats[9] = static_cast<int32_t>(gLastDivider);
    native_ir_stats[10] = static_cast<int32_t>(gClockLevel);
    native_ir_stats[11] = static_cast<int32_t>(gSpi.info.hw_param0);
    native_ir_stats[12] = static_cast<int32_t>(gSpi.info.qup_hw_version);
    native_ir_stats[13] = static_cast<int32_t>((gSpi.info.fifo_disabled ? 1 : 0) |
                                               ((gSpi.poll_only == 1 ? 1 : 0) << 1));
}

void fail(int step, int rc) {
    syncStats(rc);
    native_ir_stats[0] = -step;
    printf("[nuwa-ir] init failed step=%d rc=%d se=%#x lvl=%u src=%u dfs=%d fw=%#x hp=%#x qup=%#x fl=%d\n",
           step, rc, static_cast<unsigned>(kSe), gClockLevel, gClockSourceHz, gClockDfs ? 1 : 0,
           gSpi.info.fw_revision, gSpi.info.hw_param0, gSpi.info.qup_hw_version, gSpi.info.fifo_disabled);
}

void unmapWindow(Window &w) {
    if (w.map) {
        w.map->release();
        w.map = nullptr;
    }
    w.va = nullptr;
}

void cleanupMaps() {
    unmapWindow(gTlmm);
    unmapWindow(gSe);
    unmapWindow(gWrapper);
    unmapWindow(gGccLow);
    unmapWindow(gGcc1e);
    unmapWindow(gGcc23);
    unmapWindow(gGccVote);
}

void releaseWrap2Vote() {
    if (!gWrap2Voted || !gGccVote.va) return;
    volatile uint32_t *vote = reinterpret_cast<volatile uint32_t *>(
        reinterpret_cast<uintptr_t>(gGccVote.va) + (kGccVote & 0xfffu));
    if (sm8550_gcc_update32) {
        (void)sm8550_gcc_update32(vote, kVoteBits, 0u);
    } else {
        wr(gGccVote.va, kGccVote & 0xfffu, rd(gGccVote.va, kGccVote & 0xfffu) & ~kVoteBits);
    }
    gWrap2Voted = false;
}

void cleanupResources() {
    releaseWrap2Vote();
    cleanupMaps();
    memset(&gSpi, 0, sizeof gSpi);
    gClockLevel = 0u;
    gLastDivider = 0u;
    gLastActualCarrier = 0u;
}

void abortProbe(int step, int rc) {
    fail(step, rc);
    cleanupResources();
    if (gLock) {
        IOLockFree(gLock);
        gLock = nullptr;
    }
    gReady = false;
    memset(&gSlot, 0, sizeof gSlot);
    __atomic_store_n(&gProbeStarted, 0u, __ATOMIC_RELEASE);
}

bool setupPins() {
    if (!mapWindow(gTlmm, kTlmm + static_cast<uint64_t>(NUWA_IR_GPIO_MISO) * 0x1000ULL, kTlmmSpan)) {
        native_ir_stats[1] = -12;
        printf("[nuwa-ir] pin map failed base=%#llx span=%#x\n",
               static_cast<unsigned long long>(kTlmm), kTlmmSpan);
        return false;
    }
    for (unsigned i = 0u; i < 4u; ++i) {
        const uint32_t want = kPinFuncQup2Se1 | kPinDrive6mA;
        wr(gTlmm.va, i * 0x1000u, want);
        const uint32_t rb = rd(gTlmm.va, i * 0x1000u);
        if ((rb & 0x1fcu) != want) {
            printf("[nuwa-ir] pin cfg mismatch gpio=%u rb=%#x want=%#x\n",
                   NUWA_IR_GPIO_MISO + i, rb, want);
        }
    }
    return true;
}

bool setupClocks() {
    if (!mapWindow(gGccLow, kGcc, 0x1000) || !mapWindow(gGcc1e, kGcc + 0x1e000, 0x1000) ||
        !mapWindow(gGcc23, kGcc + 0x23000, 0x1000) || !mapWindow(gGccVote, kGcc + 0x52000, 0x1000)) {
        native_ir_stats[1] = -12;
        printf("[nuwa-ir] gcc map failed low=%d 1e=%d 23=%d vote=%d\n",
               gGccLow.va ? 1 : 0, gGcc1e.va ? 1 : 0, gGcc23.va ? 1 : 0, gGccVote.va ? 1 : 0);
        return false;
    }
    // GPLL0 is the 300/600 MHz parent used by the 100 MHz etc. QUP DFS entries; enable and wait for lock.
    // The GPLL0 enable bit is shared with other subsystems and is intentionally left on rollback.
    wr(gGccVote.va, kGccPllEnable & 0xfffu, rd(gGccVote.va, kGccPllEnable & 0xfffu) | 1u);
    bool locked = (rd(gGccLow.va, 0u) & (1u << 31)) != 0u;
    for (unsigned waited = 0u; !locked && waited < 10000u; ++waited) {
        IODelay(10);
        locked = (rd(gGccLow.va, 0u) & (1u << 31)) != 0u;
    }
    if (!locked) locked = (rd(gGccLow.va, 0u) & (1u << 31)) != 0u;
    if (!locked) {
        native_ir_stats[1] = -110;
        printf("[nuwa-ir] gpll0 unlock mode=%#x en=%#x\n",
               rd(gGccLow.va, 0u), rd(gGccVote.va, kGccPllEnable & 0xfffu));
        return false;
    }
    volatile uint32_t *vote = reinterpret_cast<volatile uint32_t *>(
        reinterpret_cast<uintptr_t>(gGccVote.va) + (kGccVote & 0xfffu));
    if (sm8550_gcc_update32) {
        if (!sm8550_gcc_update32(vote, 0u, kVoteBits)) {
            native_ir_stats[1] = -5;
            printf("[nuwa-ir] wrap2 vote failed vote=%#x\n", rd(gGccVote.va, kGccVote & 0xfffu));
            return false;
        }
    } else {
        wr(gGccVote.va, kGccVote & 0xfffu, rd(gGccVote.va, kGccVote & 0xfffu) | kVoteBits);
    }
    gWrap2Voted = true;
    // AHB branches with hardware clock gating (bit 1) can read CLK_OFF while idle (clk-branch.c hwcg).
    unsigned stuck = 5u;
    uint32_t stuckVal = 0u;
    for (unsigned tries = 0u; tries < 2000u; ++tries) {
        bool running = true;
        for (unsigned h = 0u; h < 5u; ++h) {
            const uint32_t reg = kHalts[h];
            volatile uint32_t *page = ((reg >> 12) == 0x1eu) ? gGcc1e.va : gGcc23.va;
            const uint32_t v = rd(page, reg & 0xfffu);
            if ((v & (1u << 31)) && !(v & 2u)) {
                running = false;
                stuck = h;
                stuckVal = v;
                break;
            }
        }
        if (running) return true;
        IODelay(10);
    }
    native_ir_stats[1] = -110;
    printf("[nuwa-ir] gcc halt timeout idx=%u reg=%#x val=%#x vote=%#x\n",
           stuck, stuck < 5u ? kHalts[stuck] : 0u, stuckVal, rd(gGccVote.va, kGccVote & 0xfffu));
    return false;
}

bool chooseClock(nuwa_ir_clock_source_t &choice, uint32_t oversampling) {
    const uint32_t base = kRcg & 0xfffu;
    const uint32_t dfsr = rd(gGcc1e.va, base + TB_RCG_DFSR_CMD);
    nuwa_ir_rcg_level_t levels[TB_DFS_LEVELS];
    for (unsigned l = 0u; l < TB_DFS_LEVELS; ++l) {
        levels[l].cfg = rd(gGcc1e.va, base + TB_RCG_PERF_CFG(l));
        levels[l].m = rd(gGcc1e.va, base + TB_RCG_PERF_M(l));
        levels[l].n = rd(gGcc1e.va, base + TB_RCG_PERF_N(l));
    }
    const uint32_t directCfg = rd(gGcc1e.va, base + TB_RCG_CFG);
    const uint32_t directM = rd(gGcc1e.va, base + 0x8u);
    const uint32_t directN = rd(gGcc1e.va, base + 0xcu);
    if (nuwa_ir_choose_rcg_source(dfsr, levels, TB_DFS_LEVELS, directCfg, directM, directN,
                                  gCarrierHz, oversampling, &choice) == 0) {
        return true;
    }
    printf("[nuwa-ir] no usable RCG source dfsr=%#x active=%u direct=%#x/%#x/%#x dhz=%llu\n",
           dfsr, static_cast<unsigned>((dfsr >> 1) & 7u), directCfg, directM, directN,
           static_cast<unsigned long long>(nuwa_ir_rcg_hz(directCfg, directM, directN)));
    for (unsigned l = 0u; l < TB_DFS_LEVELS; ++l) {
        printf("[nuwa-ir] dfs[%u] cfg=%#x m=%#x n=%#x hz=%llu\n", l, levels[l].cfg, levels[l].m, levels[l].n,
               static_cast<unsigned long long>(nuwa_ir_rcg_hz(levels[l].cfg, levels[l].m, levels[l].n)));
    }
    return false;
}

bool setupSpi() {
    if (!mapWindow(gSe, kSe, NUWA_IR_SE_SIZE) || !mapWindow(gWrapper, kWrapper, NUWA_IR_WRAPPER_SIZE)) {
        native_ir_stats[1] = -12;
        printf("[nuwa-ir] se map failed se=%#llx wrapper=%#llx\n",
               static_cast<unsigned long long>(kSe), static_cast<unsigned long long>(kWrapper));
        return false;
    }
    gClockLevel = 0u;
    gClockSourceHz = 0u;
    gClockDfs = false;

    memset(&gSpi, 0, sizeof gSpi);
    gSpi.se.ctx = const_cast<void *>(static_cast<const volatile void *>(gSe.va));
    gSpi.se.rd = ioRd;
    gSpi.se.wr = ioWr;
    gSpi.se.delay_us = delayUs;
    gSpi.wrapper.ctx = const_cast<void *>(static_cast<const volatile void *>(gWrapper.va));
    gSpi.wrapper.rd = ioRd;
    gSpi.wrapper.wr = nullptr;
    gSpi.wrapper.delay_us = nullptr;
    gSpi.poll_only = 1;           // poll SE_GENI_M_IRQ_STATUS; keep GIC SPI 583 output disabled
    gSpi.allow_fifo_disabled = 1; // FIFO PIO fallback when firmware sets FIFO_IF_DISABLE (no GPI DMA path)
    gSpi.poll_limit = 1000000u;

    int rc = geni_spi_init(&gSpi);
    if (rc) {
        native_ir_stats[1] = rc;
        printf("[nuwa-ir] geni_spi_init failed rc=%d fw=%#x if_dis=%#x hp=%#x qup=%#x\n",
               rc, gSpi.info.fw_revision, gSpi.info.if_disable, gSpi.info.hw_param0, gSpi.info.qup_hw_version);
        return false;
    }
    const uint32_t oversampling = gSpi.oversampling ? gSpi.oversampling : 1u;
    nuwa_ir_clock_source_t choice;
    if (!chooseClock(choice, oversampling)) {
        native_ir_stats[1] = -19;
        return false;
    }
    gClockLevel = choice.sel;
    gClockSourceHz = choice.src_hz;
    gClockDfs = choice.dfs != 0u;

    rc = geni_spi_setup(&gSpi, 0u, 0u); // SPI mode 0, CS0
    if (rc) {
        native_ir_stats[1] = rc;
        printf("[nuwa-ir] geni_spi_setup failed rc=%d fw=%#x hp=%#x qup=%#x\n",
               rc, gSpi.info.fw_revision, gSpi.info.hw_param0, gSpi.info.qup_hw_version);
        return false;
    }
    uint32_t spi_speed = 0u, divider = 0u, actual = 0u;
    if (nuwa_ir_clock_plan(choice.src_hz, gCarrierHz, oversampling, &spi_speed, &divider, &actual)) {
        native_ir_stats[1] = -22;
        printf("[nuwa-ir] clock plan failed src=%u carrier=%u os=%u\n", choice.src_hz, gCarrierHz, oversampling);
        return false;
    }
    rc = geni_spi_set_clock(&gSpi, spi_speed, choice.src_hz, choice.sel);
    if (rc) {
        native_ir_stats[1] = rc;
        printf("[nuwa-ir] geni_spi_set_clock failed rc=%d speed=%u src=%u sel=%u div=%u\n",
               rc, spi_speed, choice.src_hz, static_cast<unsigned>(choice.sel), divider);
        return false;
    }
    gLastDivider = divider;
    gLastActualCarrier = actual;
    return true;
}

bool allocateBuffers() {
    if (!gWords) {
        gWords = static_cast<uint16_t *>(IOMalloc(NUWA_IR_MAX_WORDS * sizeof(uint16_t)));
        if (!gWords) {
            printf("[nuwa-ir] alloc words failed bytes=%u\n", static_cast<unsigned>(NUWA_IR_MAX_WORDS * sizeof(uint16_t)));
            return false;
        }
    }
    if (!gBytes) {
        gBytes = static_cast<uint8_t *>(IOMalloc(NUWA_IR_MAX_BYTES));
        if (!gBytes) {
            IOFree(gWords, NUWA_IR_MAX_WORDS * sizeof(uint16_t));
            gWords = nullptr;
            printf("[nuwa-ir] alloc bytes failed bytes=%u\n", static_cast<unsigned>(NUWA_IR_MAX_BYTES));
            return false;
        }
    }
    return true;
}

int failTx(const nuwa_ir_request_t *req, int rc) {
    ++gTxErrors;
    native_ir_stats[15] = rc;
    if (gTxErrors <= kLogTxLimit) {
        printf("[nuwa-ir] tx failed kind=%u rc=%d irq=%#x status=%#x txfs=%#x rxfs=%#x\n",
               static_cast<unsigned>(req ? req->kind : 0u), rc, gSpi.snap_irq, gSpi.snap_status,
               gSpi.snap_txfs, gSpi.snap_rxfs);
    }
    syncStats(rc);
    return rc;
}

int transmit(const nuwa_ir_request_t *req, uint32_t carrier_hz, uint32_t duty_percent) {
    if (!gReady || !gWords || !gBytes) return -19;
    if (req->kind == NUWA_IR_KIND_OFF) return 0;
    const uint32_t oversampling = gSpi.oversampling ? gSpi.oversampling : 1u;
    const uint32_t srcHz = gClockSourceHz ? gClockSourceHz : NUWA_IR_SRC_HZ;
    uint32_t spi_speed = 0u, divider = 0u, actual = 0u;
    if (nuwa_ir_clock_plan(srcHz, carrier_hz, oversampling, &spi_speed, &divider, &actual)) {
        return failTx(req, -22);
    }
    nuwa_ir_encoded_t enc;
    const int words = nuwa_ir_build_request(req, carrier_hz, duty_percent, gWords, NUWA_IR_MAX_WORDS, &enc);
    if (words < 0) return failTx(req, -22);
    if (words == 0) return 0;
    const uint32_t bytes = nuwa_ir_pack_bytes(gWords, enc.words, gBytes, NUWA_IR_MAX_BYTES);
    if (!bytes) return failTx(req, -22);
    int rc = geni_spi_set_clock(&gSpi, spi_speed, srcHz, gClockLevel);
    if (rc) return failTx(req, rc);
    rc = geni_spi_transfer(&gSpi, gBytes, nullptr, static_cast<size_t>(bytes), 0);
    gLastDivider = divider;
    gLastActualCarrier = actual;
    native_ir_stats[5] = static_cast<int32_t>(enc.words);
    native_ir_stats[6] = static_cast<int32_t>(bytes);
    native_ir_stats[14] = static_cast<int32_t>(enc.requested_us > 0x7fffffffull ? 0x7fffffffull : enc.requested_us);
    if (rc) return failTx(req, rc);
    native_ir_stats[15] = 0;
    ++gTxCount;
    syncStats(0);
    if (gTxCount <= kLogTxLimit) {
        printf("[nuwa-ir] tx #%u kind=%u words=%u bytes=%u carrier=%u->%u div=%u\n",
               gTxCount, static_cast<unsigned>(req->kind), enc.words, bytes,
               carrier_hz, actual, divider);
    }
    return 0;
}

int validateQueuedRequestLocked(const nuwa_ir_request_t &req, uint32_t carrier_hz) {
    if (req.kind == NUWA_IR_KIND_OFF) return 0;
    const uint32_t oversampling = gSpi.oversampling ? gSpi.oversampling : 1u;
    const uint32_t srcHz = gClockSourceHz ? gClockSourceHz : NUWA_IR_SRC_HZ;
    uint32_t spi_speed = 0u, divider = 0u, actual = 0u;
    if (nuwa_ir_clock_plan(srcHz, carrier_hz, oversampling, &spi_speed, &divider, &actual)) return -22;
    uint32_t words = 0u;
    if (nuwa_ir_request_fits(&req, carrier_hz, NUWA_IR_MAX_WORDS, &words)) return -22;
    return 0;
}

int enqueueRequest(const nuwa_ir_request_t &req, const char *command_text) {
    if (!gLock || !gReady) return -19;
    IOLockLock(gLock);
    if (gSlot.pending) {
        IOLockUnlock(gLock);
        return EBUSY;
    }
    const int error = validateQueuedRequestLocked(req, gCarrierHz);
    if (error) {
        IOLockUnlock(gLock);
        return error;
    }
    gSlot.request = req;
    gSlot.pending = 1u;
    if (command_text) {
        size_t n = 0u;
        while (n + 1u < sizeof gIrCommand && command_text[n]) {
            gIrCommand[n] = command_text[n];
            ++n;
        }
        gIrCommand[n] = '\0';
    }
    IOLockWakeup(gLock, &gSlot, false);
    IOLockUnlock(gLock);
    return 0;
}

int queueRequest(const nuwa_ir_request_t &req) {
    return enqueueRequest(req, nullptr);
}

int carrierSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req) {
    int value = static_cast<int>(gCarrierHz);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (!gLock) return ENXIO;
    if (value < static_cast<int>(NUWA_IR_CARRIER_MIN_HZ) ||
        value > static_cast<int>(NUWA_IR_CARRIER_MAX_HZ)) return EINVAL;
    IOLockLock(gLock);
    gCarrierHz = static_cast<uint32_t>(value);
    IOLockUnlock(gLock);
    return 0;
}

int dutySysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req) {
    int value = static_cast<int>(gDutyPercent);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    if (!gLock) return ENXIO;
    if (value < static_cast<int>(NUWA_IR_DUTY_MIN_PERCENT) ||
        value > static_cast<int>(NUWA_IR_DUTY_MAX_PERCENT)) return EINVAL;
    IOLockLock(gLock);
    gDutyPercent = static_cast<uint32_t>(value);
    IOLockUnlock(gLock);
    return 0;
}

int commandSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req) {
    char command[NUWA_IR_CMD_MAX];
    if (gLock) {
        IOLockLock(gLock);
        memcpy(command, gIrCommand, sizeof command);
        IOLockUnlock(gLock);
    } else {
        command[0] = '\0';
    }
    command[sizeof command - 1u] = '\0';
    const int error = sysctl_handle_string(oidp, command, static_cast<int>(sizeof command), req);
    if (error || !req->newptr) return error;
    command[sizeof command - 1u] = '\0';
    if (!gReady || !gLock) return ENXIO;
    nuwa_ir_request_t parsed;
    if (nuwa_ir_parse_command(command, &parsed)) return EINVAL;
    const int queued = enqueueRequest(parsed, command);
    if (queued) return queued == EBUSY ? EBUSY : EINVAL;
    return 0;
}

void registerSysctls() {
    static struct sysctl_oid carrierOid, dutyOid, commandOid;
    carrierOid.oid_parent = &sysctl__kern_children;
    carrierOid.oid_number = OID_AUTO;
    carrierOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    carrierOid.oid_name = "nuwa_ir_carrier";
    carrierOid.oid_handler = carrierSysctl;
    carrierOid.oid_fmt = "I";
    carrierOid.oid_descr = "nuwa IR carrier Hz (20000..60000, default 38000)";
    carrierOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&carrierOid);

    dutyOid.oid_parent = &sysctl__kern_children;
    dutyOid.oid_number = OID_AUTO;
    dutyOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    dutyOid.oid_name = "nuwa_ir_duty";
    dutyOid.oid_handler = dutySysctl;
    dutyOid.oid_fmt = "I";
    dutyOid.oid_descr = "nuwa IR duty cycle percent (1..100, default 50)";
    dutyOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&dutyOid);

    commandOid.oid_parent = &sysctl__kern_children;
    commandOid.oid_number = OID_AUTO;
    commandOid.oid_kind = int(CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    commandOid.oid_name = "nuwa_ir";
    commandOid.oid_handler = commandSysctl;
    commandOid.oid_fmt = "A";
    commandOid.oid_descr = "nuwa IR command: off | nec <addr> <cmd> | repeat | raw <us...> | burst <us>";
    commandOid.oid_version = SYSCTL_OID_VERSION;
    commandOid.oid_arg1 = gIrCommand;
    commandOid.oid_arg2 = static_cast<int>(sizeof gIrCommand);
    sysctl_register_oid(&commandOid);
}

void workerThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "nuwa-ir");
    IOSleep(kInitDelayMs);
    if (!setupPins()) { abortProbe(1, native_ir_stats[1] ? native_ir_stats[1] : -12); return; }
    if (!setupClocks()) { abortProbe(2, native_ir_stats[1] ? native_ir_stats[1] : -110); return; }
    native_ir_stats[0] = 1;
    if (!setupSpi()) { abortProbe(3, native_ir_stats[1] ? native_ir_stats[1] : -19); return; }
    native_ir_stats[0] = 2;
    if (!allocateBuffers()) { abortProbe(4, -12); return; }
    gReady = true;
    registerSysctls();
    native_ir_stats[0] = 3;
    syncStats(0);
    printf("[nuwa-ir] ready: se=%#x wrapper=%#x level=%u src=%u dfs=%d carrier=%u->%u div=%u fw=%#x qup=%#x fifo_dis=%d\n",
           static_cast<unsigned>(kSe), static_cast<unsigned>(kWrapper), gClockLevel, gClockSourceHz,
           gClockDfs ? 1 : 0, gCarrierHz, gLastActualCarrier, gLastDivider, gSpi.info.fw_revision,
           gSpi.info.qup_hw_version, gSpi.info.fifo_disabled);

    if (gMode == 2u || gMode == 3u) {
        nuwa_ir_request_t req;
        nuwa_ir_request_clear(&req);
        if (gMode == 2u) {
            req.kind = NUWA_IR_KIND_NEC;
            req.address = 0u;
            req.command = 0u;
        } else {
            req.kind = NUWA_IR_KIND_BURST;
            req.burst_us = 100000u;
        }
        const int bootRc = transmit(&req, gCarrierHz, gDutyPercent);
        printf("[nuwa-ir] boot test mode=%u rc=%d\n", gMode, bootRc);
    }

    for (;;) {
        nuwa_ir_request_t local;
        IOLockLock(gLock);
        while (!gSlot.pending) IOLockSleep(gLock, &gSlot, THREAD_UNINT);
        local = gSlot.request;
        gSlot.pending = 0u;
        const uint32_t carrier = gCarrierHz;
        const uint32_t duty = gDutyPercent;
        IOLockUnlock(gLock);
        (void)transmit(&local, carrier, duty); // failures counted/logged/stats in transmit()
    }
}

} // namespace

extern "C" void nuwa_ir_probe(void) {
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&gProbeStarted, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    unsigned mode = 1u;
    PE_parse_boot_argn("nuwa-ir", &mode, sizeof mode);
    if (mode == 0u) {
        native_ir_stats[0] = 0;
        return;
    }
    gMode = mode;
    gLock = IOLockAlloc();
    if (!gLock) {
        native_ir_stats[0] = -1;
        printf("[nuwa-ir] probe failed: lock alloc\n");
        __atomic_store_n(&gProbeStarted, 0u, __ATOMIC_RELEASE);
        return;
    }
    thread_t th = nullptr;
    const kern_return_t kr = kernel_thread_start(workerThread, nullptr, &th);
    if (kr == KERN_SUCCESS && th) {
        thread_deallocate(th);
    } else {
        IOLockFree(gLock);
        gLock = nullptr;
        native_ir_stats[0] = -2;
        printf("[nuwa-ir] probe failed: thread start kr=%#x\n", static_cast<unsigned>(kr));
        __atomic_store_n(&gProbeStarted, 0u, __ATOMIC_RELEASE);
    }
}

extern "C" bool nuwa_ir_available(void) {
    return __atomic_load_n(&native_ir_stats[0], __ATOMIC_ACQUIRE) == 3;
}

extern "C" int nuwa_ir_send_nec(uint8_t address, uint8_t command) {
    nuwa_ir_request_t req;
    nuwa_ir_request_clear(&req);
    req.kind = NUWA_IR_KIND_NEC;
    req.address = address;
    req.command = command;
    return queueRequest(req);
}

extern "C" int nuwa_ir_burst(uint32_t microseconds) {
    if (microseconds == 0u || microseconds > NUWA_IR_MAX_DURATION_US) return -22;
    nuwa_ir_request_t req;
    nuwa_ir_request_clear(&req);
    req.kind = NUWA_IR_KIND_BURST;
    req.burst_us = microseconds;
    return queueRequest(req);
}

extern "C" int nuwa_ir_send_raw(const uint32_t *durations_us, uint32_t count) {
    if (!durations_us || count == 0u || count > NUWA_IR_MAX_RAW) return -22;
    nuwa_ir_request_t req;
    nuwa_ir_request_clear(&req);
    req.kind = NUWA_IR_KIND_RAW;
    req.raw_count = static_cast<uint16_t>(count);
    for (uint32_t i = 0u; i < count; ++i) req.raw_us[i] = durations_us[i];
    return queueRequest(req);
}

extern "C" int nuwa_ir_send_command(const char *command) {
    nuwa_ir_request_t req;
    if (nuwa_ir_parse_command(command, &req)) return -22;
    if (req.kind == NUWA_IR_KIND_OFF) return 0;
    return queueRequest(req);
}

// BootLog.c prints this row through a weak_import call; the IR row appears even when the probe fails.
extern "C" unsigned nuwa_ir_row(char *row, unsigned size) {
    if (!row || size < 2u) return 0u;
    const int written = snprintf(row, size,
        "[ir] st=%d rc=%d fw=%x tx=%d err=%d wc=%d bc=%d car=%d->%d div=%d lvl=%d hp=%x qup=%x fl=%x bt=%d dur=%d src=%u dfs=%d",
        native_ir_stats[0], native_ir_stats[1], static_cast<unsigned>(native_ir_stats[2]),
        native_ir_stats[3], native_ir_stats[4], native_ir_stats[5], native_ir_stats[6],
        native_ir_stats[7], native_ir_stats[8], native_ir_stats[9], native_ir_stats[10],
        static_cast<unsigned>(native_ir_stats[11]), static_cast<unsigned>(native_ir_stats[12]),
        static_cast<unsigned>(native_ir_stats[13]), native_ir_stats[15], native_ir_stats[14],
        static_cast<unsigned>(gClockSourceHz), gClockDfs ? 1 : 0);
    if (written <= 0) {
        row[0] = '\0';
        return 0u;
    }
    return static_cast<unsigned>(written) >= size ? size - 1u : static_cast<unsigned>(written);
}
