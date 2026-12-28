/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#define HOST_ALIGNED_ALLOC(p, a, s) ((*(p) = _aligned_malloc((s), (a))) ? 0 : -1)
#define HOST_ALIGNED_FREE(p) _aligned_free(p)
#else
#define HOST_ALIGNED_ALLOC(p, a, s) posix_memalign((p), (a), (s))
#define HOST_ALIGNED_FREE(p) free(p)
#endif

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/sched_prim.h>

#include "QcomCameraDarwin.h"
#include "../../../package/NuwaMmRails.h"

static NuwaMmRailState gRails{};
static bool gFailRailGet;
extern "C" int nuwa_mm_rail_get(uint32_t client)
{
    assert(client == NUWA_MM_CLIENT_CAMERA);
    if (nuwa_mm_rail_plan_get(&gRails, client) == 1) {
        nuwa_mm_rail_commit_get(&gRails, client, !gFailRailGet);
        return gFailRailGet ? -1 : 0;
    }
    return 0;
}
extern "C" void nuwa_mm_rail_put(uint32_t client)
{
    assert(client == NUWA_MM_CLIENT_CAMERA && (gRails.clients_mask & client));
    if (nuwa_mm_rail_plan_put(&gRails, client) == 1) nuwa_mm_rail_commit_put(&gRails, client, 1);
}

struct IOLock {
    int depth;
};

task_t kernel_task = reinterpret_cast<task_t>(1);

static int gLockAllocs = 0;
static int gLockFrees = 0;
static int gSmmuLockCnt = 0;
static int gSmmuUnlockCnt = 0;
static int gWakeups = 0;
static int gDmaAllocs = 0;
static int gDmaFrees = 0;
static int gDmaAllocAttempts = 0;
static int gFailDmaAllocOn = -1; /* 1-based allocation attempt to fail; -1 = never */
static int gMapFrees = 0;
static uint8_t *gLiveDmaBuf[8];
static int gLiveDmaCount = 0;

static void (*gIrqHandlers[1024])(void *);
static void *gIrqCtx[1024];
static int gIrqAttachedCnt = 0;

struct FakeRegion {
    uint64_t pa;
    size_t   sz;
    uint8_t *buf;
};

static FakeRegion gRegions[32];
static int gRegionCnt = 0;
static QcomCamBoardId gBoard = QCOM_CAM_BOARD_SHENG;
static size_t gLastDmaCapacity = 0;

static uint8_t *findOrAllocRegion(uint64_t pa, size_t sz)
{
    for (int i = 0; i < gRegionCnt; i++) {
        if (gRegions[i].pa == pa && gRegions[i].sz == sz) return gRegions[i].buf;
    }
    assert(gRegionCnt < 32);
    uint8_t *buf = static_cast<uint8_t *>(calloc(1, sz));
    assert(buf != nullptr);
    gRegions[gRegionCnt++] = { pa, sz, buf };
    return buf;
}

static uint32_t *regWord(uint64_t pa, uint32_t off)
{
    for (int i = 0; i < gRegionCnt; i++) {
        if (gRegions[i].pa == pa && off + 4u <= gRegions[i].sz) {
            return reinterpret_cast<uint32_t *>(gRegions[i].buf + off);
        }
    }
    return nullptr;
}

