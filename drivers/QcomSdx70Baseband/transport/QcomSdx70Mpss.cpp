/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Qualcomm SM8550 (SDX70) unified MPSS cold-boot, IPA v5.5 + GSI 3.0 + APPS SMMU
 * 4 KiB engine, GLINK/QRTR transport (17408 B x 10 intents, 64-slot TX queue),
 * ServReg, RMTFS, TFTP, GNSS LOC (0x10), dual-SIM IMS DCM (mux 5 & 6), SIM slot
 * hotplug monitor, kern.marble_cellular sysctls, and CommCenter bridge worker.
 */
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/systm.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../include/QcomSdx70Baseband.h"
#include "../../../package/NuwaBasebandGate.h"
#include "QcomScm.h"
#include "QcomSdx70Pas.h"
#include "QcomSdx70Assign.h"
#include "QcomSdx70LowMeta.h"
#include "QcomMdt.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "QcomQmp.h"
#include "QcomRpmh.h"
#include "QcomGlink.h"
#include "QcomQrtr.h"
#include "QcomServReg.h"
#include "QcomRmtfs.h"
#include "QcomTftp.h"

#include "../ipa/ArmSmmu4K.h"
#include "../ipa/ArmSmmu4KContext.h"
#include "../ipa/ArmSmmu4KProgram.h"
#include "../ipa/QcomIpaV55.h"
#include "../ipa/QcomIpaSmmu.h"
#include "../ipa/QcomIpaQmi.h"
#include "../ipa/QcomIpaConfig.h"
#include "../ipa/QcomIpaFilter.h"
#include "../ipa/QcomIpaRule.h"
#include "../ipa/QcomIpaTables.h"
#include "../ipa/QcomIpaPublish.h"
#include "../ipa/QcomIpaNotify.h"
#include "../ipa/QcomIpaStats.h"
#include "../ipa/QcomIpaWan.h"

#include "../commcenter/QcomBaseband.h"
#include "../commcenter/QcomModem.h"
#include "../commcenter/QcomModemQrtr.h"
#include "../commcenter/QcomModemRadio.h"
#include "../commcenter/XiguaBasebandTx.h"
#include "../commcenter/XiguaModemUimPolicy.h"
#include "../commcenter/MarbleSimSlots.h"
#include "../commcenter/MarbleRadioStatus.h"
#include "../commcenter/MarbleCellularService.h"
#include "../ims/XiguaImsDcmActivation.h"

#ifndef QCOM_QRTR_DATA
#define QCOM_QRTR_DATA           QRTR_TYPE_DATA
#define QCOM_QRTR_HELLO_CMD      QRTR_TYPE_HELLO
#define QCOM_QRTR_NEW_SERVER     QRTR_TYPE_NEW_SERVER
#define QCOM_QRTR_DEL_SERVER     QRTR_TYPE_DEL_SERVER
#define QCOM_QRTR_DEL_CLIENT     QRTR_TYPE_DEL_CLIENT
#define QCOM_QRTR_PORT_CTRL      QRTR_PORT_CTRL
#define QCOM_QRTR_NODE_BROADCAST QRTR_NODE_BCAST
#endif

extern "C" {
extern kmod_info_t g_kernel_kmod_info __attribute__((weak));
extern volatile uint32_t native_xigua_control[20];
void coachz_baseband_static_init(void);
void xigua_baseband_control_context(uint64_t epoch, unsigned admitted, uint64_t deadline_ms);
void xigua_commcenter_set_sim_source(unsigned source);
void marble_carrier_slot(uint64_t epoch, unsigned sub, unsigned route,
                         uint64_t cookie, const uint8_t *ef, bool inserted) __attribute__((weak));
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *) __attribute__((weak_import));
int armcpu_spi_mask(uint32_t, bool) __attribute__((weak_import));

/* Shared C-linkage telemetry and runtime state arrays exported for coachz_baseband.cpp & diagnostics */
volatile uint32_t native_xigua_abp[24] = { 1 };
volatile int32_t native_xigua_auto[8] = { 1 };
volatile uint32_t native_xigua_data[24] = { 1 };
volatile uint32_t native_xigua_dds[24] = { 1 };
volatile int32_t native_xigua_ims[36] = { 1 };
volatile int32_t native_xigua_link[32] = { 1 };
volatile int32_t native_xigua_lte[8];
volatile int32_t native_xigua_nas[16] = { 1 };
volatile int32_t native_xigua_nas2[16] = { 1 };
volatile int32_t native_xigua_nas_routes[2][12];
volatile int32_t native_xigua_packets[20] = { 1 };
volatile int32_t native_xigua_pref[8];
volatile int32_t native_xigua_recheck[20] = { 1 };
volatile int32_t native_xigua_reinsert[20];
volatile uint32_t native_xigua_timers[16] = { 1 };
volatile int32_t native_xigua_uim[12];
volatile int32_t native_xigua_voice[40] = { 1 };
volatile int32_t native_xigua_voice2[40] = { 1 };
volatile uint32_t native_xigua_voice_events[12];
volatile uint32_t native_xigua_voice_events2[12];
volatile uint32_t native_xigua_wan[32] = { 1 };
volatile uint32_t native_xigua_wan_irq[4];
volatile int32_t native_xigua_wds[32] = { 1 };
volatile int32_t native_xigua_dcm[20] = { 1 };
volatile int32_t native_xigua_sim_slots[48] = { 1 };
volatile int32_t native_xigua_ingress[12];
volatile int32_t native_xigua_ims_excluded;
volatile int32_t native_radio_status[4][8];
volatile int32_t native_radio_online[3] = { 1 };
volatile int32_t native_radio_attempts[8];
volatile uint64_t marble_system_sleep[24];
volatile int32_t native_sdx70_boot_stats[16];

/* IPA v5.5 + GSI 3.0 + SMMU 4K diagnostic telemetry */
volatile int32_t native_ipa_domain[12];
volatile int32_t native_ipa_dma[12];
volatile int32_t native_ipa_ap[16];
volatile int32_t native_ipa_gsi[16];
volatile int32_t native_ipa_irq[12];
volatile int32_t native_ipa_rsrc[16];
volatile int32_t native_ipa_cmd[18];
volatile int32_t native_ipa_init[20];
volatile int32_t native_ipa_host[12];
volatile int32_t native_ipa_complete[18] = { 1 };
volatile int32_t native_ipa_filter[8] = { 1 };
volatile int32_t native_ipa_config[12] = { 1 };
volatile int32_t native_ipa_publish[12] = { 1 };
volatile int32_t native_ipa_notify[12] = { 1 };
}

#include "../commcenter/MarbleCellularService.inc"

namespace {

/* SM8550 hardware constants */
constexpr uint64_t kSmemBase        = QCOM_IPA_V55_SMEM_BASE;
constexpr uint64_t kSmemSize        = QCOM_IPA_V55_SMEM_WINDOW;
constexpr uint64_t kTcsrMutexBase   = 0x01f43000ull;
constexpr uint64_t kAossQmpBase     = 0x0c300000ull;
constexpr uint64_t kAossQmpSize     = 0x00000400ull;
constexpr uint64_t kIpccAppsBase    = 0x00408000ull;
constexpr uint64_t kMpssDtbBase     = 0x9b000000ull;
constexpr uint64_t kMpssDtbSize     = 0x00080000ull;
constexpr uint64_t kMpssImageBase   = 0x8a800000ull;
constexpr uint64_t kMpssImageSize   = 0x10800000ull;
constexpr uint64_t kIpaFwBase       = 0x9b080000ull;
constexpr uint64_t kIpaFwSize       = 0x00010000ull;
constexpr uint32_t kGlinkFifoBytes  = 0x00004000u;
constexpr uint32_t kMdtChunkBytes   = 256u * 1024u;
constexpr uint32_t kRscTcsIndex     = 2u;
constexpr uint32_t kIpccClientMpss  = 2u;
constexpr uint32_t kIpccSigGlink    = 0u;
constexpr uint32_t kIpccSigSmp2p    = 2u;
constexpr uint32_t kSmemHostMpss    = 1u;
constexpr uint32_t kGlinkDescItem   = 478u;
constexpr uint32_t kGlinkTxItem     = 479u;
constexpr uint32_t kGlinkRxItem     = 480u;
constexpr uint32_t kSmp2pInItem     = 0x1b3u;
constexpr uint32_t kSmp2pOutItem    = 0x1acu;
constexpr uint32_t kSmp2pFatal      = 1u << 0;
constexpr uint32_t kSmp2pReady      = 1u << 1;
constexpr const char *kModemLoadMsg = "{class: image, res: load_state, name: modem, val: on}";

enum BootStage : int32_t {
    kBsMapped     = 1,
    kBsAssigned   = 2,
    kBsRails      = 3,
    kBsSmp2pIpcc  = 4,
    kBsIpaFw      = 5,
    kBsDtbLoaded  = 6,
    kBsQmp        = 7,
    kBsDtbReset   = 8,
    kBsModemReset = 9,
    kBsReady      = 10,
    kBsGlinkUp    = 11,
};

enum IpaBootErr : int32_t {
    kIpaErrGsiStatus = -1,
    kIpaErrSmem497   = -2,
    kIpaErrSmmu      = -3,
    kIpaErrGsiRings  = -4,
    kIpaErrCmdTest   = -5,
    kIpaErrTables    = -6,
    kIpaErrInitReq   = -7,
};

constexpr uint32_t kLocalNode       = QCOM_SDX70_QRTR_LOCAL_NODE;
constexpr uint32_t kLocatorPort     = QCOM_SDX70_PORT_SERVLOC;
constexpr uint32_t kRmtfsPort       = QCOM_SDX70_PORT_RMTFS;
constexpr uint32_t kTftpPort        = QCOM_SDX70_PORT_TFTP;
constexpr uint32_t kTftpAltPort     = QCOM_SDX70_PORT_TFTP_ALT;
constexpr uint32_t kIpaHostPort     = QCOM_SDX70_PORT_IPA_HOST;
constexpr uint32_t kImsDcmPort      = QCOM_SDX70_PORT_IMS_DCM;
constexpr uint32_t kIpaClientPort   = QCOM_SDX70_PORT_IPA_CLIENT;
constexpr uint32_t kGnssLocPort     = QCOM_SDX70_PORT_GNSS_LOC;
constexpr uint32_t kRadioPort       = 0x4200u;

constexpr uint32_t kEvSend          = 1u << 0;
constexpr uint32_t kEvRx            = 1u << 1;
constexpr uint32_t kFatal           = 1u << 31;

struct MmioWindow {
    IOMemoryMap *map;
    volatile uint8_t *va;
    uint64_t pa, size;
};

static bool mapWindow(MmioWindow &w, uint64_t pa, uint64_t size,
                      IOOptionBits opts = kIOMapInhibitCache)
{
    if (w.va && w.pa == pa && w.size >= size) return true;
    IODeviceMemory *mem = IODeviceMemory::withRange(pa, size);
    if (!mem) return false;
    IOMemoryMap *m = mem->map(opts);
    mem->release();
    if (!m) return false;
    w.map = m;
    w.va = reinterpret_cast<volatile uint8_t *>(m->getVirtualAddress());
    w.pa = pa;
    w.size = size;
    return w.va != nullptr;
}

static inline uint32_t rd(const MmioWindow &w, uint32_t off)
{
    return *reinterpret_cast<volatile uint32_t *>(w.va + off);
}

static inline void wr(const MmioWindow &w, uint32_t off, uint32_t val)
{
    *reinterpret_cast<volatile uint32_t *>(w.va + off) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline void cleanToPoc(const void *ptr, size_t len)
{
    uintptr_t p = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t(63);
    const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + len;
    for (; p < end; p += 64)
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint64_t mft_ms64()
{
    uint64_t ticks = 0, ns = 0;
    clock_get_uptime(&ticks);
    absolutetime_to_nanoseconds(ticks, &ns);
    return ns / 1000000ull;
}

static uint32_t mft_ms()
{
    return static_cast<uint32_t>(mft_ms64());
}

static bool sdx70BoolFlag(const char *arg, bool def)
{
    unsigned v = def ? 1u : 0u;
    (void)PE_parse_boot_argn(arg, &v, sizeof(v));
    return v != 0u;
}

/* Telemetry & state shared with WAN / IMS / SIM / CommCenter includes */
static qcom_sdx70_config gCfg;
static qcom_sdx70_gnss_callbacks gGnssCb;
static IOLock *gTxLock;
static bool gStarted, gBasebandConfigured, gBasebandClassesInited;
static bool gImsDcmAnnounced = false;
static bool xiguaOwner = true, xiguaAdmitted = false;
static uint64_t xiguaEpoch = 1;
static uint32_t gRemoteNode = QCOM_QRTR_NODE_BROADCAST;
static uint32_t gSlave = 0;
static uint32_t gWakeFlags = 0;
static uint32_t ipaSubscriber = 0;
static uint32_t ipaFaultIntid = 0;
static uint16_t gIpaInitTxn = 1u;
static uint64_t gIpaInitSentMs = 0;
static uint32_t gIpaInitAttempts = 0;
static int32_t gIpaFailDiag = 0;
static int gIpaSmp2pOut = -1;
static bool gIpaSmp2pSeen = false;
static uint32_t gIpaSmp2pLastIn = 0;
static bool gIpaFwLoaded = false;
static unsigned radioSeconds = 0;

static MmioWindow gSmemW, gMutexW, gIpccW, gRscW, gQmpW, gLowMetaW, ipaConfig, ipaGsi, ipaSmmu;
static QcomSmp2p gSmp2p;
static QcomQmp gQmp;
static QcomGlink gGlink;
static QcomGlinkChannel *gIpcrtrCh;
static volatile uint32_t gGlinkUp;
static uint8_t gLookupSent;
static uint32_t gAnnouncedHellos;
static uint64_t gLookupAtMs;
static uint8_t *gIpcrtrIntents;
static struct qrtr_state gQrtr;
static struct qcom_rmtfs_state gRmtfs;
static struct qcom_tftp_state gTftp;
static struct ci_handshake gIpaHs;
static struct MarbleIpaConfig ipaPeripheral;
static struct MarbleFilterCache ipaFilters;
static struct MarbleFilterCache ipaFiltersStage;
static uint32_t gIpaCmdOrdinal = 8u;
static unsigned gWanActiveBank = 0u;
static unsigned gWanStagedBank = 0u;
static uint32_t gWanPublishedPtrs[4] = { 0x10001u, 0x10001u, 0x10001u, 0x10001u };
static uint16_t gIpaNotifyTxn = 1u;
static uint32_t gIpaNotifyPendingGen = 0u;
static uint32_t gIpaNotifyAckedGen = 0u;
static struct QcomGsiRing ipaRings[4];
static struct qcom_apps_smmu_domain ipaSmmuDom;
static ArmSmmu4KContextConfig ipaCtx;

struct IpaDmaState {
    IOBufferMemoryDescriptor *owner;
    ArmSmmu4KConfig config;
    ArmSmmu4KRange ranges[3];
    ArmSmmu4KResult tables;
    ArmSmmu4KContextImage image;
    uint8_t request[256];
};
static IpaDmaState ipaDma;

struct RadioPeer { uint32_t node, port; uint16_t txn; bool waiting; };
static RadioPeer radioPeers[4]; /* 0=DMS(2), 1=UIM(11), 2=NAS(3), 3=WDS(1) */
static RadioPeer onlinePeer;

/* Bounded 64-slot TX queue for GLINK IPCRTR */
struct TxEntry {
    uint32_t type, local, node, port, len;
    uint8_t data[QCOM_SDX70_IPCRTR_INTENT_SIZE];
};
static TxEntry *gTxQueue;
static TxEntry gTxScratch; /* Avoid ~17.4 KiB stack frame when flushTxQueue inlines into mpssWorkerMain. */
static uint32_t gTxHead, gTxCount;

static void (*gDataReceiver)(uint32_t mux, const uint8_t *ip, uint32_t len, uint32_t ip_version);
static volatile uint32_t gSimSource;
static volatile uint64_t gVoiceDemand;
static volatile bool gVoiceOccupied;

static void wake(uint32_t bits)
{
    __atomic_fetch_or(&gWakeFlags, bits, __ATOMIC_RELEASE);
}

static void ipccRingGlink(void *)
{
    if (!gIpccW.va) return;
    /* IPCC_REG_SEND_ID: client << 16 | signal */
    wr(gIpccW, QCOM_IPCC_SEND, qcom_ipcc_id(kIpccClientMpss, kIpccSigGlink));
}

static void kickSmp2p()
{
    if (!gIpccW.va) return;
    wr(gIpccW, QCOM_IPCC_SEND, qcom_ipcc_id(kIpccClientMpss, kIpccSigSmp2p));
}

static void kickAop(void *)
{
    if (!gIpccW.va) return;
    wr(gIpccW, QCOM_IPCC_SEND, qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP));
}

/* Strictly aligned volatile stores for Device-GRE write-combine DRAM outside 0x8c0000000. */
static void copyToDevice(volatile uint8_t *dst, const uint8_t *src, size_t len)
{
    for (; len && (reinterpret_cast<uintptr_t>(dst) & 7u); --len) *dst++ = *src++;
    for (; len >= 8u; len -= 8u, dst += 8u, src += 8u) {
        uint64_t w = 0;
        memcpy(&w, src, sizeof(w));
        *reinterpret_cast<volatile uint64_t *>(dst) = w;
    }
    for (; len; --len) *dst++ = *src++;
}

static void zeroDevice(volatile uint8_t *dst, size_t len)
{
    for (; len && (reinterpret_cast<uintptr_t>(dst) & 7u); --len) *dst++ = 0;
    for (; len >= 8u; len -= 8u, dst += 8u)
        *reinterpret_cast<volatile uint64_t *>(dst) = 0;
    for (; len; --len) *dst++ = 0;
}

struct ScmResult { int64_t x0; uint64_t x1; };

extern "C" void sheng_scm_lock(void) __attribute__((weak_import));
extern "C" void sheng_scm_unlock(void) __attribute__((weak_import));
#ifndef SHENG_SCM_H
static inline int sheng_scm_yielding(uint64_t function) { return !(function & 0x80000000u); }
#endif
static ScmResult smcCall(uint32_t svc, uint32_t cmd, uint32_t arginfo,
                         uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    const int yield = sheng_scm_yielding(qcom_scm_fn(svc, cmd)) && &sheng_scm_lock && &sheng_scm_unlock;
    ScmResult res = { -1, 0 };
    for (unsigned busy = 0; busy < 20u; ++busy) {
        if (yield) sheng_scm_lock();
        uint64_t fn = qcom_scm_fn(svc, cmd), session = 0;
        unsigned resumes = 0;
        for (;;) {
            register uint64_t x0 __asm__("x0") = fn;
            register uint64_t x1 __asm__("x1") = arginfo;
            register uint64_t x2 __asm__("x2") = a;
            register uint64_t x3 __asm__("x3") = b;
            register uint64_t x4 __asm__("x4") = c;
            register uint64_t x5 __asm__("x5") = d;
            register uint64_t x6 __asm__("x6") = session;
            register uint64_t x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0"
                             : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
                               "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                             :: "x8", "x9", "x10", "x11", "x12", "x13",
                                "x14", "x15", "x16", "x17", "memory");
            res = { static_cast<int64_t>(x0), x1 };
            if (res.x0 != QCOM_SCM_INTERRUPTED || ++resumes > 100000u) break;
            fn = QCOM_SCM_INTERRUPTED;
            session = x6;
        }
        if (yield) sheng_scm_unlock();
        if (res.x0 != QCOM_SCM_V2_EBUSY) break;
        IOSleep(30);
    }
    return res;
}

static bool lockSmem()
{
    if (!gMutexW.va) return false;
    for (unsigned i = 0; i < 1000u; ++i) {
        wr(gMutexW, 0, 1u);
        if (rd(gMutexW, 0) == 1u) return true;
        IODelay(10);
    }
    return false;
}

static void unlockSmem()
{
    if (gMutexW.va) wr(gMutexW, 0, 0u);
}

static int allocSmemItem(const QcomSmem *smem, const QcomSmemPartition *part,
                         uint16_t item, uint32_t size)
{
    if (!lockSmem()) return -EBUSY;
    const int rc = qcom_smem_alloc(smem, part, item, size);
    unlockSmem();
    return (rc == QcomSmemExists) ? 0 : rc;
}

static int assignRegion(uint64_t mem_addr, uint64_t mem_size,
                        const uint32_t *src_vmids, unsigned src_count,
                        const uint32_t *dst_vmids, const uint32_t *dst_perms, unsigned dst_count,
                        int32_t *out_x0)
{
    const uint64_t block_bytes = fuxi_modem_assign_block_size(src_count, dst_count);
    const uint64_t total = block_bytes + FUXI_MODEM_ASSIGN_EXT_SIZE;
    if (total > 4096u) return -EINVAL;
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
        4096u, 0xfffffffffffff000ull);
    if (!buf || buf->prepare() != kIOReturnSuccess) {
        if (buf) buf->release();
        return -ENOMEM;
    }
    auto *va = static_cast<uint8_t *>(buf->getBytesNoCopy());
    const uint64_t base = buf->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone);
    if (!va || !base) {
        buf->complete();
        buf->release();
        return -EIO;
    }
    memset(va, 0, 4096u);
    fuxi_modem_assign_write_block_many(va, mem_addr, mem_size,
                                       src_vmids, src_count, dst_vmids, dst_perms, dst_count);
    const uint64_t map_phys = base + fuxi_modem_assign_mem_map_offset(src_count);
    const uint64_t dst_phys = base + fuxi_modem_assign_perm_offset(src_count, dst_count);
    fuxi_modem_assign_write_ext(va + block_bytes,
                                uint64_t(src_count) * FUXI_MODEM_ASSIGN_SRC_ENTRY,
                                dst_phys,
                                uint64_t(dst_count) * FUXI_MODEM_ASSIGN_PERM_SIZE);
    cleanToPoc(va, size_t(total));
    const ScmResult r = smcCall(FUXI_MODEM_MP_SVC, FUXI_MODEM_MP_ASSIGN, fuxi_modem_assign_arginfo(),
                                map_phys, FUXI_MODEM_ASSIGN_MEM_MAP_SIZE, base, base + block_bytes);
    buf->complete();
    buf->release();
    if (out_x0) *out_x0 = int32_t(r.x0);
    return fuxi_modem_scm_ok(r.x0, r.x1) ? 0 : -EACCES;
}

