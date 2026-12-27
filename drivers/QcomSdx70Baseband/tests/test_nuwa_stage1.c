/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host checks for nuwa SM8550 X70 stage 1. No MMIO. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>

#include "NuwaBasebandGate.h"
#include "NuwaModemReserved.h"
#include "QcomIpaSmmu.h"
#include "ArmSmmu4K.h"
#include "coachz_bb_sahara.h"
#include "coachz_bb_data.h"

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

struct FakeSmmu {
    uint32_t regs[0x40000 / 4u];
    unsigned writes;
};
static uint32_t fake_rd(void *ctx, uint32_t off)
{
    struct FakeSmmu *s = ctx;
    return off < sizeof s->regs ? s->regs[off / 4u] : 0u;
}
static void fake_wr(void *ctx, uint32_t off, uint32_t val)
{
    struct FakeSmmu *s = ctx;
    if (off < sizeof s->regs) {
        s->regs[off / 4u] = val;
        s->writes++;
    }
}
static bool fake_lock(void *ctx) { (void)ctx; return 1; }
static void fake_unlock(void *ctx) { (void)ctx; }

static void prime(struct FakeSmmu *fs)
{
    memset(fs, 0, sizeof *fs);
    fs->regs[0x00 / 4u] = (1u << 10);
    fs->regs[0x20 / 4u] = (1u << 30) | (1u << 27) | 16u;
    fs->regs[0x24 / 4u] = (3u << 28) | 8u;
    fs->regs[0x28 / 4u] = (1u << 12) | (2u << 4) | 2u;
}

static int walk4k(const uint64_t *tables, uint64_t pool, unsigned input_bits, uint64_t iova, uint64_t *pa)
{
    unsigned levels = (input_bits - 12u + 8u) / 9u;
    unsigned start = 4u - levels;
    size_t table = 0;
    for (unsigned level = start; level < 3u; ++level) {
        unsigned shift = 39u - 9u * level;
        unsigned width = level == start ? input_bits - shift : 9u;
        size_t slot = table * 512u + ((iova >> shift) & ((1u << width) - 1u));
        uint64_t desc = tables[slot];
        if ((desc & 3ull) != 3ull) return -1;
        uint64_t next = desc & 0x0000fffffffff000ull;
        if (next < pool || ((next - pool) % 4096ull)) return -1;
        table = (size_t)((next - pool) / 4096ull);
    }
    uint64_t leaf = tables[table * 512u + ((iova >> 12) & 511u)];
    if ((leaf & 3ull) != 3ull) return -1;
    *pa = (leaf & 0x0000fffffffff000ull) | (iova & 4095ull);
    return 0;
}

static int range_hits(uint64_t base, uint64_t end)
{
    static const struct { uint64_t base, end; } rows[] = { NUWA_GPU_POOL_RESERVED_INIT };
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i)
        if (!(end <= rows[i].base || base >= rows[i].end)) return 1;
    return 0;
}

static void test_gate(void)
{
    CHECK(nuwa_baseband_start_decision(0, 0, 0, 0) == 0);
    CHECK(nuwa_baseband_start_decision(0, 1, 1, 1) == 0);
    CHECK(nuwa_baseband_start_decision(1, 0, 1, 1) == 0);
    CHECK(nuwa_baseband_start_decision(1, 1, 0, 1) == -22);
    CHECK(nuwa_baseband_start_decision(1, 1, 1, 0) == -16);
    CHECK(nuwa_baseband_start_decision(1, 1, 1, 1) == 1);
    CHECK(nuwa_baseband_stage_enabled(0, 1, 1, 1) == 0);
    CHECK(nuwa_baseband_stage_enabled(1, 0, 1, 1) == 0);
    CHECK(nuwa_baseband_stage_enabled(1, 1, 0, 1) == 0);
    CHECK(nuwa_baseband_stage_enabled(1, 1, 1, 0) == 0);
    CHECK(nuwa_baseband_stage_enabled(1, 1, 1, 1) == 1);
    CHECK(nuwa_lite_job_disabled("com.apple.CommCenter", 20, 0) == 1);
    CHECK(nuwa_lite_job_disabled("com.apple.CommCenter", 20, 1) == 0);
    CHECK(nuwa_lite_job_disabled("com.apple.photoanalysisd", 24, 1) == 1);
    CHECK(nuwa_baseband_resolve_chip_id(0, 0x001F30E1u) == QCOM_SDX70_DEFAULT_CHIP_ID);
    CHECK(nuwa_baseband_active_chip_id() == QCOM_SDX70_DEFAULT_CHIP_ID);
    nuwa_baseband_install_chip_id(1, 0x001F30E1u);
    CHECK(nuwa_baseband_active_chip_id() == 0x001F30E1u);
    uint8_t reg[8];
    cbs_read_register(3u, reg, sizeof reg);
    CHECK(cbs_get32(reg + 4) == 0x001F30E1u);
    nuwa_baseband_install_chip_id(0, 0);
    cbs_read_register(3u, reg, sizeof reg);
    CHECK(cbs_get32(reg + 4) == QCOM_SDX70_DEFAULT_CHIP_ID);
    if (!failures) printf("PASS gate, CommCenter lite skip, chip-id override\n");
}

