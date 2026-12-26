/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "QcomTftp.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static uint32_t tftp_parse_u32(const char *s)
{
    uint32_t v = 0u;
    if (!s) return 0u;
    while (*s >= '0' && *s <= '9') {
        const uint32_t d = (uint32_t)(*s - '0');
        if (v > (0xffffffffu - d) / 10u) return 0xffffffffu;
        v = v * 10u + d;
        s++;
    }
    return v;
}

static uint32_t tftp_append_opt_u32(uint8_t *buf, uint32_t off, uint32_t cap,
                                    const char *key, uint32_t val)
{
    const size_t klen = strlen(key);
    char digits[12];
    uint32_t dlen = 0u;
    uint32_t tmp = val;
    do {
        digits[dlen++] = (char)('0' + (tmp % 10u));
        tmp /= 10u;
    } while (tmp != 0u);
    if (off + (uint32_t)klen + 1u + dlen + 1u > cap) return 0u;
    memcpy(buf + off, key, klen);
    off += (uint32_t)klen;
    buf[off++] = 0u;
    while (dlen > 0u) buf[off++] = (uint8_t)digits[--dlen];
    buf[off++] = 0u;
    return off;
}

void qcom_tftp_init(struct qcom_tftp_state *st, const struct qcom_sdx70_tftp_ops *ops,
                    qcom_tftp_send_fn send, void *send_ctx)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    if (ops) st->ops = *ops;
    st->send = send;
    st->send_ctx = send_ctx;
}

int qcom_tftp_sanitize_path(const char *raw, char *out, size_t out_cap, int *is_rw_overlay)
{
    if (!raw || !out || out_cap < 8u) return 0;
    if (is_rw_overlay) *is_rw_overlay = 0;

    static const char *const prefixes[4] = {
        "/readonly/", "/readwrite/", "/shared/", "/hlos/"
    };
    const char *rest = NULL;
    for (unsigned i = 0; i < 4u; ++i) {
        const size_t plen = strlen(prefixes[i]);
        if (strncmp(raw, prefixes[i], plen) == 0) {
            rest = raw + plen;
            if (i == 1u && is_rw_overlay) *is_rw_overlay = 1;
            break;
        }
    }
    if (!rest || !rest[0]) return 0;
    /* Reject path traversal */
    for (const char *p = rest; *p; ++p) {
        if (p[0] == '.' && p[1] == '.' && (p == rest || p[-1] == '/') &&
            (p[2] == '\0' || p[2] == '/'))
            return 0;
        if (*p == '\\') return 0;
    }
    const size_t rlen = strlen(rest);
    if (rlen + 1u > out_cap) return 0;
    memcpy(out, rest, rlen + 1u);
    return 1;
}

static void tftp_send_error(struct qcom_tftp_state *st, uint32_t local_port,
                            uint32_t node, uint32_t port, uint16_t code, const char *msg)
{
    uint8_t buf[64];
    const size_t mlen = msg ? strlen(msg) : 0u;
    const size_t n = 4u + (mlen < 56u ? mlen : 56u) + 1u;
    buf[0] = 0; buf[1] = (uint8_t)QCOM_TFTP_ERROR;
    buf[2] = (uint8_t)(code >> 8); buf[3] = (uint8_t)code;
    if (mlen) memcpy(buf + 4, msg, n - 5u);
    buf[n - 1u] = 0;
    st->errors++;
    if (st->send) st->send(st->send_ctx, local_port, node, port, buf, (uint32_t)n);
}

static void tftp_send_ack(struct qcom_tftp_state *st, uint32_t local_port,
                          uint32_t node, uint32_t port, uint16_t block)
{
    uint8_t buf[4] = { 0, (uint8_t)QCOM_TFTP_ACK, (uint8_t)(block >> 8), (uint8_t)block };
    if (st->send) st->send(st->send_ctx, local_port, node, port, buf, 4u);
}

static void tftp_send_next_data(struct qcom_tftp_state *st, struct qcom_tftp_transfer *x)
{
    if (!x->active || x->is_write || x->eof) return;
    const uint32_t remain = x->offset < x->file_size ? x->file_size - x->offset : 0u;
    const uint32_t want = remain < x->blksize ? remain : x->blksize;
    uint32_t got = 0u;
    if (want > 0u && st->ops.read_file) {
        if (st->ops.read_file(st->ops.context, x->path, x->offset, st->pkt_buf + 4u, want, &got) != 0) {
            tftp_send_error(st, x->local_port, x->peer_node, x->peer_port, 1u, "read error");
            x->active = 0;
            return;
        }
    }
    x->block++;
    st->pkt_buf[0] = 0;
    st->pkt_buf[1] = (uint8_t)QCOM_TFTP_DATA;
    st->pkt_buf[2] = (uint8_t)(x->block >> 8);
    st->pkt_buf[3] = (uint8_t)x->block;
    x->offset += got;
    if (got < x->blksize) x->eof = 1u;
    st->data_sent++;
    if (st->send)
        st->send(st->send_ctx, x->local_port, x->peer_node, x->peer_port, st->pkt_buf, 4u + got);
}