static bool sendRscActive(const QcomRscLayout *layout, const uint32_t *addrs,
                          const uint32_t *vals, unsigned count)
{
    QcomRpmhWrite writes[16];
    const unsigned n = qcom_rpmh_active_request(layout, kRscTcsIndex, addrs, vals, count, writes, 16u);
    if (!n) return false;
    if (gCfg.smmu.lock && !gCfg.smmu.lock(gCfg.smmu.context)) return false;
    /* Shared TCS 2 must NOT enable RSC_DRV_IRQ_ENABLE bit 2 (ADSP SPI 5 handler only services
     * TCS 1; enabling bit 2 triggers an unhandled level-IRQ storm on CPU 0). Poll CONTROLLER_IDLE
     * (bit 0) + CMD_STATUS_COMPL (bit 16) matching Linux drivers/soc/qcom/rpmh-rsc.c. */
    const uint32_t tcsBit = 1u << kRscTcsIndex;
    const uint32_t en = rd(gRscW, QCOM_SDX70_RSC_TCS_OFFSET);
    if (en & tcsBit) wr(gRscW, QCOM_SDX70_RSC_TCS_OFFSET, en & ~tcsBit);
    const uint32_t base = layout->tcs_stride * kRscTcsIndex;
    for (unsigned w = 0; w < 1000u && !(rd(gRscW, QCOM_SDX70_RSC_TCS_OFFSET + base + layout->status) & 1u); ++w)
        IODelay(10);
    for (unsigned i = 0; i < n; ++i)
        wr(gRscW, QCOM_SDX70_RSC_TCS_OFFSET + writes[i].offset, writes[i].value);
    const uint32_t cmdStatusOff = layout->cmd_data + 4u;
    const uint64_t deadline = mft_ms64() + 100ull;
    bool done = false;
    while (mft_ms64() < deadline) {
        if (rd(gRscW, QCOM_SDX70_RSC_TCS_OFFSET + layout->irq_status) & tcsBit) {
            done = true;
            break;
        }
        if (rd(gRscW, QCOM_SDX70_RSC_TCS_OFFSET + base + layout->status) & 1u) {
            bool allDone = count > 0u;
            for (unsigned c = 0; c < count; ++c) {
                if (!(rd(gRscW, QCOM_SDX70_RSC_TCS_OFFSET + base + layout->cmd_stride * c + cmdStatusOff) & (1u << 16))) {
                    allDone = false;
                    break;
                }
            }
            if (allDone) { done = true; break; }
        }
        IOSleep(1);
    }
    const unsigned fin = qcom_rpmh_finish(layout, kRscTcsIndex, writes, 16u);
    for (unsigned i = 0; i < fin; ++i)
        wr(gRscW, QCOM_SDX70_RSC_TCS_OFFSET + writes[i].offset, writes[i].value);
    if (gCfg.smmu.unlock) gCfg.smmu.unlock(gCfg.smmu.context);
    return done;
}

static int voteModemRailsAndIpa()
{
    MmioWindow cmdDbW = {};
    if (!mapWindow(cmdDbW, QCOM_SDX70_CMD_DB_BASE, QCOM_SDX70_CMD_DB_SIZE, kIOMapWriteCombineCache))
        return -ENOMEM;
    auto *copy = static_cast<uint8_t *>(IOMallocData(QCOM_SDX70_CMD_DB_SIZE));
    if (!copy) return -ENOMEM;
    for (uint32_t i = 0; i < QCOM_SDX70_CMD_DB_SIZE; i += 4u) {
        const uint32_t v = rd(cmdDbW, i);
        memcpy(copy + i, &v, 4u);
    }
    const uint32_t drv_id = qcom_sdx70_rsc_drv_id(rd(gRscW, 0));
    const QcomRscLayout layout = qcom_rsc_layout(drv_id);

    QcomRpmhResource cx = {}, mss = {}, cn0 = {}, mc0 = {}, ip0 = {};
    int rc = 0;
    if (qcom_cmd_db_find(copy, QCOM_SDX70_CMD_DB_SIZE, "cx.lvl", &cx) || !cx.level_count) {
        rc = -ENOENT;
    } else {
        uint32_t addrs[2] = { cx.address, 0 };
        uint32_t vals[2]  = { cx.level_count - 1u, 0 };
        unsigned count = 1u;
        if (!qcom_cmd_db_find(copy, QCOM_SDX70_CMD_DB_SIZE, "mss.lvl", &mss) && mss.level_count) {
            addrs[1] = mss.address;
            vals[1] = mss.level_count - 1u;
            count = 2u;
        }
        (void)sendRscActive(&layout, addrs, vals, count);
    }
    if (!rc &&
        !qcom_cmd_db_find(copy, QCOM_SDX70_CMD_DB_SIZE, "CN0", &cn0) &&
        !qcom_cmd_db_find(copy, QCOM_SDX70_CMD_DB_SIZE, "MC0", &mc0) &&
        !qcom_cmd_db_find(copy, QCOM_SDX70_CMD_DB_SIZE, "IP0", &ip0)) {
        const uint32_t addrs[3] = { cn0.address, mc0.address, ip0.address };
        const uint32_t vals[3]  = { QCOM_SDX70_BCM_CN0_VOTE, QCOM_SDX70_BCM_MC0_VOTE, QCOM_SDX70_BCM_IP0_VOTE };
        if (!sendRscActive(&layout, addrs, vals, 3u))
            IOLog("[sdx70] IPA BCM vote timed out\n");
    }
    IOFreeData(copy, QCOM_SDX70_CMD_DB_SIZE);
    if (cmdDbW.map) cmdDbW.map->release();
    return rc;
}

struct SplitMdt {
    uint8_t mdt[16384];
    size_t mdt_len;
    QcomMdtSplit split;
    QcomMdtImage img;
    const char *stem;
};
static SplitMdt gDtbImg, gModemImg, gIpaImg;
static uint8_t *gMdtBounce;

static int splitReadPiece(void *ctx, unsigned piece, uint64_t offset, void *to, size_t len)
{
    auto *s = static_cast<SplitMdt *>(ctx);
    if (piece == 0u) {
        if (offset > s->mdt_len || len > s->mdt_len - offset) return -EINVAL;
        memcpy(to, s->mdt + offset, len);
        return 0;
    }
    char name[64];
    snprintf(name, sizeof(name), "%s.b%02u", s->stem, piece);
    if (gCfg.fw.read_range)
        return gCfg.fw.read_range(gCfg.fw.context, name, offset, to, len);
    return -ENOTSUP;
}

static int splitReadJoined(void *ctx, uint64_t offset, void *to, size_t len)
{
    auto *s = static_cast<SplitMdt *>(ctx);
    return qcom_mdt_split_read(&s->split, splitReadPiece, s, offset, to, len);
}

static int openSplitMdt(SplitMdt &out, const char *stem)
{
    memset(&out, 0, sizeof(out));
    out.stem = stem;
    if (!gCfg.fw.read_file) return -ENOTSUP;
    char name[64];
    snprintf(name, sizeof(name), "%s.mdt", stem);
    int rc = gCfg.fw.read_file(gCfg.fw.context, name, out.mdt, sizeof(out.mdt), &out.mdt_len);
    if (rc || !out.mdt_len) return rc ? rc : -ENOENT;
    rc = qcom_mdt_split(&out.split, out.mdt, out.mdt_len);
    if (rc) return rc;
    rc = qcom_mdt_parse(&out.img, out.split.size, splitReadJoined, &out);
    if (rc) return rc;
    return 0;
}

static int authMdtHeader(const SplitMdt &s, uint32_t pas, uint64_t base, unsigned which, int32_t *init_x0)
{
    const uint64_t bytes = qcom_mdt_metadata_size(&s.img);
    if (!bytes || !fuxi_modem_low_meta_fits(which, bytes) || bytes > s.mdt_len)
        return -EINVAL;
    if (!gLowMetaW.va && !mapWindow(gLowMetaW, FUXI_MODEM_LOW_META_BASE, FUXI_MODEM_LOW_META_SPAN, kIOMapWriteCombineCache))
        return -ENOMEM;
    volatile uint8_t *va = gLowMetaW.va + fuxi_modem_low_meta_offset(which);
    const uint64_t occupied = fuxi_modem_low_meta_occupied(bytes);
    zeroDevice(va, size_t(occupied));
    copyToDevice(va, s.mdt, size_t(bytes));
    cleanToPoc(const_cast<const uint8_t *>(va), size_t(occupied));
    const uint64_t phys = FUXI_MODEM_LOW_META_BASE + fuxi_modem_low_meta_offset(which);
    unsigned steps[FuxiModemPasStepCount];
    const unsigned n = fuxi_modem_pas_header_steps(s.img.relocatable ? 1 : 0, steps, FuxiModemPasStepCount);
    for (unsigned i = 0; i < n; ++i) {
        ScmResult r = { -1, 0 };
        if (steps[i] == FuxiModemPasInitImage) {
            r = smcCall(QCOM_SCM_SVC_PIL, fuxi_modem_pas_command(steps[i]), fuxi_modem_pas_arginfo(steps[i]),
                        pas, phys, 0, 0);
            if (init_x0) *init_x0 = int32_t(r.x0);
        } else if (steps[i] == FuxiModemPasMemSetup) {
            r = smcCall(QCOM_SCM_SVC_PIL, fuxi_modem_pas_command(steps[i]), fuxi_modem_pas_arginfo(steps[i]),
                        pas, base, qcom_mdt_span(&s.img), 0);
        }
        if (!fuxi_modem_scm_ok(r.x0, r.x1)) {
            IOLog("[sdx70] pas %u step %u failed x0=%lld x1=%llu\n", pas, steps[i], (long long)r.x0, (unsigned long long)r.x1);
            return -EACCES;
        }
    }
    return 0;
}

static int loadMdtSegments(const SplitMdt &s, uint64_t base, uint64_t region_size)
{
    if (!gMdtBounce) gMdtBounce = static_cast<uint8_t *>(IOMallocData(kMdtChunkBytes));
    if (!gMdtBounce) return -ENOMEM;
    MmioWindow regW = {};
    if (!mapWindow(regW, base, region_size, kIOMapWriteCombineCache)) return -ENOMEM;
    int rc = 0;
    for (unsigned i = 0; !rc && i < s.img.count; ++i) {
        const QcomMdtSegment &seg = s.img.segment[i];
        if (!seg.load) continue;
        uint64_t off = 0;
        if (qcom_mdt_place(&s.img, i, base, region_size, &off)) { rc = -ERANGE; break; }
        volatile uint8_t *dst = regW.va + off;
        char bname[64];
        snprintf(bname, sizeof(bname), "%s.b%02u", s.stem, i);
        for (uint64_t done = 0; !rc && done < seg.file_size;) {
            const size_t chunk = (seg.file_size - done < kMdtChunkBytes) ? size_t(seg.file_size - done) : kMdtChunkBytes;
            if (gCfg.fw.read_range)
                rc = gCfg.fw.read_range(gCfg.fw.context, bname, done, gMdtBounce, chunk);
            else
                rc = -ENOTSUP;
            if (!rc) copyToDevice(dst + done, gMdtBounce, chunk);
            done += chunk;
        }
        if (!rc && seg.memory_size > seg.file_size)
            zeroDevice(dst + seg.file_size, size_t(seg.memory_size - seg.file_size));
    }
    __asm__ volatile("dsb sy" ::: "memory");
    if (regW.map) regW.map->release();
    return rc;
}

static int resetMdtPas(uint32_t pas, int32_t *out_x0)
{
    const ScmResult r = smcCall(QCOM_SCM_SVC_PIL, fuxi_modem_pas_command(fuxi_modem_pas_reset_step),
                                fuxi_modem_pas_arginfo(fuxi_modem_pas_reset_step), pas, 0, 0, 0);
    if (out_x0) *out_x0 = int32_t(r.x0);
    if (!fuxi_modem_scm_ok(r.x0, r.x1)) {
        IOLog("[sdx70] pas %u auth_and_reset failed x0=%lld x1=%llu\n", pas, (long long)r.x0, (unsigned long long)r.x1);
        return -EACCES;
    }
    return 0;
}

static int openAndSendQmpLoadState()
{
    qcom_qmp_init(&gQmp, reinterpret_cast<volatile uint32_t *>(gQmpW.va), kAossQmpSize, kickAop, nullptr);
    for (unsigned phase = 0; phase < 8u; ++phase) {
        if (qcom_qmp_step(&gQmp) == QcomQmpOpen || gQmp.state < 0) break;
        const uint64_t deadline = mft_ms64() + 1000ull;
        while (gQmp.state != QcomQmpOpen && gQmp.state >= 0 && mft_ms64() < deadline) {
            (void)qcom_qmp_step(&gQmp);
            IOSleep(10);
        }
    }
    native_sdx70_boot_stats[9] = gQmp.state;
    if (gQmp.state != QcomQmpOpen) {
        qcom_qmp_abandon(&gQmp);
        return -ETIMEDOUT;
    }
    if (qcom_qmp_send(&gQmp, kModemLoadMsg) != QcomQmpSending) {
        qcom_qmp_abandon(&gQmp);
        return -EIO;
    }
    const uint64_t deadline = mft_ms64() + 1000ull;
    while (gQmp.state == QcomQmpSending && mft_ms64() < deadline) {
        (void)qcom_qmp_step(&gQmp);
        IOSleep(10);
    }
    native_sdx70_boot_stats[9] = gQmp.state;
    if (gQmp.state != QcomQmpOpen) {
        qcom_qmp_abandon(&gQmp);
        return -ETIMEDOUT;
    }
    return 0;
}

static int bringUpIpaStackV55();

static void pollSmp2p()
{
    if (!gSmp2p.in) return;
    uint32_t val = 0, changed = 0;
    if (qcom_smp2p_service(&gSmp2p, "slave-kernel", &val, &changed)) kickSmp2p();
    native_sdx70_boot_stats[10] = int32_t(val);
    if (val & kSmp2pFatal) gSlave |= kFatal;

    /* Answer MPSS SMP2P "ipa" clock-query (bit 0) -> outbound bit 1 (enabled) then bit 0 (valid),
     * matching Linux drivers/net/ipa/ipa_smp2p.c (sm8550.dtsi ipa_smp2p_in / ipa_smp2p_out). */
    if (gIpaSmp2pOut >= 0 &&
        qcom_smp2p_check_in(gSmp2p.in, gSmp2p.local_pid, gSmp2p.remote_pid) == 0) {
        const int ipaIdx = qcom_smp2p_find_in(&gSmp2p, "ipa");
        if (ipaIdx >= 0) {
            const uint32_t ipaIn = qcom_smp2p_in_value(&gSmp2p, ipaIdx);
            const uint32_t prevOut = qcom_smp2p_out_value(&gSmp2p, gIpaSmp2pOut);
            bool rung = false;
            if (ipaIn & 1u) {
                if (qcom_smp2p_update(&gSmp2p, gIpaSmp2pOut, 2u, 2u)) { kickSmp2p(); rung = true; }
                if (qcom_smp2p_update(&gSmp2p, gIpaSmp2pOut, 1u, 1u)) { kickSmp2p(); rung = true; }
            } else if (prevOut & 3u) {
                if (qcom_smp2p_update(&gSmp2p, gIpaSmp2pOut, 1u, 0u)) { kickSmp2p(); rung = true; }
                if (qcom_smp2p_update(&gSmp2p, gIpaSmp2pOut, 2u, 0u)) { kickSmp2p(); rung = true; }
            }
            const uint32_t curOut = qcom_smp2p_out_value(&gSmp2p, gIpaSmp2pOut);
            if (!gIpaSmp2pSeen || ipaIn != gIpaSmp2pLastIn || curOut != prevOut || rung) {
                gIpaSmp2pSeen = true;
                gIpaSmp2pLastIn = ipaIn;
                IOLog("[sdx70] SMP2P ipa in=%#x out=%#x\n", ipaIn, curOut);
            }
        }
    }
}

