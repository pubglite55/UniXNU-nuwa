/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "QcomTftp.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct qcom_tftp_opts {
    uint32_t mask;
    uint8_t any_known;
    uint8_t has_blksize;
    uint8_t has_tsize;
    uint8_t has_timeout;
    uint8_t has_timeoutms;
    uint8_t has_rsize;
    uint8_t has_seek;
    uint8_t has_wsize;
    uint8_t wsize_is_rfc7440;
    uint8_t has_unlink;
    uint32_t blksize;
    uint32_t tsize;
    uint32_t timeout;
    uint32_t timeoutms;
    uint32_t rsize;
    uint32_t seek;
    uint32_t wsize;
    uint32_t unlink_val;
};

static char tftp_ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int tftp_str_eq_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tftp_ascii_lower(*a) != tftp_ascii_lower(*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int tftp_parse_u32_strict(const char *s, uint32_t *out)
{
    uint32_t v = 0u;
    if (!s || !*s || !out) return 0;
    while (*s) {
        if (*s < '0' || *s > '9') return 0;
        const uint32_t d = (uint32_t)(*s - '0');
        if (v > (0xffffffffu - d) / 10u) return 0;
        v = v * 10u + d;
        s++;
    }
    *out = v;
    return 1;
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

static uint32_t tftp_build_oack(uint8_t *oack, uint32_t cap,
                                const struct qcom_tftp_opts *o,
                                int is_write, uint32_t blksize,
                                uint32_t fsize, int is_unlink)
{
    if (!oack || cap < 2u || !o) return 0u;
    oack[0] = 0u;
    oack[1] = (uint8_t)QCOM_TFTP_OACK;
    uint32_t off = 2u;
    uint32_t next;

    /* RFC 2347: only include options explicitly requested by the client. */
    if (o->has_blksize) {
        next = tftp_append_opt_u32(oack, off, cap, "blksize", blksize);
        if (!next) return 0u;
        off = next;
    }
    if (o->has_timeout) {
        next = tftp_append_opt_u32(oack, off, cap, "timeout", o->timeout);
        if (!next) return 0u;
        off = next;
    }
    if (o->has_timeoutms) {
        next = tftp_append_opt_u32(oack, off, cap, "timeoutms", o->timeoutms);
        if (!next) return 0u;
        off = next;
    }
    if (o->has_tsize && !is_unlink) {
        const uint32_t tsz = is_write ? o->tsize : fsize;
        next = tftp_append_opt_u32(oack, off, cap, "tsize", tsz);
        if (!next) return 0u;
        off = next;
    }
    if (o->has_wsize) {
        /* Single-packet lockstep server: negotiate window size 1 per RFC 7440. */
        next = tftp_append_opt_u32(oack, off, cap,
                                   o->wsize_is_rfc7440 ? "windowsize" : "wsize", 1u);
        if (!next) return 0u;
        off = next;
    }
    if (o->has_rsize && !is_unlink) {
        next = tftp_append_opt_u32(oack, off, cap, "rsize", o->rsize);
        if (!next) return 0u;
        off = next;
    }
    if (o->has_seek && !is_unlink) {
        next = tftp_append_opt_u32(oack, off, cap, "seek", o->seek);
        if (!next) return 0u;
        off = next;
    }
    if (is_unlink) {
        next = tftp_append_opt_u32(oack, off, cap, "unlink", o->unlink_val);
        if (!next) return 0u;
        off = next;
    }
    return off;
}

static int tftp_parse_options(const uint8_t *data, uint32_t pos, uint32_t length,
                              struct qcom_tftp_opts *o, const char **err_msg)
{
    memset(o, 0, sizeof(*o));
    o->blksize = QCOM_TFTP_DEFAULT_BLKSIZE;
    if (err_msg) *err_msg = "malformed option";

    while (pos < length) {
        const char *opt = (const char *)(data + pos);
        while (pos < length && data[pos] != 0u) pos++;
        if (pos >= length) return 0;
        pos++;
        if (pos >= length) return 0;
        const char *val = (const char *)(data + pos);
        while (pos < length && data[pos] != 0u) pos++;
        if (pos >= length) return 0;
        pos++;

        uint32_t num = 0u;
        if (tftp_str_eq_ci(opt, "blksize")) {
            if (!tftp_parse_u32_strict(val, &num)) return 0;
            if (num < 8u) {
                if (err_msg) *err_msg = "blksize too small";
                return 0;
            }
            o->has_blksize = 1u;
            o->blksize = num > QCOM_TFTP_MAX_BLKSIZE ? QCOM_TFTP_MAX_BLKSIZE : num;
            o->mask |= QCOM_TFTP_OPT_BLKSIZE;
            o->any_known = 1u;
        } else if (tftp_str_eq_ci(opt, "tsize")) {
            if (!tftp_parse_u32_strict(val, &num)) return 0;
            o->has_tsize = 1u;
            o->tsize = num;
            o->mask |= QCOM_TFTP_OPT_TSIZE;
            o->any_known = 1u;
        } else if (tftp_str_eq_ci(opt, "timeout")) {
            if (!tftp_parse_u32_strict(val, &num)) return 0;
            if (num < 1u) num = 1u;
            if (num > QCOM_TFTP_MAX_TIMEOUT) num = QCOM_TFTP_MAX_TIMEOUT;
            o->has_timeout = 1u;
            o->timeout = num;
            o->mask |= QCOM_TFTP_OPT_TIMEOUT;
            o->any_known = 1u;
        } else if (tftp_str_eq_ci(opt, "timeoutms")) {
            if (!tftp_parse_u32_strict(val, &num)) return 0;
            if (num < 1u) num = 1u;
            if (num > QCOM_TFTP_MAX_TIMEOUTMS) num = QCOM_TFTP_MAX_TIMEOUTMS;
            o->has_timeoutms = 1u;
            o->timeoutms = num;
            o->mask |= QCOM_TFTP_OPT_TIMEOUTMS;
            o->any_known = 1u;
        } else if (tftp_str_eq_ci(opt, "rsize")) {
            if (!tftp_parse_u32_strict(val, &num)) return 0;
            o->has_rsize = 1u;
            o->rsize = num;
            o->mask |= QCOM_TFTP_OPT_RSIZE;
            o->any_known = 1u;
        } else if (tftp_str_eq_ci(opt, "seek")) {
            if (!tftp_parse_u32_strict(val, &num)) return 0;
            o->has_seek = 1u;
            o->seek = num;
            o->mask |= QCOM_TFTP_OPT_SEEK;
            o->any_known = 1u;
        } else if (tftp_str_eq_ci(opt, "wsize") || tftp_str_eq_ci(opt, "windowsize")) {
            if (!tftp_parse_u32_strict(val, &num)) return 0;
            if (num == 0u) {
                if (err_msg) *err_msg = "wsize zero";
                return 0;
            }
            const int is_rfc = tftp_str_eq_ci(opt, "windowsize");
            o->has_wsize = 1u;
            o->wsize_is_rfc7440 = (uint8_t)is_rfc;
            o->wsize = 1u;
            o->mask |= is_rfc ? QCOM_TFTP_OPT_WINDOWSIZE : QCOM_TFTP_OPT_WSIZE;
            o->any_known = 1u;
        } else if (tftp_str_eq_ci(opt, "unlink")) {
            if (val[0] == '\0') {
                num = 0u;
            } else if (!tftp_parse_u32_strict(val, &num)) {
                return 0;
            }
            o->has_unlink = 1u;
            o->unlink_val = num;
            o->mask |= QCOM_TFTP_OPT_UNLINK;
            o->any_known = 1u;
        }
        /* Unknown options are ignored per RFC 2347. */
    }
    return 1;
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
            tftp_send_error(st, x->local_port, x->peer_node, x->peer_port,
                            QCOM_TFTP_ERR_NOTFOUND, "read error");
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
        /* Locate NUL-terminated path + mode + optional RFC 2347 / RFS options */
        const char *path_str = (const char *)(data + 2u);
        uint32_t pos = 2u;
        while (pos < length && data[pos] != 0u) pos++;
        if (pos >= length || pos == 2u) {
            tftp_send_error(st, dst_port, src_node, src_port, QCOM_TFTP_ERR_BADOP, "bad path");
            return;
        }
        pos++; /* skip path NUL */
        if (pos >= length) {
            tftp_send_error(st, dst_port, src_node, src_port, QCOM_TFTP_ERR_BADOP, "missing mode");
            return;
        }
        const char *mode_str = (const char *)(data + pos);
        while (pos < length && data[pos] != 0u) pos++;
        if (pos >= length) {
            tftp_send_error(st, dst_port, src_node, src_port, QCOM_TFTP_ERR_BADOP, "bad mode");
            return;
        }
        pos++; /* skip mode NUL */
        if (!tftp_str_eq_ci(mode_str, "octet") && !tftp_str_eq_ci(mode_str, "netascii")) {
            tftp_send_error(st, dst_port, src_node, src_port, QCOM_TFTP_ERR_BADOP, "unsupported mode");
            return;
        }

        struct qcom_tftp_opts opts;
        const char *opt_err = NULL;
        if (!tftp_parse_options(data, pos, length, &opts, &opt_err)) {
            tftp_send_error(st, dst_port, src_node, src_port, QCOM_TFTP_ERR_OPTNEG, opt_err);
            return;
        }
        st->opt_mask |= opts.mask;

        char rel[192];
        int is_rw = 0;
        if (!qcom_tftp_sanitize_path(path_str, rel, sizeof(rel), &is_rw)) {
            tftp_send_error(st, dst_port, src_node, src_port, QCOM_TFTP_ERR_ACCESS, "access violation");
            return;
        }

        /* Qualcomm RFS rfs_unlink(): WRQ with option "unlink" deletes overlay file
         * and completes immediately on OACK without entering a DATA phase. */
        if (opts.has_unlink) {
            if (op != QCOM_TFTP_WRQ) {
                tftp_send_error(st, dst_port, src_node, src_port,
                                QCOM_TFTP_ERR_OPTNEG, "unlink on rrq");
                return;
            }
            if (!is_rw) {
                tftp_send_error(st, dst_port, src_node, src_port,
                                QCOM_TFTP_ERR_ACCESS, "read-only path");
                return;
            }
            st->unlink_count++;
            if (!st->ops.unlink_file || st->ops.unlink_file(st->ops.context, rel) != 0) {
                tftp_send_error(st, dst_port, src_node, src_port,
                                QCOM_TFTP_ERR_NOTFOUND, "file not found");
                return;
            }
            uint8_t oack[192];
            const uint32_t olen = tftp_build_oack(oack, (uint32_t)sizeof(oack),
                                                  &opts, 1, opts.blksize, 0u, 1);
            if (!olen) {
                tftp_send_error(st, dst_port, src_node, src_port,
                                QCOM_TFTP_ERR_OPTNEG, "oack overflow");
                return;
            }
            if (st->send) st->send(st->send_ctx, dst_port, src_node, src_port, oack, olen);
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
        x->blksize = opts.blksize;
        memcpy(x->path, rel, strlen(rel) + 1u);

        if (op == QCOM_TFTP_WRQ) {
            st->wrq_count++;
            x->active = 1u;
            x->is_write = 1u;
            x->offset = opts.has_seek ? opts.seek : 0u;
            if (opts.any_known) {
                uint8_t oack[192];
                const uint32_t olen = tftp_build_oack(oack, (uint32_t)sizeof(oack),
                                                      &opts, 1, opts.blksize, 0u, 0);
                if (!olen) {
                    x->active = 0u;
                    tftp_send_error(st, dst_port, src_node, src_port,
                                    QCOM_TFTP_ERR_OPTNEG, "oack overflow");
                    return;
                }
                x->sent_oack = 1u;
                if (st->send) st->send(st->send_ctx, x->local_port, src_node, src_port, oack, olen);
            } else {
                tftp_send_ack(st, x->local_port, src_node, src_port, 0u);
            }
            return;
        }

        st->rrq_count++;
        uint32_t fsize = 0u;
        if (!st->ops.stat_file || st->ops.stat_file(st->ops.context, rel, &fsize) != 0) {
            tftp_send_error(st, dst_port, src_node, src_port, QCOM_TFTP_ERR_NOTFOUND, "not found");
            return;
        }
        const uint32_t start = opts.has_seek ? (opts.seek < fsize ? opts.seek : fsize) : 0u;
        const uint32_t avail = fsize - start;
        const uint32_t take = (opts.has_rsize && opts.rsize < avail) ? opts.rsize : avail;
        x->active = 1u;
        x->offset = start;
        x->file_size = start + take;
        if (opts.any_known) {
            uint8_t oack[192];
            const uint32_t olen = tftp_build_oack(oack, (uint32_t)sizeof(oack),
                                                  &opts, 0, opts.blksize, fsize, 0);
            if (!olen) {
                x->active = 0u;
                tftp_send_error(st, dst_port, src_node, src_port,
                                QCOM_TFTP_ERR_OPTNEG, "oack overflow");
                return;
            }
            x->sent_oack = 1u;
            if (st->send) st->send(st->send_ctx, x->local_port, src_node, src_port, oack, olen);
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
        if (blk == x->block) {
            /* Duplicate retransmit: re-ACK without duplicating written bytes. */
            tftp_send_ack(st, x->local_port, src_node, src_port, blk);
            return;
        }
        if (blk != (uint16_t)(x->block + 1u)) {
            tftp_send_error(st, x->local_port, src_node, src_port,
                            QCOM_TFTP_ERR_BADOP, "block out of sequence");
            x->active = 0u;
            return;
        }
        if (payload > x->blksize || x->offset > 0xffffffffu - payload) {
            tftp_send_error(st, x->local_port, src_node, src_port,
                            QCOM_TFTP_ERR_BADOP, "block too large");
            x->active = 0u;
            return;
        }
        static const uint8_t empty[1] = { 0u };
        if (st->ops.write_file &&
            st->ops.write_file(st->ops.context, x->path, x->offset,
                               payload > 0u ? (data + 4u) : empty, payload) != 0) {
            tftp_send_error(st, x->local_port, src_node, src_port,
                            QCOM_TFTP_ERR_NOSPC, "write error");
            x->active = 0u;
            return;
        }
        x->offset += payload;
        x->block = blk;
        tftp_send_ack(st, x->local_port, src_node, src_port, blk);
        if (payload < x->blksize) x->active = 0u;
    } else if (op == QCOM_TFTP_ERROR) {
        x->active = 0u;
    }
}
