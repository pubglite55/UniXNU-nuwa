/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "QcomRmtfs.h"
#include <string.h>

static const uint8_t *rmtfs_tlv(const uint8_t *m, uint32_t len, uint8_t type, uint32_t *out_len)
{
    if (!m || len < 7u) return NULL;
    for (uint32_t at = 7u; at + 3u <= len;) {
        const uint32_t n = (uint32_t)m[at + 1] | ((uint32_t)m[at + 2] << 8);
        if (n > len - at - 3u) return NULL;
        if (m[at] == type) {
            if (out_len) *out_len = n;
            return m + at + 3u;
        }
        at += 3u + n;
    }
    return NULL;
}

static uint32_t rmtfs_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void rmtfs_put_tlv(uint8_t *out, uint32_t cap, uint32_t *at, uint8_t type, const void *val, uint32_t n)
{
    if (*at + 3u + n > cap) return;
    out[(*at)++] = type;
    out[(*at)++] = (uint8_t)n;
    out[(*at)++] = (uint8_t)(n >> 8);
    if (n) memcpy(out + *at, val, n);
    *at += n;
}

static void rmtfs_put_u32(uint8_t *out, uint32_t cap, uint32_t *at, uint8_t type, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    rmtfs_put_tlv(out, cap, at, type, b, 4u);
}

static void rmtfs_put_u64(uint8_t *out, uint32_t cap, uint32_t *at, uint8_t type, uint64_t v)
{
    uint8_t b[8];
    for (unsigned i = 0; i < 8u; ++i) b[i] = (uint8_t)(v >> (i * 8u));
    rmtfs_put_tlv(out, cap, at, type, b, 8u);
}

void qcom_rmtfs_init(struct qcom_rmtfs_state *st, const struct qcom_sdx70_rmtfs_ops *ops)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (ops) st->ops = *ops;
}