static int waitSmp2pReady(const QcomSmem *smem, const QcomSmemPartition *mpssPart)
{
    const uint64_t deadline = mft_ms64() + 15000ull;
    while (mft_ms64() < deadline) {
        if (!gSmp2p.in) {
            uint32_t in_off = 0, in_sz = 0;
            if (qcom_smem_find(smem, mpssPart, kSmp2pInItem, &in_off, &in_sz) == QcomSmemOk && in_sz)
                gSmp2p.in = reinterpret_cast<volatile uint32_t *>(gSmemW.va + in_off);
        }
        if (gSmp2p.in) {
            pollSmp2p();
            const uint32_t val = uint32_t(native_sdx70_boot_stats[10]);
            if (val & kSmp2pFatal) return -EIO;
            if (val & kSmp2pReady) return 0;
        }
        IOSleep(10);
    }
    return -ETIMEDOUT;
}

static int coldBootMpssAndIpa(const QcomSmem *smem, const QcomSmemPartition *mpssPart)
{
    /* 1. Assign mpss_dsm_region@0xd4d00000 (HLOS -> MSS_MSA RW) and RMTFS@0x9c900000 (HLOS + MSS_MSA RW; no NAV on SM8550). */
    const uint32_t src_hlos = FUXI_MODEM_VMID_HLOS;
    const uint32_t dsm_dst = FUXI_MODEM_VMID_MSS_MSA;
    const uint32_t rw = FUXI_MODEM_PERM_RW;
    int32_t x0 = 0;
    int rc = assignRegion(FUXI_MODEM_DSM_BASE, FUXI_MODEM_DSM_SIZE, &src_hlos, 1u, &dsm_dst, &rw, 1u, &x0);
    native_sdx70_boot_stats[2] = x0;
    if (rc) IOLog("[sdx70] DSM assign refused rc=%d x0=%d\n", rc, x0);

    if (gCfg.rmtfs.shared_phys && gCfg.rmtfs.shared_size) {
        const uint32_t rmt_dst[2] = { FUXI_MODEM_VMID_HLOS, FUXI_MODEM_VMID_MSS_MSA };
        const uint32_t rmt_perm[2] = { FUXI_MODEM_PERM_RW, FUXI_MODEM_PERM_RW };
        rc = assignRegion(gCfg.rmtfs.shared_phys, gCfg.rmtfs.shared_size, &src_hlos, 1u, rmt_dst, rmt_perm, 2u, &x0);
        native_sdx70_boot_stats[3] = x0;
        if (rc) IOLog("[sdx70] RMTFS assign refused rc=%d x0=%d\n", rc, x0);
    }
    native_sdx70_boot_stats[0] = kBsAssigned;

    /* 2. Vote RPMh proxy rails (cx.lvl, mss.lvl) and IPA BCMs (CN0, MC0, IP0). */
    rc = voteModemRailsAndIpa();
    if (rc) return rc;
    native_sdx70_boot_stats[0] = kBsRails;

    /* 3. Allocate & publish SMP2P outbound item 0x1ac ("master-kernel" + "ipa") and enable IPCC signals. */
    rc = allocSmemItem(smem, mpssPart, kSmp2pOutItem, QCOM_SMP2P_ITEM_BYTES);
    if (rc) return rc;
    uint32_t out_off = 0, out_sz = 0;
    if (qcom_smem_find(smem, mpssPart, kSmp2pOutItem, &out_off, &out_sz) != QcomSmemOk || !out_sz)
        return -ENOENT;
    qcom_smp2p_init_out(&gSmp2p, reinterpret_cast<volatile uint32_t *>(gSmemW.va + out_off), 0u, kSmemHostMpss);
    if (qcom_smp2p_add_entry(&gSmp2p, "master-kernel") < 0) return -EINVAL;
    gIpaSmp2pOut = qcom_smp2p_add_entry(&gSmp2p, "ipa");
    if (gIpaSmp2pOut < 0) return -EINVAL;
    wr(gIpccW, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(kIpccClientMpss, kIpccSigSmp2p));
    wr(gIpccW, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(kIpccClientMpss, kIpccSigGlink));
    wr(gIpccW, QCOM_IPCC_RECV_ENABLE, qcom_ipcc_id(QCOM_IPCC_CLIENT_AOP, QCOM_IPCC_SIGNAL_GLINK_QMP));
    kickSmp2p();
    native_sdx70_boot_stats[0] = kBsSmp2pIpcc;

    /* 4. Shut down any stale MPSS/DTB/IPA state, then bring up IPA firmware (PAS 0x0f) +
     *    APPS SMMU/GSI/IPA v5.5 HW/SRAM tables BEFORE booting MPSS (matches sm8550.dtsi
     *    qcom,gsi-loader="self" and SM8550 dataipa cold-boot ordering so PAS_SHUTDOWN/reset
     *    and SRAM init never collide with a live MPSS EE1). */
    const uint32_t pasDtb = fuxi_modem_pas_id(FuxiModemPasImageDtb);
    const uint32_t pasModem = fuxi_modem_pas_id(FuxiModemPasImageModem);
    const uint32_t pasIpa = fuxi_modem_pas_id(FuxiModemPasImageIpa);
    (void)smcCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), pasModem, 0, 0, 0);
    (void)smcCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), pasDtb, 0, 0, 0);
    (void)smcCall(QCOM_SCM_SVC_PIL, QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), pasIpa, 0, 0, 0);

    int32_t tmp_x0 = 0;
    gIpaFwLoaded = false;
    if (!openSplitMdt(gIpaImg, "ipa_fws") &&
        !authMdtHeader(gIpaImg, pasIpa, kIpaFwBase, FuxiModemLowMetaIpa, &tmp_x0) &&
        !loadMdtSegments(gIpaImg, kIpaFwBase, kIpaFwSize) &&
        !resetMdtPas(pasIpa, &tmp_x0)) {
        gIpaFwLoaded = true;
        native_sdx70_boot_stats[8] = tmp_x0;
        native_sdx70_boot_stats[0] = kBsIpaFw;
        if (native_ipa_complete[0]) {
            const int ipa_rc = bringUpIpaStackV55();
            if (ipa_rc) {
                IOLog("[sdx70] IPA v5.5 bring-up failed diag=%d rc=%d\n", (int)gIpaFailDiag, ipa_rc);
            }
        }
    } else {
        native_sdx70_boot_stats[8] = tmp_x0 ? tmp_x0 : -1;
        IOLog("[sdx70] IPA firmware load skipped/failed (x0=%d)\n", tmp_x0);
    }
    native_sdx70_boot_stats[13] = native_ipa_init[0] ? native_ipa_init[0] : gIpaFailDiag;

    /* 5. Load modem_dtb (PAS 0x26) header + segments before QMP load_state (Linux order). */
    rc = openSplitMdt(gDtbImg, "modem_dtb");
    if (!rc) rc = openSplitMdt(gModemImg, "modem");
    if (rc) return rc;
    tmp_x0 = 0;
    rc = authMdtHeader(gDtbImg, pasDtb, kMpssDtbBase, FuxiModemLowMetaDtb, &tmp_x0);
    native_sdx70_boot_stats[4] = tmp_x0;
    if (!rc) rc = loadMdtSegments(gDtbImg, kMpssDtbBase, kMpssDtbSize);
    if (rc) return rc;
    native_sdx70_boot_stats[0] = kBsDtbLoaded;

    /* 6. Open AOSS QMP and send load_state: modem BEFORE AUTH_AND_RESET. */
    rc = openAndSendQmpLoadState();
    if (rc) return rc;
    native_sdx70_boot_stats[0] = kBsQmp;

    /* 7. AUTH_AND_RESET DTB (0x26), then load + AUTH_AND_RESET modem (4). */
    rc = resetMdtPas(pasDtb, &tmp_x0);
    native_sdx70_boot_stats[5] = tmp_x0;
    if (rc) return rc;
    native_sdx70_boot_stats[0] = kBsDtbReset;

    rc = authMdtHeader(gModemImg, pasModem, kMpssImageBase, FuxiModemLowMetaImage, &tmp_x0);
    native_sdx70_boot_stats[6] = tmp_x0;
    if (!rc) rc = loadMdtSegments(gModemImg, kMpssImageBase, kMpssImageSize);
    if (!rc) rc = resetMdtPas(pasModem, &tmp_x0);
    native_sdx70_boot_stats[7] = tmp_x0;
    if (rc) return rc;
    native_sdx70_boot_stats[0] = kBsModemReset;

    /* 8. Wait for MPSS SMP2P slave-kernel ready bit (pollSmp2p also answers SMP2P "ipa" clock-query). */
    rc = waitSmp2pReady(smem, mpssPart);
    if (rc) return rc;
    native_sdx70_boot_stats[0] = kBsReady;
    IOLog("[sdx70] MPSS ready (smp2p=%#x ipa_in=%#x ipa_out=%#x)\n",
          (unsigned)native_sdx70_boot_stats[10], (unsigned)gIpaSmp2pLastIn,
          (gIpaSmp2pOut >= 0) ? (unsigned)qcom_smp2p_out_value(&gSmp2p, gIpaSmp2pOut) : 0u);
    return 0;
}

static int qrtrEmit(uint32_t type, uint32_t local, uint32_t node, uint32_t port,
                    const uint8_t *body, uint32_t len)
{
    if (!gTxQueue || !gTxLock || len > QCOM_SDX70_IPCRTR_INTENT_SIZE)
        return EMSGSIZE;
    IOLockLock(gTxLock);
    if (gTxCount >= QCOM_SDX70_TX_QUEUE_SLOTS) {
        IOLockUnlock(gTxLock);
        return EAGAIN;
    }
    TxEntry &e = gTxQueue[(gTxHead + gTxCount) % QCOM_SDX70_TX_QUEUE_SLOTS];
    e.type = type; e.local = local; e.node = node; e.port = port; e.len = len;
    if (len && body) memcpy(e.data, body, len);
    gTxCount++;
    IOLockUnlock(gTxLock);
    wake(kEvSend);
    return 0;
}

static void basebandQrtrSend(uint32_t local, uint32_t node, uint32_t port,
                             const void *msg, uint32_t len)
{
    (void)qrtrEmit(QCOM_QRTR_DATA, local, node, port,
                   static_cast<const uint8_t *>(msg), len);
}

static void basebandQrtrDelClient(uint32_t local)
{
    uint8_t ctrl[20] = {};
    ctrl[0] = QCOM_QRTR_DEL_CLIENT;
    ctrl[4] = uint8_t(kLocalNode);
    ctrl[8] = uint8_t(local); ctrl[9] = uint8_t(local >> 8);
    ctrl[10] = uint8_t(local >> 16); ctrl[11] = uint8_t(local >> 24);
    (void)qrtrEmit(QCOM_QRTR_DEL_CLIENT, QCOM_QRTR_PORT_CTRL,
                   QCOM_QRTR_NODE_BROADCAST, QCOM_QRTR_PORT_CTRL, ctrl, sizeof(ctrl));
}

static bool smmuLockBridge(void *) { return gCfg.smmu.lock ? gCfg.smmu.lock(gCfg.smmu.context) : true; }
static void smmuUnlockBridge(void *) { if (gCfg.smmu.unlock) gCfg.smmu.unlock(gCfg.smmu.context); }
static uint32_t smmuReadBridge(void *, uint32_t off) { return rd(ipaSmmu, off); }
static void smmuWriteBridge(void *, uint32_t off, uint32_t val) { wr(ipaSmmu, off, val); }

static void ipaFault(void *)
{
    if (ipaFaultIntid && armcpu_spi_mask) (void)armcpu_spi_mask(ipaFaultIntid, true);
    if (ipaSmmu.va) {
        const uint32_t cb = (ipaSmmuDom.pages + ipaSmmuDom.bank) * 4096u;
        native_ipa_ap[9] = int32_t(rd(ipaSmmu, cb + 0x58u));
        native_ipa_ap[10] = int32_t(rd(ipaSmmu, cb + 0x68u));
    }
    __atomic_add_fetch(&native_ipa_ap[11], 1, __ATOMIC_RELEASE);
}

static const ArmSmmu4KIo ipaIo = {
    nullptr, QCOM_APPS_SMMU_SIZE,
    [](void *, size_t o, uint32_t *v) -> int {
        if ((o & 3u) || o > QCOM_APPS_SMMU_SIZE - 4u || !ipaSmmu.va) return 1;
        *v = rd(ipaSmmu, uint32_t(o));
        return 0;
    },
    [](void *, size_t o, uint64_t *v) -> int {
        if ((o & 7u) || o > QCOM_APPS_SMMU_SIZE - 8u || !ipaSmmu.va) return 1;
        *v = *reinterpret_cast<volatile uint64_t *>(ipaSmmu.va + o);
        return 0;
    },
    [](void *, size_t o, uint32_t v) -> int {
        if ((o & 3u) || o > QCOM_APPS_SMMU_SIZE - 4u || !ipaSmmu.va) return 1;
        wr(ipaSmmu, uint32_t(o), v);
        return 0;
    },
    [](void *, size_t o, uint64_t v) -> int {
        if ((o & 7u) || o > QCOM_APPS_SMMU_SIZE - 8u || !ipaSmmu.va) return 1;
        *reinterpret_cast<volatile uint64_t *>(ipaSmmu.va + o) = v;
        __asm__ volatile("dsb sy" ::: "memory");
        return 0;
    },
    [](void *) -> int {
        __asm__ volatile("dsb sy" ::: "memory");
        return 0;
    }
};

static int observeIpaAp()
{
    if (!ipaSmmu.va) return -EIO;
    ArmSmmu4KProgramResult res = {};
    int rc = ArmSmmu4KObserveOwnedContext(&ipaIo, ipaSmmuDom.bank, &ipaCtx, &res);
    if (!rc && ipaSmmuDom.routed) {
        const unsigned slot = ipaSmmuDom.slots[0];
        if (rd(ipaSmmu, 0x800u + slot * 4u) != (0x80000000u | QCOM_IPA_V55_SID_AP) ||
            rd(ipaSmmu, 0xc00u + slot * 4u) != ipaSmmuDom.bank)
            rc = -EIO;
    }
    if (!rc && __atomic_load_n(&native_ipa_ap[11], __ATOMIC_ACQUIRE)) rc = -EIO;
    native_ipa_ap[12] = rc;
    native_ipa_ap[13] = native_ipa_ap[13] + 1;
    return rc;
}

static void queryRadio(bool uimOnly = false);

#include "../commcenter/MarbleSimSlots.inc"
#include "../commcenter/MarbleReinsert.inc"
#include "../ims/QcomImsBearer.inc"
#include "../ipa/QcomIpaWan.inc"

/* Allocate & locate SMEM item 497 (0xb000) in AP/MPSS partition (HOST_APPS=0, HOST_MPSS=1).
 * Matches FoXLinne/UniXNU_marble (os27) package/MarbleModem.cpp:372-389. */
static int prepareIpaSmemItem(const QcomSmem *smem, const QcomSmemPartition *mpssPart,
                              uint32_t *out_off, uint32_t *out_size)
{
    auto *v = native_ipa_domain;
    v[0] = 1;
    uint32_t at = 0, size = 0;
    if (!lockSmem()) {
        v[1] = -EBUSY;
        IOLog("[sdx70] IPA SMEM 497 lock failed\n");
        return -EBUSY;
    }
    int rc = qcom_smem_alloc(smem, mpssPart, QCOM_IPA_V55_SMEM_ITEM, QCOM_IPA_V55_SMEM_SIZE);
    v[2] = rc;
    if (rc == QcomSmemOk || rc == QcomSmemExists)
        rc = qcom_smem_find(smem, mpssPart, QCOM_IPA_V55_SMEM_ITEM, &at, &size);
    unlockSmem();
    if (rc != QcomSmemOk || size != QCOM_IPA_V55_SMEM_SIZE || at > kSmemSize - QCOM_IPA_V55_SMEM_SIZE) {
        const int err = rc ? rc : -EINVAL;
        v[1] = err;
        IOLog("[sdx70] IPA SMEM 497 alloc/find failed rc=%d alloc_rc=%d off=%#x sz=%#x\n",
              rc, (int)v[2], at, size);
        return err;
    }
    v[0] = 2;
    v[1] = 0;
    v[3] = int32_t(at);
    v[4] = int32_t(size);
    if (out_off) *out_off = at;
    if (out_size) *out_size = size;
    IOLog("[sdx70] IPA SMEM 497 ready in mpssPart off=%#x sz=%#x (alloc=%d)\n", at, size, (int)v[2]);
    return 0;
}

/* Activate APPS SMMU 4 KiB stage-1 context bank for SM8550 IPA AP SID 0x4a0 ONLY.
 * Uses prepare(), getPhysicalSegment(0, &length, kIOMemoryMapperNone), ArmSmmu4KProgramDisabledContext(),
 * fault clear, fault SPI (sm8550.dtsi mapping), and observeIpaAp() verification. */
