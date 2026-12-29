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
#define FUXI_ANI_PLATFORM_MAX_BYTES  64LL

#define FUXI_ANI_PROV_CLIENT_INFO_MAC "<MacBookPro13,3> <Mac OS X;26.6;25F84> <com.apple.AuthKit/1 (com.apple.akd/1.0)>"
#define FUXI_ANI_PROV_CLIENT_INFO_IOS "<iPhone14,3> <iPhone OS;18.6.2;22G100> <com.apple.AuthKit/1 (com.apple.akd/1.0)>"
#define FUXI_ANI_PROV_CLIENT_INFO     FUXI_ANI_PROV_CLIENT_INFO_MAC

#define FUXI_AK_PUSH_CMD_LOGIN_CODE   100ULL

typedef enum {
    FUXI_ANI_PLAT_MAC    = 1,
    FUXI_ANI_PLAT_IPHONE = 3,
} fuxi_ani_platform_t;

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

static inline bool
fuxi_ani_eq_ci(const char *s, size_t slen, const char *lit)
{
    if (s == NULL || lit == NULL) return false;
    size_t llen = strlen(lit);
    if (slen != llen) return false;
    for (size_t i = 0u; i < llen; i++) {
        if (fuxi_ani_ascii_tolower((unsigned char)s[i]) !=
            fuxi_ani_ascii_tolower((unsigned char)lit[i])) {
            return false;
        }
    }
    return true;
}

static inline fuxi_ani_platform_t
fuxi_ani_parse_platform_flag(const char *raw, size_t len)
{
    if (raw == NULL || len == 0u) return FUXI_ANI_PLAT_IPHONE;
    size_t s = 0u;
    while (s < len && (raw[s] == ' ' || raw[s] == '\t' || raw[s] == '\r' || raw[s] == '\n')) {
        s++;
    }
    if (s >= len || raw[s] == '#') return FUXI_ANI_PLAT_IPHONE;
    size_t e = s;
    while (e < len && raw[e] != '\r' && raw[e] != '\n' && raw[e] != ' ' && raw[e] != '\t') {
        e++;
    }
    size_t tlen = e - s;
    if (fuxi_ani_eq_ci(raw + s, tlen, "mac") || fuxi_ani_eq_ci(raw + s, tlen, "macos")) {
        return FUXI_ANI_PLAT_MAC;
    }
    if (fuxi_ani_eq_ci(raw + s, tlen, "iphone") || fuxi_ani_eq_ci(raw + s, tlen, "ios")) {
        return FUXI_ANI_PLAT_IPHONE;
    }
    return FUXI_ANI_PLAT_IPHONE;
}

static inline const char *
fuxi_ani_client_info_for_platform(fuxi_ani_platform_t plat)
{
    return (plat == FUXI_ANI_PLAT_IPHONE) ? FUXI_ANI_PROV_CLIENT_INFO_IOS : FUXI_ANI_PROV_CLIENT_INFO_MAC;
}

static inline const char *
fuxi_ani_platform_name(fuxi_ani_platform_t plat)
{
    return (plat == FUXI_ANI_PLAT_IPHONE) ? "iphone" : "mac";
}

static inline bool
fuxi_ani_serial_is_valid(const char *s, size_t len)
{
    if (s == NULL || len < 8u || len > 32u) return false;
    for (size_t i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '-';
        if (!ok) return false;
    }
    return true;
}

static inline uint32_t
fuxi_ani_rotl32(uint32_t x, unsigned n)
{
    return (x << n) | (x >> (32u - n));
}

