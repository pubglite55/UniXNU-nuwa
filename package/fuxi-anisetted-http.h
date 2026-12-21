// SPDX-License-Identifier: MIT
// Pure C/C++ HTTP parsing, provisioning session table, and backoff helpers for fuxi-anisetted.
// Shared between package/fuxi-anisetted.mm (arm64e iOS 27) and package/tests/anisetted_http_host.c (host ASan+UBSan).
#ifndef FUXI_ANISETTED_HTTP_H
#define FUXI_ANISETTED_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FUXI_ANI_DEFAULT_PORT        6969u
#define FUXI_ANI_MAX_HDR_BYTES       4096u
#define FUXI_ANI_MAX_BODY_BYTES      262144u
#define FUXI_ANI_MAX_PROV_SESSIONS   16u
#define FUXI_ANI_PROV_SESSION_TTL_S  120LL
#define FUXI_ANI_MAX_MD_CACHE        16u

static inline int
fuxi_ani_ascii_tolower(int c)
{
    return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c;
}

static inline bool
fuxi_ani_find_hdr_end(const char *buf, size_t len, size_t *hdr_end_out)
{
    if (hdr_end_out != NULL) *hdr_end_out = 0u;
    if (buf == NULL || len < 4u) return false;
    for (size_t i = 0u; i + 3u < len; i++) {
        if (buf[i] == '\r' && buf[i + 1u] == '\n' &&
            buf[i + 2u] == '\r' && buf[i + 3u] == '\n') {
            if (hdr_end_out != NULL) *hdr_end_out = i + 4u;
            return true;
        }
    }
    return false;
}

static inline bool
fuxi_ani_prefix_ci(const char *s, size_t slen, const char *prefix, size_t plen)
{
    if (slen < plen) return false;
    for (size_t i = 0u; i < plen; i++) {
        if (fuxi_ani_ascii_tolower((unsigned char)s[i]) !=
            fuxi_ani_ascii_tolower((unsigned char)prefix[i])) {
            return false;
        }
    }
    return true;
}

// Parse HTTP/1.x Content-Length inside [0, hdr_len). Rejects duplicate Content-Length,
// Transfer-Encoding, malformed digits, or lengths exceeding FUXI_ANI_MAX_BODY_BYTES.
static inline bool
fuxi_ani_parse_content_length(const char *hdrs, size_t hdr_len, size_t *cl_out, int *err_status_out)
{
    if (cl_out != NULL) *cl_out = 0u;
    if (err_status_out != NULL) *err_status_out = 400;
    if (hdrs == NULL || hdr_len < 4u) return false;

    bool seen_cl = false;
    size_t cl_val = 0u;

    size_t pos = 0u;
    while (pos + 1u < hdr_len) {
        size_t eol = pos;
        while (eol + 1u < hdr_len && !(hdrs[eol] == '\r' && hdrs[eol + 1u] == '\n')) {
            eol++;
        }
        if (eol + 1u >= hdr_len) return false;
        size_t line_len = eol - pos;
        const char *line = hdrs + pos;
        if (line_len == 0u) break;

        if (pos > 0u) {
            if (fuxi_ani_prefix_ci(line, line_len, "transfer-encoding:", 18u)) {
                if (err_status_out != NULL) *err_status_out = 400;
                return false;
            }
            if (fuxi_ani_prefix_ci(line, line_len, "content-length:", 15u)) {
                if (seen_cl) {
                    if (err_status_out != NULL) *err_status_out = 400;
                    return false;
                }
                size_t p = 15u;
                while (p < line_len && (line[p] == ' ' || line[p] == '\t')) p++;
                if (p >= line_len || line[p] < '0' || line[p] > '9') {
                    if (err_status_out != NULL) *err_status_out = 400;
                    return false;
                }
                size_t val = 0u;
                bool overflow = false;
                while (p < line_len && line[p] >= '0' && line[p] <= '9') {
                    size_t d = (size_t)(line[p] - '0');
                    if (val > (FUXI_ANI_MAX_BODY_BYTES - d) / 10u) {
                        overflow = true;
                    } else {
                        val = val * 10u + d;
                    }
                    p++;
                }
                while (p < line_len && (line[p] == ' ' || line[p] == '\t')) p++;
                if (p != line_len) {
                    if (err_status_out != NULL) *err_status_out = 400;
                    return false;
                }
                if (overflow || val > FUXI_ANI_MAX_BODY_BYTES) {
                    if (err_status_out != NULL) *err_status_out = 413;
                    return false;
                }
                seen_cl = true;
                cl_val = val;
            }
        }
        pos = eol + 2u;
    }

    if (cl_out != NULL) *cl_out = cl_val;
    if (err_status_out != NULL) *err_status_out = 200;
    return true;
}