static int ipaActivateSmmuV55(uint32_t smem_item_off, uint32_t smem_item_size)
{
    auto *v = native_ipa_ap;
    auto *dv = native_ipa_domain;
    v[0] = 1;
    if (!mapWindow(ipaSmmu, QCOM_APPS_SMMU_BASE, QCOM_APPS_SMMU_SIZE)) {
        v[1] = -ENOMEM;
        IOLog("[sdx70] IPA SMMU map failed\n");
        return -ENOMEM;
    }
    const qcom_apps_smmu_io io = { nullptr, smmuReadBridge, smmuWriteBridge,
                                   smmuLockBridge, smmuUnlockBridge, nullptr, 0u, 1 };
    const uint16_t sid = QCOM_IPA_V55_SID_AP;
    int rc = qcom_apps_smmu_pick(&io, &sid, nullptr, 1u, &ipaSmmuDom);
    dv[1] = rc;
    dv[5] = int32_t(ipaSmmuDom.bank);
    dv[6] = int32_t(ipaSmmuDom.asid);
    dv[7] = int32_t(ipaSmmuDom.free_slots);
    dv[8] = int32_t(ipaSmmuDom.id0);
    dv[9] = int32_t(ipaSmmuDom.id1);
    dv[10] = int32_t(ipaSmmuDom.id2);
    dv[11] = int32_t(ipaSmmuDom.exhausted);
    if (rc) {
        dv[0] = 3;
        v[1] = rc;
        IOLog("[sdx70] IPA SMMU pick failed rc=%d exh=%u free_smr=%u\n",
              rc, ipaSmmuDom.exhausted, ipaSmmuDom.free_slots);
        return rc;
    }
    dv[0] = 4;

    const unsigned hw_oas = qcom_apps_smmu_oas_bits(ipaSmmuDom.id2);
    const unsigned out_bits = gCfg.smmu_output_bits ? gCfg.smmu_output_bits : (hw_oas >= 40u ? 40u : 36u);
    if (out_bits != 36u && out_bits != 40u && out_bits != 48u) {
        v[1] = -ENOTSUP;
        IOLog("[sdx70] IPA SMMU unsupported OAS=%u (id2=%#x)\n", out_bits, ipaSmmuDom.id2);
        return -ENOTSUP;
    }
    const uint64_t limit = UINT64_C(1) << out_bits;
    const uint32_t arena = native_xigua_wan[0] ? uint32_t(MwArena) : 0x40000u;
    const uint32_t pt_pages = 16u;
    const uint32_t total = arena + pt_pages * 4096u;

    IOBufferMemoryDescriptor *owner = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, (IOOptionBits)kIODirectionInOut | (IOOptionBits)kIOMemoryPhysicallyContiguous,
        total, (limit - 1ull) & ~UINT64_C(4095));
    if (!owner) {
        v[1] = -ENOMEM;
        IOLog("[sdx70] IPA DMA alloc failed total=%#x out_bits=%u\n", total, out_bits);
        return -ENOMEM;
    }
    if (owner->prepare() != kIOReturnSuccess) {
        owner->release();
        v[1] = -EIO;
        IOLog("[sdx70] IPA DMA prepare() failed\n");
        return -EIO;
    }
    IOByteCount seg_len = 0;
    const uint64_t pa = owner->getPhysicalSegment(0, &seg_len, kIOMemoryMapperNone);
    auto *va = static_cast<uint8_t *>(owner->getBytesNoCopy());
    if (!va || seg_len < total || !pa || pa > limit - total ||
        qcom_ipa_v55_ap_ranges(ipaDma.ranges, QCOM_IPA_V55_SID_AP, out_bits,
                               pa, arena, smem_item_off, smem_item_size)) {
        IOLog("[sdx70] IPA DMA bounds/range check failed pa=%#llx len=%#llx total=%#x oas=%u\n",
              (unsigned long long)pa, (unsigned long long)seg_len, total, out_bits);
        owner->complete();
        owner->release();
        v[1] = -EINVAL;
        return -EINVAL;
    }

    native_ipa_dma[0] = 1;
    memset(va, 0, total);
    ipaDma.config = { 32u, out_bits, pa + arena, (arena / 4096u) + 32u };
    rc = ArmSmmu4KBuild(&ipaDma.config, ipaDma.ranges, 3u,
                        reinterpret_cast<uint64_t *>(va + arena), pt_pages, &ipaDma.tables);
    if (rc) {
        IOLog("[sdx70] IPA SMMU ArmSmmu4KBuild failed rc=%d\n", rc);
        owner->complete();
        owner->release();
        v[1] = rc;
        return rc;
    }
    native_ipa_dma[0] = 2;
    native_ipa_dma[2] = int32_t(ipaDma.tables.table_pages);
    native_ipa_dma[3] = int32_t(ipaDma.tables.leaf_pages);

    ipaCtx = {};
    ipaCtx.lower = &ipaDma.config;
    ipaCtx.lower_tables = &ipaDma.tables;
    ipaCtx.id0 = ipaSmmuDom.id0;
    ipaCtx.id2 = ipaSmmuDom.id2;
    ipaCtx.asid = ipaSmmuDom.asid;
    rc = ArmSmmu4KEncodeContext(&ipaCtx, &ipaDma.image);
    if (rc) {
        IOLog("[sdx70] IPA SMMU ArmSmmu4KEncodeContext failed rc=%d\n", rc);
        owner->complete();
        owner->release();
        v[1] = rc;
        return rc;
    }
    native_ipa_dma[0] = 3;
    native_ipa_dma[5] = int32_t(ipaDma.ranges[2].bytes);
    native_ipa_dma[6] = int32_t(arena);
    cleanToPoc(va, total);
    ipaDma.owner = owner;
    native_ipa_dma[0] = 4;

    /* Initialize peripheral stats header in SMEM 497 before enabling IPA AP DMA */
    auto *stats = reinterpret_cast<volatile uint32_t *>(gSmemW.va + smem_item_off);
    if (marble_ipa_stats_init(stats, smem_item_size)) {
        v[1] = -EINVAL;
        IOLog("[sdx70] IPA SMEM 497 stats init failed\n");
        return -EINVAL;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    v[2] = int32_t(stats[0]);
    if (v[2] != 12) {
        v[1] = -EIO;
        IOLog("[sdx70] IPA SMEM 497 stats readback mismatch (%d)\n", (int)v[2]);
        return -EIO;
    }

    v[3] = int32_t(ipaSmmuDom.bank);
    v[4] = int32_t(ipaSmmuDom.asid);
    v[5] = int32_t(ipaSmmuDom.slots[0]);
    v[0] = 2;

    /* Attach SMMU context-bank fault SPI when armcpu_spi_attach is linked */
    ipaFaultIntid = qcom_ipa_v55_smmu_cb_intid(ipaSmmuDom.bank);
    if (ipaFaultIntid && armcpu_spi_attach && armcpu_spi_mask) {
        rc = armcpu_spi_attach(ipaFaultIntid, false, ipaFault, nullptr, nullptr, nullptr);
        if (rc) {
            v[1] = rc;
            IOLog("[sdx70] IPA SMMU fault SPI %u attach failed rc=%d\n", ipaFaultIntid, rc);
            return rc;
        }
    }

    /* Re-verify bank/ASID/SMR slot before programming */
    struct qcom_apps_smmu_domain check = {};
    if (qcom_apps_smmu_pick(&io, &sid, nullptr, 1u, &check) ||
        check.bank != ipaSmmuDom.bank || check.asid != ipaSmmuDom.asid ||
        check.slots[0] != ipaSmmuDom.slots[0]) {
        v[1] = -EBUSY;
        IOLog("[sdx70] IPA SMMU domain changed before programming\n");
        return -EBUSY;
    }

    /* Program disabled CB via ArmSmmu4KProgramDisabledContext (clears FSR, syncs TLB, verifies readback) */
    ArmSmmu4KProgramResult res = {};
    v[0] = 3;
    if (!smmuLockBridge(nullptr)) {
        v[1] = -EBUSY;
        IOLog("[sdx70] IPA SMMU lock failed before program\n");
        return -EBUSY;
    }
    rc = ArmSmmu4KProgramDisabledContext(&ipaIo, ipaSmmuDom.bank, &ipaCtx, 100000u, &res);
    smmuUnlockBridge(nullptr);
    v[6] = int32_t(res.phase);
    v[7] = int32_t(res.tlb_synchronized);
    v[8] = int32_t(res.enabled);
    if (rc) {
        v[1] = rc;
        IOLog("[sdx70] IPA SMMU ProgramDisabledContext failed rc=%d phase=%u fsr=%#x\n",
              rc, res.phase, res.fault_status);
        return rc;
    }
    v[0] = 4;
    if (observeIpaAp() || (rd(ipaSmmu, 0x800u + ipaSmmuDom.slots[0] * 4u) & 0x80000000u)) {
        v[1] = -EBUSY;
        IOLog("[sdx70] IPA SMMU pre-route observe/SMR check failed\n");
        return -EBUSY;
    }

    /* Route SID 0x4a0 ONLY (uC SID 0x4a2 stays unrouted) */
    rc = qcom_apps_smmu_route(&io, &ipaSmmuDom);
    if (rc) {
        v[1] = rc;
        IOLog("[sdx70] IPA SMMU route SID 0x4a0 failed rc=%d\n", rc);
        return rc;
    }
    v[0] = 5;
    rc = observeIpaAp();
    v[1] = rc;
    if (!rc) {
        v[0] = 6;
        IOLog("[sdx70] IPA SMMU active bank=%u asid=%u slot=%u intid=%u pa=%#llx arena=%#x\n",
              ipaSmmuDom.bank, ipaSmmuDom.asid, ipaSmmuDom.slots[0], ipaFaultIntid,
              (unsigned long long)pa, arena);
    } else {
        IOLog("[sdx70] IPA SMMU post-route observe failed rc=%d\n", rc);
    }
    return rc;
}

/* Allocate one GSI 3.0 EE0 event or channel ring in stopped state, polling the per-source latch. */
static int allocateGsiRing(const QcomGsiRing &r, bool event)
{
    const unsigned id = event ? r.event : r.channel;
    const unsigned base = event ? r.ev_context : r.ch_context;
    const uint32_t *words = event ? r.completion : r.transfer;
    auto *v = native_ipa_gsi;
    v[5] = event ? 1 : 0;
    v[6] = int32_t(id);
    if (qcom_gsi_state(rd(ipaGsi, base)) || observeIpaAp()) return -EBUSY;

    const unsigned src = event ? QcomGsiEvIrq : QcomGsiChIrq;
    const uint32_t bit = 1u << id;
    const uint32_t saved = rd(ipaGsi, src + 4u);
    auto *q = native_ipa_irq;
    const uint32_t original = rd(ipaGsi, QcomGsiTypeIrqMsk);
    q[0] = int32_t(original);
    const uint32_t typeBit = event ? 2u : 1u;
    if (rd(ipaGsi, src) & bit) return -EBUSY;

    wr(ipaGsi, QcomGsiTypeIrqMsk, original & ~typeBit);
    if (rd(ipaGsi, QcomGsiTypeIrqMsk) & typeBit) {
        wr(ipaGsi, QcomGsiTypeIrqMsk, original);
        return -EIO;
    }
    wr(ipaGsi, src + 8u, bit);
    wr(ipaGsi, src + 4u, saved | bit);
    q[1] = int32_t(rd(ipaGsi, src + 4u));
    if (!(uint32_t(q[1]) & bit)) {
        wr(ipaGsi, src + 4u, saved);
        wr(ipaGsi, QcomGsiTypeIrqMsk, original);
        return -EIO;
    }

    wr(ipaGsi, event ? QcomGsiEvCmd : QcomGsiChCmd, id);
    unsigned retry = 0;
    for (; retry < 2000u; ++retry) {
        q[2] = int32_t(rd(ipaGsi, src));
        v[7] = int32_t(rd(ipaGsi, base));
        if ((uint32_t(q[2]) & bit) && qcom_gsi_state(uint32_t(v[7]))) break;
        if (retry < 100u) IODelay(5);
        else IOSleep(1);
    }
    q[3] = int32_t(retry);
    q[4] = int32_t(rd(ipaGsi, QcomGsiGlobIrq));
    q[5] = int32_t(rd(ipaGsi, QcomGsiErrorLog));
    q[6] = int32_t(rd(ipaGsi, QcomGsiTypeIrq));
    q[7] = int32_t(rd(ipaGsi, QcomGsiStatus));
    q[8] = int32_t(rd(ipaGsi, QcomGsiChIrq));
    q[9] = int32_t(rd(ipaGsi, QcomGsiEvIrq));
    wr(ipaGsi, src + 8u, bit);
    q[10] = int32_t(rd(ipaGsi, src));
    wr(ipaGsi, src + 4u, saved);
    wr(ipaGsi, QcomGsiTypeIrqMsk, original);

    if (rd(ipaGsi, QcomGsiTypeIrqMsk) != original) return -EIO;
    if (retry == 2000u) return -ETIMEDOUT;
    if (qcom_gsi_state(uint32_t(v[7])) != 1u || (uint32_t(q[10]) & bit)) return -EIO;
    q[11] = q[11] + 1;
    v[event ? 8 : 9] |= int32_t(1u << id);

    for (unsigned k = 0; k < 4u; ++k) wr(ipaGsi, base + 4u * k, words[k]);
    for (unsigned k = 0; k < 4u; ++k) {
        const uint32_t word = rd(ipaGsi, base + 4u * k);
        const uint32_t mask = k ? 0xffffffffu : 0xff0000ffu;
        if ((word & mask) != words[k] || (!k && qcom_gsi_state(word) != 1u)) {
            v[10] = int32_t(k);
            v[11] = int32_t(word);
            v[12] = int32_t(words[k]);
            return -EIO;
        }
    }
    return observeIpaAp();
}

static int prepareGsiRings()
{
    auto *v = native_ipa_gsi;
    if (native_ipa_ap[0] != 6 || native_ipa_ap[1] || observeIpaAp()) return -EINVAL;
    if (!mapWindow(ipaGsi, QCOM_IPA_V55_GSI_BASE, QCOM_IPA_V55_GSI_SIZE)) return -ENOMEM;
    v[0] = 1;
    const unsigned channels = rd(ipaGsi, QcomGsiParam2) & 0xffu;
    const unsigned events = rd(ipaGsi, QcomGsiParam4) & 0xffu;
    v[2] = int32_t(channels);
    v[3] = int32_t(events);
    if (!(rd(ipaGsi, QcomGsiStatus) & 1u) || channels < 14u || channels > 32u ||
        events < 4u || events > 32u) {
        v[1] = -ENOTSUP;
        IOLog("[sdx70] GSI params unsupported status=%#x ch=%u ev=%u\n",
              rd(ipaGsi, QcomGsiStatus), channels, events);
        return -ENOTSUP;
    }
    v[13] = 0;
    v[14] = 0;
    for (unsigned i = 0; i < 4u; ++i) {
        auto &r = ipaRings[i];
        if (qcom_gsi_ring(&r, i, channels, events, uint32_t(native_ipa_dma[6]))) {
            v[1] = -EINVAL;
            return -EINVAL;
        }
        v[13] |= int32_t(qcom_gsi_state(rd(ipaGsi, r.ev_context)) << (4u * i));
        v[14] |= int32_t(qcom_gsi_state(rd(ipaGsi, r.ch_context)) << (4u * i));
    }
    if (v[13] || v[14]) {
        v[1] = -EBUSY;
        IOLog("[sdx70] GSI rings already active ev_st=%#x ch_st=%#x\n", (unsigned)v[13], (unsigned)v[14]);
        return -EBUSY;
    }
    v[0] = 2;
    for (unsigned i = 0; i < 4u; ++i) {
        v[4] = int32_t(i);
        int rc = allocateGsiRing(ipaRings[i], true);
        if (!rc) rc = allocateGsiRing(ipaRings[i], false);
        if (rc) {
            v[1] = rc;
            IOLog("[sdx70] GSI ring %u (ev=%u ch=%u) alloc failed rc=%d\n",
                  i, ipaRings[i].event, ipaRings[i].channel, rc);
            return rc;
        }
        v[15] = int32_t(i + 1u);
    }
    v[0] = 3;
    v[1] = 0;
    IOLog("[sdx70] GSI 3.0 rings allocated (ch=%u ev=%u)\n", channels, events);
    return 0;
}

static int ipaClockTimers()
{
    auto *v = native_xigua_timers;
    v[1] = rd(ipaConfig, QCOM_IPA_REG_QTIME_TIMESTAMP);
    v[2] = rd(ipaConfig, QCOM_IPA_REG_QTIME_DIVIDER);
    v[3] = rd(ipaConfig, QCOM_IPA_REG_QTIME_GRANULARITY);
    wr(ipaConfig, QCOM_IPA_REG_QTIME_TIMESTAMP, MwTimestamp);
    wr(ipaConfig, QCOM_IPA_REG_QTIME_GRANULARITY, MwGranularity);
    if (v[2] & (1u << 31))
        wr(ipaConfig, QCOM_IPA_REG_QTIME_DIVIDER, mwDivider(v[2], 0));
    const uint32_t div_en = mwDivider(v[2], 1);
    wr(ipaConfig, QCOM_IPA_REG_QTIME_DIVIDER, div_en);
    v[4] = rd(ipaConfig, QCOM_IPA_REG_QTIME_TIMESTAMP);
    v[5] = rd(ipaConfig, QCOM_IPA_REG_QTIME_DIVIDER);
    v[6] = rd(ipaConfig, QCOM_IPA_REG_QTIME_GRANULARITY);
    v[7] = (v[4] == MwTimestamp && v[5] == div_en && v[6] == MwGranularity) ? 1u : 0u;
    if (!v[7]) {
        IOLog("[sdx70] IPA timers mismatch ts=%#x/%#x div=%#x/%#x gran=%#x/%#x\n",
              (unsigned)v[4], MwTimestamp, (unsigned)v[5], div_en, (unsigned)v[6], MwGranularity);
    }
    return v[7] ? 0 : -EIO;
}

/* Program exact SM8550 IPA v5.5 COMP_CFG, QSB limits, IDLE_INDICATION_CFG, ROUTE,
 * and 6-src / 7-dst resource group registers (verified against Linux ipa_main.c & ipa_reg-v5.5.c). */
static int ipaProgramResourcesV55()
{
    if (!ipaConfig.va) return -EINVAL;
    auto *v = native_ipa_rsrc;
    v[0] = int32_t(rd(ipaConfig, QCOM_IPA_REG_SRC_RSRC_BASE));
    v[1] = int32_t(rd(ipaConfig, QCOM_IPA_REG_DST_RSRC_BASE));
    const uint32_t comp = rd(ipaConfig, QCOM_IPA_REG_COMP_CFG);
    wr(ipaConfig, QCOM_IPA_REG_COMP_CFG, comp | QCOM_IPA_COMP_CFG_GSI_INORDER_DIS);
    wr(ipaConfig, QCOM_IPA_REG_QSB_MAX_WRITES, QCOM_IPA_V55_QSB_MAX_WRITES);
    wr(ipaConfig, QCOM_IPA_REG_QSB_MAX_READS, QCOM_IPA_V55_QSB_MAX_READS);
    wr(ipaConfig, QCOM_IPA_REG_IDLE_INDICATION_CFG, QCOM_IPA_V55_IDLE_DEBOUNCE_THRESH);
    wr(ipaConfig, QCOM_IPA_REG_ROUTE, QCOM_IPA_V55_ROUTE_DEFAULT);

    for (unsigned t = 0; t < QCOM_IPA_V55_SRC_RSRC_TYPES; ++t) {
        for (unsigned w = 0; w < QCOM_IPA_V55_SRC_RSRC_WORDS; ++w) {
            const uint32_t off = QCOM_IPA_REG_SRC_RSRC_BASE + t * 0x20u + w * 4u;
            const uint32_t val = qcom_ipa_v55_rsrc_src[t][w];
            wr(ipaConfig, off, val);
            const uint32_t got = rd(ipaConfig, off);
            if (got != val) {
                v[3] = int32_t(off); v[4] = int32_t(val); v[5] = int32_t(got);
                IOLog("[sdx70] IPA src rsrc off=%#x wrote=%#x got=%#x\n", off, val, got);
                return -EIO;
            }
            v[2] = v[2] + 1;
        }
    }
    for (unsigned t = 0; t < QCOM_IPA_V55_DST_RSRC_TYPES; ++t) {
        for (unsigned w = 0; w < QCOM_IPA_V55_DST_RSRC_WORDS; ++w) {
            const uint32_t off = QCOM_IPA_REG_DST_RSRC_BASE + t * 0x20u + w * 4u;
            const uint32_t val = qcom_ipa_v55_rsrc_dst[t][w];
            wr(ipaConfig, off, val);
            const uint32_t got = rd(ipaConfig, off);
            if (got != val) {
                v[3] = int32_t(off); v[4] = int32_t(val); v[5] = int32_t(got);
                IOLog("[sdx70] IPA dst rsrc off=%#x wrote=%#x got=%#x\n", off, val, got);
                return -EIO;
            }
            v[2] = v[2] + 1;
        }
    }
    return 0;
}

