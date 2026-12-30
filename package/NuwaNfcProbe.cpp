// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Xiaomi 13 Pro (nuwa, SM8550) NXP SN-NCI NFC diagnostic probe.
// Hardware: qcom,sn-nci at i2c@a80000@0x28 (QUP1 SE0, 1 MHz, GIC SPI 353),
// TLMM GPIO55 IRQ, GPIO30 VEN, GPIO12 FIRM, GPIO31 CLKREQ, GPIO28/29 I2C,
// L15B 1.8 V (RPMh ldob15). The USB PS5169 retimer shares 0x28 and is gated
// off by patches/qcomdwc3/0009-nuwa-usb-retimer-board-gate.patch.
//
// Safe default: no hardware probe and no RF at boot. Opt-in only:
//   boot arg nuwa-nfc=1  -> RESET + INIT, then power down
//   boot arg nuwa-nfc=2  -> RESET + INIT + RF_DISCOVERY, then power down
//   sysctl kern.nuwa_nfc write 1/2 (same modes), write 0 = no-op/off
// Read kern.nuwa_nfc returns packed status:
//   [7:0] last mode, [15:8] SM state, [23:16] stage (two's complement),
//   [31:24] last error (two's complement).
// native_nfc_stats[16]:
// [0] stage (0 idle, 1 gate/hw, 2 bus/power, 3 NCI, 4 done, negative failure),
// [1] requested mode, [2] NCI SM state, [3] last error, [4] last RX
// mt<<24|gid<<16|oid<<8|nci_status, [5] TX frames, [6] RX packets,
// [7] RX fragments, [8] timeouts, [9] I2C errors, [10] protocol errors,
// [11] pin levels VEN|FIRM<<1|CLKREQ<<2|IRQ<<3, [12] clock result |
// post CLK_CFG<<8, [13] post SCL_COUNTERS, [14] rail result | IRQ count<<8,
// [15] sysctl writes (16b, saturating) | diagnostic runs (15b, saturating)<<16.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/simple_lock.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <string.h>
#include "AppsSmmuLock.h"

extern "C" {
#include "GeniI2c.h"
#include "QcomRpmh.h"
#include "NuwaNfcCore.h"
}

extern "C" int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
extern "C" int armcpu_spi_share(uint32_t, void (*)(void *), void *) __attribute__((weak_import));
extern "C" bool sm8550_gcc_update32(volatile uint32_t *, uint32_t, uint32_t) __attribute__((weak_import));

extern "C" { volatile int32_t native_nfc_stats[16]; }

namespace {

constexpr uint64_t kGcc = 0x00100000ULL, kTlmm = 0x0f100000ULL;
constexpr uint32_t kTlmmMapSize = 0x40000u; /* covers GPIO55 page */
constexpr uint32_t kSeIntid = NUWA_NFC_GIC_INTID, kTlmmIntid = NUWA_NFC_TLMM_INTID;
constexpr uint32_t kPinIo = 0x4u, kIntrCfg = 0x8u, kIntrStatus = 0xcu;
constexpr uint32_t kNciTimeoutMs = 1000u, kOverallTimeoutMs = 5000u;
constexpr uint32_t kBusWaitMs = 50u;

struct Region {
    OSSharedPtr<IOMemoryMap> keep;
    uintptr_t va = 0;
};

bool mapRegion(uint64_t phys, uint64_t length, Region &region)
{
    if (region.va)
        return true;
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory)
        return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}

void unmapRegion(Region &region)
{
    region.keep = OSSharedPtr<IOMemoryMap>();
    region.va = 0;
}

uint32_t rd32(uintptr_t base, uint32_t reg)
{
    return *reinterpret_cast<volatile uint32_t *>(base + reg);
}

void wr32(uintptr_t base, uint32_t reg, uint32_t value)
{
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

uint32_t ioRd(void *ctx, uint32_t reg)
{
    return rd32(reinterpret_cast<uintptr_t>(ctx), reg);
}

void ioWr(void *ctx, uint32_t reg, uint32_t value)
{
    wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);
}

uint64_t nowMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000ull;
}

uint64_t deadlineMs(uint32_t ms)
{
    uint64_t d = 0;
    clock_interval_to_deadline(ms ? ms : 1u, kMillisecondScale, &d);
    return d;
}

struct NfcHw {
    Region tlmm, gccLow, gcc18, gcc23, gccVote, se;
    GeniI2c bus;
    IOSimpleLock *busLock = nullptr;
    uint32_t clockWords[16] = {};
    uint32_t pinCtlOrig[6] = {};
    uint32_t pinIoOrig[6] = {};
    uint32_t irqIntrCfgOrig = 0;
    uint32_t irqIntrStatusOrig = 0;
    int railResult = 0;
    bool pinsSaved = false, pinsConfigured = false;
    bool gpllEnabled = false, se0BitAdded = false, railVoted = false;
    bool tlmmShared = false, seAttached = false;
    bool ready = false;
};

constexpr unsigned kPins[] = {NUWA_NFC_GPIO_SDA, NUWA_NFC_GPIO_SCL, NUWA_NFC_GPIO_VEN,
                              NUWA_NFC_GPIO_FIRM, NUWA_NFC_GPIO_CLKREQ, NUWA_NFC_GPIO_IRQ};

NfcHw gHw;
IOLock *gStateLock = nullptr;
volatile int32_t gRequestedMode = 0;
volatile uint32_t gWake = 0;
volatile int gBusResult = GeniPending;
volatile uint32_t gBusIrqs = 0, gNfcIrqs = 0;
volatile uint32_t gNfcPending = 0;
volatile uint32_t gBusWake = 0, gNfcWake = 0;
bool gProbeStarted = false;

