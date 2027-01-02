/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Qualcomm QMI/QRTR TFTP service (service 4096 / 0x1000, v1 & v3 alt).
 * Serves MCFG carrier files via board qcom_sdx70_tftp_ops callbacks with
 * strict path sanitization and bounded block transfers.
 */
#ifndef QCOM_TFTP_H
#define QCOM_TFTP_H

#include <stddef.h>
#include <stdint.h>
#include "../include/QcomSdx70Baseband.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_TFTP_SERVICE            0x1000u
#define QCOM_TFTP_VERSION            1u
#define QCOM_TFTP_VERSION_ALT        3u
#define QCOM_TFTP_TRANSFER_PORT_BASE 0x4010u
#define QCOM_TFTP_TRANSFER_SLOTS     8u
#define QCOM_TFTP_DEFAULT_BLKSIZE    512u
#define QCOM_TFTP_MAX_BLKSIZE        4096u
#define QCOM_TFTP_MAX_TIMEOUT        255u
#define QCOM_TFTP_MAX_TIMEOUTMS      255000u

enum {
    QCOM_TFTP_RRQ   = 1u,
    QCOM_TFTP_WRQ   = 2u,
    QCOM_TFTP_DATA  = 3u,
    QCOM_TFTP_ACK   = 4u,
    QCOM_TFTP_ERROR = 5u,
    QCOM_TFTP_OACK  = 6u,
};

enum {
    QCOM_TFTP_ERR_UNDEF    = 0u,
    QCOM_TFTP_ERR_NOTFOUND = 1u,
    QCOM_TFTP_ERR_ACCESS   = 2u,
    QCOM_TFTP_ERR_NOSPC    = 3u,
    QCOM_TFTP_ERR_BADOP    = 4u,
    QCOM_TFTP_ERR_BADID    = 5u,
    QCOM_TFTP_ERR_EXISTS   = 6u,
    QCOM_TFTP_ERR_NOUSER   = 7u,
    QCOM_TFTP_ERR_OPTNEG   = 8u,
};

enum {
    QCOM_TFTP_OPT_BLKSIZE    = 1u << 0,
    QCOM_TFTP_OPT_TSIZE      = 1u << 1,
    QCOM_TFTP_OPT_TIMEOUT    = 1u << 2,
    QCOM_TFTP_OPT_TIMEOUTMS  = 1u << 3,
    QCOM_TFTP_OPT_RSIZE      = 1u << 4,
    QCOM_TFTP_OPT_SEEK       = 1u << 5,
    QCOM_TFTP_OPT_WSIZE      = 1u << 6,
    QCOM_TFTP_OPT_WINDOWSIZE = 1u << 7,
    QCOM_TFTP_OPT_UNLINK     = 1u << 8,
};

struct qcom_tftp_transfer {
    uint8_t active, is_write, sent_oack, eof;
    uint16_t block;
    uint32_t local_port, peer_node, peer_port;
    uint32_t blksize, file_size, offset;
    char path[192];
};

typedef int (*qcom_tftp_send_fn)(void *ctx, uint32_t local_port,
                                 uint32_t dst_node, uint32_t dst_port,
                                 const uint8_t *data, uint32_t length);

struct qcom_tftp_state {
    struct qcom_sdx70_tftp_ops ops;
    qcom_tftp_send_fn send;
    void *send_ctx;
    struct qcom_tftp_transfer slots[QCOM_TFTP_TRANSFER_SLOTS];
    uint8_t pkt_buf[QCOM_TFTP_MAX_BLKSIZE + 8u];
    uint32_t rrq_count, wrq_count, unlink_count, data_sent, errors, opt_mask;
};

void qcom_tftp_init(struct qcom_tftp_state *st, const struct qcom_sdx70_tftp_ops *ops,
                    qcom_tftp_send_fn send, void *send_ctx);

/* Sanitize a modem TFTP path (maps /readonly/, /readwrite/, /shared/, /hlos/ -> relative path;
 * rejects any '..' traversal). Returns 1 on valid path, 0 on rejection. */
int qcom_tftp_sanitize_path(const char *raw, char *out, size_t out_cap, int *is_rw_overlay);

/* Handle an incoming packet on a TFTP service port (0x4003/0x4004) or transfer port (0x4010..0x4017). */
void qcom_tftp_receive(struct qcom_tftp_state *st, uint32_t dst_port,
                       uint32_t src_node, uint32_t src_port,
                       const uint8_t *data, uint32_t length);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_TFTP_H */