static void putLe16(uint8_t *p, uint16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
static void putLe32(uint8_t *p, uint32_t v) { putLe16(p, static_cast<uint16_t>(v)); putLe16(p + 2, static_cast<uint16_t>(v >> 16)); }

static void initHardwareMocks()
{
    uint8_t *db = findOrAllocRegion(SM8550_CAM_PA_CMD_DB, SM8550_CAM_SZ_CMD_DB);
    putLe32(db + 4u, 0x0C0330DBu);
    const char *const shengNames[] = {
        "xo.lvl", "mxc.lvl", "mmcx.lvl",
        "bobb2", "smpg4", "smpg6", "ldoe1", "ldoe3",
        "ldob4", "ldom2", "ldom4", "ldom5", "ldom1", "ldom3",
        "CN0", "MM0", "MM1",
    };
    const char *const nuwaNames[] = {
        "xo.lvl", "mxc.lvl", "mmcx.lvl",
        "bobb2", "smpg4", "smpg6", "ldoe1", "ldoe3",
        "ldom5", "ldom2", "ldom1", "ldom3", "ldom4",
        "ldoc1", "ldoc2", "ldob14", "ldob16",
        "CN0", "MM0", "MM1",
    };
    const char *const *names = (gBoard == QCOM_CAM_BOARD_NUWA) ? nuwaNames : shengNames;
    const uint32_t n = (gBoard == QCOM_CAM_BOARD_NUWA) ? 20u : 17u;
    putLe16(db + 8u, 1u);
    putLe16(db + 10u, 0u);
    putLe16(db + 12u, 0x400u);
    putLe16(db + 14u, static_cast<uint16_t>(n));
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *ent = db + 144u + 24u * i;
        memcpy(ent, names[i], strlen(names[i]));
        putLe32(ent + 16u, 0x30000u + 0x100u * i);
        if (i < 3u) {
            putLe16(ent + 20u, 6u);
            putLe16(ent + 22u, static_cast<uint16_t>(8u * i));
            uint8_t *d = db + 144u + 0x400u + 8u * i;
            putLe16(d + 0u, 0x40u);
            putLe16(d + 2u, 0x80u);
            putLe16(d + 4u, 256u);
        }
    }

    findOrAllocRegion(SM8550_CAM_PA_APPS_RSC, SM8550_CAM_SZ_APPS_RSC);
    *regWord(SM8550_CAM_PA_APPS_RSC, 0x0000u) = 0x00030000u;
    *regWord(SM8550_CAM_PA_APPS_RSC, 0x0D00u + 672u * 2u + 0x28u) = 1u; /* TCS 2 idle */
    *regWord(SM8550_CAM_PA_APPS_RSC, 0x0D00u + 672u * 2u + 0x40u) = (1u << 16); /* CMD_STATUS_COMPL */

    findOrAllocRegion(SM8550_CAM_PA_GCC, SM8550_CAM_SZ_GCC);
    *regWord(SM8550_CAM_PA_GCC, SM8550_GCC_CAM_AHB_CBCR) = 1u;
    *regWord(SM8550_CAM_PA_GCC, SM8550_GCC_CAM_NRT_AHB_CBCR) = 1u;
    *regWord(SM8550_CAM_PA_GCC, SM8550_GCC_CAM_RT_AHB_CBCR) = 1u;
    *regWord(SM8550_CAM_PA_GCC, SM8550_GCC_CAM_HF_AXI_CBCR) = 1u;
    *regWord(SM8550_CAM_PA_GCC, SM8550_GCC_CAM_SF_AXI_CBCR) = 1u;
    *regWord(SM8550_CAM_PA_GCC, SM8550_GCC_CAM_XO_CBCR) = 1u;

    findOrAllocRegion(SM8550_CAM_PA_TLMM, SM8550_CAM_SZ_TLMM);
    *regWord(SM8550_CAM_PA_TLMM, SHENG_CAM_GPIO_MCLK4 * 0x1000u) = (1u << 11);
    *regWord(SM8550_CAM_PA_TLMM, SHENG_CAM_GPIO_CCI1_1_SDA * 0x1000u) = (1u << 11);
    *regWord(SM8550_CAM_PA_TLMM, SHENG_CAM_GPIO_CCI1_1_SCL * 0x1000u) = (1u << 11);

    findOrAllocRegion(SM8550_CAM_PA_CAMCC, SM8550_CAM_SZ_CAMCC);
    *regWord(SM8550_CAM_PA_CAMCC, CAMCC_TITAN_TOP_GDSCR + 4u) = (1u << 16);
    *regWord(SM8550_CAM_PA_CAMCC, CAMCC_PLL0_BASE + CAMCC_PLL_MODE) = (1u << 31) | 5u;
    *regWord(SM8550_CAM_PA_CAMCC, CAMCC_PLL2_BASE + CAMCC_PLL_MODE) = (1u << 31) | 7u;
    const uint32_t cbcrs[] = {
        CAMCC_CORE_AHB_CBCR, CAMCC_GDSC_CLK_CBCR, CAMCC_SLEEP_CLK_CBCR,
        CAMCC_CPAS_AHB_CBCR, CAMCC_CPAS_FAST_AHB_CBCR,
        CAMCC_CAMNOC_AXI_CBCR, CAMCC_CAMNOC_DCD_XO_CBCR, CAMCC_CAMNOC_XO_CBCR,
        CAMCC_CCI0_CBCR, CAMCC_CCI1_CBCR,
        CAMCC_MCLK1_CBCR, CAMCC_MCLK2_CBCR, CAMCC_MCLK3_CBCR, CAMCC_MCLK4_CBCR,
        CAMCC_CSID_CBCR, CAMCC_CSID_CSIPHY_RX_CBCR,
        CAMCC_IFE_LITE_CBCR, CAMCC_CPAS_IFE_LITE_CBCR,
        CAMCC_IFE_LITE_CSID_CBCR, CAMCC_IFE_LITE_CPHY_RX_CBCR, CAMCC_IFE_LITE_AHB_CBCR,
        CAMCC_CSI2PHYTIMER_CBCR, CAMCC_CSIPHY2_CBCR,
        CAMCC_CSI3PHYTIMER_CBCR, CAMCC_CSIPHY3_CBCR,
        CAMCC_CSI4PHYTIMER_CBCR, CAMCC_CSIPHY4_CBCR,
        CAMCC_CSI5PHYTIMER_CBCR, CAMCC_CSIPHY5_CBCR,
    };
    for (uint32_t off : cbcrs) *regWord(SM8550_CAM_PA_CAMCC, off) = 1u;

    const uint64_t cciPas[2] = { SM8550_CAM_PA_CCI0, SM8550_CAM_PA_CCI1 };
    for (uint64_t pa : cciPas) {
        findOrAllocRegion(pa, SM8550_CAM_SZ_CCI);
        *regWord(pa, CCI2_HW_VERSION) = 0x01020000u;
        *regWord(pa, CCI2_IRQ_STATUS_0) = CCI2_IRQ_RST_DONE_ACK |
            CCI2_IRQ_M0_HALT_ACK | CCI2_IRQ_M1_HALT_ACK |
            CCI2_IRQ_M0_Q0_REPORT | CCI2_IRQ_M1_Q0_REPORT |
            CCI2_IRQ_M0_RD_DONE | CCI2_IRQ_M1_RD_DONE;
    }
    if (gBoard == QCOM_CAM_BOARD_NUWA) {
        /* Pre-seed CCI read FIFO so probes return the nuwa sensor chip IDs. */
        *regWord(SM8550_CAM_PA_CCI0, CCI2_READ_BUF_LEVEL(0u)) = 1u;
        *regWord(SM8550_CAM_PA_CCI0, CCI2_READ_DATA(0u)) = 0x00E13800u; /* Tele S5KJN1 0x38E1 */
        *regWord(SM8550_CAM_PA_CCI0, CCI2_READ_BUF_LEVEL(1u)) = 1u;
        *regWord(SM8550_CAM_PA_CCI0, CCI2_READ_DATA(1u)) = 0x00890900u; /* Wide IMX989 0x0989 */
        *regWord(SM8550_CAM_PA_CCI1, CCI2_READ_BUF_LEVEL(0u)) = 1u;
        *regWord(SM8550_CAM_PA_CCI1, CCI2_READ_DATA(0u)) = 0x00E13800u; /* Ultra S5KJN1 0x38E1 */
        *regWord(SM8550_CAM_PA_CCI1, CCI2_READ_BUF_LEVEL(1u)) = 1u;
        *regWord(SM8550_CAM_PA_CCI1, CCI2_READ_DATA(1u)) = 0x43325600u; /* Front OV32C 0x563243 */
    }
    const uint64_t csidPas[2] = { SM8550_CAM_PA_CSID_LITE0, SM8550_CAM_PA_CSID_LITE1 };
    for (uint64_t pa : csidPas) {
        findOrAllocRegion(pa, SM8550_CAM_SZ_CSID_LITE);
        *regWord(pa, CSID780_HW_VERSION) = 0x07080000u;
        *regWord(pa, CSID780_TOP_IRQ_STATUS) = CSID780_TOP_IRQ_RESET_DONE;
    }
    findOrAllocRegion(SM8550_CAM_PA_APPS_SMMU, SM8550_CAM_SZ_APPS_SMMU);
    /* Realistic live SM8550 APPS_SMMU state (translation enabled, shared bypass bank 69 ready) */
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x000u) = 0x002F0406u;
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x020u) = 0x4C017E69u; /* num_smr=105 */
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x024u) = 0x60000046u; /* 4K pages, num_page=128, num_cb=70 */
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x028u) = 0x00005111u; /* IAS=OAS=UBS=36-bit, VA64=1 */
    for (uint32_t i = 0u; i < 105u; i++) {
        *regWord(SM8550_CAM_PA_APPS_SMMU, 0x0C00u + 4u * i) = 0x00020000u;
    }
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x0800u + 4u * 103u) = 0x80001401u;
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x0C00u + 4u * 103u) = 69u;
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x0800u + 4u * 104u) = 0x80000060u;
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x0C00u + 4u * 104u) = 69u;
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x1000u + 4u * 69u)  = 0x00010000u;
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x1800u + 4u * 69u)  = 1u;
    *regWord(SM8550_CAM_PA_APPS_SMMU, 0x80000u + 69u * 0x1000u) = 0u;
}