bool dtPropertyToken(IORegistryEntry *entry, const char *name, const char *token)
{
    if (!entry)
        return false;
    OSData *data = OSDynamicCast(OSData, entry->getProperty(name));
    if (!data)
        return false;
    const char *bytes = static_cast<const char *>(data->getBytesNoCopy());
    return bytes && nuwa_usb_dt_token_match(bytes, (unsigned)data->getLength(), token);
}

bool dtPathToken(const char *path, const char *name, const char *token)
{
    if (!gIODTPlane)
        return false;
    IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
    const bool match = dtPropertyToken(entry, name, token);
    if (entry)
        entry->release();
    return match;
}

bool dtPathCompatible(const char *path, const char *compatible)
{
    return dtPathToken(path, "compatible", compatible);
}

/* Uses the same DT facts and NuwaUsbRetimerCore decision as USB patch 0009:
 * on nuwa the PS5169 retimer is denied, so 0x28 belongs exclusively to NFC.
 * The stock nuwa ABL DTB exposes i2c@a80000 (qcom,geni-i2c) but no nq@28
 * child; accept that SE0 I2C node on nuwa while keeping the retimer gate. */
int nfcGate(int request)
{
    NuwaUsbRetimerSignals usb = {};
    usb.boardNuwa = dtPathToken("/", "compatible", "xiaomi,nuwa") ||
                    dtPathToken("/", "model", "Xiaomi 13 Pro") ||
                    dtPathToken("/product", "model", "xiaomi,nuwa");
    usb.hasNfcAt0x28 = dtPathCompatible("/soc/qcom,qupv3_1_geni_se@ac0000/i2c@a80000/nq@28", "qcom,sn-nci") ||
                       dtPathCompatible("/soc@0/geniqup@ac0000/i2c@a80000/nq@28", "qcom,sn-nci");
    const bool hasSe0I2c = dtPathCompatible("/soc/qcom,qupv3_1_geni_se@ac0000/i2c@a80000", "qcom,geni-i2c") ||
                            dtPathCompatible("/soc@0/geniqup@ac0000/i2c@a80000", "qcom,geni-i2c");
    usb.hasSbuUartGpio7 = dtPathToken("/soc/pinctrl@f000000/sbu_uart_en_ctrl/uart_audio_en_active/config", "pins", "gpio7") ||
                          dtPathToken("/soc/pinctrl@f000000/sbu_uart_en_ctrl/uart_audio_en_idle/config", "pins", "gpio7");
    uint32_t retimer = 0;
    usb.bootRetimer = PE_parse_boot_argn("usb-retimer", &retimer, sizeof retimer) ? (retimer ? 1 : 0) : -1;
    const bool usbAllowed = nuwa_usb_retimer_allowed(&usb);

    NuwaNfcGateSignals signals = {};
    signals.boardNuwa = usb.boardNuwa;
    signals.hasSnNciAt0x28 = usb.hasNfcAt0x28;
    signals.hasSe0I2c = hasSe0I2c;
    signals.usbRetimerAllowed = usbAllowed;
    signals.request = request;
    const int decision = nuwa_nfc_gate_decision(&signals);
    if (decision != kNuwaNfcGateAllow) {
        IOLog("nuwa-nfc: gate decision=%d board=%d sn_nci=%d se0=%d usb=%d req=%d\n",
              decision, usb.boardNuwa ? 1 : 0, usb.hasNfcAt0x28 ? 1 : 0, hasSe0I2c ? 1 : 0,
              usbAllowed ? 1 : 0, request);
    }
    return decision;
}

uint32_t gccRead(uint32_t reg)
{
    const uintptr_t base = (reg >> 12) == 0x18 ? gHw.gcc18.va :
                           (reg >> 12) == 0x23 ? gHw.gcc23.va : gHw.gccLow.va;
    return rd32(base, reg & 0xfffu);
}

bool gccUpdate(uint32_t reg, uint32_t clear, uint32_t set)
{
    if (!gHw.gccVote.va)
        return false;
    volatile uint32_t *p = reinterpret_cast<volatile uint32_t *>(gHw.gccVote.va + (reg & 0xfffu));
    if (sm8550_gcc_update32)
        return sm8550_gcc_update32(p, clear, set);
    const uint32_t old = rd32(gHw.gccVote.va, reg & 0xfffu);
    wr32(gHw.gccVote.va, reg & 0xfffu, (old & ~clear) | set);
    const uint32_t now = rd32(gHw.gccVote.va, reg & 0xfffu);
    return (now & set) == set && (now & (clear & ~set)) == 0;
}

