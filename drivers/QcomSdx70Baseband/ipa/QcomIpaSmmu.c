/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "QcomIpaSmmu.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

#define S2CR_FAULT (2u << 16)
#define SMR_VALID  (1u << 31)

static uint32_t smmu_rd(const struct qcom_apps_smmu_io *io, uint32_t o)
{
    return io->read(io->context, o);
}

static void smmu_wr(const struct qcom_apps_smmu_io *io, uint32_t o, uint32_t v)
{
    io->write(io->context, o, v);
}

static bool smr_overlaps(uint16_t id_a, uint16_t mask_a, uint16_t id_b, uint16_t mask_b)
{
    return !((id_a ^ id_b) & 0x7fffu & ~(uint32_t)(mask_a | mask_b));
}

int qcom_apps_smmu_bank_denied(unsigned bank, unsigned banks,
                               const unsigned *deny, unsigned deny_count)
{
    if (banks < 2u || bank == 0u || bank >= banks || bank + 1u == banks)
        return 1;
    if (!deny || !deny_count)
        return 0;
    for (unsigned i = 0; i < deny_count; ++i) {
        const unsigned d = deny[i];
        if (d == QCOM_APPS_SMMU_DENY_LAST_BANK || d == banks - 1u || d == bank)
            return 1;
    }
    return 0;
}

unsigned qcom_apps_smmu_oas_bits(uint32_t id2)
{
    static const unsigned oas_table[8] = { 32u, 36u, 40u, 42u, 44u, 48u, 48u, 48u };
    return oas_table[(id2 >> 4) & 7u];
}

int qcom_apps_smmu_pick(const struct qcom_apps_smmu_io *io,
                        const uint16_t *sids, const uint16_t *masks, unsigned count,
                        struct qcom_apps_smmu_domain *d)
{
    if (!io || !io->read || !io->write || !sids || !d || !count || count > QCOM_APPS_SMMU_MAX_STREAMS)
        return -EINVAL;
    /* Missing real lock: do not read or write the SMMU. */
    if (io->require_lock && (!io->lock || !io->unlock))
        return -EBUSY;
    for (unsigned i = 0; i < count; ++i) {
        const uint16_t mi = masks ? masks[i] : 0;
        if (sids[i] > 0x7fffu || mi > 0x7fffu)
            return -EINVAL;
        /* Never route IPA uC stream (0x4a2) into an AP context bank. */
        if (smr_overlaps(sids[i], mi, QCOM_IPA_V55_SID_UC, 0))
            return -EINVAL;
        for (unsigned j = 0; j < i; ++j) {
            const uint16_t mj = masks ? masks[j] : 0;
            if (smr_overlaps(sids[i], mi, sids[j], mj))
                return -EINVAL;
        }
    }
    if (io->lock && !io->lock(io->context))
        return -EBUSY;

    int rc = 0;
    *d = (struct qcom_apps_smmu_domain){ 0 };
    const uint32_t id0 = smmu_rd(io, 0x20), id1 = smmu_rd(io, 0x24), id2 = smmu_rd(io, 0x28);
    d->id0 = id0; d->id1 = id1; d->id2 = id2;
    const unsigned slots = id0 & 255u, banks = id1 & 255u, pages = 1u << (((id1 >> 28) & 7u) + 1u);
    if (!(id0 & (1u << 30)) || !(id0 & (1u << 27)) || (id0 & (1u << 8)) || !(id2 & (1u << 12)) ||
        !slots || slots > 128u || banks < 2u || banks > 128u || (id1 >> 31) ||
        (pages + banks) * 4096u > QCOM_APPS_SMMU_SIZE) {
        rc = -ENOTSUP;
        goto out;
    }
    const uint32_t scr0 = smmu_rd(io, 0);
    if ((scr0 & 1u) || !(scr0 & (1u << 10))) {
        rc = -ENOTSUP;
        goto out;
    }