void qcom_tftp_receive(struct qcom_tftp_state *st, uint32_t dst_port,
                       uint32_t src_node, uint32_t src_port,
                       const uint8_t *data, uint32_t length)
{
    if (!st || !data || length < 4u) return;
    const uint16_t op = (uint16_t)(((uint32_t)data[0] << 8) | data[1]);

    if (op == QCOM_TFTP_RRQ || op == QCOM_TFTP_WRQ) {
        /* Locate NUL-terminated path + mode + optional RFC 2347 options */
        const char *path_str = (const char *)(data + 2u);
        uint32_t pos = 2u;
        while (pos < length && data[pos] != 0) pos++;
        if (pos >= length) {
            tftp_send_error(st, dst_port, src_node, src_port, 4u, "bad path");
            return;
        }
        pos++; /* skip NUL */
        while (pos < length && data[pos] != 0) pos++;
        if (pos < length) pos++; /* skip mode NUL */

        uint32_t blksize = QCOM_TFTP_DEFAULT_BLKSIZE;
        int want_tsize = 0, has_opts = 0;
        while (pos < length) {
            const char *opt = (const char *)(data + pos);
            while (pos < length && data[pos] != 0) pos++;
            if (pos >= length) break;
            pos++;
            const char *val = (const char *)(data + pos);
            while (pos < length && data[pos] != 0) pos++;
            if (pos >= length) break;
            pos++;
            if (strcmp(opt, "blksize") == 0) {
                unsigned v = (unsigned)tftp_parse_u32(val);
                if (v >= 8u) {
                    blksize = v > QCOM_TFTP_MAX_BLKSIZE ? QCOM_TFTP_MAX_BLKSIZE : v;
                    has_opts = 1;
                }
            } else if (strcmp(opt, "tsize") == 0) {
                want_tsize = 1;
                has_opts = 1;
            }
        }

        char rel[192];
        int is_rw = 0;
        if (!qcom_tftp_sanitize_path(path_str, rel, sizeof(rel), &is_rw)) {
            tftp_send_error(st, dst_port, src_node, src_port, 2u, "access violation");
            return;
        }

        /* Allocate transfer slot */
        int idx = -1;
        for (int i = 0; i < (int)QCOM_TFTP_TRANSFER_SLOTS; ++i) {
            if (!st->slots[i].active) { idx = i; break; }
        }
        if (idx < 0) idx = 0;
        struct qcom_tftp_transfer *x = &st->slots[idx];
        memset(x, 0, sizeof(*x));
        x->local_port = QCOM_TFTP_TRANSFER_PORT_BASE + (uint32_t)idx;
        x->peer_node = src_node;
        x->peer_port = src_port;
        x->blksize = blksize;
        memcpy(x->path, rel, strlen(rel) + 1u);

        if (op == QCOM_TFTP_WRQ) {
            st->wrq_count++;
            x->active = 1u;
            x->is_write = 1u;
            if (has_opts) {
                uint8_t oack[64];
                oack[0] = 0; oack[1] = (uint8_t)QCOM_TFTP_OACK;
                uint32_t off = tftp_append_opt_u32(oack, 2u, (uint32_t)sizeof(oack), "blksize", blksize);
                if (off > 2u) {
                    if (st->send) st->send(st->send_ctx, x->local_port, src_node, src_port, oack, off);
                }
            } else {
                tftp_send_ack(st, x->local_port, src_node, src_port, 0u);
            }
            return;
        }

        st->rrq_count++;
        uint32_t fsize = 0;
        if (!st->ops.stat_file || st->ops.stat_file(st->ops.context, rel, &fsize) != 0) {
            tftp_send_error(st, dst_port, src_node, src_port, 1u, "not found");
            return;
        }
        x->active = 1u;
        x->file_size = fsize;
        if (has_opts) {
            uint8_t oack[96];
            uint32_t off = 2u;
            oack[0] = 0; oack[1] = (uint8_t)QCOM_TFTP_OACK;
            uint32_t next = tftp_append_opt_u32(oack, off, (uint32_t)sizeof(oack), "blksize", blksize);
            if (next > off) off = next;
            if (want_tsize) {
                next = tftp_append_opt_u32(oack, off, (uint32_t)sizeof(oack), "tsize", fsize);
                if (next > off) off = next;
            }
            x->sent_oack = 1u;
            if (st->send) st->send(st->send_ctx, x->local_port, src_node, src_port, oack, off);
        } else {
            tftp_send_next_data(st, x);
        }
        return;
    }

    if (dst_port < QCOM_TFTP_TRANSFER_PORT_BASE ||
        dst_port >= QCOM_TFTP_TRANSFER_PORT_BASE + QCOM_TFTP_TRANSFER_SLOTS)
        return;
    struct qcom_tftp_transfer *x = &st->slots[dst_port - QCOM_TFTP_TRANSFER_PORT_BASE];
    if (!x->active || x->peer_node != src_node || x->peer_port != src_port) return;

    if (op == QCOM_TFTP_ACK && !x->is_write) {
        const uint16_t blk = (uint16_t)(((uint32_t)data[2] << 8) | data[3]);
        if (blk == x->block) {
            if (x->eof) x->active = 0u;
            else tftp_send_next_data(st, x);
        }
    } else if (op == QCOM_TFTP_DATA && x->is_write) {
        const uint16_t blk = (uint16_t)(((uint32_t)data[2] << 8) | data[3]);
        const uint32_t payload = length - 4u;
        if (st->ops.write_file && payload > 0u)
            st->ops.write_file(st->ops.context, x->path, x->offset, data + 4u, payload);
        x->offset += payload;
        x->block = blk;
        tftp_send_ack(st, x->local_port, src_node, src_port, blk);
        if (payload < x->blksize) x->active = 0u;
    } else if (op == QCOM_TFTP_ERROR) {
        x->active = 0u;
    }
}