bool setupClocks()
{
    if (!mapRegion(kGcc, 0x1000, gHw.gccLow) ||
        !mapRegion(kGcc + 0x18000, 0x1000, gHw.gcc18) ||
        !mapRegion(kGcc + 0x23000, 0x1000, gHw.gcc23) ||
        !mapRegion(kGcc + 0x52000, 0x1000, gHw.gccVote)) {
        IOLog("nuwa-nfc: gcc map failed low=%d 18=%d 23=%d vote=%d\n",
              gHw.gccLow.va ? 1 : 0, gHw.gcc18.va ? 1 : 0, gHw.gcc23.va ? 1 : 0, gHw.gccVote.va ? 1 : 0);
        return false;
    }
    if (!gHw.gpllEnabled) {
        if (!gccUpdate(NUWA_NFC_GCC_GPLL0_ENABLE, 0, 1u)) {
            IOLog("nuwa-nfc: gpll0 vote failed en=%#x\n",
                  gHw.gccVote.va ? rd32(gHw.gccVote.va, NUWA_NFC_GCC_GPLL0_ENABLE & 0xfffu) : 0u);
            return false;
        }
        bool gpllReady = false;
        for (unsigned i = 0; i < 10000u; ++i) {
            if (rd32(gHw.gccLow.va, NUWA_NFC_GCC_GPLL0_MODE) & (1u << 31)) {
                gpllReady = true;
                break;
            }
            IODelay(10);
        }
        if (!gpllReady) {
            IOLog("nuwa-nfc: gpll0 unlock mode=%#x en=%#x\n",
                  rd32(gHw.gccLow.va, NUWA_NFC_GCC_GPLL0_MODE),
                  rd32(gHw.gccVote.va, NUWA_NFC_GCC_GPLL0_ENABLE & 0xfffu));
            return false;
        }
        gHw.gpllEnabled = true;
    }

    const uint32_t origVote = rd32(gHw.gccVote.va, NUWA_NFC_GCC_VOTE & 0xfffu);
    if ((origVote & (1u << 22)) == 0)
        gHw.se0BitAdded = true;
    if (!gccUpdate(NUWA_NFC_GCC_VOTE, 0, NUWA_NFC_GCC_VOTE_BITS)) {
        IOLog("nuwa-nfc: wrap1 vote failed vote=%#x\n", rd32(gHw.gccVote.va, NUWA_NFC_GCC_VOTE & 0xfffu));
        return false;
    }
    const uint32_t halts[] = {NUWA_NFC_HALT_CORE_2X, NUWA_NFC_HALT_CORE, NUWA_NFC_HALT_M_AHB,
                              NUWA_NFC_HALT_S_AHB, NUWA_NFC_HALT_S0};
    uint32_t stuckReg = 0u, stuckVal = 0u;
    for (unsigned i = 0; i < 2000u; ++i) {
        bool running = true;
        for (uint32_t reg : halts) {
            const uint32_t v = gccRead(reg);
            if ((v & TB_CBCR_CLK_OFF) && !(v & 2u)) {
                running = false;
                stuckReg = reg;
                stuckVal = v;
            }
        }
        if (running)
            return true;
        IODelay(10);
    }
    IOLog("nuwa-nfc: gcc halt timeout reg=%#x val=%#x vote=%#x\n",
          stuckReg, stuckVal, rd32(gHw.gccVote.va, NUWA_NFC_GCC_VOTE & 0xfffu));
    return false;
}

bool setupPins()
{
    if (gHw.pinsConfigured)
        return true;
    if (!mapRegion(kTlmm, kTlmmMapSize, gHw.tlmm))
        return false;
    for (unsigned i = 0; i < sizeof kPins / sizeof kPins[0]; ++i) {
        const uint32_t ctl = tb_tlmm_ctl(kPins[i]);
        gHw.pinCtlOrig[i] = rd32(gHw.tlmm.va, ctl);
        gHw.pinIoOrig[i] = rd32(gHw.tlmm.va, ctl + kPinIo);
    }
    const uint32_t irqCtl = tb_tlmm_ctl(NUWA_NFC_GPIO_IRQ);
    gHw.irqIntrCfgOrig = rd32(gHw.tlmm.va, irqCtl + kIntrCfg);
    gHw.irqIntrStatusOrig = rd32(gHw.tlmm.va, irqCtl + kIntrStatus);
    gHw.pinsSaved = true;
    wr32(gHw.tlmm.va, tb_tlmm_ctl(NUWA_NFC_GPIO_SDA), NUWA_NFC_PIN_CTL_I2C);
    wr32(gHw.tlmm.va, tb_tlmm_ctl(NUWA_NFC_GPIO_SCL), NUWA_NFC_PIN_CTL_I2C);
    wr32(gHw.tlmm.va, tb_tlmm_io(NUWA_NFC_GPIO_VEN), 0);
    wr32(gHw.tlmm.va, tb_tlmm_ctl(NUWA_NFC_GPIO_VEN), NUWA_NFC_PIN_CTL_OUTPUT);
    wr32(gHw.tlmm.va, tb_tlmm_io(NUWA_NFC_GPIO_FIRM), 0);
    wr32(gHw.tlmm.va, tb_tlmm_ctl(NUWA_NFC_GPIO_FIRM), NUWA_NFC_PIN_CTL_OUTPUT);
    /* DTS nfc_enable_active sets bias-disable on CLKREQ (input, no pull). */
    wr32(gHw.tlmm.va, tb_tlmm_ctl(NUWA_NFC_GPIO_CLKREQ), NUWA_NFC_PIN_CTL_INPUT_NOPULL);
    wr32(gHw.tlmm.va, tb_tlmm_ctl(NUWA_NFC_GPIO_IRQ), NUWA_NFC_PIN_CTL_INPUT_PULLDOWN);
    wr32(gHw.tlmm.va, irqCtl + kIntrCfg, gHw.irqIntrCfgOrig & ~1u);
    wr32(gHw.tlmm.va, irqCtl + kIntrStatus, 0);
    gHw.pinsConfigured = true;
    return true;
}

void restorePins()
{
    if (!gHw.pinsSaved || !gHw.tlmm.va) {
        gHw.pinsConfigured = false;
        gHw.pinsSaved = false;
        return;
    }
    for (unsigned i = 0; i < sizeof kPins / sizeof kPins[0]; ++i) {
        const uint32_t ctl = tb_tlmm_ctl(kPins[i]);
        wr32(gHw.tlmm.va, ctl + kPinIo, gHw.pinIoOrig[i]);
        wr32(gHw.tlmm.va, ctl, gHw.pinCtlOrig[i]);
    }
    const uint32_t irqCtl = tb_tlmm_ctl(NUWA_NFC_GPIO_IRQ);
    wr32(gHw.tlmm.va, irqCtl + kIntrCfg, gHw.irqIntrCfgOrig);
    wr32(gHw.tlmm.va, irqCtl + kIntrStatus, 0);
    gHw.pinsConfigured = false;
    gHw.pinsSaved = false;
}