static inline void
fuxi_ani_sha1_compress(uint32_t h[5], const uint8_t block[64])
{
    uint32_t w[80];
    for (size_t i = 0u; i < 16u; i++) {
        w[i] = ((uint32_t)block[i * 4u] << 24) |
               ((uint32_t)block[i * 4u + 1u] << 16) |
               ((uint32_t)block[i * 4u + 2u] << 8) |
               ((uint32_t)block[i * 4u + 3u]);
    }
    for (size_t i = 16u; i < 80u; i++) {
        w[i] = fuxi_ani_rotl32(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (size_t i = 0u; i < 80u; i++) {
        uint32_t f, k;
        if (i < 20u) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40u) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60u) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t tmp = fuxi_ani_rotl32(a, 5u) + f + e + k + w[i];
        e = d;
        d = c;
        c = fuxi_ani_rotl32(b, 30u);
        b = a;
        a = tmp;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    volatile uint32_t *vw = w;
    for (size_t i = 0u; i < 80u; i++) vw[i] = 0u;
}

/*
 * Clean-room Apple ADIGenerateOTPCode derivation:
 *   digest = SHA-1(otp16 || mid60)
 *   code   = be64(digest[0..7]) % 1000000
 */
static inline bool
fuxi_ani_derive_login_code(const uint8_t otp16[16], const uint8_t mid60[60], uint32_t *out_code)
{
    if (otp16 == NULL || mid60 == NULL || out_code == NULL) return false;
    uint8_t blk0[64];
    uint8_t blk1[64];
    memcpy(blk0, otp16, 16u);
    memcpy(blk0 + 16u, mid60, 48u);
    memset(blk1, 0, sizeof(blk1));
    memcpy(blk1, mid60 + 48u, 12u);
    blk1[12] = 0x80u;
    blk1[62] = 0x02u;
    blk1[63] = 0x60u;

    uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
    fuxi_ani_sha1_compress(h, blk0);
    fuxi_ani_sha1_compress(h, blk1);

    uint64_t v = ((uint64_t)h[0] << 32) | (uint64_t)h[1];
    *out_code = (uint32_t)(v % 1000000ULL);

    volatile uint8_t *v0 = blk0;
    volatile uint8_t *v1 = blk1;
    volatile uint32_t *vh = h;
    for (size_t i = 0u; i < 64u; i++) { v0[i] = 0u; v1[i] = 0u; }
    for (size_t i = 0u; i < 5u; i++) vh[i] = 0u;
    return true;
}

static inline uint32_t
fuxi_ani_login_code_ttl_sec(int64_t unix_sec)
{
    int64_t s = (unix_sec >= 0LL) ? unix_sec : 0LL;
    return (uint32_t)(30LL - (s % 30LL));
}

static inline bool
fuxi_ak_login_code_validate(int64_t raw_val, uint32_t *out_code)
{
    if (out_code != NULL) *out_code = 0u;
    if (raw_val < 0LL || raw_val > 999999LL) return false;
    if (out_code != NULL) *out_code = (uint32_t)raw_val;
    return true;
}

static inline bool
fuxi_ak_push_should_suppress_cmd(bool self_2fa_enabled, uint64_t cmd)
{
    return !self_2fa_enabled && cmd == FUXI_AK_PUSH_CMD_LOGIN_CODE;
}

static inline bool
fuxi_proc_is_dav_daemon(const char *proc)
{
    if (proc == NULL || proc[0] == '\0') return false;
    return strcmp(proc, "dataaccessd") == 0 || strcmp(proc, "calaccessd") == 0;
}

static inline bool
fuxi_url_is_icloud_host_strict(const char *url)
{
    if (url == NULL || url[0] == '\0') return false;
    if (!fuxi_ani_prefix_ci(url, strlen(url), "https://", 8u)) return false;
    const char *p = url + 8u;
    char host[256];
    size_t hlen = 0u;
    while (*p != '\0' && *p != '/' && *p != '?') {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20u || c >= 0x7fu || c == '@' || c == '\\' || c == '#') return false;
        if (c == ':') {
            p++;
            if (strncmp(p, "443", 3u) != 0 || (p[3] != '\0' && p[3] != '/' && p[3] != '?')) {
                return false;
            }
            break;
        }
        if (hlen + 1u >= sizeof(host)) return false;
        if (c == '.' && hlen > 0u && host[hlen - 1u] == '.') return false;
        host[hlen++] = (char)fuxi_ani_ascii_tolower(c);
        p++;
    }
    if (hlen == 0u || host[0] == '.' || host[hlen - 1u] == '.') return false;
    host[hlen] = '\0';
    if (strcmp(host, "icloud.com") == 0 || strcmp(host, "icloud.com.cn") == 0) return true;
    if (hlen > 11u && strcmp(host + (hlen - 11u), ".icloud.com") == 0) return true;
    if (hlen > 14u && strcmp(host + (hlen - 14u), ".icloud.com.cn") == 0) return true;
    return false;
}

