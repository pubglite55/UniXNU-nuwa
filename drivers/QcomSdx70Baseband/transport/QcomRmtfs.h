/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Qualcomm QMI RMTFS host service (service 14 / 0x0e, v1 inst 0).
 * Board-agnostic protocol engine taking qcom_sdx70_rmtfs_ops callbacks.
 * Default SM8550 shared buffer: 0x9c900000 (0x280000 bytes, 2-owner HLOS + MSS_MSA).
 */
#ifndef QCOM_RMTFS_H
#define QCOM_RMTFS_H

#include <stddef.h>
#include <stdint.h>
#include "../include/QcomSdx70Baseband.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_RMTFS_SERVICE          0x0eu
#define QCOM_RMTFS_VERSION          1u
#define QCOM_RMTFS_INSTANCE         0u
#define QCOM_RMTFS_SECTOR_SIZE      512u
#define QCOM_RMTFS_DEFAULT_PHYS     0x9c900000ull
#define QCOM_RMTFS_DEFAULT_SIZE     0x00280000u
#define QCOM_RMTFS_MAX_FILES        8u

#define QCOM_RMTFS_OPEN             1u
#define QCOM_RMTFS_CLOSE            2u
#define QCOM_RMTFS_RW_IOVEC         3u
#define QCOM_RMTFS_ALLOC_BUFF       4u
#define QCOM_RMTFS_GET_DEV_ERROR    5u

struct qcom_rmtfs_state {
    struct qcom_sdx70_rmtfs_ops ops;
    uint32_t open_ids[QCOM_RMTFS_MAX_FILES];
    uint32_t open_sectors[QCOM_RMTFS_MAX_FILES];
    uint8_t open_used[QCOM_RMTFS_MAX_FILES];
    uint32_t opens, closes, reads, writes, allocs, errors;
};

void qcom_rmtfs_init(struct qcom_rmtfs_state *st, const struct qcom_sdx70_rmtfs_ops *ops);

/* Serve one QMI RMTFS request; returns response length (0 if not a request). */
uint32_t qcom_rmtfs_serve(struct qcom_rmtfs_state *st,
                          const uint8_t *req, uint32_t req_len,
                          uint8_t *resp, uint32_t resp_cap);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_RMTFS_H */