/* Unmap the private clock/engine windows. TLMM is handled separately in
 * rollbackHardware because a shared TLMM IRQ handler stays registered. */
void unmapRegions()
{
    unmapRegion(gHw.gccLow);
    unmapRegion(gHw.gcc18);
    unmapRegion(gHw.gcc23);
    unmapRegion(gHw.gccVote);
    unmapRegion(gHw.se);
    for (unsigned i = 0; i < (unsigned)sizeof gHw.bus; ++i)
        ((uint8_t *)&gHw.bus)[i] = 0;
}

int voteRailL15B()
{
    constexpr size_t kDbSize = NUWA_NFC_RPMH_CMD_DB_SIZE;
    uint8_t *db = static_cast<uint8_t *>(IOMallocData(kDbSize));
    if (!db)
        return -12;
    Region dbw, rsc;
    if (!mapRegion(NUWA_NFC_RPMH_CMD_DB_BASE, kDbSize, dbw) ||
        !mapRegion(NUWA_NFC_RPMH_RSC_BASE, NUWA_NFC_RPMH_RSC_SIZE, rsc)) {
        IOFreeData(db, kDbSize);
        return -12;
    }
    for (size_t i = 0; i < kDbSize; i += 4) {
        const uint32_t w = rd32(dbw.va, static_cast<uint32_t>(i));
        memcpy(db + i, &w, 4);
    }
    QcomRpmhResource res;
    if (qcom_cmd_db_find(db, kDbSize, NUWA_NFC_RAIL_NAME, &res)) {
        IOFreeData(db, kDbSize);
        return -2;
    }
    const QcomRscLayout layout = qcom_rsc_layout(rd32(rsc.va, 0));
    AppsSmmuLock tcsOwner;
    if (!tcsOwner.ready()) {
        IOFreeData(db, kDbSize);
        return -16;
    }
    auto send = [&](uint32_t address, uint32_t value) -> bool {
        QcomRpmhWrite writes[16];
        const unsigned n = qcom_rpmh_active_request(&layout, NUWA_NFC_RPMH_TCS, &address, &value, 1, writes, 16);
        if (n == 0 || n > 16u)
            return false;
        for (unsigned i = 0; i < n; ++i)
            wr32(rsc.va, NUWA_NFC_RPMH_TCS_OFFSET + writes[i].offset, writes[i].value);
        IOSleep(2);
        const unsigned m = qcom_rpmh_finish(&layout, NUWA_NFC_RPMH_TCS, writes, 16);
        if (m == 0 || m > 16u)
            return false;
        for (unsigned i = 0; i < m; ++i)
            wr32(rsc.va, NUWA_NFC_RPMH_TCS_OFFSET + writes[i].offset, writes[i].value);
        return true;
    };
    if (!send(res.address + 8u, NUWA_NFC_RAIL_MODE_HPM) ||
        !send(res.address, NUWA_NFC_RAIL_MV) ||
        !send(res.address + 4u, 1u)) {
        IOFreeData(db, kDbSize);
        return -5;
    }
    IOFreeData(db, kDbSize);
    return 1;
}

bool setupBus()
{
    if (!mapRegion(NUWA_NFC_SE_BASE, NUWA_NFC_SE_SIZE, gHw.se))
        return false;
    const GeniIo seIo = {ioRd, ioWr, reinterpret_cast<void *>(gHw.se.va)};
    const GeniIo rcgIo = {ioRd, nullptr,
                          reinterpret_cast<void *>(gHw.gcc18.va + (NUWA_NFC_GCC_RCG & 0xfffu))};
    const int clockResult = nuwa_nfc_i2c_clock(&seIo, &rcgIo, gHw.clockWords);
    native_nfc_stats[12] = (clockResult & 0xff) | (static_cast<int32_t>(gHw.clockWords[8] & 0xffu) << 8);
    native_nfc_stats[13] = static_cast<int32_t>(gHw.clockWords[9]);
    if (clockResult)
        return false;
    uint32_t config = 0;
    return geni_i2c_prepare(&gHw.bus, &seIo, NUWA_NFC_I2C_ADDR, &config) == 0;
}

void nfcBusIrq(void *)
{
    if (!gHw.busLock)
        return;
    IOSimpleLockLock(gHw.busLock);
    const int result = geni_i2c_poll(&gHw.bus);
    if (result != GeniPending)
        __atomic_store_n(&gBusResult, result, __ATOMIC_RELEASE);
    IOSimpleLockUnlock(gHw.busLock);
    __atomic_fetch_add(&gBusIrqs, 1, __ATOMIC_RELEASE);
    if (result != GeniPending)
        thread_wakeup((event_t)&gBusWake);
}

void nfcTlmmIrq(void *)
{
    if (!gHw.tlmm.va)
        return;
    const uint32_t ctl = tb_tlmm_ctl(NUWA_NFC_GPIO_IRQ);
    if (rd32(gHw.tlmm.va, ctl + kIntrStatus) & 1u) {
        wr32(gHw.tlmm.va, ctl + kIntrStatus, 0);
        __atomic_store_n(&gNfcPending, 1u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&gNfcIrqs, 1, __ATOMIC_RELEASE);
        thread_wakeup((event_t)&gNfcWake);
    }
}