static inline bool
fuxi_url_is_icloud_dav_host(const char *url)
{
    if (url == NULL || url[0] == '\0') return false;
    if (!fuxi_ani_prefix_ci(url, strlen(url), "https://", 8u)) return false;
    const char *p = url + 8u;
    const char *at = NULL;
    size_t auth_len = 0u;
    while (p[auth_len] != '\0' && p[auth_len] != '/' && p[auth_len] != '?') {
        unsigned char c = (unsigned char)p[auth_len];
        if (auth_len >= 384u || c <= 0x20u || c >= 0x7fu || c == '\\' || c == '#') return false;
        if (c == '@') {
            if (at != NULL) return false;
            at = p + auth_len;
        }
        auth_len++;
    }
    if (at == NULL) return fuxi_url_is_icloud_host_strict(url);
    size_t ulen = (size_t)(at - p);
    if (ulen == 0u || ulen > 256u) return false;
    for (size_t i = 0u; i < ulen; i++) {
        unsigned char c = (unsigned char)p[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '-' ||
                  c == '_' || c == '~' || c == '%' || c == '+' ||
                  c == '!' || c == '$' || c == '&' || c == '\'' ||
                  c == '(' || c == ')' || c == '*' || c == ',' ||
                  c == ';' || c == '=';
        if (!ok) return false;
    }
    const char *after = at + 1;
    size_t after_len = strlen(after);
    if (after_len == 0u || after_len > 2040u) return false;
    char stripped[2064];
    memcpy(stripped, "https://", 8u);
    memcpy(stripped + 8u, after, after_len + 1u);
    return fuxi_url_is_icloud_host_strict(stripped);
}

static inline bool
fuxi_url_is_icloud_host_for_proc(const char *proc, const char *url)
{
    if (fuxi_proc_is_dav_daemon(proc)) {
        return fuxi_url_is_icloud_dav_host(url);
    }
    return fuxi_url_is_icloud_host_strict(url);
}

static inline void
fuxi_strip_url_userinfo(const char *url, char *out, size_t cap)
{
    if (out == NULL || cap == 0u) return;
    out[0] = '\0';
    if (url == NULL || url[0] == '\0') return;
    const char *scheme = strstr(url, "://");
    const char *auth = (scheme != NULL) ? (scheme + 3) : url;
    const char *at = NULL;
    for (const char *q = auth; *q != '\0' && *q != '/' && *q != '?' && *q != '#'; q++) {
        if (*q == '@') at = q;
    }
    size_t pos = 0u;
    if (at != NULL && scheme != NULL) {
        size_t slen = (size_t)(auth - url);
        if (slen >= cap) slen = cap - 1u;
        memcpy(out, url, slen);
        pos = slen;
        url = at + 1;
    } else if (at != NULL) {
        url = at + 1;
    }
    size_t rlen = strlen(url);
    if (rlen > cap - 1u - pos) rlen = cap - 1u - pos;
    memcpy(out + pos, url, rlen);
    out[pos + rlen] = '\0';
}

#ifdef __cplusplus
}
#endif

#endif /* FUXI_ANISETTED_HTTP_H */