static void ipaCommandSnapshot()
{
    if (!ipaGsi.va || !ipaConfig.va) return;
    auto *v = native_ipa_rsrc;
    const auto &r = ipaRings[0];
    v[8] = int32_t(rd(ipaGsi, r.ch_context));
    v[9] = int32_t(rd(ipaGsi, r.ch_context + 0x18u));
    v[10] = int32_t(rd(ipaGsi, r.ch_context + 0x10u));
    v[11] = int32_t(rd(ipaGsi, r.ev_context + 0x10u));
    v[12] = int32_t(rd(ipaConfig, QCOM_IPA_REG_ENDP_BASE + QCOM_IPA_REG_ENDP_STRIDE * QCOM_IPA_V55_EP_CMD_TX));
    v[13] = int32_t(rd(ipaConfig, QCOM_IPA_REG_ENDP_BASE + QCOM_IPA_REG_ENDP_STRIDE * QCOM_IPA_V55_EP_CMD_TX + 0x64u));
    v[14] = int32_t(rd(ipaGsi, QcomGsiGlobIrq));
    v[15] = int32_t(rd(ipaGsi, QcomGsiErrorLog));
}

/* Configure IPA v5.5 SRAM guards, timers, resources, CMD_TX ep 14, QoS/DB prime, ch 12 start + NOP test. */
static int ipaCommandTest(uint32_t *out_flavor, uint32_t *out_shared)
{
    auto *v = native_ipa_cmd;
    if (native_ipa_gsi[0] != 3 || native_ipa_gsi[1] || observeIpaAp()) return -EINVAL;
    if (!mapWindow(ipaConfig, QCOM_IPA_V55_REG_BASE, QCOM_IPA_V55_REG_SIZE + QCOM_IPA_V55_SHARED_SIZE))
        return -ENOMEM;
    v[0] = 1;
    const uint32_t flavor = rd(ipaConfig, QCOM_IPA_REG_FLAVOR_0);
    const uint32_t shared = rd(ipaConfig, QCOM_IPA_REG_SHARED_MEM_SIZE);
    if (!qcom_ipa_v55_flavor_valid(flavor, shared)) {
        v[1] = -ENODEV;
        IOLog("[sdx70] IPA v5.5 flavor/shared invalid flavor=%#x shared=%#x\n", flavor, shared);
        return -ENODEV;
    }
    if (out_flavor) *out_flavor = flavor;
    if (out_shared) *out_shared = shared;

    auto *ram = reinterpret_cast<volatile uint32_t *>(ipaConfig.va + QCOM_IPA_V55_REG_SIZE);
    v[2] = qcom_ipa_v55_sram_guards(ram, QCOM_IPA_V55_SHARED_SIZE, flavor, shared, 1);
    if (v[2]) {
        v[1] = -EIO;
        IOLog("[sdx70] IPA SRAM guard install failed at %d\n", (int)v[2]);
        return -EIO;
    }
    if (native_xigua_timers[0] && ipaClockTimers()) {
        v[1] = -EIO;
        return -EIO;
    }
    if (ipaProgramResourcesV55()) {
        v[1] = -EIO;
        return -EIO;
    }
    v[0] = 2;

    const auto &r = ipaRings[0];
    const unsigned ep = QCOM_IPA_REG_ENDP_BASE + QCOM_IPA_REG_ENDP_STRIDE * r.endpoint;
    if (r.channel != 12u || r.endpoint != QCOM_IPA_V55_EP_CMD_TX || r.event != 0u ||
        qcom_gsi_state(rd(ipaGsi, r.ch_context)) != 1u) {
        v[1] = -EINVAL;
        return -EINVAL;
    }
    /* IPA DMA mode to AP LAN consumer 16 (0x10 << 4 | 3 = 0x103), DMA-only sequencer, UL group 0. */
    static const unsigned offsets[] = { 8u, 12u, 16u, 20u, 32u, 36u, 52u, 56u, 60u, 64u };
    for (unsigned o : offsets) wr(ipaConfig, ep + o, o == 32u ? 0x103u : 0u);
    v[3] = int32_t(rd(ipaConfig, ep + 32u));
    if ((uint32_t(v[3]) & 0xff7u) != 0x103u) {
        v[1] = -EIO;
        IOLog("[sdx70] IPA CMD_TX ep 14 mode mismatch (%#x)\n", (unsigned)v[3]);
        return -EIO;
    }
    v[0] = 3;

    for (const auto &ring : ipaRings) {
        wr(ipaGsi, ring.ch_context + 0x48u, qcom_gsi_qos(&ring));
        wr(ipaGsi, ring.ev_context + 0x20u, 1u << 16);
        for (unsigned o = 0x24u; o <= 0x34u; o += 4u) wr(ipaGsi, ring.ev_context + o, 0u);
        wr(ipaGsi, ring.ev_db + 4u, 0u);
        wr(ipaGsi, ring.ev_db, qcom_gsi_event_prime(&ring));
    }
    v[4] = int32_t(rd(ipaGsi, r.ch_context + 0x48u));
    v[5] = int32_t(rd(ipaGsi, r.ev_context + 0x18u));
    if (observeIpaAp()) {
        v[1] = -EIO;
        return -EIO;
    }
    v[0] = 4;

    /* Start GSI channel 12 (CMD_TX) */
    const uint32_t mask = rd(ipaGsi, QcomGsiTypeIrqMsk), bit = 1u << r.channel;
    wr(ipaGsi, QcomGsiTypeIrqMsk, mask & ~1u);
    wr(ipaGsi, QcomGsiChClear, bit);
    wr(ipaGsi, QcomGsiChCmd, (1u << 24) | r.channel);
    for (unsigned i = 0; i < 500u; ++i) {
        v[6] = int32_t(rd(ipaGsi, QcomGsiChIrq));
        v[7] = int32_t(qcom_gsi_state(rd(ipaGsi, r.ch_context)));
        if ((uint32_t(v[6]) & bit) && v[7] == 2) break;
        IOSleep(1);
    }
    wr(ipaGsi, QcomGsiChClear, bit);
    wr(ipaGsi, QcomGsiTypeIrqMsk, mask);
    if (v[7] != 2 || !(uint32_t(v[6]) & bit)) {
        v[1] = -ETIMEDOUT;
        IOLog("[sdx70] IPA CMD_TX ch 12 start timeout st=%d irq=%#x\n", (int)v[7], (unsigned)v[6]);
        return -ETIMEDOUT;
    }
    v[0] = 5;

    /* Execute immediate REGISTER_WRITE NOP (opcode 12, zero mask, slot 0) */
    auto *a = static_cast<uint32_t *>(ipaDma.owner->getBytesNoCopy());
    memset(a + 0x8000 / 4, 0, 16u);
    a[0] = r.transfer[2] + 0x8000u;
    a[1] = 0u;
    a[2] = 12u;
    a[3] = 0x30600u;
    cleanToPoc(a + 0x8000 / 4, 16u);
    cleanToPoc(a, 16u);
    if (observeIpaAp()) { v[1] = -EIO; return -EIO; }
    wr(ipaGsi, r.ch_db + 4u, 0u);
    wr(ipaGsi, r.ch_db, r.transfer[2] + 16u);
    v[0] = 6;
    for (unsigned i = 0; i < 500u; ++i) {
        v[8] = int32_t(rd(ipaGsi, r.ch_context + 0x10u));
        v[9] = int32_t(rd(ipaGsi, r.ev_context + 0x10u));
        if (uint32_t(v[9]) == r.completion[2] + 16u || native_ipa_ap[11]) break;
        IOSleep(1);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    auto *ev = reinterpret_cast<volatile uint32_t *>(a + 4096 / 4);
    for (unsigned k = 0; k < 4u; ++k) v[10 + k] = int32_t(ev[k]);
    v[14] = int32_t(rd(ipaGsi, QcomGsiGlobIrq));
    v[15] = int32_t(rd(ipaGsi, QcomGsiErrorLog));
    v[16] = qcom_ipa_v55_sram_guards(ram, QCOM_IPA_V55_SHARED_SIZE, flavor, shared, 0);
    v[17] = observeIpaAp();
    if (v[16] || v[17] || (uint32_t(v[14]) & 1u)) {
        v[1] = -EIO;
        IOLog("[sdx70] IPA NOP check failed guard=%d ap=%d glob=%#x err=%#x\n",
              (int)v[16], (int)v[17], (unsigned)v[14], (unsigned)v[15]);
        return -EIO;
    }
    if (uint32_t(v[9]) != r.completion[2] + 16u) {
        v[1] = -ETIMEDOUT;
        IOLog("[sdx70] IPA NOP timeout rp=%#x ev_rp=%#x\n", (unsigned)v[8], (unsigned)v[9]);
        return -ETIMEDOUT;
    }
    if (uint32_t(v[10]) != r.transfer[2] || v[11] ||
        (uint32_t(v[13]) >> 24) != r.channel || (uint32_t(v[12]) >> 24) != 2u) {
        v[1] = -EIO;
        IOLog("[sdx70] IPA NOP bad completion %#x %#x %#x %#x\n",
              (unsigned)v[10], (unsigned)v[11], (unsigned)v[12], (unsigned)v[13]);
        return -EIO;
    }
    wr(ipaGsi, r.ev_db, r.completion[2]);
    v[0] = 7;
    v[1] = 0;
    IOLog("[sdx70] IPA v5.5 CMD_TX NOP test passed (flavor=%#x shared=%#x)\n", flavor, shared);
    return 0;
}

/* Initialize IPA v5.5 SRAM headers/proc-ctx/modem/route/filter tables (slots 1..7 + 0x478=0x1b40). */
static int initIpaTables(uint32_t flavor, uint32_t shared)
{
    auto *v = native_ipa_init;
    if (native_ipa_cmd[0] != 7 || native_ipa_cmd[1] || observeIpaAp()) return -EINVAL;
    const auto &r = ipaRings[0];
    const uint32_t arena = uint32_t(native_ipa_dma[6]);
    auto *a = static_cast<uint32_t *>(ipaDma.owner->getBytesNoCopy());
    auto *ram = reinterpret_cast<volatile uint32_t *>(ipaConfig.va + QCOM_IPA_V55_REG_SIZE);
    MarbleIpaImmediate cmd[7] = {};
    if (marble_ipa_tables(reinterpret_cast<uint64_t *>(a), arena, cmd)) {
        v[1] = -EINVAL;
        return -EINVAL;
    }
    cleanToPoc(a + 0x9000 / 4, 0x2000u);
    v[0] = 1;
    for (unsigned slot = 1u; slot <= 7u; ++slot) {
        v[2] = int32_t(slot);
        v[3] = int32_t(cmd[slot - 1u].opcode);
        if (marble_ipa_table_tre(a, arena, slot, cmd + slot - 1u)) {
            v[1] = -EINVAL;
            return -EINVAL;
        }
        cleanToPoc(a + 0x8000 / 4 + 8u * slot, 32u);
        cleanToPoc(a + 4u * slot, 16u);
        const unsigned next = (slot + 1u) * 16u;
        wr(ipaGsi, r.ch_db, r.transfer[2] + next);
        for (unsigned i = 0; i < 500u; ++i) {
            v[4] = int32_t(rd(ipaGsi, r.ev_context + 0x10u));
            if (uint32_t(v[4]) == r.completion[2] + next || native_ipa_ap[11]) break;
            IOSleep(1);
        }
        __asm__ volatile("dsb sy" ::: "memory");
        auto *ev = reinterpret_cast<volatile uint32_t *>(a + 4096 / 4 + 4u * slot);
        v[5] = int32_t(ev[0]);
        v[6] = int32_t(ev[2] >> 24);
        v[7] = int32_t(ev[3] >> 24);
        if (observeIpaAp() || (rd(ipaGsi, QcomGsiGlobIrq) & 1u)) {
            v[1] = -EIO;
            IOLog("[sdx70] IPA table slot %u fault/err glob=%#x\n", slot, rd(ipaGsi, QcomGsiGlobIrq));
            return -EIO;
        }
        if (uint32_t(v[4]) != r.completion[2] + next) {
            v[1] = -ETIMEDOUT;
            IOLog("[sdx70] IPA table slot %u timeout ev_rp=%#x\n", slot, (unsigned)v[4]);
            return -ETIMEDOUT;
        }
        if (ev[0] != r.transfer[2] + 16u * slot || ev[1] || v[6] != 2 || v[7] != 12) {
            v[1] = -EIO;
            IOLog("[sdx70] IPA table slot %u bad ev %#x %#x %d %d\n",
                  slot, (unsigned)ev[0], (unsigned)ev[1], (int)v[6], (int)v[7]);
            return -EIO;
        }
        wr(ipaGsi, r.ev_db, r.completion[2] + 16u * slot);
        if (slot == 2u) wr(ipaConfig, QCOM_IPA_REG_PROC_CTX_BASE, QCOM_IPA_SRAM_MODEM_PROC_CTX);
        v[8] = qcom_ipa_v55_sram_guards(ram, QCOM_IPA_V55_SHARED_SIZE, flavor, shared, 0);
        if (v[8]) {
            v[1] = -EIO;
            IOLog("[sdx70] IPA table slot %u SRAM guard corrupted at %d\n", slot, (int)v[8]);
            return -EIO;
        }
    }
    v[0] = 2;
    for (unsigned i = 3u; i < 7u; ++i) {
        const uint64_t fields = cmd[i].data[1];
        const unsigned start = unsigned(cmd[i].data[0] - 0x20000000u);
        for (unsigned shift = 12u; shift <= 40u; shift += 28u) {
            const unsigned off = unsigned((fields >> shift) & 65535u);
            for (unsigned j = 0; j < unsigned(fields & 4095u); j += 4u) {
                if (ram[(off + j) / 4u] != a[(start + j) / 4u]) {
                    v[9] = int32_t(off + j);
                    v[10] = int32_t(ram[(off + j) / 4u]);
                    v[11] = int32_t(a[(start + j) / 4u]);
                    v[1] = -EIO;
                    IOLog("[sdx70] IPA SRAM table readback mismatch off=%#x got=%#x exp=%#x\n",
                          off + j, (unsigned)v[10], (unsigned)v[11]);
                    return -EIO;
                }
            }
        }
    }
    v[0] = 3;
    v[1] = 0;
    IOLog("[sdx70] IPA v5.5 SRAM tables initialized & verified\n");
    return 0;
}

static int bringUpIpaStackV55()
{
    uint32_t gsi_status = 0;
    if (gIpaFwLoaded &&
        mapWindow(ipaGsi, QCOM_IPA_V55_GSI_BASE, QCOM_IPA_V55_GSI_SIZE)) {
        gsi_status = rd(ipaGsi, QcomGsiStatus);
        native_sdx70_boot_stats[14] = int32_t(gsi_status);
    }
    if (!(gsi_status & 1u)) {
        gIpaFailDiag = kIpaErrGsiStatus;
        IOLog("[sdx70] IPA bring-up skipped: GSI not ready (st=%d gsi=%#x)\n",
              (int)native_sdx70_boot_stats[0], gsi_status);
        return -ENODEV;
    }
    if (native_ipa_domain[0] < 2 || native_ipa_domain[4] != int32_t(QCOM_IPA_V55_SMEM_SIZE)) {
        gIpaFailDiag = kIpaErrSmem497;
        IOLog("[sdx70] IPA bring-up skipped: SMEM 497 unavailable (dom=%d err=%d)\n",
              (int)native_ipa_domain[0], (int)native_ipa_domain[1]);
        return -ENOENT;
    }
    const uint32_t smem_off = uint32_t(native_ipa_domain[3]);
    const uint32_t smem_sz = uint32_t(native_ipa_domain[4]);
    int rc = ipaActivateSmmuV55(smem_off, smem_sz);
    if (rc) { gIpaFailDiag = kIpaErrSmmu; return rc; }

    rc = prepareGsiRings();
    if (rc) { gIpaFailDiag = kIpaErrGsiRings; return rc; }

    uint32_t flavor = 0, shared = 0;
    rc = ipaCommandTest(&flavor, &shared);
    if (rc) { gIpaFailDiag = kIpaErrCmdTest; return rc; }

    rc = initIpaTables(flavor, shared);
    if (rc) { gIpaFailDiag = kIpaErrTables; return rc; }

    const size_t n = qcom_ipa_v55_init_request(
        ipaDma.request, sizeof(ipaDma.request), 1u, flavor, shared,
        CI_PLATFORM_MSM_ANDROID, smem_sz, uint32_t(kSmemBase) + smem_off);
    if (n != QCOM_IPA_V55_INIT_REQ_LEN) {
        gIpaFailDiag = kIpaErrInitReq;
        native_ipa_init[1] = -EINVAL;
        IOLog("[sdx70] IPA INIT_DRIVER build failed len=%zu (exp=%u)\n", n, (unsigned)QCOM_IPA_V55_INIT_REQ_LEN);
        return -EINVAL;
    }
    native_ipa_dma[4] = int32_t(n);
    gIpaFailDiag = 0;
    return 0;
}

/* WAN rule staging, double-buffered atomic publication, and 0x24 notification
 * supporting repeated INSTALL_FILTER_RULE_REQ (0x23) updates from MPSS. */
static int stageWanRulesInto(const struct MarbleFilterCache &filters, unsigned bank, unsigned used_out[4])
{
    if (!native_ipa_config[0] || !ipaDma.owner || !native_ipa_init[17] || observeIpaAp())
        return -EINVAL;
    const unsigned off = marble_wan_bank_offset(bank);
    auto *buf = static_cast<uint8_t *>(ipaDma.owner->getBytesNoCopy()) + off;
    const int rc = marble_ipa_rule_tables(&filters, buf, MarbleWanBankBytes, used_out);
    if (!rc) cleanToPoc(buf, MarbleWanBankBytes);
    return rc;
}

static int publishWanRules()
{
    auto *v = native_ipa_publish;
    auto *a = static_cast<uint32_t *>(ipaDma.owner->getBytesNoCopy());
    auto *ram = reinterpret_cast<volatile uint32_t *>(ipaConfig.va + QCOM_IPA_V55_REG_SIZE);
    const auto &r = ipaRings[0];
    const uint32_t arena = uint32_t(native_ipa_dma[6]);
    const uint32_t flavor = rd(ipaConfig, QCOM_IPA_REG_FLAVOR_0);
    const uint32_t shared = rd(ipaConfig, QCOM_IPA_REG_SHARED_MEM_SIZE);
    const unsigned wanState = qcom_gsi_state(rd(ipaGsi, ipaRings[2].ch_context));
    if (observeIpaAp() || !gIpaHs.indication_sent ||
        (wanState != 1u && wanState != 2u) ||
        rd(ipaGsi, r.ev_context + 0x10u) != mwRing(r.completion[2], gIpaCmdOrdinal))
        return -EINVAL;
    unsigned used[4] = {};
    for (unsigned i = 0; i < 4u; ++i) {
        const unsigned at = marble_wan_header(i) / 4u;
        v[3] = int32_t(i);
        v[4] = int32_t(ram[at]);
        v[5] = int32_t(ram[at + 1u]);
        if (ram[at - 4u] != 0x94e6u || ram[at - 3u] ||
            uint32_t(v[4]) != gWanPublishedPtrs[i] || v[5])
            return -EBUSY;
        used[i] = uint32_t(native_ipa_config[6 + i]);
    }
    MarbleIpaImmediate cmd[6] = {};
    if (marble_wan_commands_bank(reinterpret_cast<uint64_t *>(a), arena, gWanStagedBank, used, cmd))
        return -EINVAL;
    const unsigned cmdCount = (wanState == 2u) ? 6u : 5u;
    if (cmdCount == 6u) cmd[5] = cmd[0];
    cleanToPoc(a + 0xb000 / 4, 32u);
    v[8] = 0;
    v[9] = 0;
    for (unsigned i = 0; i < cmdCount; ++i) {
        const unsigned ord = gIpaCmdOrdinal;
        const unsigned ringIdx = ord & 255u;
        const unsigned payload = 0x8000u + 32u * (ord & 127u);
        const unsigned nextChDb = mwRing(r.transfer[2], ord + 1u);
        const unsigned nextEvRp = mwRing(r.completion[2], ord + 1u);
        v[6] = int32_t(ord);
        if (marble_ipa_table_tre(a, arena, ord, cmd + i)) return -EINVAL;
        cleanToPoc(a + payload / 4u, 32u);
        cleanToPoc(a + 4u * ringIdx, 16u);
        wr(ipaGsi, r.ch_db, nextChDb);
        for (unsigned retry = 0; retry < 100u; ++retry) {
            v[7] = int32_t(rd(ipaGsi, r.ev_context + 0x10u));
            if (uint32_t(v[7]) == nextEvRp || native_ipa_ap[11]) break;
            IOSleep(1);
        }
        __asm__ volatile("dsb sy" ::: "memory");
        auto *ev = reinterpret_cast<volatile uint32_t *>(a + 4096 / 4 + 4u * ringIdx);
        if (observeIpaAp() || (rd(ipaGsi, QcomGsiGlobIrq) & 1u)) return -EIO;
        if (uint32_t(v[7]) != nextEvRp) return -ETIMEDOUT;
        if (ev[0] != mwRing(r.transfer[2], ord) || ev[1] ||
            (ev[2] >> 24) != 2u || (ev[3] >> 24) != 12u)
            return -EIO;
        wr(ipaGsi, r.ev_db, mwRing(r.completion[2], ord));
        gIpaCmdOrdinal = ord + 1u;
        v[8] = int32_t(i + 1u);
        if (qcom_ipa_v55_sram_guards(ram, QCOM_IPA_V55_SHARED_SIZE, flavor, shared, 0))
            return -EIO;
        if (i >= 1u && i <= 4u) {
            const unsigned at = marble_wan_header(i - 1u) / 4u;
            v[3] = int32_t(i - 1u);
            v[4] = int32_t(ram[at]);
            v[5] = int32_t(ram[at + 1u]);
            if (uint32_t(v[4]) != a[0xb000 / 4 + 2u * (i - 1u)] || v[5]) return -EIO;
            gWanPublishedPtrs[i - 1u] = uint32_t(v[4]);
            v[9] = int32_t(i);
        }
    }
    gWanActiveBank = gWanStagedBank;
    v[10] = int32_t(ipaFilters.generation);
    IOLog("[sdx70] IPA WAN filter rules published (gen=%u count=%u bank=%u live=%u)\n",
          ipaFilters.generation, ipaFilters.count, gWanActiveBank, wanState == 2u ? 1u : 0u);
    return 0;
}

static void maybePublishWanRules()
{
    auto *v = native_ipa_publish;
    if (!v[0] || v[2] || gTxCount || !native_ipa_complete[17] || !native_ipa_config[4] ||
        !ipaDma.owner || !native_ipa_config[10] ||
        unsigned(native_ipa_config[10]) != ipaFilters.generation ||
        unsigned(v[10]) == ipaFilters.generation)
        return;
    v[1] = v[1] + 1;
    v[2] = publishWanRules();
    if (v[2]) IOLog("[sdx70] IPA WAN filter publish failed rc=%d slot=%d\n", (int)v[2], (int)v[6]);
}

static void notifyWanRules()
{
    auto *v = native_ipa_notify;
    if (!v[0] || gIpaNotifyPendingGen || !native_ipa_publish[1] || gTxCount || !ipaSubscriber ||
        !gIpaHs.indication_sent || !native_ipa_host[1] || !native_ipa_init[17] ||
        native_ipa_publish[2] || native_ipa_publish[11] || !native_ipa_publish[10] ||
        unsigned(native_ipa_publish[10]) != ipaFilters.generation ||
        gIpaNotifyAckedGen == unsigned(native_ipa_publish[10]) || observeIpaAp())
        return;
    const uint16_t nextTxn = (gIpaNotifyTxn >= 0xfffeu || gIpaNotifyTxn < 1u)
        ? 2u : uint16_t(gIpaNotifyTxn + 1u);
    uint8_t request[27 + 4 * MarbleRuleMax];
    const size_t n = marble_ipa_notify_txn(&ipaFilters, native_ipa_publish, nextTxn, request, sizeof(request));
    if (!n) return;
    const int rc = qrtrEmit(QCOM_QRTR_DATA, kIpaClientPort, gRemoteNode,
                            uint32_t(native_ipa_host[1]), request, uint32_t(n));
    v[1] = v[1] + 1;
    v[2] = int32_t(n);
    v[3] = native_ipa_host[1];
    v[4] = int32_t(ipaFilters.generation);
    v[5] = rc;
    v[6] = -3;
    if (!rc) {
        gIpaNotifyTxn = nextTxn;
        gIpaNotifyPendingGen = ipaFilters.generation;
    }
}

static void ensureBasebandConfigured()
{
    if (gBasebandConfigured || !coachz_baseband_enabled()) return;
    if (!gBasebandClassesInited) {
        void *handle = OSMetaClass::preModLoad(&g_kernel_kmod_info ? g_kernel_kmod_info.name : "QcomSdx70Baseband");
        qcom_sdx70_baseband_static_init();
        if (OSMetaClass::postModLoad(handle) != KERN_SUCCESS) return;
        gBasebandClassesInited = true;
    }
    xigua_commcenter_set_sim_source(0); /* 1:1 DSDS slot mapping */
    coachz_baseband_configure(basebandQrtrSend, basebandQrtrDelClient);
    gBasebandConfigured = true;
}

static void reconcileControl()
{
    if (!xiguaOwner) return;
    const bool ready = (__atomic_load_n(&gGlinkUp, __ATOMIC_ACQUIRE) != 0u) &&
                       gBasebandConfigured && !(gSlave & kFatal);
    if (ready == xiguaAdmitted) return;
    xiguaAdmitted = ready;
    if (!ready) ++xiguaEpoch;
    xigua_baseband_control_context(xiguaEpoch, ready ? 1u : 0u, 0ull);
    IOLog("[sdx70] baseband control context epoch=%llu admitted=%u\n",
          (unsigned long long)xiguaEpoch, ready ? 1u : 0u);
}

static void updateImsDcmReady()
{
    if (!native_xigua_dcm[0]) {
        native_xigua_dcm[1] = 0;
        return;
    }
    if (gImsDcmAnnounced && radioPeers[3].port && radioPeers[3].node == gRemoteNode)
        native_xigua_dcm[1] = 1;
    else
        native_xigua_dcm[1] = 0;
}

/* Radio status queries (DMS=2, UIM=11, NAS=3, WDS=1) & UIM/SIM/online state */
static void sampleUim(const uint8_t *p, unsigned n)
{
    auto *v = native_xigua_uim;
    QmStatus u = {};
    MarbleUsimView view = {};
    if (!marble_uim_view(p, n, &u, &view)) {
        v[1] = v[1] + 1;
        msDropCards();
        return;
    }
    msSample(u);
    mrSample(u, view);
}

static void tryRadioOnline()
{
    const bool secondary = msSecondaryOnly(ms.sockets, ms.cards, native_xigua_uim, native_xigua_nas2[0]);
    if (native_ipa_notify[0] && ((!native_xigua_uim[3] && !secondary) || !native_ipa_notify[7])) return;
    if (!native_radio_online[0] ||
        !marble_online_due(radioSeconds, unsigned(native_radio_online[1]), native_radio_online[2]) ||
        !radioPeers[0].port || !radioPeers[1].port ||
        radioPeers[0].waiting || radioPeers[1].waiting || onlinePeer.waiting)
        return;
    if (!marble_radio_can_online_uim(native_radio_status[0], native_radio_status[1],
                                     secondary ? 1u : 0u) ||
        !xiguaAdmitted || !native_xigua_control[10] || native_xigua_control[11] ||
        gRmtfs.opens < 2u || !gRmtfs.reads)
        return;
    const unsigned attempt = unsigned(native_radio_online[1]);
    if (attempt >= 4u) return;
    const uint8_t request[] = { 0, uint8_t(attempt + 1u), 0, 0x2e, 0, 4, 0, 1, 1, 0, 0 };
    onlinePeer = radioPeers[0];
    onlinePeer.txn = uint16_t(attempt + 1u);
    native_radio_attempts[2u * attempt] = int32_t(radioSeconds);
    native_radio_attempts[2u * attempt + 1u] = -3;
    native_radio_online[1] = int32_t(attempt + 1u);
    native_radio_online[2] = -3;
    onlinePeer.waiting = true;
    if (qrtrEmit(QCOM_QRTR_DATA, kRadioPort + 4u, onlinePeer.node, onlinePeer.port, request, sizeof(request))) {
        onlinePeer.waiting = false;
        native_radio_attempts[2u * attempt + 1u] = -4;
        native_radio_online[2] = -4;
    }
}

static void queryRadio(bool uimOnly)
{
    for (unsigned i = 0; i < 4u; ++i) {
        if (uimOnly && i != 1u) continue;
        RadioPeer &peer = radioPeers[i];
        if (!peer.port) continue;
        volatile int32_t *row = native_radio_status[i];
        if (peer.waiting) {
            row[2] = -3;
            peer.waiting = false;
            if (i == 1u && native_xigua_sim_slots[0]) msDropCards();
        }
        if (!++peer.txn) ++peer.txn;
        uint8_t request[7] = {
            0, uint8_t(peer.txn), uint8_t(peer.txn >> 8),
            marble_radio_queries[i].message, 0, 0, 0
        };
        if (!qrtrEmit(QCOM_QRTR_DATA, kRadioPort + i, peer.node, peer.port, request, sizeof(request))) {
            row[0] = row[0] + 1;
            peer.waiting = true;
        } else {
            row[2] = -4;
            if (i == 1u && native_xigua_sim_slots[0]) msDropCards();
        }
    }
}

static void radioResponse(unsigned i, uint32_t node, uint32_t port, const uint8_t *data, uint32_t size)
{
    if (i >= 4u) return;
    RadioPeer &peer = radioPeers[i];
    if (!peer.waiting || peer.node != node || peer.port != port) return;
    uint32_t values[5] = {};
    const int rc = marble_radio_decode(i, peer.txn, data, size, values);
    if (rc == -2) return;
    peer.waiting = false;
    volatile int32_t *row = native_radio_status[i];
    for (unsigned j = 0; j < 5u; ++j) row[3u + j] = rc ? -1 : int32_t(values[j]);
    row[2] = rc;
    row[1] = row[1] + 1;
    if (i == 1u) {
        if (!rc) sampleUim(data, size);
        else msDropCards();
    }
    if (i < 2u && !rc) tryRadioOnline();
}

static int qrtrLinkSend(void *, uint32_t, uint32_t, uint32_t, const void *pkt, uint32_t len)
{
    if (!gIpcrtrCh) return -1;
    return sdx70_glink_send(&gGlink, gIpcrtrCh, pkt, len) == QcomGlinkOk ? 0 : -1;
}

static int tftpSendBridge(void *, uint32_t local, uint32_t node, uint32_t port,
                          const uint8_t *data, uint32_t len)
{
    return qrtrEmit(QCOM_QRTR_DATA, local, node, port, data, len);
}

static void finishIpaHandshake()
{
    auto *v = native_ipa_complete;
    if (!v[0] || !ipaSubscriber || native_ipa_init[0] != 5 || !native_ipa_init[17] || observeIpaAp())
        return;
    const struct ci_step step = ci_ready_step(&gIpaHs);
    if (!step.send_init_complete) return;
    uint8_t rsp[32];
    const size_t n = ci_init_complete_ind(rsp, sizeof(rsp), 1u);
    if (!n) return;
    v[3] = qrtrEmit(QCOM_QRTR_DATA, kIpaHostPort, gRemoteNode, ipaSubscriber, rsp, uint32_t(n));
    if (!v[3]) {
        ci_indication_sent(&gIpaHs);
        (void)ci_ready_step(&gIpaHs);
        v[4] = 1;
        IOLog("[sdx70] IPA INIT_COMPLETE_IND (0x22) sent to port %u\n", ipaSubscriber);
    }
}

static bool handleIpaFilters(const struct ci_msg &msg, uint32_t node, uint32_t port)
{
    auto *v = native_ipa_complete;
    v[5] = v[5] + 1;
    v[6] = int32_t(msg.tlv_len);
    uint32_t seen = 0;
    bool empty = true;
    for (unsigned i = 0; i < msg.tlv_len;) {
        if (msg.tlv_len - i < 3u) return false;
        const auto *p = msg.tlv + i;
        const unsigned t = p[0], n = p[1] | (unsigned(p[2]) << 8);
        i += 3u;
        if (n > msg.tlv_len - i || t < 0x10u || t > 0x17u || (seen & (1u << (t - 16u)))) return false;
        seen |= 1u << (t - 16u);
        if (t >= 0x11u && t <= 0x13u) {
            if (n != 4u) return false;
            v[8u + t - 16u] = int32_t(ci_le32(p + 3));
            if (t != 0x11u && ci_le32(p + 3)) empty = false;
        } else {
            if (!n) return false;
            v[8u + t - 16u] = int32_t(p[3]);
            if (n != 1u || p[3]) empty = false;
        }
        i += n;
    }
    v[7] = int32_t(seen);
    if (native_ipa_filter[0]) {
        if (!native_ipa_init[17] || port != ipaSubscriber || observeIpaAp()) {
            native_ipa_filter[1] = -6;
            return false;
        }
        const bool alreadyPublished = native_ipa_publish[1] != 0;
        struct MarbleFilterCache &next = ipaFiltersStage;
        next = ipaFilters;
        const int rc = marble_stage_filters(&next, &msg);
        native_ipa_filter[1] = rc;
        if (rc) {
            IOLog("[sdx70] IPA 0x23 filter stage rejected rc=%d (live=%d); replying QMI failure\n",
                  rc, alreadyPublished ? 1 : 0);
            uint8_t response[32];
            const uint16_t qerr = (rc == -4 || rc == -5)
                ? MarbleQmiErrNotSupported : MarbleQmiErrMalformed;
            const size_t n = marble_filter_error_reply(msg.txn, qerr, response, sizeof(response));
            native_ipa_filter[4] = int32_t(n);
            if (!n) return false;
            v[16] = qrtrEmit(QCOM_QRTR_DATA, kIpaHostPort, node, port, response, uint32_t(n));
            return !v[16];
        }
        const unsigned targetBank = alreadyPublished ? (gWanActiveBank ^ 1u) : 0u;
        unsigned used[4] = {};
        const int tableRc = stageWanRulesInto(next, targetBank, used);
        if (tableRc) {
            if (!alreadyPublished) {
                native_ipa_config[5] = tableRc;
                for (unsigned i = 0; i < 4u; ++i) native_ipa_config[6 + i] = 0;
                native_ipa_config[10] = 0;
            }
            IOLog("[sdx70] IPA 0x23 table stage failed rc=%d count=%u (live=%d gen=%u); replying QMI failure\n",
                  tableRc, next.count, alreadyPublished ? 1 : 0, ipaFilters.generation);
            uint8_t response[32];
            const uint16_t qerr = (tableRc == -3)
                ? MarbleQmiErrNotSupported : MarbleQmiErrInternal;
            const size_t n = marble_filter_error_reply(msg.txn, qerr, response, sizeof(response));
            native_ipa_filter[4] = int32_t(n);
            if (!n) return false;
            v[16] = qrtrEmit(QCOM_QRTR_DATA, kIpaHostPort, node, port, response, uint32_t(n));
            return !v[16];
        }
        uint8_t response[18 + 4 * MarbleRuleMax];
        const size_t n = marble_filter_reply(&next, msg.txn, response, sizeof(response));
        native_ipa_filter[4] = int32_t(n);
        if (!n) return false;
        v[16] = qrtrEmit(QCOM_QRTR_DATA, kIpaHostPort, node, port, response, uint32_t(n));
        if (!v[16]) {
            ipaFilters = next;
            gWanStagedBank = targetBank;
            native_ipa_config[5] = 0;
            for (unsigned i = 0; i < 4u; ++i) native_ipa_config[6 + i] = int32_t(used[i]);
            native_ipa_config[10] = int32_t(ipaFilters.generation);
            native_ipa_filter[2] = int32_t(ipaFilters.count);
            native_ipa_filter[3] = int32_t(ipaFilters.generation);
            v[17] = v[17] + 1;
        }
        return !v[16];
    }
    if (!empty || ((seen & 0x61u) != 0x20u && (seen & 0x61u) != 0x40u) || !native_ipa_init[17] || observeIpaAp())
        return false;
    uint8_t response[32];
    size_t n = ci_success_rsp(response, sizeof(response), msg.txn, msg.id);
    if (!n) return false;
    if (seen & 0x20u) {
        response[n++] = 0x11u;
        response[n++] = 1u;
        response[n++] = 0u;
        response[n++] = 0u;
        response[5] = uint8_t(n - CI_QMI_HDR);
    }
    v[16] = qrtrEmit(QCOM_QRTR_DATA, kIpaHostPort, node, port, response, uint32_t(n));
    if (!v[16]) v[17] = v[17] + 1;
    return !v[16];
}

static void sendIpaInitDriver(uint32_t node, uint32_t port, bool isRetry)
{
    if (!port || node == QCOM_QRTR_NODE_BROADCAST ||
        native_ipa_dma[4] != int32_t(QCOM_IPA_V55_INIT_REQ_LEN) || observeIpaAp())
        return;
    if (isRetry) {
        gIpaInitTxn = (gIpaInitTxn >= 0xfffeu) ? 1u : uint16_t(gIpaInitTxn + 1u);
    } else {
        gIpaInitTxn = 1u;
    }
    ipaDma.request[1] = uint8_t(gIpaInitTxn & 0xffu);
    ipaDma.request[2] = uint8_t((gIpaInitTxn >> 8) & 0xffu);
    const int rc = qrtrEmit(QCOM_QRTR_DATA, kIpaClientPort, node, port,
                            ipaDma.request, uint32_t(native_ipa_dma[4]));
    native_ipa_init[12] = rc;
    IOLog("[sdx70] IPA INIT_DRIVER (0x21) tx attempt=%u txn=%u len=%d -> node=%u port=%u rc=%d\n",
          gIpaInitAttempts + 1u, (unsigned)gIpaInitTxn, (int)native_ipa_dma[4], node, port, rc);
    if (!rc) {
        native_ipa_init[0] = 4;
        gIpaInitSentMs = mft_ms64();
        gIpaInitAttempts++;
    }
}

static void pollIpaInitRetry()
{
    if (!native_ipa_complete[0] || !native_ipa_host[1] || gRemoteNode == QCOM_QRTR_NODE_BROADCAST ||
        native_ipa_dma[4] != int32_t(QCOM_IPA_V55_INIT_REQ_LEN) || observeIpaAp())
        return;
    if (native_ipa_init[0] == 3 && !native_ipa_init[1]) {
        sendIpaInitDriver(gRemoteNode, uint32_t(native_ipa_host[1]), false);
    } else if (native_ipa_init[0] == 4 && gIpaInitAttempts < 5u &&
               (mft_ms64() - gIpaInitSentMs) >= 5000ull) {
        sendIpaInitDriver(gRemoteNode, uint32_t(native_ipa_host[1]), true);
    }
}

static void handleIpaHost(uint32_t src_node, uint32_t src_port, const uint8_t *body, uint32_t len)
{
    if (gRemoteNode == QCOM_QRTR_NODE_BROADCAST &&
        src_node != QCOM_QRTR_NODE_BROADCAST && src_node != kLocalNode)
        gRemoteNode = src_node;

    struct ci_msg m = {};
    const bool parsed = ci_parse(body, len, &m) && len == CI_QMI_HDR + m.tlv_len;
    uint16_t qerr = 0;
    const int qres = parsed ? ci_result(&m, &qerr) : -1;
    static uint32_t ipaHostLogs;
    if (ipaHostLogs < 64u) {
        ipaHostLogs++;
        IOLog("[sdx70] IPA host rx: node=%u(rem=%u) port=%u len=%u ok=%d type=%u id=0x%x txn=%u qres=%d qerr=0x%x\n",
              src_node, gRemoteNode, src_port, len, parsed ? 1 : 0,
              parsed ? (unsigned)m.type : 0xffu, parsed ? (unsigned)m.id : 0u,
              parsed ? (unsigned)m.txn : 0u, qres, (unsigned)qerr);
    }

    if (src_node != gRemoteNode || !src_port) return;
    if (!parsed || m.type != CI_QMI_REQUEST) {
        native_ipa_host[6] = native_ipa_host[6] + 1;
        return;
    }
    native_ipa_host[2] = int32_t(m.id);
    native_ipa_host[3] = int32_t(src_port);
    if (native_ipa_complete[0] && m.id == 0x23u && handleIpaFilters(m, src_node, src_port)) return;
    if (native_ipa_config[0] && m.id == 0x27u && ipaSubscriber == src_port) {
        auto *v = native_ipa_config;
        v[1] = marble_ipa_config(&m, &ipaPeripheral);
        if (!v[1]) {
            v[2] = int32_t(ipaPeripheral.mask);
            uint8_t response[32];
            const size_t n = ci_success_rsp(response, sizeof(response), m.txn, m.id);
            v[3] = n ? qrtrEmit(QCOM_QRTR_DATA, kIpaHostPort, src_node, src_port, response, uint32_t(n)) : -EINVAL;
            if (!v[3]) {
                v[4] = v[4] + 1;
                return;
            }
        }
    }
    if (m.id == CI_DRIVER_INIT_COMPLETE) {
        uint16_t slen = 0;
        const auto *status = ci_find(&m, 1u, &slen);
        native_ipa_complete[1] = (status && slen == 1u) ? int32_t(status[0]) : -1;
        if (!status || slen != 1u) return;
    }
    if (m.id != CI_INDICATION_REGISTER && m.id != CI_DRIVER_INIT_COMPLETE) {
        native_ipa_host[6] = native_ipa_host[6] + 1;
        return;
    }
    uint8_t rsp[32];
    const size_t n = ci_success_rsp(rsp, sizeof(rsp), m.txn, m.id);
    if (!n || qrtrEmit(QCOM_QRTR_DATA, kIpaHostPort, src_node, src_port, rsp, uint32_t(n))) {
        native_ipa_host[7] = native_ipa_host[7] + 1;
        return;
    }
    if (m.id == CI_INDICATION_REGISTER) {
        ipaSubscriber = src_port;
        native_ipa_complete[2] = int32_t(src_port);
        ci_on_indication_register_answered(&gIpaHs);
    } else if (native_ipa_complete[1] == 1) {
        ci_on_driver_init_complete_answered(&gIpaHs);
    }
    /* If modem sent 0x20/0x35 while INIT_DRIVER was queued/raced, drive INIT_DRIVER cleanly. */
    if (native_ipa_host[1] > 0 && native_ipa_dma[4] == int32_t(QCOM_IPA_V55_INIT_REQ_LEN)) {
        if (native_ipa_init[0] == 3 && !native_ipa_init[1])
            sendIpaInitDriver(src_node, uint32_t(native_ipa_host[1]), false);
        else if (native_ipa_init[0] == 4 && gIpaInitAttempts < 5u &&
                 (mft_ms64() - gIpaInitSentMs) >= 2000ull)
            sendIpaInitDriver(src_node, uint32_t(native_ipa_host[1]), true);
    }
    finishIpaHandshake();
    native_ipa_host[4] = int32_t(gIpaHs.indication_requested);
    native_ipa_host[5] = int32_t(gIpaHs.uc_ready);
}

static void ipaInitReply(uint32_t src_node, uint32_t src_port, const uint8_t *body, uint32_t len)
{
    auto *v = native_ipa_init;
    struct ci_msg m = {};
    const bool parsed = ci_parse(body, len, &m) && len == CI_QMI_HDR + m.tlv_len;
    uint16_t qerr = 0;
    const int qres = parsed ? ci_result(&m, &qerr) : -1;
    static uint32_t ipaClientLogs;
    if (ipaClientLogs < 64u) {
        ipaClientLogs++;
        IOLog("[sdx70] IPA client rx: node=%u(rem=%u) port=%u(exp=%d) len=%u st=%d ok=%d type=%u id=0x%x txn=%u(exp<=%u) qres=%d qerr=0x%x\n",
              src_node, gRemoteNode, src_port, (int)native_ipa_host[1], len, (int)v[0],
              parsed ? 1 : 0, parsed ? (unsigned)m.type : 0xffu, parsed ? (unsigned)m.id : 0u,
              parsed ? (unsigned)m.txn : 0u, (unsigned)gIpaInitTxn, qres, (unsigned)qerr);
    }

    if (src_node != gRemoteNode || src_port != uint32_t(native_ipa_host[1]) || !src_port) return;

    auto *q = native_ipa_notify;
    if (gIpaNotifyPendingGen && !q[5] && q[6] == -3 && uint32_t(q[3]) == src_port &&
        !native_ipa_publish[11]) {
        const int rc = marble_ipa_notify_reply_txn(body, len, gIpaNotifyTxn);
        if (rc != -2) {
            const uint32_t ackedGen = gIpaNotifyPendingGen;
            gIpaNotifyPendingGen = 0u;
            q[6] = rc;
            q[7] = !rc;
            q[8] = int32_t(len);
            if (!rc) {
                gIpaNotifyAckedGen = ackedGen;
                IOLog("[sdx70] IPA FILTER_INSTALLED_NOTIF (0x24) acknowledged (gen=%u txn=%u)\n",
                      ackedGen, (unsigned)gIpaNotifyTxn);
                qcom_sdx70_wan_publication(1u);
            } else {
                IOLog("[sdx70] IPA FILTER_INSTALLED_NOTIF (0x24) failed rc=%d (gen=%u txn=%u)\n",
                      rc, ackedGen, (unsigned)gIpaNotifyTxn);
            }
            return;
        }
    }

    if (v[0] != 4) return;
    struct ci_init_driver_rsp dr = {};
    if (!parsed || m.txn < 1u || m.txn > gIpaInitTxn || !ci_init_driver_rsp_parse(&m, &dr))
        return;
    v[13] = int32_t(dr.error);
    v[14] = dr.has_ctrl ? int32_t(dr.ctrl_end_pt) : -1;
    v[15] = dr.has_default ? int32_t(dr.default_end_pt) : -1;
    v[16] = dr.has_pending ? int32_t(dr.pending) : -1;
    v[17] = dr.ok ? 1 : 0;
    v[0] = 5;
    if (dr.ok) {
        ci_on_init_driver_success(&gIpaHs);
        IOLog("[sdx70] IPA INIT_DRIVER (0x21) succeeded (ctrl=%d def=%d)\n",
              (int)v[14], (int)v[15]);
    } else {
        IOLog("[sdx70] IPA INIT_DRIVER (0x21) error=%u\n", dr.error);
    }
    /* Fix handshake deadlock: emit 0x22 INIT_COMPLETE_IND if 0x20 + 0x35 arrived before 0x21 reply. */
    finishIpaHandshake();
}

static void onQrtrServer(void *, uint32_t svc, uint32_t inst, uint32_t node, uint32_t port)
{
    if (gRemoteNode == QCOM_QRTR_NODE_BROADCAST &&
        node != QCOM_QRTR_NODE_BROADCAST && node != kLocalNode)
        gRemoteNode = node;

    /* Populate radioPeers[0..3]: 0=DMS(2), 1=UIM(11), 2=NAS(3), 3=WDS(1) */
    if ((inst & 0xffu) == 1u && node == gRemoteNode && port) {
        for (unsigned i = 0; i < 4u; ++i) {
            RadioPeer &peer = radioPeers[i];
            if (marble_radio_queries[i].service == svc &&
                (!peer.port || (inst >> 8) == 0u) &&
                (peer.node != node || peer.port != port)) {
                if (i == 1u) msReset();
                peer = { node, port, peer.txn, false };
            }
        }
        updateImsDcmReady();
    }

    /* Unified GNSS LOC (0x10) hook on the same modem QRTR worker */
    if (svc == QCOM_SDX70_SVC_LOC && gGnssCb.on_loc_server)
        gGnssCb.on_loc_server(gGnssCb.context, inst, node, port, port != 0u);

    if (svc == CI_IPA_SERVICE) {
        IOLog("[sdx70] IPA QRTR NEW_SERVER svc=0x31 inst=0x%x node=%u(rem=%u) port=%u init_st=%d req_len=%d\n",
              inst, node, gRemoteNode, port, (int)native_ipa_init[0], (int)native_ipa_dma[4]);
    }
    if (ci_is_modem_service(svc, inst) && node == gRemoteNode && port) {
        if (native_ipa_host[1] && uint32_t(native_ipa_host[1]) != port && native_ipa_init[0] >= 4) {
            native_ipa_init[0] = 3;
            native_ipa_init[17] = 0;
            gIpaInitAttempts = 0;
            gIpaInitSentMs = 0;
        }
        native_ipa_host[1] = int32_t(port);
        if (native_ipa_init[0] == 3 && !native_ipa_init[1] &&
            native_ipa_dma[4] == int32_t(QCOM_IPA_V55_INIT_REQ_LEN) && !observeIpaAp()) {
            sendIpaInitDriver(node, port, false);
        }
    }

    ensureBasebandConfigured();
    if (gBasebandConfigured) {
        if (port) coachz_baseband_new_server(svc, inst, node, port);
        else coachz_baseband_del_server(svc, node, port);
    }
    reconcileControl();
}

static void onQrtrDelServer(void *, uint32_t svc, uint32_t inst, uint32_t node, uint32_t port)
{
    for (unsigned i = 0; i < 4u; ++i) {
        if (svc == marble_radio_queries[i].service &&
            radioPeers[i].node == node && radioPeers[i].port == port)
            radioPeers[i] = { 0, 0, radioPeers[i].txn, false };
    }
    if (svc == 11u && !radioPeers[1].port) {
        msReset();
        native_xigua_uim[2] = 0;
        native_xigua_uim[3] = 0;
    }
    if (svc == 1u && !radioPeers[3].port)
        updateImsDcmReady();
    if (svc == CI_IPA_SERVICE && node == gRemoteNode && port == uint32_t(native_ipa_host[1])) {
        native_ipa_notify[7] = 0;
        gIpaNotifyPendingGen = 0u;
        gIpaNotifyAckedGen = 0u;
        native_ipa_host[1] = 0;
        if (native_ipa_init[0] >= 4) {
            native_ipa_init[0] = 3;
            native_ipa_init[17] = 0;
            gIpaInitAttempts = 0;
            gIpaInitSentMs = 0;
        }
    }
    if (svc == QCOM_SDX70_SVC_LOC && gGnssCb.on_loc_server)
        gGnssCb.on_loc_server(gGnssCb.context, inst, node, port, false);
    if (gBasebandConfigured)
        coachz_baseband_del_server(svc, node, port);
}

static void onQrtrData(void *, uint32_t dst_port, uint32_t src_node, uint32_t src_port,
                       const void *body_v, uint32_t len)
{
    const auto *body = static_cast<const uint8_t *>(body_v);
    if (dst_port == kLocatorPort) {
        uint8_t out[512];
        uint32_t out_len = 0, found = 0;
        if (qcom_servreg_serve(body, len, out, sizeof(out), &out_len, &found))
            (void)qrtrEmit(QCOM_QRTR_DATA, kLocatorPort, src_node, src_port, out, out_len);
        return;
    }
    if (dst_port == kRmtfsPort) {
        uint8_t out[128];
        const uint32_t out_len = qcom_rmtfs_serve(&gRmtfs, body, len, out, sizeof(out));
        if (out_len) (void)qrtrEmit(QCOM_QRTR_DATA, kRmtfsPort, src_node, src_port, out, out_len);
        return;
    }
    if (dst_port == kTftpPort || dst_port == kTftpAltPort ||
        (dst_port >= QCOM_TFTP_TRANSFER_PORT_BASE &&
         dst_port < QCOM_TFTP_TRANSFER_PORT_BASE + QCOM_TFTP_TRANSFER_SLOTS)) {
        qcom_tftp_receive(&gTftp, dst_port, src_node, src_port, body, len);
        return;
    }
    if (dst_port == kIpaHostPort) {
        handleIpaHost(src_node, src_port, body, len);
        return;
    }
    if (dst_port == kIpaClientPort) {
        ipaInitReply(src_node, src_port, body, len);
        return;
    }
    if (dst_port == kImsDcmPort) {
        QmQrtrQmiMessage m = {};
        if (marbleQmiView(body, len, m))
            (void)qcomIms::request(src_node, src_port, m);
        return;
    }
    if (dst_port >= qcomIms::firstPort && dst_port <= qcomIms::lastPort) {
        qcomIms::receive(dst_port, src_node, src_port, body, len);
        return;
    }
    if (dst_port == kGnssLocPort) {
        if (gGnssCb.on_loc_data)
            gGnssCb.on_loc_data(gGnssCb.context, src_node, src_port, body, len);
        return;
    }
    if (dst_port == kRadioPort + 4u && onlinePeer.waiting &&
        src_node == onlinePeer.node && src_port == onlinePeer.port) {
        const int rc = marble_online_result(body, len, onlinePeer.txn);
        if (rc != -2) {
            if (onlinePeer.txn >= 1u && onlinePeer.txn <= 4u)
                native_radio_attempts[2u * onlinePeer.txn - 1u] = rc;
            native_radio_online[2] = rc;
            onlinePeer.waiting = false;
            basebandQrtrDelClient(kRadioPort + 4u);
        }
        return;
    }
    if (dst_port >= kRadioPort && dst_port < kRadioPort + 4u) {
        radioResponse(dst_port - kRadioPort, src_node, src_port, body, len);
        return;
    }
    if (dst_port == kSimPort) {
        const auto before = native_xigua_sim_slots[2];
        msReply(src_node, src_port, body, len);
        if (before != native_xigua_sim_slots[2] && !native_xigua_sim_slots[3]) mrPhysical();
        return;
    }
    if (dst_port == kReinsertPort) {
        mrReply(src_node, src_port, body, len);
        return;
    }
    if (gBasebandConfigured)
        (void)coachz_baseband_qrtr(dst_port, src_node, src_port, body, len);
}

static void onQrtrLookup(void *, uint32_t svc, uint32_t, uint32_t node)
{
    if (!svc || svc == QCOM_SERVREG_SERVICE)
        (void)qrtr_send_new_server(&gQrtr, node, QCOM_SERVREG_SERVICE, QCOM_SERVREG_VERSION, QCOM_SERVREG_INSTANCE, kLocatorPort);
    if (!svc || svc == QCOM_RMTFS_SERVICE)
        (void)qrtr_send_new_server(&gQrtr, node, QCOM_RMTFS_SERVICE, QCOM_RMTFS_VERSION, QCOM_RMTFS_INSTANCE, kRmtfsPort);
    if (!svc || svc == QCOM_TFTP_SERVICE) {
        (void)qrtr_send_new_server(&gQrtr, node, QCOM_TFTP_SERVICE, QCOM_TFTP_VERSION, 0u, kTftpPort);
        (void)qrtr_send_new_server(&gQrtr, node, QCOM_TFTP_SERVICE, QCOM_TFTP_VERSION_ALT, 0u, kTftpAltPort);
    }
    if (!svc || svc == CI_IPA_SERVICE) {
        const int rc = qrtr_send_new_server(&gQrtr, node, CI_IPA_SERVICE, CI_IPA_VERSION, CI_HOST_INSTANCE, kIpaHostPort);
        native_ipa_host[rc ? 7 : 0] = native_ipa_host[rc ? 7 : 0] + 1;
    }
    if (native_xigua_dcm[0] && (!svc || svc == QCOM_SDX70_SVC_IMS_DCM)) {
        if (!qrtr_send_new_server(&gQrtr, node, QCOM_SDX70_SVC_IMS_DCM, 1u, 0u, kImsDcmPort)) {
            gImsDcmAnnounced = true;
            updateImsDcmReady();
        }
    }
}

static void sendInitialQrtrHello()
{
    uint8_t body[QRTR_CTRL_LEN] = {};
    body[0] = QCOM_QRTR_HELLO_CMD;
    body[4] = uint8_t(kLocalNode);
    body[8] = uint8_t(QCOM_QRTR_PORT_CTRL);
    body[9] = uint8_t(QCOM_QRTR_PORT_CTRL >> 8);
    body[10] = uint8_t(QCOM_QRTR_PORT_CTRL >> 16);
    body[11] = uint8_t(QCOM_QRTR_PORT_CTRL >> 24);
    (void)qrtr_send(&gQrtr, QCOM_QRTR_NODE_BROADCAST, QCOM_QRTR_PORT_CTRL,
                    QRTR_TYPE_HELLO, body, sizeof(body));
}

static void onGlinkState(void *, QcomGlinkChannel *, int up)
{
    if (!up) {
        __atomic_store_n(&gGlinkUp, 0u, __ATOMIC_RELEASE);
        gImsDcmAnnounced = false;
        native_xigua_dcm[1] = 0;
        native_ipa_notify[7] = 0;
        gIpaNotifyPendingGen = 0u;
        gIpaNotifyAckedGen = 0u;
        native_xigua_uim[2] = 0;
        native_xigua_uim[3] = 0;
        ipaSubscriber = 0;
        ipaFilters.count = 0;
        ipaPeripheral.mask = 0;
        native_ipa_config[10] = 0;
        ci_teardown(&gIpaHs);
        native_ipa_host[1] = 0;
        native_ipa_host[4] = 0;
        if (native_ipa_init[0] >= 4) {
            native_ipa_init[0] = 3;
            native_ipa_init[17] = 0;
        }
        gIpaInitAttempts = 0;
        gIpaInitSentMs = 0;
        for (auto &peer : radioPeers) peer = { 0, 0, peer.txn, false };
        msReset();
        reconcileControl();
        return;
    }
    __atomic_store_n(&gGlinkUp, 1u, __ATOMIC_RELEASE);
    native_sdx70_boot_stats[0] = kBsGlinkUp;
    native_sdx70_boot_stats[11] = 1;
    qrtr_init(&gQrtr, kLocalNode, qrtrLinkSend, onQrtrServer, nullptr);
    qrtr_set_del_server_handler(&gQrtr, onQrtrDelServer);
    qrtr_set_data_handler(&gQrtr, onQrtrData);
    qrtr_set_lookup_handler(&gQrtr, onQrtrLookup);
    sendInitialQrtrHello();
    ensureBasebandConfigured();
    reconcileControl();
    native_sdx70_boot_stats[15] = gBasebandConfigured ? 1 : 0;
    IOLog("[sdx70] GLINK IPCRTR up (bb=%d hello=%d admitted=%d)\n",
          gBasebandConfigured ? 1 : 0, gQrtr.hello_sent, xiguaAdmitted ? 1 : 0);
}

static void onGlinkRx(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t len)
{
    qrtr_receive(&gQrtr, data, len);
}

static void flushTxQueue()
{
    while (gTxQueue && gTxLock) {
        IOLockLock(gTxLock);
        if (!gTxCount) { IOLockUnlock(gTxLock); break; }
        gTxScratch = gTxQueue[gTxHead];
        IOLockUnlock(gTxLock);
        int rc = (gTxScratch.type == QCOM_QRTR_DATA)
            ? qrtr_send_data(&gQrtr, gTxScratch.local, gTxScratch.node, gTxScratch.port, gTxScratch.data, gTxScratch.len)
            : qrtr_send_from(&gQrtr, gTxScratch.local, gTxScratch.node, gTxScratch.port, gTxScratch.type, gTxScratch.data, gTxScratch.len);
        if (rc != 0) break;
        IOLockLock(gTxLock);
        gTxHead = (gTxHead + 1u) % QCOM_SDX70_TX_QUEUE_SLOTS;
        gTxCount--;
        IOLockUnlock(gTxLock);
    }
}

/* Default-enable all verified baseband/IPA/telephony/cellular flags with boot-arg opt-out.
 * Legacy single-SIM LTE-only test gates (native_xigua_lte[0] / native_xigua_pref[0]) remain
 * opt-in only when nas2 is disabled so 4G+5G NR and dual-SIM NAS2 are never blocked. */
static void initRuntimeFlags()
{
    const bool ipaOn = sdx70BoolFlag("sdx70-ipa", true);
    native_ipa_complete[0] = ipaOn ? 1 : 0;
    native_ipa_filter[0]   = ipaOn ? 1 : 0;
    native_ipa_config[0]   = ipaOn ? 1 : 0;
    native_ipa_publish[0]  = ipaOn ? 1 : 0;
    native_ipa_notify[0]   = ipaOn ? 1 : 0;

    native_xigua_wan[0]       = (gCfg.enable_wan && ipaOn && sdx70BoolFlag("sdx70-wan", true)) ? 1u : 0u;
    native_xigua_timers[0]    = sdx70BoolFlag("sdx70-timers", true) ? 1u : 0u;
    native_xigua_abp[0]       = sdx70BoolFlag("sdx70-abp", true) ? 1u : 0u;
    native_xigua_auto[0]      = sdx70BoolFlag("sdx70-auto", true) ? 1 : 0;
    native_xigua_data[0]      = sdx70BoolFlag("sdx70-data", true) ? 1u : 0u;
    native_xigua_dds[0]       = sdx70BoolFlag("sdx70-dds", true) ? 1u : 0u;
    native_xigua_link[0]      = sdx70BoolFlag("sdx70-link", true) ? 1 : 0;
    native_xigua_nas[0]       = sdx70BoolFlag("sdx70-nas", true) ? 1 : 0;
    native_xigua_nas2[0]      = sdx70BoolFlag("sdx70-nas2", true) ? 1 : 0;
    native_xigua_packets[0]   = sdx70BoolFlag("sdx70-packets", true) ? 1 : 0;
    native_xigua_recheck[0]   = sdx70BoolFlag("sdx70-recheck", true) ? 1 : 0;
    native_xigua_sim_slots[0] = sdx70BoolFlag("sdx70-sim-slots", true) ? 1 : 0;
    native_xigua_wds[0]       = sdx70BoolFlag("sdx70-wds", true) ? 1 : 0;
    native_radio_online[0]    = sdx70BoolFlag("sdx70-radio-online", true) ? 1 : 0;

    native_xigua_voice[0]  = sdx70BoolFlag("sdx70-voice", true) ? 1 : 0;
    native_xigua_voice[36] = native_xigua_voice[0];
    native_xigua_voice[37] = -1;
    for (unsigned i = 7u; i < 28u; ++i) native_xigua_voice[i] = -1;

    native_xigua_voice2[0]  = (native_xigua_voice[0] && sdx70BoolFlag("sdx70-voice2", true)) ? 1 : 0;
    native_xigua_voice2[36] = native_xigua_voice2[0];
    native_xigua_voice2[37] = -1;
    for (unsigned i = 7u; i < 28u; ++i) native_xigua_voice2[i] = -1;

    native_xigua_dcm[0]  = (gCfg.enable_ims && sdx70BoolFlag("sdx70-dcm", true)) ? 1 : 0;
    native_xigua_ims[0]  = (native_xigua_dcm[0] && sdx70BoolFlag("sdx70-ims", true)) ? 1 : 0;
    native_xigua_ims2[0] = (gCfg.enable_ims_sim2 && native_xigua_ims[0] && sdx70BoolFlag("sdx70-ims2", true)) ? 1 : 0;

    native_xigua_lte[0]  = (!native_xigua_nas2[0] && sdx70BoolFlag("sdx70-lte-only", false)) ? 1 : 0;
    native_xigua_pref[0] = (!native_xigua_nas2[0] && (native_xigua_lte[0] || sdx70BoolFlag("sdx70-pref-lte", false))) ? 1 : 0;

    if (sdx70BoolFlag("sdx70-service", true)) startMarbleCell();
}

static void mpssWorkerMain(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "sdx70-mpss");

    initRuntimeFlags();

    /* 1. Map SMEM + TCSR mutex + IPCC + AOP QMP + RSC and initialize host services */
    if (!mapWindow(gSmemW, kSmemBase, kSmemSize, kIOMapWriteCombineCache) ||
        !mapWindow(gMutexW, kTcsrMutexBase, 0x1000u) ||
        !mapWindow(gIpccW, kIpccAppsBase, 0x10000u) ||
        !mapWindow(gQmpW, kAossQmpBase, kAossQmpSize) ||
        !mapWindow(gRscW, QCOM_SDX70_RSC_DRV2_BASE, 0x10000u)) {
        native_sdx70_boot_stats[1] = -ENOMEM;
        native_sdx70_boot_stats[0] = -1;
        return;
    }
    native_sdx70_boot_stats[0] = kBsMapped;

    qcom_rmtfs_init(&gRmtfs, &gCfg.rmtfs);
    qcom_tftp_init(&gTftp, &gCfg.tftp, tftpSendBridge, nullptr);
    ci_setup(&gIpaHs);

    const QcomSmem smem = { gSmemW.va, uint32_t(kSmemSize) };
    QcomSmemPartition mpssPart = {};
    if (qcom_smem_partition(&smem, QCOM_SMEM_HOST_APPS, kSmemHostMpss, &mpssPart) != QcomSmemOk) {
        native_sdx70_boot_stats[1] = -ENOENT;
        native_sdx70_boot_stats[0] = -2;
        return;
    }

    /* 2. Allocate IPA SMEM item 497 (0xb000) in mpssPart (HOST_APPS=0, HOST_MPSS=1) before MPSS cold boot */
    if (native_ipa_complete[0])
        (void)prepareIpaSmemItem(&smem, &mpssPart, nullptr, nullptr);

    /* 3. Cold-boot SM8550 IPA v5.5 + MPSS (DSM/RMTFS assign, RPMh/BCM votes, SMP2P/IPCC,
     *    IPA fw + APPS SMMU/GSI/SRAM bring-up BEFORE DTB, QMP, MPSS). */
    const int boot_rc = coldBootMpssAndIpa(&smem, &mpssPart);
    if (boot_rc) {
        native_sdx70_boot_stats[1] = boot_rc;
        if (native_sdx70_boot_stats[0] > 0) native_sdx70_boot_stats[0] = -native_sdx70_boot_stats[0];
        IOLog("[sdx70] MPSS cold boot stopped at stage=%d rc=%d\n",
              (int)native_sdx70_boot_stats[0], boot_rc);
        return;
    }
    native_sdx70_boot_stats[13] = native_ipa_init[0] ? native_ipa_init[0] : gIpaFailDiag;

    /* 5. Ensure GLINK items 478/479 exist, wait for modem RX FIFO 480, and open IPCRTR (17408 B x 10 intents) */
    gIpcrtrIntents = static_cast<uint8_t *>(
        IOMallocData(QCOM_SDX70_IPCRTR_INTENT_SIZE * QCOM_SDX70_IPCRTR_INTENT_COUNT));
    gTxQueue = static_cast<TxEntry *>(IOMallocData(sizeof(TxEntry) * QCOM_SDX70_TX_QUEUE_SLOTS));
    if (!gIpcrtrIntents || !gTxQueue) return;

    (void)allocSmemItem(&smem, &mpssPart, kGlinkDescItem, 32u);
    (void)allocSmemItem(&smem, &mpssPart, kGlinkTxItem, kGlinkFifoBytes);
    uint32_t desc_off = 0, desc_sz = 0, tx_off = 0, tx_sz = 0, rx_off = 0, rx_sz = 0;
    const uint64_t rx_deadline = mft_ms64() + 5000ull;
    while (mft_ms64() < rx_deadline) {
        if (qcom_smem_find(&smem, &mpssPart, kGlinkRxItem, &rx_off, &rx_sz) == QcomSmemOk && rx_sz)
            break;
        IOSleep(10);
    }
    if (qcom_smem_find(&smem, &mpssPart, kGlinkDescItem, &desc_off, &desc_sz) == QcomSmemOk &&
        qcom_smem_find(&smem, &mpssPart, kGlinkTxItem, &tx_off, &tx_sz) == QcomSmemOk && tx_sz) {
        const bool has_rx = (qcom_smem_find(&smem, &mpssPart, kGlinkRxItem, &rx_off, &rx_sz) == QcomSmemOk && rx_sz);
        auto *desc = reinterpret_cast<volatile uint32_t *>(gSmemW.va + desc_off);
        auto *tx_buf = gSmemW.va + tx_off;
        auto *rx_buf = has_rx ? (gSmemW.va + rx_off) : nullptr;
        QcomGlinkFifo txf = { &desc[1], &desc[0], tx_buf, tx_sz };
        QcomGlinkFifo rxf = { &desc[3], &desc[2], rx_buf, has_rx ? rx_sz : 0u };
        sdx70_glink_init(&gGlink, txf, rxf, ipccRingGlink, nullptr);
        static const QcomGlinkClient client = { onGlinkState, onGlinkRx };
        gIpcrtrCh = sdx70_glink_channel(&gGlink, "IPCRTR",
                                       QCOM_SDX70_IPCRTR_INTENT_SIZE,
                                       QCOM_SDX70_IPCRTR_INTENT_COUNT,
                                       gIpcrtrIntents, &client, nullptr, 1);
    }

    /* 6. Main unified worker loop (GLINK + QRTR + IPA WAN + IMS DCM + SIM + Radio + CommCenter) */
    uint64_t lastReportMs = mft_ms64();
    uint64_t lastUimMs = lastReportMs;
    unsigned earlySamples = 0;
    for (;;) {
        pollSmp2p();
        (void)sdx70_glink_poll(&gGlink);
        if (__atomic_load_n(&gGlinkUp, __ATOMIC_ACQUIRE)) {
            if (!gQrtr.hello_sent) sendInitialQrtrHello();
            if (gQrtr.hello_reply_owed) (void)qrtr_flush_hello_reply(&gQrtr);
            if (gQrtr.remote_node_known && gRemoteNode == QCOM_QRTR_NODE_BROADCAST &&
                gQrtr.remote_node != kLocalNode && gQrtr.remote_node != QCOM_QRTR_NODE_BROADCAST) {
                gRemoteNode = gQrtr.remote_node;
            }
            if (gQrtr.hello_sent && gQrtr.hello_received && gQrtr.hellos != gAnnouncedHellos) {
                const uint32_t dst = gQrtr.remote_node_known ? gQrtr.remote_node : QCOM_QRTR_NODE_BROADCAST;
                onQrtrLookup(nullptr, 0u, 0u, dst);
                gAnnouncedHellos = gQrtr.hellos;
            }
            if (gQrtr.hello_sent && gQrtr.hello_received &&
                (!gLookupSent || (gQrtr.servers == 0 && gLookupSent < 3u && mft_ms64() - gLookupAtMs > 2000ull))) {
                (void)qrtr_send_lookup(&gQrtr, 0u, 0u, 0u);
                gLookupSent++;
                gLookupAtMs = mft_ms64();
            }
            native_sdx70_boot_stats[12] = int32_t(gQrtr.servers);
            native_sdx70_boot_stats[13] = native_ipa_init[0] ? native_ipa_init[0] : gIpaFailDiag;
            native_sdx70_boot_stats[15] = gBasebandConfigured ? 1 : 0;
        }
        flushTxQueue();
        pollIpaInitRetry();
        maybePublishWanRules();
        notifyWanRules();
        reconcileControl();
        msPoll();
        if (native_xigua_ims[0] && gTxCount < 24u) qcomIms::poll();
        mwPoll();
        if (gBasebandConfigured && !gTxCount) coachz_baseband_poll();

        const uint64_t nowMs = mft_ms64();
        const uint64_t elapsed = nowMs - lastReportMs;
        if (elapsed >= 10000ull) {
            lastUimMs = nowMs;
            lastReportMs = nowMs;
            radioSeconds += unsigned(elapsed / 1000ull);
            if (native_ipa_ap[0] == 6 && !native_ipa_ap[12]) (void)observeIpaAp();
            if (native_ipa_cmd[0] >= 6 && radioSeconds <= 180u) ipaCommandSnapshot();
            queryRadio(false);
            if (gBasebandConfigured) coachz_baseband_report(radioSeconds);
        } else if (earlySamples < 16u && radioPeers[1].port &&
                   (!native_xigua_uim[2] || msTransition())) {
            if (nowMs - lastUimMs >= 2000ull && elapsed < 8000ull) {
                ++earlySamples;
                lastUimMs = nowMs;
                if (!radioPeers[1].waiting) queryRadio(true);
            }
        }
        if (elapsed < 9000ull) mrPoll();
        IOSleep(2);
    }
}

} // namespace