/* Share the TLMM summary line (SPI 240) before attaching the exclusive SE
 * engine IRQ (SPI 353). Both calls retry kIOReturnNotReady a finite number of
 * times; progress is recorded in NuwaNfcIrqState so a retry after an SE attach
 * failure keeps the TLMM share and never re-attaches an already-bound SPI. */
bool setupInterrupts()
{
    if (!armcpu_spi_attach || !armcpu_spi_share)
        return false;
    NuwaNfcIrqState state = {gHw.tlmmShared, gHw.seAttached};
    for (;;) {
        const int step = nuwa_nfc_irq_next(&state);
        if (step == NuwaNfcIrqReady)
            break;
        int rc = -1;
        for (unsigned tries = 0;; ++tries) {
            if (step == NuwaNfcIrqShareTlmm)
                rc = armcpu_spi_share(kTlmmIntid, nfcTlmmIrq, nullptr);
            else if (step == NuwaNfcIrqAttachSe)
                rc = armcpu_spi_attach(kSeIntid, false, nfcBusIrq, nullptr, nullptr, nullptr);
            if (rc != kIOReturnNotReady || tries >= 60u)
                break;
            IOSleep(250);
        }
        if (rc) {
            gHw.tlmmShared = state.tlmmShared;
            gHw.seAttached = state.seAttached;
            IOLog("nuwa-nfc: irq step %d failed rc=0x%x (tlmm=%d se=%d)\n",
                  step, rc, state.tlmmShared ? 1 : 0, state.seAttached ? 1 : 0);
            return false;
        }
        (void)nuwa_nfc_irq_step_done(&state, step, rc);
        gHw.tlmmShared = state.tlmmShared;
        gHw.seAttached = state.seAttached;
    }
    return true;
}

void armNfcIrqPin(bool enable)
{
    if (!gHw.tlmm.va)
        return;
    const uint32_t ctl = tb_tlmm_ctl(NUWA_NFC_GPIO_IRQ);
    uint32_t cfg = rd32(gHw.tlmm.va, ctl + kIntrCfg);
    cfg &= ~((7u << 5) | (3u << 2) | (1u << 1) | 1u);
    cfg |= NUWA_NFC_IRQ_CFG_BASE;
    if (enable)
        cfg |= 1u;
    wr32(gHw.tlmm.va, ctl + kIntrCfg, cfg);
    wr32(gHw.tlmm.va, ctl + kIntrStatus, 0);
}

/* Undo only the private parts of a failed setup: restore the saved pinmux and
 * IRQ trigger state, drop our SE0 bit 22 vote when we added it, and unmap the
 * regions. Shared GPLL0/QUP1 core-AHB votes, the L15B rail vote (shared with
 * Wi-Fi/audio) and an already-registered TLMM share are retained so retries are
 * idempotent and cannot cut another driver's clock or supply. */
void rollbackHardware(int fail)
{
    NuwaNfcRollbackPlan plan = {};
    (void)nuwa_nfc_rollback_plan(gHw.pinsConfigured, gHw.se0BitAdded, gHw.railVoted,
                                 gHw.tlmmShared, gHw.seAttached, &plan);
    if (plan.restorePins)
        restorePins();
    if (plan.clearSe0Vote && gHw.gccVote.va) {
        if (gccUpdate(NUWA_NFC_GCC_VOTE, 1u << 22, 0))
            gHw.se0BitAdded = false;
    }
    if (plan.unmapRegions) {
        unmapRegions();
        /* A registered TLMM share cannot be detached; keep its mapping so a
         * late nfcTlmmIrq cannot dereference an unmapped register window. */
        if (!plan.keepTlmmShare)
            unmapRegion(gHw.tlmm);
    }
    IOLog("nuwa-nfc: setup rollback fail=%d pins=%d se0=%d unmap=%d keep_gpll=%d keep_rail=%d keep_tlmm=%d\n",
          fail, plan.restorePins ? 1 : 0, plan.clearSe0Vote ? 1 : 0, plan.unmapRegions ? 1 : 0,
          plan.keepSharedVotes ? 1 : 0, plan.keepRail ? 1 : 0, plan.keepTlmmShare ? 1 : 0);
}

int setupHardware()
{
    if (gHw.ready)
        return 0;
    if (!gHw.busLock)
        return -1;
    int fail = 0;
    do {
        if (!setupPins()) {
            fail = -1;
            break;
        }
        if (!setupClocks()) {
            fail = -2;
            break;
        }
        if (!gHw.railVoted) {
            gHw.railResult = voteRailL15B();
            if (gHw.railResult < 0) {
                fail = -3;
                break;
            }
            gHw.railVoted = true;
        }
        if (!setupBus()) {
            fail = -4;
            break;
        }
        if (!setupInterrupts()) {
            fail = -5;
            break;
        }
        gHw.ready = true;
        return 0;
    } while (false);
    rollbackHardware(fail);
    return fail;
}

bool prepareBusForRun()
{
    if (!gHw.ready || !gHw.busLock)
        return false;
    const GeniIo seIo = {ioRd, ioWr, reinterpret_cast<void *>(gHw.se.va)};
    IOSimpleLockLock(gHw.busLock);
    for (unsigned i = 0; i < 4u && geni_i2c_busy(&gHw.bus); ++i)
        (void)geni_i2c_timeout(&gHw.bus);
    if (geni_i2c_busy(&gHw.bus)) {
        IOSimpleLockUnlock(gHw.busLock);
        return false;
    }
    uint32_t config = 0;
    const int rc = geni_i2c_prepare(&gHw.bus, &seIo, NUWA_NFC_I2C_ADDR, &config);
    IOSimpleLockUnlock(gHw.busLock);
    return rc == 0;
}