class FakeMap : public IOMemoryMap {
public:
    explicit FakeMap(void *p) : p_(p) {}
    uint64_t getVirtualAddress() const override { return reinterpret_cast<uint64_t>(p_); }
    void release() override { gMapFrees++; delete this; }
private:
    void *p_;
};

class FakeDevMem : public IODeviceMemory {
public:
    FakeDevMem(uint64_t pa, size_t sz) : pa_(pa), sz_(sz) {}
    IOMemoryMap *map(IOOptionBits) override {
        return new FakeMap(findOrAllocRegion(pa_, sz_));
    }
    void release() override { delete this; }
private:
    uint64_t pa_;
    size_t   sz_;
};

IODeviceMemory *IODeviceMemory::withRange(uint64_t address, size_t length)
{
    return new FakeDevMem(address, length);
}

class FakeBufDesc : public IOBufferMemoryDescriptor {
public:
    FakeBufDesc(size_t bytes, uint64_t pa) : bytes_(bytes), pa_(pa) {
        int rc = HOST_ALIGNED_ALLOC(&buf_, 16384u, bytes_);
        assert(rc == 0 && buf_ != nullptr);
        memset(buf_, 0, bytes_);
        gDmaAllocs++;
        assert(gLiveDmaCount < 8);
        gLiveDmaBuf[gLiveDmaCount++] = static_cast<uint8_t *>(buf_);
    }
    ~FakeBufDesc() override {
        for (int i = 0; i < gLiveDmaCount; i++) {
            if (gLiveDmaBuf[i] == buf_) {
                gLiveDmaBuf[i] = gLiveDmaBuf[--gLiveDmaCount];
                break;
            }
        }
        HOST_ALIGNED_FREE(buf_);
        gDmaFrees++;
    }
    IOReturn prepare() override { return kIOReturnSuccess; }
    void complete() override {}
    addr64_t getPhysicalSegment(IOByteCount, IOByteCount *length, IOOptionBits) override {
        if (length) *length = bytes_;
        return pa_;
    }
    IOMemoryMap *createMappingInTask(task_t, uint64_t, IOOptionBits) override {
        return new FakeMap(buf_);
    }
    void release() override { delete this; }
private:
    size_t   bytes_;
    uint64_t pa_;
    void    *buf_ = nullptr;
};