extern "C" void coachz_modem_data_receiver(void (*receiver)(uint32_t, const uint8_t *, uint32_t, uint32_t))
{
    gDataReceiver = receiver;
}

extern "C" volatile int nuwa_baseband_ipcc_armed = 0;
extern "C" void fuxi_modem_ipcc_id(uint32_t id)
{
    if ((id >> 16) == kIpccClientMpss) {
        wake((id & 0xffffu) == kIpccSigSmp2p ? kEvRx : kEvSend);
    }
}
extern "C" void nuwa_modem_ipcc_irq(uint32_t id)
{
    if (!nuwa_baseband_ipcc_armed) return;
    fuxi_modem_ipcc_id(id);
}

extern "C" void marble_voice_demand(uint64_t demand)
{
    __atomic_store_n(&gVoiceDemand, demand, __ATOMIC_RELEASE);
}

extern "C" void marble_voice_occupied(bool occupied)
{
    __atomic_store_n(&gVoiceOccupied, occupied, __ATOMIC_RELEASE);
}

extern "C" void xigua_commcenter_set_sim_source(unsigned source)
{
    __atomic_store_n(&gSimSource, source, __ATOMIC_RELEASE);
}

extern "C" void qcom_sdx70_set_gnss_callbacks(const struct qcom_sdx70_gnss_callbacks *cb)
{
    if (cb) gGnssCb = *cb;
    else gGnssCb = {};
}