    bool used[128] = { false };
    unsigned found = 0;
    for (unsigned i = 0; i < slots; ++i) {
        const uint32_t smr = smmu_rd(io, 0x800u + i * 4u), s2cr = smmu_rd(io, 0xc00u + i * 4u);
        if (!(smr & SMR_VALID)) {
            d->free_slots++;
            if (found < count) d->slots[found++] = i;
            continue;
        }
        if (((s2cr >> 16) & 3u) == 0u && (s2cr & 255u) < banks)
            used[s2cr & 255u] = true;
        const uint16_t sid = (uint16_t)(smr & 0x7fffu);
        const uint16_t mask = (uint16_t)((smr >> 16) & 0x7fffu);
        for (unsigned k = 0; k < count; ++k) {
            const uint16_t mk = masks ? masks[k] : 0;
            if (smr_overlaps(sid, mask, sids[k], mk)) {
                rc = -EBUSY;
                goto out;
            }
        }
    }
    if (found < count) { d->exhausted = 1; rc = -ENOSPC; goto out; }

    unsigned bank = banks;
    for (unsigned i = 1; i < banks; ++i) {
        if (used[i]) continue;
        if (qcom_apps_smmu_bank_denied(i, banks, io->deny_banks, io->deny_count))
            continue;
        d->unused_banks++;
        const unsigned cb = (pages + i) * 4096u;
        if (smmu_rd(io, 0x1000u + i * 4u) || smmu_rd(io, 0x1800u + i * 4u) ||
            (smmu_rd(io, cb) & 1u) || (smmu_rd(io, cb + 0x58u) & 0xc00001feu))
            continue;
        bank = i;
        break;
    }
    if (bank == banks) { d->exhausted = 2; rc = -ENOSPC; goto out; }

    unsigned asid = 0;
    for (unsigned candidate = 1; candidate < 256u && !asid; ++candidate) {
        bool taken = false;
        for (unsigned i = 0; i < banks && !taken; ++i) {
            const unsigned cb = (pages + i) * 4096u;
            if (!used[i] && !(smmu_rd(io, cb) & 1u)) continue;
            taken = (smmu_rd(io, cb + 0x24u) >> 16) == candidate ||
                    (smmu_rd(io, cb + 0x2cu) >> 16) == candidate;
        }
        if (!taken) asid = candidate;
    }
    if (!asid) { d->exhausted = 3; rc = -ENOSPC; goto out; }

    d->bank = bank; d->asid = asid; d->pages = pages; d->count = count;
    for (unsigned k = 0; k < count; ++k) {
        d->sids[k] = sids[k];
        d->masks[k] = masks ? masks[k] : 0;
    }
out:
    if (io->unlock) io->unlock(io->context);
    return rc;
}

int qcom_apps_smmu_find_sid(const struct qcom_apps_smmu_io *io,
                            uint16_t target_sid,
                            struct qcom_apps_smmu_sid_info *out)
{
    if (!io || !io->read || !out || target_sid > 0x7fffu)
        return -EINVAL;
    out->slot = -1;
    out->smr = 0u;
    out->s2cr = 0u;
    out->matches = 0u;
    if (io->require_lock && (!io->lock || !io->unlock))
        return -EBUSY;
    if (io->lock && !io->lock(io->context))
        return -EBUSY;
    const uint32_t id0 = smmu_rd(io, 0x20u);
    const unsigned slots = id0 & 255u;
    if (slots && slots <= 128u) {
        for (unsigned i = 0; i < slots; ++i) {
            const uint32_t smr = smmu_rd(io, 0x800u + i * 4u);
            if (!(smr & SMR_VALID)) continue;
            const uint16_t sid = (uint16_t)(smr & 0x7fffu);
            const uint16_t mask = (uint16_t)((smr >> 16) & 0x7fffu);
            if (smr_overlaps(sid, mask, target_sid, 0u)) {
                if (!out->matches) {
                    out->slot = (int32_t)i;
                    out->smr = smr;
                    out->s2cr = smmu_rd(io, 0xc00u + i * 4u);
                }
                out->matches++;
            }
        }
    }
    if (io->unlock) io->unlock(io->context);
    return 0;
}