IOBufferMemoryDescriptor *IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
    task_t, IOOptionBits, size_t capacity, uint64_t physicalMask)
{
    /* Verify caller requested 40-bit 256B-aligned mask */
    assert(physicalMask == 0x000000FFFFFFFF00ull);
    assert((capacity & 16383u) == 0u);
    gDmaAllocAttempts++;
    if (gFailDmaAllocOn > 0 && gDmaAllocAttempts == gFailDmaAllocOn) return nullptr;
    static uint64_t nextPa = 0x0000000240000000ull; /* > 4 GiB, <= 1 TiB */
    const uint64_t pa = nextPa;
    nextPa += 0x02000000ull;
    gLastDmaCapacity = capacity;
    return new FakeBufDesc(capacity, pa);
}

void IODelay(uint32_t) {}
void IOSleep(uint32_t) {}
void *IOMallocData(size_t sz) { return calloc(1, sz); }
void IOFreeData(void *p, size_t) { free(p); }
IOLock *IOLockAlloc(void) { gLockAllocs++; return new IOLock{0}; }
void IOLockFree(IOLock *lk) { gLockFrees++; delete lk; }
void IOLockLock(IOLock *lk) { lk->depth++; }
void IOLockUnlock(IOLock *lk) { assert(lk->depth > 0); lk->depth--; }
static int gWaitCalls = 0;
void thread_wakeup(event_t) { gWakeups++; }
wait_result_t assert_wait_timeout(event_t, wait_interrupt_t, uint32_t, uint32_t) { gWaitCalls++; return 0; }
kern_return_t thread_wakeup_thread(event_t, thread_t) { return 0; }
wait_result_t thread_block(thread_continue_t) { return 0; }
thread_t current_thread(void) { return reinterpret_cast<thread_t>(1); }

extern "C" bool sm8550_apps_smmu_lock(void) { gSmmuLockCnt++; return true; }
extern "C" void sm8550_apps_smmu_unlock(void) { gSmmuUnlockCnt++; }
extern "C" int armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *ctx,
                                 uint32_t *out_intid, uint64_t *out_flags)
{
    assert(edge && intid >= 32u && intid < 1024u && handler != nullptr);
    gIrqHandlers[intid] = handler;
    gIrqCtx[intid] = ctx;
    if (out_intid) *out_intid = intid;
    if (out_flags) *out_flags = 0u;
    gIrqAttachedCnt++;
    return 0;
}