static void test_board_gates(void)
{
    enum { MASTER = 1, DATA = 2, IMS = 4, SIM2 = 8, ALL = MASTER | DATA | IMS | SIM2 };
    /* Vary presence and value independently, including absent args with stale nonzero values. */
    for (unsigned present = 0; present <= ALL; ++present) {
        for (unsigned values = 0; values <= ALL; ++values) {
            const int baseband_present = !!(present & MASTER), baseband = !!(values & MASTER);
            const int data_present = !!(present & DATA), data = !!(values & DATA);
            const int ims_present = !!(present & IMS), ims = !!(values & IMS);
            const int ims2_present = !!(present & SIM2), ims2 = !!(values & SIM2);

            /* Mirror NuwaBasebandProbe.cpp's baseband-data, baseband-ims and baseband-ims-sim2 wiring. */
            struct { bool enable_wan, enable_ims, enable_ims_sim2; } cfg;
            cfg.enable_ims = nuwa_baseband_stage_enabled(baseband_present, baseband, ims_present, ims);
            cfg.enable_ims_sim2 = cfg.enable_ims &&
                nuwa_baseband_stage_enabled(baseband_present, baseband, ims2_present, ims2);
            cfg.enable_wan = nuwa_baseband_stage_enabled(baseband_present, baseband, data_present, data);

            const unsigned active = present & values;
            const bool want_wan = (active & (MASTER | DATA)) == (MASTER | DATA);
            const bool want_ims = (active & (MASTER | IMS)) == (MASTER | IMS);
            const bool want_sim2 = (active & (MASTER | IMS | SIM2)) == (MASTER | IMS | SIM2);
            if (cfg.enable_wan != want_wan || cfg.enable_ims != want_ims || cfg.enable_ims_sim2 != want_sim2) {
                fprintf(stderr, "FAIL board gates present=%#x values=%#x WAN/IMS/SIM2=%d/%d/%d expected %d/%d/%d\n",
                        present, values, cfg.enable_wan, cfg.enable_ims, cfg.enable_ims_sim2,
                        want_wan, want_ims, want_sim2);
                failures++;
            }
        }
    }
    if (!failures) printf("PASS board WAN/IMS/SIM2 defaults and opt-ins (256 combinations)\n");
}

static void test_smmu(void)
{
    struct FakeSmmu *fs = calloc(1, sizeof *fs);
    CHECK(fs != NULL);
    prime(fs);
    struct qcom_apps_smmu_io io = { fs, fake_rd, fake_wr, NULL, NULL, NULL, 0, 1 };
    struct qcom_apps_smmu_domain dom;
    const uint16_t ap = QCOM_IPA_V55_SID_AP;
    const uint16_t uc = QCOM_IPA_V55_SID_UC;
    CHECK(qcom_apps_smmu_pick(&io, &ap, NULL, 1u, &dom) == -EBUSY);
    CHECK(fs->writes == 0u);
    CHECK(qcom_apps_smmu_pick(&io, &uc, NULL, 1u, &dom) < 0);
    CHECK(fs->writes == 0u);

    io.lock = fake_lock;
    io.unlock = fake_unlock;
    io.require_lock = 1;
    CHECK(qcom_apps_smmu_pick(&io, &uc, NULL, 1u, &dom) < 0);
    CHECK(qcom_apps_smmu_pick(&io, &ap, NULL, 1u, &dom) == 0);
    CHECK(dom.bank == 1u);
    CHECK(dom.bank != 7u);
    CHECK(qcom_apps_smmu_bank_denied(7u, 8u, NULL, 0) == 1);
    CHECK(qcom_apps_smmu_bank_denied(1u, 8u, NULL, 0) == 0);

    const unsigned roles[] = { 1u, 2u, 3u, 4u, 5u, 6u };
    io.deny_banks = roles;
    io.deny_count = 6u;
    CHECK(qcom_apps_smmu_pick(&io, &ap, NULL, 1u, &dom) == -ENOSPC);

    const unsigned some[] = { 2u, 3u, 4u, 5u, 6u };
    io.deny_banks = some;
    io.deny_count = 5u;
    CHECK(qcom_apps_smmu_pick(&io, &ap, NULL, 1u, &dom) == 0);
    CHECK(dom.bank == 1u);
    free(fs);
    if (!failures) printf("PASS IPA SID 0x4a0, reject 0x4a2, banks-1 and role denylist\n");
}