static void unroute_unlocked(const struct qcom_apps_smmu_io *io, struct qcom_apps_smmu_domain *d)
{
    for (unsigned k = 0; k < d->count; ++k) {
        smmu_wr(io, 0xc00u + d->slots[k] * 4u, S2CR_FAULT);
        smmu_wr(io, 0x800u + d->slots[k] * 4u, 0u);
    }
    d->routed = false;
}

int qcom_apps_smmu_route(const struct qcom_apps_smmu_io *io, struct qcom_apps_smmu_domain *d)
{
    if (!io || !io->read || !io->write || !d || !d->count || d->routed)
        return -EINVAL;
    if (io->lock && !io->lock(io->context))
        return -EBUSY;
    int rc = 0;
    for (unsigned k = 0; k < d->count; ++k) {
        const unsigned slot = d->slots[k];
        const uint32_t smr = SMR_VALID | ((uint32_t)d->masks[k] << 16) | d->sids[k];
        smmu_wr(io, 0xc00u + slot * 4u, d->bank);
        if (smmu_rd(io, 0xc00u + slot * 4u) != d->bank) {
            d->count = k + 1u;
            unroute_unlocked(io, d);
            rc = -EIO;
            goto out;
        }
        smmu_wr(io, 0x800u + slot * 4u, smr);
        if (smmu_rd(io, 0x800u + slot * 4u) != smr) {
            d->count = k + 1u;
            unroute_unlocked(io, d);
            rc = -EIO;
            goto out;
        }
    }
    d->routed = true;
out:
    if (io->unlock) io->unlock(io->context);
    return rc;
}

void qcom_apps_smmu_unroute(const struct qcom_apps_smmu_io *io, struct qcom_apps_smmu_domain *d)
{
    if (!io || !io->write || !d) return;
    if (io->lock && !io->lock(io->context)) return;
    unroute_unlocked(io, d);
    if (io->unlock) io->unlock(io->context);
}

int qcom_ipa_v55_ap_ranges(ArmSmmu4KRange *out, uint16_t sid, unsigned output_bits,
                           uint64_t arena_pa, uint32_t bytes,
                           uint32_t smem_offset, uint32_t smem_size)
{
    if (!out || sid != QCOM_IPA_V55_SID_AP)
        return -1;
    if (output_bits != 36u && output_bits != 40u && output_bits != 48u)
        return -1;
    const uint64_t pa_limit = UINT64_C(1) << output_bits;
    if (!arena_pa || !bytes || ((arena_pa | bytes) & 4095u) ||
        bytes > 0x20000000u || arena_pa > pa_limit - bytes)
        return -1;
    if (!smem_offset || (smem_offset & 7u) || smem_size != QCOM_IPA_V55_SMEM_SIZE ||
        smem_offset > QCOM_IPA_V55_SMEM_WINDOW - smem_size)
        return -1;
    /* Guard against overlap with SM8550 SMEM (0x81d00000..0x81f00000) or IPA IMEM (0x146a8000..0x146aa000). */
    if ((arena_pa < QCOM_IPA_V55_SMEM_BASE + QCOM_IPA_V55_SMEM_WINDOW &&
         arena_pa + bytes > QCOM_IPA_V55_SMEM_BASE) ||
        (arena_pa < QCOM_IPA_V55_IMEM_ADDR + QCOM_IPA_V55_IMEM_SIZE &&
         arena_pa + bytes > QCOM_IPA_V55_IMEM_ADDR))
        return -1;

    const unsigned rw = ArmSmmu4KRead | ArmSmmu4KWrite;
    const uint32_t smem_base = QCOM_IPA_V55_SMEM_BASE + (smem_offset & ~4095u);
    const uint32_t smem_span = ((smem_offset & 4095u) + smem_size + 4095u) & ~4095u;
    const ArmSmmu4KRange ranges[3] = {
        { QCOM_IPA_V55_IMEM_ADDR, QCOM_IPA_V55_IMEM_ADDR, QCOM_IPA_V55_IMEM_SIZE, rw, 0, 2 },
        { 0x20000000u, arena_pa, bytes, rw, 1, 3 },
        { smem_base, smem_base, smem_span, rw, 0, 2 },
    };
    for (unsigned i = 0; i < 3u; ++i)
        out[i] = ranges[i];
    return 0;
}