static inline bool
fuxi_ani_parse_positive_dsid(const char *s, size_t len, uint64_t *out)
{
    if (out != NULL) *out = 0ULL;
    if (s == NULL || len == 0u || len > 20u) return false;
    uint64_t val = 0ULL;
    for (size_t i = 0u; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        uint64_t d = (uint64_t)(s[i] - '0');
        if (val > (UINT64_MAX - d) / 10ULL) return false;
        val = val * 10ULL + d;
    }
    if (val == 0ULL || val == UINT64_MAX || val == (UINT64_MAX - 1ULL)) return false;
    if (out != NULL) *out = val;
    return true;
}

static inline bool
fuxi_ani_parse_u32_nonzero(const char *s, size_t len, uint32_t *out)
{
    if (out != NULL) *out = 0u;
    if (s == NULL || len == 0u || len > 10u) return false;
    uint64_t val = 0ULL;
    for (size_t i = 0u; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        val = val * 10ULL + (uint64_t)(s[i] - '0');
        if (val > UINT32_MAX) return false;
    }
    if (val == 0ULL) return false;
    if (out != NULL) *out = (uint32_t)val;
    return true;
}

static inline bool
fuxi_ani_is_valid_hw_hex(const char *s, size_t len)
{
    if (s == NULL || (len != 12u && len != 40u)) return false;
    for (size_t i = 0u; i < len; i++) {
        char c = s[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

typedef struct {
    uint32_t session_id;
    uint64_t dsid;
    int64_t  created_at;
    bool     is_store_amd;
    bool     active;
} fuxi_prov_slot_meta_t;

static inline bool
fuxi_prov_slot_is_expired(const fuxi_prov_slot_meta_t *m, int64_t now_sec)
{
    if (m == NULL || !m->active) return true;
    if (now_sec < m->created_at) return true;
    return (now_sec - m->created_at) > FUXI_ANI_PROV_SESSION_TTL_S;
}

static inline size_t
fuxi_prov_pick_slot(const fuxi_prov_slot_meta_t *slots, size_t count, int64_t now_sec)
{
    size_t oldest_idx = 0u;
    int64_t oldest_ts = INT64_MAX;
    for (size_t i = 0u; i < count; i++) {
        if (fuxi_prov_slot_is_expired(&slots[i], now_sec)) {
            return i;
        }
        if (slots[i].created_at < oldest_ts) {
            oldest_ts = slots[i].created_at;
            oldest_idx = i;
        }
    }
    return oldest_idx;
}

static inline int
fuxi_prov_find_slot(const fuxi_prov_slot_meta_t *slots, size_t count,
                    uint32_t sid, uint64_t dsid, bool is_store_amd, int64_t now_sec)
{
    if (sid == 0u) return -1;
    for (size_t i = 0u; i < count; i++) {
        if (!fuxi_prov_slot_is_expired(&slots[i], now_sec) &&
            slots[i].session_id == sid &&
            slots[i].dsid == dsid &&
            slots[i].is_store_amd == is_store_amd) {
            return (int)i;
        }
    }
    return -1;
}

static inline uint32_t
fuxi_prov_next_sid(uint32_t *counter)
{
    uint32_t v = (*counter)++;
    if (v == 0u) v = (*counter)++;
    return v;
}

typedef struct {
    uint32_t consec_fail;
    int64_t  next_retry_ms;
} fuxi_ani_backoff_t;

static inline void
fuxi_ani_backoff_on_success(fuxi_ani_backoff_t *b)
{
    if (b == NULL) return;
    b->consec_fail = 0u;
    b->next_retry_ms = 0LL;
}

static inline int64_t
fuxi_ani_backoff_on_failure(fuxi_ani_backoff_t *b, int64_t now_ms, int64_t base_ms, int64_t max_ms)
{
    if (b == NULL || base_ms <= 0LL) return 0LL;
    if (max_ms < base_ms) max_ms = base_ms;
    if (b->consec_fail < 31u) b->consec_fail++;
    uint32_t shift = (b->consec_fail > 0u) ? (b->consec_fail - 1u) : 0u;
    if (shift > 10u) shift = 10u;
    int64_t delay = base_ms;
    for (uint32_t i = 0u; i < shift; i++) {
        if (delay >= max_ms / 2LL) {
            delay = max_ms;
            break;
        }
        delay *= 2LL;
    }
    if (delay > max_ms) delay = max_ms;
    b->next_retry_ms = now_ms + delay;
    return delay;
}

static inline bool
fuxi_ani_backoff_is_open(const fuxi_ani_backoff_t *b, int64_t now_ms)
{
    if (b == NULL || b->consec_fail == 0u) return false;
    return now_ms < b->next_retry_ms;
}

static inline bool
fuxi_ani_path_is_endpoint(const char *path, const char *ep)
{
    if (path == NULL || ep == NULL) return false;
    size_t n = strlen(ep);
    return strncmp(path, ep, n) == 0 && (path[n] == '\0' || path[n] == '?');
}

static inline bool
fuxi_ani_parse_http_status_line(const char *buf, size_t len, long *code_out)
{
    if (code_out != NULL) *code_out = 0L;
    if (buf == NULL || len < 12u) return false;
    if (memcmp(buf, "HTTP/1.", 7u) != 0 || (buf[7] != '0' && buf[7] != '1') || buf[8] != ' ') {
        return false;
    }
    size_t i = 8u;
    while (i < len && buf[i] == ' ') i++;
    if (i + 3u > len) return false;
    long code = 0L;
    for (size_t k = 0u; k < 3u; k++) {
        char c = buf[i + k];
        if (c < '0' || c > '9') return false;
        code = code * 10L + (long)(c - '0');
    }
    if (i + 3u < len && buf[i + 3u] != ' ' && buf[i + 3u] != '\r' && buf[i + 3u] != '\n') {
        return false;
    }
    if (code < 100L || code > 599L) return false;
    if (code_out != NULL) *code_out = code;
    return true;
}

static inline bool
fuxi_ani_decode_chunked_bounds(const uint8_t *src, size_t src_len,
                               uint8_t *dst, size_t dst_cap, size_t *out_len)
{
    if (out_len != NULL) *out_len = 0u;
    if (src == NULL || (dst == NULL && dst_cap > 0u)) return false;
    size_t pos = 0u;
    size_t out_pos = 0u;
    while (pos < src_len) {
        size_t crlf = pos;
        while (crlf + 1u < src_len && !(src[crlf] == '\r' && src[crlf + 1u] == '\n')) {
            crlf++;
        }
        if (crlf + 1u >= src_len) return false;
        size_t hex_end = pos;
        while (hex_end < crlf && src[hex_end] != ';' && src[hex_end] != ' ' && src[hex_end] != '\t') {
            hex_end++;
        }
        if (hex_end == pos || (hex_end - pos) > 8u) return false;
        uint64_t csz = 0ULL;
        for (size_t i = pos; i < hex_end; i++) {
            uint8_t c = src[i];
            uint64_t nib = 0ULL;
            if (c >= '0' && c <= '9') nib = (uint64_t)(c - '0');
            else if (c >= 'a' && c <= 'f') nib = (uint64_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') nib = (uint64_t)(c - 'A' + 10);
            else return false;
            if (csz > (UINT64_MAX >> 4)) return false;
            csz = (csz << 4) | nib;
        }
        pos = crlf + 2u;
        if (csz == 0ULL) {
            if (out_len != NULL) *out_len = out_pos;
            return true;
        }
        if (csz > (uint64_t)(src_len - pos) || csz > (uint64_t)(dst_cap - out_pos)) {
            return false;
        }
        if (dst != NULL) {
            memcpy(dst + out_pos, src + pos, (size_t)csz);
        }
        out_pos += (size_t)csz;
        pos += (size_t)csz;
        if (pos + 2u > src_len || src[pos] != '\r' || src[pos + 1u] != '\n') {
            return false;
        }
        pos += 2u;
    }
    return false;
}

static inline bool
fuxi_ani_skip_dns_name(const uint8_t *pkt, size_t pkt_len, size_t off, size_t *next_off_out)
{
    if (next_off_out != NULL) *next_off_out = off;
    if (pkt == NULL || off >= pkt_len) return false;
    for (unsigned steps = 0u; steps < 128u && off < pkt_len; steps++) {
        uint8_t tag = pkt[off];
        if (tag == 0u) {
            if (next_off_out != NULL) *next_off_out = off + 1u;
            return true;
        }
        if ((tag & 0xc0u) == 0xc0u) {
            if (off + 2u > pkt_len) return false;
            if (next_off_out != NULL) *next_off_out = off + 2u;
            return true;
        }
        if ((tag & 0xc0u) != 0u) {
            return false;
        }
        size_t adv = 1u + (size_t)tag;
        if (adv > pkt_len - off) return false;
        off += adv;
    }
    return false;
}

#ifdef __cplusplus
}
#endif

#endif /* FUXI_ANISETTED_HTTP_H */