int main(int argc, char **argv)
{
    gBoard = (argc > 1 && strcmp(argv[1], "nuwa") == 0) ? QCOM_CAM_BOARD_NUWA : QCOM_CAM_BOARD_SHENG;
    assert(qcom_cam_board_select(gBoard) == 0);
    initHardwareMocks();

    if (gBoard == QCOM_CAM_BOARD_NUWA) {
        /* DMA pre-alloc failure on the second slot: ensureSharedDma rolls back
         * the first slot (no leak), probe still succeeds with stage 3, and start
         * retries allocation lazily. */
        gFailDmaAllocOn = 2;
        assert(qcom_camera_probe() == 0);
        assert(!gRails.clients_mask && gRails.active_mask == NUWA_MM_RAIL_DISPLAY_RETAINED);
        assert(native_camera_stats[0] == 3);
        assert(gIrqAttachedCnt == 2);
        assert(gDmaAllocAttempts == 2);
        assert(gDmaAllocs == 1 && gDmaFrees == 1);

        /* Lazy retry in start: slot 0 succeeds (attempt 3), slot 1 fails (attempt 4)
         * -> rollback both and return -2 without touching streaming/sensor state. */
        gFailDmaAllocOn = 4;
        assert(qcom_camera_start(2u) == -2);
        assert(gDmaAllocAttempts == 4);
        assert(gDmaAllocs == 2 && gDmaFrees == 2);
        QcomCameraInfo preInfo{};
        qcom_camera_get_info(&preInfo);
        assert(preInfo.tele_streaming == 0u && preInfo.sensors_awake == 0u);
        gFailDmaAllocOn = -1;

        const uint32_t intid0 = 32u + SM8550_CAM_SPI_CSID_LITE0;
        const uint32_t intid1 = 32u + SM8550_CAM_SPI_CSID_LITE1;
        assert(intid0 == 637u && intid1 == 408u);
        assert(gIrqHandlers[intid0] != nullptr && gIrqHandlers[intid1] != nullptr);
        assert(gRegionCnt == 17);
        assert(gLastDmaCapacity == 11796480u);

        QcomCameraInfo info{};
        qcom_camera_get_info(&info);
        assert(info.board_id == static_cast<uint32_t>(QCOM_CAM_BOARD_NUWA));
        assert(info.active_streams == 4u);
        assert(info.powered_up == 1u && info.sensors_awake == 0u);
        assert(info.cci0_ver == 0x01020000u && info.cci1_ver == 0x01020000u);
        assert(info.rear_probed == 1u && info.rear_chip_id == 0x0989u && info.rear_probe_err == 0u);
        assert(info.front_probed == 1u && info.front_chip_id == 0x563243u && info.front_probe_err == 0u);
        assert(info.tele_probed == 1u && info.tele_chip_id == 0x38E1u && info.tele_probe_err == 0u);
        assert(info.ultra_probed == 1u && info.ultra_chip_id == 0x38E1u && info.ultra_probe_err == 0u);
        assert(native_camera_stats[8] == 1 && native_camera_stats[9] == 0x38E1 &&
               native_camera_stats[16] == 0);
        assert(native_camera_stats[19] == 1 && native_camera_stats[20] == 0x38E1 &&
               native_camera_stats[21] == 0);
        assert(info.stream_port_type[0] == NUWA_PORT_BACK_WIDE);
        assert(info.stream_port_type[1] == NUWA_PORT_FRONT);
        assert(info.stream_port_type[2] == NUWA_PORT_BACK_TELE);
        assert(info.stream_port_type[3] == NUWA_PORT_BACK_ULTRA);
        assert(info.stream_raw_width[0] == IMX989_RAW_WIDTH && info.stream_raw_height[0] == IMX989_RAW_HEIGHT &&
               info.stream_raw_stride[0] == IMX989_RAW_STRIDE && info.stream_raw_bytes[0] == IMX989_RAW_BYTES);
        assert(info.stream_raw_width[1] == OV32C_RAW_WIDTH && info.stream_raw_height[1] == OV32C_RAW_HEIGHT &&
               info.stream_raw_stride[1] == OV32C_RAW_STRIDE && info.stream_raw_bytes[1] == OV32C_RAW_BYTES);
        assert(info.stream_raw_width[2] == S5KJN1_RAW_WIDTH && info.stream_raw_height[2] == S5KJN1_RAW_HEIGHT);
        assert(info.stream_raw_width[3] == S5KJN1_RAW_WIDTH && info.stream_raw_height[3] == S5KJN1_RAW_HEIGHT);
        assert(info.stream_csiphy_id[0] == 2u && info.stream_csiphy_id[1] == 4u &&
               info.stream_csiphy_id[2] == 3u && info.stream_csiphy_id[3] == 5u);
        assert(info.stream_csid_lite[0] == 0u && info.stream_csid_lite[1] == 1u &&
               info.stream_csid_lite[2] == 0u && info.stream_csid_lite[3] == 1u);
        assert(*regWord(SM8550_CAM_PA_APPS_RSC, 0x0D00u) == 0u);

        /* Tele S5KJN1 (idx=2) on CSIPHY3/CSID_LITE0/CCI0 M0 */
        gFailRailGet = true;
        assert(qcom_camera_start(2u) != 0 && !gRails.clients_mask);
        gFailRailGet = false;
        const int preLocks = gSmmuLockCnt;
        assert(preLocks == gSmmuUnlockCnt && preLocks > 0);
        assert(qcom_camera_start(2u) == 0);
        assert(native_camera_stats[0] == 2); /* lazy DMA retry succeeded */
        assert(gSmmuLockCnt == preLocks + 2 && gSmmuUnlockCnt == preLocks + 2);
        assert(gDmaAllocAttempts == 6 && gDmaAllocs == 4 && gDmaFrees == 2);
        assert(*regWord(SM8550_CAM_PA_APPS_SMMU, 0x0800u + 4u * 102u) == 0x80000800u);
        assert(*regWord(SM8550_CAM_PA_APPS_SMMU, 0x0800u + 4u * 101u) == 0x80000820u);
        assert(*regWord(SM8550_CAM_PA_APPS_SMMU, 0x0800u + 4u * 9u) == 0u);
        assert(*regWord(SM8550_CAM_PA_TLMM, NUWA_CAM_GPIO_RST_TELE * 0x1000u + 4u) == 2u);
        assert(*regWord(SM8550_CAM_PA_TLMM, NUWA_CAM_GPIO_AVDD_TELE * 0x1000u + 4u) == 2u);
        assert((*regWord(SM8550_CAM_PA_CAMCC, CAMCC_MCLK3_CBCR) & 1u) == 1u);
        qcom_camera_get_info(&info);
        assert(info.tele_streaming == 1u && info.sensors_awake == 1u && info.smmu_cb == 0u);

        /* Duplicate start on an already-streaming stream is idempotent and must
         * not re-attach or zero live ping-pong DMA buffers / reset frame state. */
        assert(gLiveDmaCount == 2);
        memset(gLiveDmaBuf[0], 0xAB, gLastDmaCapacity);
        memset(gLiveDmaBuf[1], 0xAB, gLastDmaCapacity);
        assert(qcom_camera_start(2u) == 0);
        assert(gLiveDmaBuf[0][0] == 0xAB && gLiveDmaBuf[0][gLastDmaCapacity - 1u] == 0xAB);
        assert(gLiveDmaBuf[1][0] == 0xAB && gLiveDmaBuf[1][gLastDmaCapacity - 1u] == 0xAB);
        qcom_camera_get_info(&info);
        assert(info.tele_streaming == 1u && info.tele_frames == 0u && info.tele_isr_count == 0u);
        /* Starting another stream while tele holds the shared pool still returns -4
         * without touching the live buffers. */
        assert(qcom_camera_start(3u) == -4);
        assert(gRails.clients_mask == NUWA_MM_CLIENT_CAMERA);
        assert(gLiveDmaBuf[0][0] == 0xAB && gLiveDmaBuf[1][0] == 0xAB);
        memset(gLiveDmaBuf[0], 0, gLastDmaCapacity);
        memset(gLiveDmaBuf[1], 0, gLastDmaCapacity);

        uint8_t nv12[64u * 48u * 3u / 2u]{};
        assert(qcom_camera_copy_nv12(2u, nv12, 64u, 48u) == -2);
        *regWord(SM8550_CAM_PA_CSID_LITE0, CSID780_BUF_DONE_IRQ_STATUS) = CSID780_LITE_BUF_DONE_RDI(0u);
        gIrqHandlers[intid0](gIrqCtx[intid0]);
        assert(gWakeups == 1);
        qcom_camera_get_info(&info);
        assert(info.tele_frames == 1u && info.tele_isr_count == 1u);
        assert(info.rear_frames == 0u && info.rear_isr_count == 0u);

        assert(qcom_camera_copy_nv12(2u, nv12, 64u, 48u) == 0);
        assert(nv12[0] == 16u && nv12[64u * 48u] == 128u && nv12[64u * 48u + 1u] == 128u);
        uint8_t *raw = static_cast<uint8_t *>(malloc(gLastDmaCapacity));
        assert(raw != nullptr);
        uint32_t rawW = 0u, rawH = 0u, rawStride = 0u, rawBayer = 99u, rawBytes = 0u;
        assert(qcom_camera_copy_raw(2u, raw, static_cast<uint32_t>(gLastDmaCapacity),
                                    &rawW, &rawH, &rawStride, &rawBayer, &rawBytes) == 0);
        assert(rawW == S5KJN1_RAW_WIDTH && rawH == S5KJN1_RAW_HEIGHT);
        assert(rawStride == S5KJN1_RAW_STRIDE && rawBytes == S5KJN1_RAW_BYTES);
        assert(rawBayer == static_cast<uint32_t>(QCOM_CAM_BAYER_GRBG));
        assert(raw[0] == 0u);
        uint64_t delivered = 0;
        const auto takeRaw = [&]() {
            return qcom_camera_copy_raw_new(2u, raw, static_cast<uint32_t>(gLastDmaCapacity),
                                            &rawW, &rawH, &rawStride, &rawBayer, &rawBytes, &delivered);
        };
        assert(takeRaw() == 0 && delivered == 1u);
        raw[0] = 0xabu;
        assert(takeRaw() == -2 && delivered == 1u && raw[0] == 0xabu);
        free(raw);
        uint8_t yuy2[64u * 48u * 2u]{};
        uint32_t lastSeq = 0u;
        assert(qcom_camera_copy_yuy2(2u, yuy2, 64u, 48u) == 0);
        assert(yuy2[0] == 16u && yuy2[1] == 128u);
        assert(qcom_camera_grab_yuy2(2u, yuy2, 64u, 48u, &lastSeq, 50u) == 1);
        assert(lastSeq == 1u && gWaitCalls == 0);
        assert(qcom_camera_grab_yuy2(2u, yuy2, 64u, 48u, &lastSeq, 50u) == 0);
        assert(lastSeq == 1u && gWaitCalls == 1);
        assert(qcom_camera_set_exposure(2u, 1024u) == 0);
        assert(qcom_camera_set_gain(2u, 0x0080u) == 0);
        qcom_camera_stop(2u);
        assert(!gRails.clients_mask && gRails.active_mask == NUWA_MM_RAIL_DISPLAY_RETAINED);
        qcom_camera_get_info(&info);
        assert(info.tele_streaming == 0u && info.sensors_awake == 0u);
        assert(*regWord(SM8550_CAM_PA_TLMM, NUWA_CAM_GPIO_RST_TELE * 0x1000u + 4u) == 0u);
        assert((*regWord(SM8550_CAM_PA_CAMCC, CAMCC_MCLK3_CBCR) & 1u) == 0u);

        /* Ultra S5KJN1 (idx=3) on CSIPHY5/CSID_LITE1/CCI1 M0 */
        assert(qcom_camera_start(3u) == 0);
        assert(*regWord(SM8550_CAM_PA_TLMM, NUWA_CAM_GPIO_RST_ULTRA * 0x1000u + 4u) == 2u);
        assert(*regWord(SM8550_CAM_PA_TLMM, NUWA_CAM_GPIO_AVDD_ULTRA * 0x1000u + 4u) == 2u);
        assert((*regWord(SM8550_CAM_PA_CAMCC, CAMCC_MCLK1_CBCR) & 1u) == 1u);
        *regWord(SM8550_CAM_PA_CSID_LITE1, CSID780_BUF_DONE_IRQ_STATUS) = CSID780_LITE_BUF_DONE_RDI(0u);
        gIrqHandlers[intid1](gIrqCtx[intid1]);
        assert(gWakeups == 2);
        qcom_camera_get_info(&info);
        assert(info.ultra_frames == 1u && info.ultra_isr_count == 1u);
        qcom_camera_stop(3u);

        /* Wrong IDs abort both cold starts and return the shared DMA pool. */
        *regWord(SM8550_CAM_PA_CCI0, CCI2_READ_DATA(1u)) = 0u;
        *regWord(SM8550_CAM_PA_CCI1, CCI2_READ_DATA(1u)) = 0u;
        assert(qcom_camera_start(0u) == -6);
        assert(!gRails.clients_mask && gRails.on_count == gRails.off_count);
        qcom_camera_get_info(&info);
        assert(info.rear_streaming == 0u && info.sensors_awake == 0u);
        assert(*regWord(SM8550_CAM_PA_TLMM, NUWA_CAM_GPIO_RST_WIDE * 0x1000u + 4u) == 0u);
        assert(*regWord(SM8550_CAM_PA_TLMM, NUWA_CAM_GPIO_AVDD_WIDE1 * 0x1000u + 4u) == 0u);
        assert((*regWord(SM8550_CAM_PA_CAMCC, CAMCC_MCLK2_CBCR) & 1u) == 0u);

        /* Shared DMA pool must be released after the failed start so Tele can restart. */
        assert(qcom_camera_start(2u) == 0);
        qcom_camera_stop(2u);
        assert(!gRails.clients_mask && gRails.active_mask == NUWA_MM_RAIL_DISPLAY_RETAINED);

        assert(qcom_camera_start(1u) == -6);
        qcom_camera_get_info(&info);
        assert(info.front_streaming == 0u && info.sensors_awake == 0u);
        assert(*regWord(SM8550_CAM_PA_TLMM, NUWA_CAM_GPIO_RST_FRONT * 0x1000u + 4u) == 0u);
        assert((*regWord(SM8550_CAM_PA_CAMCC, CAMCC_MCLK4_CBCR) & 1u) == 0u);

        int32_t pr = 99, sr = 99;
        uint32_t pe = 0u, se = 0u;
        assert(qcom_camera_phase2_open(0u, &pr, &sr, &pe, &se) == -6);
        assert(pr == 0 && sr == -6 && pe == 0xDEAD1000U && se == pe);
        *regWord(SM8550_CAM_PA_CCI0, CCI2_READ_DATA(1u)) = 0x00890900u;
        *regWord(SM8550_CAM_PA_CCI1, CCI2_READ_DATA(1u)) = 0x43325600u;
        for (uint32_t lens = 0; lens < 2u; ++lens) {
            assert(qcom_camera_phase2_open(lens, &pr, &sr, &pe, &se) == 0);
            assert(!pr && !sr && !pe && !se);
            uint8_t scratch[64]{};
            uint32_t dummy = 0u;
            assert(qcom_camera_copy_raw(lens, scratch, sizeof scratch, &dummy, &dummy, &dummy, &dummy, &dummy) == -2);
            qcom_camera_stop(lens);
            assert(!gRails.clients_mask);
        }
        assert(qcom_camera_phase2_open(2u, &pr, &sr, &pe, &se) == 0);
        assert(sr == 0);
        qcom_camera_stop(2u);
        assert(!gRails.clients_mask && gRails.active_mask == NUWA_MM_RAIL_DISPLAY_RETAINED);

        qcom_camera_idle();
        qcom_camera_shutdown();
        assert(!gRails.clients_mask && gRails.on_count == gRails.off_count);
        assert(native_camera_stats[0] == 0);
        assert(gLockAllocs == gLockFrees);
        assert(gDmaAllocs == 4 && gDmaFrees == 4);
        assert(gLiveDmaCount == 0);
        for (int i = 0; i < gRegionCnt; i++) free(gRegions[i].buf);
        printf("PASS cam_darwin_host (nuwa)\n");
        return 0;
    }

    assert(qcom_camera_probe() == 0);
    assert(native_camera_stats[0] == 2);
    assert(gIrqAttachedCnt == 2);
    const uint32_t intid0 = 32u + SM8550_CAM_SPI_CSID_LITE0;
    const uint32_t intid1 = 32u + SM8550_CAM_SPI_CSID_LITE1;
    assert(intid0 == 637u && intid1 == 408u);
    assert(gIrqHandlers[intid0] != nullptr);
    assert(gIrqHandlers[intid1] != nullptr);

    QcomCameraInfo info{};
    qcom_camera_get_info(&info);
    assert(info.powered_up == 1u && info.sensors_awake == 0u);
    assert(info.cci0_ver == 0x01020000u && info.cci1_ver == 0x01020000u);

    /* Start rear camera (idx=0) */
    const int preStartLocks = gSmmuLockCnt;
    assert(preStartLocks == gSmmuUnlockCnt && preStartLocks > 0);
    assert(*regWord(SM8550_CAM_PA_APPS_RSC, 0x0D00u) == 0u); /* RSC_DRV_IRQ_ENABLE untouched */
    assert(qcom_camera_start(0u) == 0);
    assert(gSmmuLockCnt == preStartLocks + 2 && gSmmuUnlockCnt == preStartLocks + 2);
    assert(*regWord(SM8550_CAM_PA_APPS_SMMU, 0x0800u + 4u * 102u) == 0x80000800u);
    assert(*regWord(SM8550_CAM_PA_APPS_SMMU, 0x0800u + 4u * 101u) == 0x80000820u);
    assert(*regWord(SM8550_CAM_PA_APPS_SMMU, 0x0800u + 4u * 9u) == 0u);
    qcom_camera_get_info(&info);
    assert(info.rear_streaming == 1u && info.sensors_awake == 1u && info.smmu_cb == 0u);

    /* Copy before frame arrives fails with -2 */
    uint8_t nv12[64u * 48u * 3u / 2u]{};
    assert(qcom_camera_copy_nv12(0u, nv12, 64u, 48u) == -2);

    /* Fire hardware CSID_LITE0 frame-done IRQ */
    *regWord(SM8550_CAM_PA_CSID_LITE0, CSID780_BUF_DONE_IRQ_STATUS) = CSID780_LITE_BUF_DONE_RDI(0u);
    gIrqHandlers[intid0](gIrqCtx[intid0]);
    assert(gWakeups == 1);
    qcom_camera_get_info(&info);
    assert(info.rear_frames == 1u && info.rear_isr_count == 1u);

    /* Copy NV12 succeeds (all-zero buffer -> black level -> Y=16, U=128, V=128) */
    assert(qcom_camera_copy_nv12(0u, nv12, 64u, 48u) == 0);
    assert(nv12[0] == 16u && nv12[64u * 48u] == 128u && nv12[64u * 48u + 1u] == 128u);

    /* Direct YUY2 copy & grab_yuy2 sequence tracking */
    uint8_t yuy2[64u * 48u * 2u]{};
    uint32_t lastSeq = 0u;
    assert(qcom_camera_copy_yuy2(0u, yuy2, 64u, 48u) == 0);
    assert(yuy2[0] == 16u && yuy2[1] == 128u && yuy2[2] == 16u && yuy2[3] == 128u);
    assert(qcom_camera_grab_yuy2(0u, yuy2, 64u, 48u, &lastSeq, 50u) == 1);
    assert(lastSeq == 1u && gWaitCalls == 0);
    assert(qcom_camera_grab_yuy2(0u, yuy2, 64u, 48u, &lastSeq, 50u) == 0);
    assert(lastSeq == 1u && gWaitCalls == 1);

    /* Exposure / gain / stop / switch to front */
    assert(qcom_camera_set_exposure(0u, 1024u) == 0);
    assert(qcom_camera_set_gain(0u, 0x0080u) == 0);
    qcom_camera_stop(0u);

    assert(qcom_camera_start(1u) == 0);
    *regWord(SM8550_CAM_PA_CSID_LITE1, CSID780_BUF_DONE_IRQ_STATUS) = CSID780_LITE_BUF_DONE_RDI(0u);
    gIrqHandlers[intid1](gIrqCtx[intid1]);
    assert(gWakeups == 2);
    qcom_camera_get_info(&info);
    assert(info.front_frames == 1u && info.front_isr_count == 1u);

    qcom_camera_idle();
    qcom_camera_shutdown();
    assert(native_camera_stats[0] == 0);
    assert(gLockAllocs == gLockFrees);
    assert(gDmaAllocs == 2 && gDmaFrees == 2);

    for (int i = 0; i < gRegionCnt; i++) free(gRegions[i].buf);
    printf("PASS cam_darwin_host\n");
    return 0;
}