int waitBusDone()
{
    int result = GeniPending;
    for (unsigned step = 0; step < 4u && result == GeniPending; ++step) {
        const uint64_t deadline = deadlineMs(kBusWaitMs);
        wait_result_t waited = THREAD_AWAKENED;
        while ((result = __atomic_load_n(&gBusResult, __ATOMIC_ACQUIRE)) == GeniPending &&
               waited != THREAD_TIMED_OUT) {
            assert_wait_deadline((event_t)&gBusWake, THREAD_UNINT, deadline);
            if ((result = __atomic_load_n(&gBusResult, __ATOMIC_ACQUIRE)) != GeniPending) {
                clear_wait(current_thread(), THREAD_AWAKENED);
                break;
            }
            waited = thread_block(THREAD_CONTINUE_NULL);
        }
        if (result != GeniPending)
            break;
        IOInterruptState state = IOSimpleLockLockDisableInterrupt(gHw.busLock);
        result = __atomic_load_n(&gBusResult, __ATOMIC_ACQUIRE);
        if (result == GeniPending)
            result = geni_i2c_timeout(&gHw.bus);
        IOSimpleLockUnlockEnableInterrupt(gHw.busLock, state);
    }
    return result == GeniPending ? GeniFailed : result;
}

int i2cWrite(const uint8_t *data, uint32_t length)
{
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(gHw.busLock);
    __atomic_store_n(&gBusResult, GeniPending, __ATOMIC_RELEASE);
    const int started = geni_i2c_start_write_buffer(&gHw.bus, data, length);
    IOSimpleLockUnlockEnableInterrupt(gHw.busLock, state);
    if (started)
        return GeniFailed;
    return waitBusDone();
}

int i2cReadOnly(uint8_t *buffer, uint32_t length)
{
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(gHw.busLock);
    __atomic_store_n(&gBusResult, GeniPending, __ATOMIC_RELEASE);
    const int started = geni_i2c_start_read_only_buffer(&gHw.bus, buffer, length);
    IOSimpleLockUnlockEnableInterrupt(gHw.busLock, state);
    if (started)
        return GeniFailed;
    return waitBusDone();
}

bool nfcLineReady()
{
    if (!gHw.tlmm.va)
        return false;
    const uint32_t ctl = tb_tlmm_ctl(NUWA_NFC_GPIO_IRQ);
    return (rd32(gHw.tlmm.va, ctl + kIntrStatus) & 1u) != 0 ||
           (rd32(gHw.tlmm.va, ctl + kPinIo) & 1u) != 0;
}

bool nfcIrqAsserted()
{
    return __atomic_load_n(&gNfcPending, __ATOMIC_ACQUIRE) != 0 || nfcLineReady();
}

int waitNfcReady(uint64_t deadline)
{
    for (;;) {
        if (nfcIrqAsserted())
            return 1;
        const uint64_t now = nowMs();
        if (now >= deadline)
            return 0;
        const uint32_t left = static_cast<uint32_t>(deadline - now);
        const uint32_t step = left > 20u ? 20u : left;
        assert_wait_deadline((event_t)&gNfcWake, THREAD_UNINT, deadlineMs(step));
        if (nfcIrqAsserted() || nowMs() >= deadline)
            clear_wait(current_thread(), THREAD_AWAKENED);
        else
            thread_block(THREAD_CONTINUE_NULL);
    }
}

int readNfcFragment(uint8_t *wire, unsigned *wireLen)
{
    uint8_t hdr[NUWA_NFC_HEADER_LEN];
    if (i2cReadOnly(hdr, NUWA_NFC_HEADER_LEN) != GeniDone)
        return -1;
    const unsigned plen = hdr[2];
    for (unsigned i = 0; i < NUWA_NFC_HEADER_LEN; ++i)
        wire[i] = hdr[i];
    if (plen && i2cReadOnly(wire + NUWA_NFC_HEADER_LEN, plen) != GeniDone)
        return -1;
    *wireLen = NUWA_NFC_HEADER_LEN + plen;
    return 0;
}

int pinBits()
{
    if (!gHw.tlmm.va)
        return 0;
    int bits = 0;
    if (rd32(gHw.tlmm.va, tb_tlmm_io(NUWA_NFC_GPIO_VEN)) & 1u)
        bits |= 1;
    if (rd32(gHw.tlmm.va, tb_tlmm_io(NUWA_NFC_GPIO_FIRM)) & 1u)
        bits |= 2;
    if (rd32(gHw.tlmm.va, tb_tlmm_io(NUWA_NFC_GPIO_CLKREQ)) & 1u)
        bits |= 4;
    if (rd32(gHw.tlmm.va, tb_tlmm_io(NUWA_NFC_GPIO_IRQ)) & 1u)
        bits |= 8;
    return bits;
}

void setGpio(void *, unsigned gpio, int level)
{
    wr32(gHw.tlmm.va, tb_tlmm_io(gpio), level ? 2u : 0u);
}

void delayMs(void *, unsigned ms)
{
    IOSleep(ms ? ms : 1u);
}