uint32_t qcom_rmtfs_serve(struct qcom_rmtfs_state *st,
                          const uint8_t *req, uint32_t req_len,
                          uint8_t *resp, uint32_t resp_cap)
{
    if (!st || !req || !resp || req_len < 7u || resp_cap < 32u || req[0] != 0x00u)
        return 0;

    const uint16_t msg = (uint16_t)((uint32_t)req[3] | ((uint32_t)req[4] << 8));
    memcpy(resp, req, 7u);
    resp[0] = 0x02u;
    uint32_t at = 7u;

    uint16_t qmi_res = 0u, qmi_err = 0u;
    uint8_t extra[32];
    uint32_t extra_len = 0u;

    if (msg == QCOM_RMTFS_OPEN) {
        uint32_t plen = 0;
        const uint8_t *pval = rmtfs_tlv(req, req_len, 0x01u, &plen);
        char path[128];
        if (!pval || !plen || plen >= sizeof(path) || !st->ops.open_file) {
            qmi_res = 1u; qmi_err = 2u; st->errors++;
        } else {
            memcpy(path, pval, plen);
            path[plen] = '\0';
            uint32_t fid = 0, sectors = 0;
            if (st->ops.open_file(st->ops.context, path, &fid, &sectors) != 0) {
                qmi_res = 1u; qmi_err = 1u; st->errors++;
            } else {
                int slot = -1;
                for (int i = 0; i < (int)QCOM_RMTFS_MAX_FILES; ++i) {
                    if (st->open_used[i] && st->open_ids[i] == fid) { slot = i; break; }
                    if (!st->open_used[i] && slot < 0) slot = i;
                }
                if (slot < 0) {
                    qmi_res = 1u; qmi_err = 1u; st->errors++;
                } else {
                    st->open_used[slot] = 1u;
                    st->open_ids[slot] = fid;
                    st->open_sectors[slot] = sectors;
                    st->opens++;
                    rmtfs_put_u32(extra, sizeof(extra), &extra_len, 0x10u, (uint32_t)(slot + 1));
                }
            }
        }
    } else if (msg == QCOM_RMTFS_CLOSE) {
        uint32_t flen = 0;
        const uint8_t *fval = rmtfs_tlv(req, req_len, 0x01u, &flen);
        if (!fval || flen != 4u) {
            qmi_res = 1u; qmi_err = 2u; st->errors++;
        } else {
            const uint32_t handle = rmtfs_le32(fval);
            if (handle >= 1u && handle <= QCOM_RMTFS_MAX_FILES && st->open_used[handle - 1u]) {
                if (st->ops.close_file)
                    st->ops.close_file(st->ops.context, st->open_ids[handle - 1u]);
                st->open_used[handle - 1u] = 0u;
                st->closes++;
            }
        }
    } else if (msg == QCOM_RMTFS_ALLOC_BUFF) {
        uint32_t slen = 0;
        const uint8_t *sval = rmtfs_tlv(req, req_len, 0x01u, &slen);
        const uint32_t req_size = (sval && slen == 4u) ? rmtfs_le32(sval) : 0u;
        if (!st->ops.shared_phys || !st->ops.shared_size || req_size > st->ops.shared_size) {
            qmi_res = 1u; qmi_err = 1u; st->errors++;
        } else {
            st->allocs++;
            rmtfs_put_u64(extra, sizeof(extra), &extra_len, 0x10u, st->ops.shared_phys);
        }
    } else if (msg == QCOM_RMTFS_RW_IOVEC) {
        uint32_t flen = 0, dlen = 0, ilen = 0;
        const uint8_t *fval = rmtfs_tlv(req, req_len, 0x01u, &flen);
        const uint8_t *dval = rmtfs_tlv(req, req_len, 0x02u, &dlen);
        const uint8_t *ival = rmtfs_tlv(req, req_len, 0x03u, &ilen);
        if (!fval || flen != 4u || !dval || dlen != 1u || !ival || ilen < 1u) {
            qmi_res = 1u; qmi_err = 2u; st->errors++;
        } else {
            const uint32_t handle = rmtfs_le32(fval);
            const uint8_t is_write = dval[0];
            const uint8_t count = ival[0];
            if (handle < 1u || handle > QCOM_RMTFS_MAX_FILES || !st->open_used[handle - 1u] ||
                ilen != 1u + (uint32_t)count * 12u) {
                qmi_res = 1u; qmi_err = 2u; st->errors++;
            } else {
                const uint32_t fid = st->open_ids[handle - 1u];
                for (uint8_t i = 0; i < count; ++i) {
                    const uint8_t *ent = ival + 1u + (uint32_t)i * 12u;
                    const uint32_t sector = rmtfs_le32(ent);
                    const uint32_t addr = rmtfs_le32(ent + 4u);
                    const uint32_t num = rmtfs_le32(ent + 8u);
                    const uint64_t bytes = (uint64_t)num * QCOM_RMTFS_SECTOR_SIZE;
                    uint64_t phys = addr;
                    /* Offsets relative to shared_phys or absolute physical addresses within shared window */
                    if (phys < st->ops.shared_size) phys += st->ops.shared_phys;
                    if (phys < st->ops.shared_phys ||
                        phys - st->ops.shared_phys > st->ops.shared_size ||
                        bytes > st->ops.shared_size - (phys - st->ops.shared_phys)) {
                        qmi_res = 1u; qmi_err = 1u; st->errors++;
                        break;
                    }
                    uint8_t *virt = st->ops.shared_virt
                        ? (uint8_t *)st->ops.shared_virt + (phys - st->ops.shared_phys)
                        : NULL;
                    int rc = 0;
                    if (is_write) {
                        rc = st->ops.write_sectors
                            ? st->ops.write_sectors(st->ops.context, fid, sector, num, phys, virt)
                            : 0; /* read-only flash protection default */
                        if (!rc) st->writes++;
                    } else {
                        rc = st->ops.read_sectors
                            ? st->ops.read_sectors(st->ops.context, fid, sector, num, phys, virt)
                            : -1;
                        if (!rc) st->reads++;
                    }
                    if (rc != 0) {
                        qmi_res = 1u; qmi_err = 1u; st->errors++;
                        break;
                    }
                }
            }
        }
    } else if (msg == QCOM_RMTFS_GET_DEV_ERROR) {
        rmtfs_put_u32(extra, sizeof(extra), &extra_len, 0x10u, 0u);
    } else {
        qmi_res = 1u; qmi_err = 2u; st->errors++;
    }

    const uint8_t res_tlv[4] = {
        (uint8_t)qmi_res, (uint8_t)(qmi_res >> 8),
        (uint8_t)qmi_err, (uint8_t)(qmi_err >> 8)
    };
    rmtfs_put_tlv(resp, resp_cap, &at, 0x02u, res_tlv, 4u);
    if (extra_len && at + extra_len <= resp_cap) {
        memcpy(resp + at, extra, extra_len);
        at += extra_len;
    }
    resp[5] = (uint8_t)(at - 7u);
    resp[6] = (uint8_t)((at - 7u) >> 8);
    return at;
}