static void test_tables(void)
{
    const uint64_t pool = 0x10000000ull;
    const size_t pages = 32u;
    uint64_t *tables = calloc(pages * 512u, sizeof(uint64_t));
    CHECK(tables != NULL);
    const ArmSmmu4KRange ranges[3] = {
        { 0x9b000000ull, 0x9b000000ull, 0x1000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 2 },
        { 0x9b080000ull, 0x9b080000ull, 0x1000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 2 },
        { 0x9c900000ull, 0x9c900000ull, 0x1000u, ArmSmmu4KRead | ArmSmmu4KWrite, 0, 2 },
    };
    ArmSmmu4KConfig cfg = { 32u, 40u, pool, 8u };
    ArmSmmu4KResult res;
    memset(&res, 0, sizeof res);
    CHECK(ArmSmmu4KBuild(&cfg, ranges, 3u, tables, pages, &res) == ArmSmmu4KSuccess);
    CHECK(res.leaf_pages == 3u);
    const uint64_t want[3] = { 0x9b000000ull, 0x9b080000ull, 0x9c900000ull };
    for (unsigned i = 0; i < 3u; ++i) {
        uint64_t pa = 0;
        CHECK(walk4k(tables, pool, 32u, want[i], &pa) == 0);
        CHECK(pa == want[i]);
    }
    free(tables);
    if (!failures) printf("PASS 4 KiB walk MPSS DTB, IPA fw, RMTFS\n");
}

static void test_pool(void)
{
    const struct { uint64_t base, end; } rows[] = { NUWA_GPU_POOL_RESERVED_INIT };
    CHECK(sizeof rows / sizeof rows[0] >= 12u);
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
        CHECK(rows[i].end > rows[i].base);
        for (unsigned j = i + 1; j < sizeof rows / sizeof rows[0]; ++j)
            CHECK(rows[i].end <= rows[j].base || rows[j].end <= rows[i].base);
    }
    CHECK(range_hits(0x9b000000ull, 0x9b000000ull + 0x1000ull));
    CHECK(range_hits(0x9b080000ull, 0x9b090000ull));
    CHECK(range_hits(0x9b090000ull, 0x9b09a000ull));
    CHECK(range_hits(0x81480000ull, 0x81485000ull));
    CHECK(range_hits(0x9c900000ull, 0x9c900000ull + 0x1000ull));
    CHECK(!range_hits(0x9b0a0000ull, 0x9b0a1000ull));
    CHECK(!range_hits(0x81485000ull, 0x81486000ull));
    CHECK(NUWA_MODEM_FDT_RESERVED_BYTES < (64ull << 20));
    CHECK(NUWA_MODEM_FDT_RESERVED_BYTES < (8ull << 30));
    if (!failures) printf("PASS GpuMemoryPool reserved non-overlap\n");
}

static void test_uim(void)
{
    uint8_t sdu[16];
    memset(sdu, 0, sizeof sdu);
    sdu[0] = 0;
    sdu[3] = 0x20;
    sdu[5] = 6;
    sdu[7] = 0x02;
    sdu[8] = 3;
    sdu[10] = 0xe2;
    sdu[11] = 0x2f;
    CHECK(cbd_uim_read_file(sdu, 13u) == 0x2fe2u);
    CHECK(CBD_SVC_UIM == 0x0bu);
    CHECK(cbd_uim_read_slot(sdu, 13u) == -1);
    if (!failures) printf("PASS UIM read-transparent file id\n");
}

int main(void)
{
    test_gate();
    test_board_gates();
    test_smmu();
    test_tables();
    test_pool();
    test_uim();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("PASS nuwa baseband stage1 (%d checks recorded as groups)\n", 6);
    return 0;
}