void publishStats(int stage, int mode, const NuwaNfcSm *sm, const NuwaNfcReassembler *reasm,
                  int error, int i2cErrors, int protoErrors, int pinSnapshot)
{
    if (gStateLock)
        IOLockLock(gStateLock);
    native_nfc_stats[0] = error ? -stage : stage;
    native_nfc_stats[1] = mode;
    native_nfc_stats[2] = sm ? static_cast<int32_t>(sm->state) : 0;
    native_nfc_stats[3] = error;
    if (sm) {
        native_nfc_stats[4] = (static_cast<int32_t>(sm->last_rx_mt & 7u) << 24) |
                              (static_cast<int32_t>(sm->last_rx_gid & 0xfu) << 16) |
                              (static_cast<int32_t>(sm->last_rx_oid) << 8) |
                              static_cast<int32_t>(sm->nci_status);
        native_nfc_stats[5] = static_cast<int32_t>(sm->tx_frames);
        native_nfc_stats[6] = static_cast<int32_t>(sm->rx_packets);
        native_nfc_stats[8] = static_cast<int32_t>(sm->timeouts);
    }
    native_nfc_stats[7] = reasm ? static_cast<int32_t>(reasm->rx_fragments) : 0;
    native_nfc_stats[9] = native_nfc_stats[9] + i2cErrors;
    native_nfc_stats[10] = native_nfc_stats[10] + protoErrors;
    native_nfc_stats[11] = pinSnapshot;
    native_nfc_stats[14] = (gHw.railResult & 0xff) |
                           static_cast<int32_t>((__atomic_load_n(&gNfcIrqs, __ATOMIC_ACQUIRE) & 0xffffffu) << 8);
    native_nfc_stats[15] = static_cast<int32_t>(
        nuwa_nfc_packed_inc_high(static_cast<uint32_t>(native_nfc_stats[15])));
    if (gStateLock)
        IOLockUnlock(gStateLock);
}

int runDiagnostic(int mode)
{
    const struct NuwaNfcGpioOps ops = {setGpio, delayMs};
    NuwaNfcSm sm;
    NuwaNfcReassembler reasm;
    for (unsigned i = 0; i < (unsigned)sizeof sm; ++i)
        ((uint8_t *)&sm)[i] = 0;
    nuwa_nfc_reasm_init(&reasm);
    int stage = 1, error = 0, i2cErrors = 0, protoErrors = 0;
    int pinSnapshot = 0;
    bool powered = false;

    do {
        const int gate = nfcGate(mode);
        if (gate != kNuwaNfcGateAllow) {
            error = -gate;
            IOLog("nuwa-nfc: gate denied (%d) mode=%d\n", gate, mode);
            break;
        }
        const int hw = setupHardware();
        if (hw) {
            error = hw;
            const char *hwName = hw == -1 ? "pins" : hw == -2 ? "clocks" : hw == -3 ? "rail" :
                                 hw == -4 ? "bus" : hw == -5 ? "irq" : "lock";
            IOLog("nuwa-nfc: hardware setup failed (%d %s)\n", hw, hwName);
            break;
        }

        __atomic_store_n(&gBusIrqs, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&gNfcIrqs, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&gNfcPending, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&gBusResult, GeniPending, __ATOMIC_RELEASE);
        armNfcIrqPin(false);
        stage = 2;
        if (!prepareBusForRun()) {
            error = -10;
            break;
        }
        if (nuwa_nfc_power_up(&ops, nullptr, false) != 0) {
            error = -11;
            break;
        }
        powered = true;
        armNfcIrqPin(true);
        pinSnapshot = pinBits();
        stage = 3;
        if (nuwa_nfc_sm_start(&sm, static_cast<uint8_t>(mode), kNciTimeoutMs) != 0) {
            error = -12;
            break;
        }
        const uint64_t overallDeadline = nowMs() + kOverallTimeoutMs;
        uint8_t tx[32];
        while (!nuwa_nfc_sm_terminal(&sm)) {
            if (nuwa_nfc_sm_tick(&sm, nowMs())) {
                error = sm.error;
                break;
            }
            if (nowMs() >= overallDeadline) {
                ++sm.timeouts;
                error = nuwa_nfc_sm_fail(&sm, NuwaNfcErrTimeout);
                break;
            }
            unsigned txLen = 0;
            const int cmd = nuwa_nfc_sm_next_tx(&sm, nowMs(), tx, sizeof tx, &txLen);
            if (cmd < 0) {
                error = cmd;
                break;
            }
            if (cmd > 0) {
                if (i2cWrite(tx, txLen) != GeniDone) {
                    ++i2cErrors;
                    error = nuwa_nfc_sm_tx_failed(&sm, NuwaNfcErrTransport);
                    break;
                }
                continue;
            }
            const uint64_t waitDeadline = sm.deadline_ms < overallDeadline ? sm.deadline_ms : overallDeadline;
            if (!waitNfcReady(waitDeadline)) {
                if (nuwa_nfc_sm_tick(&sm, nowMs())) {
                    error = sm.error;
                    break;
                }
                if (nowMs() >= overallDeadline) {
                    ++sm.timeouts;
                    error = nuwa_nfc_sm_fail(&sm, NuwaNfcErrTimeout);
                    break;
                }
                continue;
            }
            __atomic_store_n(&gNfcPending, 0, __ATOMIC_RELEASE);
            uint8_t wire[NUWA_NFC_HEADER_LEN + NUWA_NFC_MAX_FRAG_PAYLOAD];
            unsigned wireLen = 0;
            if (readNfcFragment(wire, &wireLen) != 0) {
                ++i2cErrors;
                error = nuwa_nfc_sm_tx_failed(&sm, NuwaNfcErrTransport);
                break;
            }
            unsigned consumed = 0;
            NuwaNfcPacket pkt;
            const int fed = nuwa_nfc_reasm_feed(&reasm, wire, wireLen, &consumed, &pkt);
            if (fed < 0) {
                ++protoErrors;
                error = nuwa_nfc_sm_fail(&sm, fed);
                break;
            }
            if (fed == NuwaNfcPacketReady) {
                const int rx = nuwa_nfc_sm_rx(&sm, &pkt);
                if (rx < 0) {
                    ++protoErrors;
                    error = rx;
                    break;
                }
            }
            pinSnapshot = pinBits();
        }
        if (!error && !nuwa_nfc_sm_done(&sm))
            error = sm.error ? sm.error : NuwaNfcErrUnexpected;
        if (!error)
            stage = 4;
    } while (false);

    if (powered) {
        pinSnapshot = pinBits();
        (void)nuwa_nfc_power_down(&ops, nullptr);
    } else if (gHw.tlmm.va) {
        pinSnapshot = pinBits();
    }
    armNfcIrqPin(false);
    publishStats(stage, mode, &sm, &reasm, error, i2cErrors, protoErrors, pinSnapshot);
    IOLog("nuwa-nfc: mode=%d stage=%d state=%u error=%d tx=%u rx=%u frag=%u i2c_err=%d proto_err=%d\n",
          mode, error ? -stage : stage, static_cast<unsigned>(sm.state), error,
          static_cast<unsigned>(sm.tx_frames), static_cast<unsigned>(sm.rx_packets),
          static_cast<unsigned>(reasm.rx_fragments), i2cErrors, protoErrors);
    return error;
}

int nfcSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
    int value = 0;
    if (gStateLock)
        IOLockLock(gStateLock);
    value = (native_nfc_stats[1] & 0xff) |
            ((native_nfc_stats[2] & 0xff) << 8) |
            ((native_nfc_stats[0] & 0xff) << 16) |
            ((native_nfc_stats[3] & 0xff) << 24);
    if (gStateLock)
        IOLockUnlock(gStateLock);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr)
        return error;
    if (value < 0 || value > 2)
        return EINVAL;
    if (gStateLock)
        IOLockLock(gStateLock);
    native_nfc_stats[15] = static_cast<int32_t>(
        nuwa_nfc_packed_inc_low(static_cast<uint32_t>(native_nfc_stats[15])));
    if (gStateLock)
        IOLockUnlock(gStateLock);
    if (value == 0)
        return 0;
    __atomic_store_n(&gRequestedMode, value, __ATOMIC_RELEASE);
    __atomic_fetch_add(&gWake, 1, __ATOMIC_RELEASE);
    thread_wakeup((event_t)&gWake);
    return 0;
}

struct sysctl_oid nfcOid;

void nfcThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "nuwa-nfc");
    unsigned bootMode = 0;
    if (PE_parse_boot_argn("nuwa-nfc", &bootMode, sizeof bootMode) &&
        bootMode >= 1u && bootMode <= 2u)
        __atomic_store_n(&gRequestedMode, static_cast<int32_t>(bootMode), __ATOMIC_RELEASE);
    for (;;) {
        int32_t mode = 0;
        for (;;) {
            mode = __atomic_load_n(&gRequestedMode, __ATOMIC_ACQUIRE);
            if (mode > 0)
                break;
            assert_wait((event_t)&gWake, THREAD_UNINT);
            if (__atomic_load_n(&gRequestedMode, __ATOMIC_ACQUIRE) > 0)
                clear_wait(current_thread(), THREAD_AWAKENED);
            else
                thread_block(THREAD_CONTINUE_NULL);
        }
        int32_t expected = mode;
        if (__atomic_compare_exchange_n(&gRequestedMode, &expected, 0, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (mode >= 1 && mode <= 2)
                (void)runDiagnostic(mode);
        }
    }
}

}  // namespace

/* Allocate resources and start the worker before publishing the sysctl and
 * latching gProbeStarted. Allocation or thread-start failure releases every
 * acquired resource and leaves gProbeStarted false so a later call can retry;
 * no half-initialized sysctl or lock is left behind. */
extern "C" void nuwa_nfc_probe(void)
{
    if (gProbeStarted)
        return;
    if (!gStateLock)
        gStateLock = IOLockAlloc();
    if (!gStateLock) {
        native_nfc_stats[0] = -1;
        IOLog("nuwa-nfc: probe failed: state lock allocation\n");
        return;
    }
    if (!gHw.busLock)
        gHw.busLock = IOSimpleLockAlloc();
    if (!gHw.busLock) {
        IOLockFree(gStateLock);
        gStateLock = nullptr;
        native_nfc_stats[0] = -1;
        IOLog("nuwa-nfc: probe failed: bus lock allocation\n");
        return;
    }
    native_nfc_stats[0] = 0;
    thread_t thread = nullptr;
    const kern_return_t kr = kernel_thread_start(nfcThread, nullptr, &thread);
    if (kr != KERN_SUCCESS || !thread) {
        if (thread)
            thread_deallocate(thread);
        IOSimpleLockFree(gHw.busLock);
        gHw.busLock = nullptr;
        IOLockFree(gStateLock);
        gStateLock = nullptr;
        native_nfc_stats[0] = -2;
        IOLog("nuwa-nfc: probe failed: kernel_thread_start kr=0x%x\n", static_cast<unsigned>(kr));
        return;
    }
    thread_deallocate(thread);
    nfcOid.oid_parent = &sysctl__kern_children;
    nfcOid.oid_number = OID_AUTO;
    nfcOid.oid_kind = int(CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2);
    nfcOid.oid_name = "nuwa_nfc";
    nfcOid.oid_handler = nfcSysctl;
    nfcOid.oid_fmt = "I";
    nfcOid.oid_descr = "nuwa SN-NCI diagnostic (write 1=RESET+INIT, 2=+RF_DISCOVERY; read packed status)";
    nfcOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&nfcOid);
    gProbeStarted = true;
}