extern "C" int qcom_sdx70_gnss_send_loc(uint32_t dst_node, uint32_t dst_port,
                                        const uint8_t *body, uint32_t length)
{
    if (!body || !length) return EINVAL;
    return qrtrEmit(QCOM_QRTR_DATA, kGnssLocPort, dst_node, dst_port, body, length);
}

extern "C" int qcom_sdx70_start(const struct qcom_sdx70_config *cfg)
{
    int bb = 0;
    const int present = PE_parse_boot_argn("baseband", &bb, sizeof(bb));
    const int decision = nuwa_baseband_start_decision(present, bb, cfg != nullptr,
        cfg && cfg->smmu.lock && cfg->smmu.unlock);
    if (decision == 0) return 0;
    if (decision < 0) return decision == -22 ? EINVAL : EBUSY;
    if (gStarted) return EALREADY;
    gCfg = *cfg;
    if (!gCfg.cbs_chip_id) {
        uint32_t chip = 0;
        const int chip_present = PE_parse_boot_argn("baseband-chip-id", &chip, sizeof(chip));
        nuwa_baseband_install_chip_id(chip_present, chip);
        gCfg.cbs_chip_id = nuwa_baseband_active_chip_id();
    } else {
        nuwa_baseband_install_chip_id(1, gCfg.cbs_chip_id);
    }
    qcom_sdx70_set_voice_callbacks(&cfg->voice);
    qcom_sdx70_set_gnss_callbacks(&cfg->gnss);
    gTxLock = IOLockAlloc();
    if (!gTxLock) return ENOMEM;
    gStarted = true;

    thread_t worker = nullptr;
    if (kernel_thread_start(mpssWorkerMain, nullptr, &worker) != KERN_SUCCESS) {
        nuwa_baseband_ipcc_armed = 0;
        IOLockFree(gTxLock);
        gTxLock = nullptr;
        gStarted = false;
        return EIO;
    }
    thread_deallocate(worker);
    nuwa_baseband_ipcc_armed = 1;
    return 0;
}
