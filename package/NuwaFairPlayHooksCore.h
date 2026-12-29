// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// 22G100-only FairPlay hook policy and blocking loopback HTTP helpers.
#ifndef NUWA_FAIRPLAY_HOOKS_CORE_H
#define NUWA_FAIRPLAY_HOOKS_CORE_H

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NUWA_FP_STATE_DIR "/private/var/db/fuxi-redwood-adi/fairplay"
#define NUWA_FP_ARMED_PATH NUWA_FP_STATE_DIR "/.rw_fpdec_armed"
#define NUWA_FP_SINF_DIR "/private/var/tmp"
#define NUWA_FP_MARKER_DIR "/private/var/containers/Bundle/Application"
#define NUWA_FP_APPS_ARMED_PATH NUWA_FP_MARKER_DIR "/.rw_fpdec_armed"
#define NUWA_FP_HTTP_HOST "127.0.0.1"
#define NUWA_FP_HTTP_PORT 19837u
#define NUWA_FP_ANI_PORT 6969u
#define NUWA_FP_SAPD_PORT 8099u
#define NUWA_FP_HTTP_TIMEOUT_MS 5000u
#define NUWA_FP_DECRYPT_TIMEOUT_MS 45000u
#define NUWA_FP_SINF_MAX_BYTES (1024u * 1024u)
#define NUWA_FP_SINF_LRU_CAPACITY 8u
#define NUWA_FP_MARKER_WAIT_STEP_MS 50u
#define NUWA_FP_MARKER_WAIT_MAX_MS 45000u

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET nuwa_fp_socket_t;
#define NUWA_FP_INVALID_SOCKET INVALID_SOCKET
#define NUWA_FP_CLOSE_SOCKET(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int nuwa_fp_socket_t;
#define NUWA_FP_INVALID_SOCKET (-1)
#define NUWA_FP_CLOSE_SOCKET(s) close(s)
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nuwa_fp_sinf_entry {
    uint64_t item_id;
    const uint8_t *bytes;
    size_t length;
    uint64_t stamp;
} nuwa_fp_sinf_entry;

typedef struct nuwa_fp_sinf_lru {
    nuwa_fp_sinf_entry entries[NUWA_FP_SINF_LRU_CAPACITY];
    uint64_t clock;
} nuwa_fp_sinf_lru;

typedef struct nuwa_fp_store_identity {
    const char *board_id;
    const char *model_identifier;
    const char *soc_family;
} nuwa_fp_store_identity;

static inline int nuwa_fp_sinf_size_valid(size_t n) {
    return n > 0u && n <= NUWA_FP_SINF_MAX_BYTES;
}

static inline int nuwa_fp_should_rewrite_variant(int is_appstored,
                                                  int loopback_ready,
                                                  int has_variant_b_asset,
                                                  size_t dp_info_bytes,
                                                  uint64_t item_id) {
    return is_appstored != 0 && loopback_ready != 0 && has_variant_b_asset != 0 &&
           dp_info_bytes != 0u && item_id != 0u;
}

static inline void nuwa_fp_sinf_lru_init(nuwa_fp_sinf_lru *lru) {
    if (lru != NULL) memset(lru, 0, sizeof(*lru));
}

static inline int nuwa_fp_sinf_lru_put(nuwa_fp_sinf_lru *lru, uint64_t item_id,
                                       const uint8_t *bytes, size_t length) {
    size_t i;
    size_t slot = NUWA_FP_SINF_LRU_CAPACITY;
    uint64_t oldest = UINT64_MAX;
    if (lru == NULL || item_id == 0u || bytes == NULL || !nuwa_fp_sinf_size_valid(length)) return 0;
    for (i = 0u; i < NUWA_FP_SINF_LRU_CAPACITY; ++i) {
        if (lru->entries[i].item_id == item_id) { slot = i; break; }
        if (lru->entries[i].item_id == 0u) { slot = i; break; }
        if (lru->entries[i].stamp < oldest) { oldest = lru->entries[i].stamp; slot = i; }
    }
    if (slot >= NUWA_FP_SINF_LRU_CAPACITY) return 0;
    lru->clock++;
    if (lru->clock == 0u) lru->clock = 1u;
    lru->entries[slot].item_id = item_id;
    lru->entries[slot].bytes = bytes;
    lru->entries[slot].length = length;
    lru->entries[slot].stamp = lru->clock;
    return 1;
}

static inline const nuwa_fp_sinf_entry *nuwa_fp_sinf_lru_get(nuwa_fp_sinf_lru *lru,
                                                              uint64_t item_id) {
    size_t i;
    if (lru == NULL || item_id == 0u) return NULL;
    for (i = 0u; i < NUWA_FP_SINF_LRU_CAPACITY; ++i) {
        if (lru->entries[i].item_id == item_id &&
            nuwa_fp_sinf_size_valid(lru->entries[i].length) && lru->entries[i].bytes != NULL) {
            lru->clock++;
            if (lru->clock == 0u) lru->clock = 1u;
            lru->entries[i].stamp = lru->clock;
            return &lru->entries[i];
        }
    }
    return NULL;
}

static inline int nuwa_fp_format_sinf_path_in_dir(const char *dir, uint64_t item_id,
                                                  char *out, size_t capacity) {
    size_t dlen;
    int n;
    if (item_id == 0u || out == NULL || capacity == 0u) return 0;
    if (dir == NULL || dir[0] != '/') dir = NUWA_FP_SINF_DIR;
    dlen = strlen(dir);
    while (dlen > 1u && dir[dlen - 1u] == '/') --dlen;
    if (dlen == 0u || dlen >= 512u || strstr(dir, "..") != NULL) return 0;
    n = snprintf(out, capacity, "%.*s" "/rw_sinf_%" PRIu64 ".bin", (int)dlen, dir, item_id);
    return n > 0 && (size_t)n < capacity;
}

static inline int nuwa_fp_format_sinf_path(uint64_t item_id, char *out, size_t capacity) {
    return nuwa_fp_format_sinf_path_in_dir(NUWA_FP_SINF_DIR, item_id, out, capacity);
}

static inline int nuwa_fp_parse_sinf_path(const char *path, uint64_t *item_id_out) {
    static const char prefix[] = NUWA_FP_SINF_DIR "/rw_sinf_";
    static const char suffix[] = ".bin";
    const char *p;
    const char *end;
    uint64_t value = 0u;
    size_t digits = 0u;
    if (path == NULL || strncmp(path, prefix, sizeof(prefix) - 1u) != 0) return 0;
    p = path + sizeof(prefix) - 1u;
    while (*p >= '0' && *p <= '9') {
        unsigned digit = (unsigned)(*p - '0');
        if (value > (UINT64_MAX - digit) / 10u) return 0;
        value = value * 10u + digit;
        ++p;
        ++digits;
    }
    end = p;
    if (digits == 0u || value == 0u || strcmp(end, suffix) != 0) return 0;
    if (item_id_out != NULL) *item_id_out = value;
    return 1;
}

static inline int nuwa_fp_has_app_suffix(const char *name, size_t len) {
    if (name == NULL || len <= 4u || name[0] == '.') return 0;
    return strcmp(name + len - 4u, ".app") == 0;
}

static inline int nuwa_fp_path_is_safe_bundle(const char *path) {
    static const char prefix[] = NUWA_FP_MARKER_DIR "/";
    size_t n;
    size_t prefix_len = sizeof(prefix) - 1u;
    if (path == NULL || strncmp(path, prefix, prefix_len) != 0) return 0;
    n = strlen(path);
    if (n <= prefix_len + 4u || n >= 1024u || strcmp(path + n - 4u, ".app") != 0) return 0;
    if (strstr(path, "..") != NULL || strchr(path, '\n') != NULL || strchr(path, '\r') != NULL || strchr(path, '\t') != NULL) return 0;
    return 1;
}

static inline int nuwa_fp_normalize_bundle_path(const char *raw, char *out, size_t cap) {
    static const char alias_prefix[] = "/var/containers/Bundle/Application/";
    size_t len;
    if (out != NULL && cap > 0u) out[0] = '\0';
    if (raw == NULL || out == NULL || cap < 32u) return 0;
    len = strlen(raw);
    while (len > 1u && raw[len - 1u] == '/') --len;
    if (len == 0u || len >= 1024u) return 0;
    if (len >= sizeof(alias_prefix) - 1u &&
        strncmp(raw, alias_prefix, sizeof(alias_prefix) - 1u) == 0) {
        if (8u + len + 1u > cap) return 0;
        memcpy(out, "/private", 8u);
        memcpy(out + 8u, raw, len);
        out[8u + len] = '\0';
    } else {
        if (len + 1u > cap) return 0;
        memcpy(out, raw, len);
        out[len] = '\0';
    }
    if (!nuwa_fp_path_is_safe_bundle(out)) {
        out[0] = '\0';
        return 0;
    }
    return 1;
}

static inline int nuwa_fp_format_marker_path(uint64_t pid, uint64_t sequence,
                                              char *out, size_t capacity) {
    int n;
    if (pid == 0u || sequence == 0u || out == NULL || capacity == 0u) return 0;
    n = snprintf(out, capacity, NUWA_FP_MARKER_DIR "/.rw_fpdec_req_%" PRIu64 "_%" PRIu64,
                 pid, sequence);
    return n > 0 && (size_t)n < capacity;
}

static inline uint32_t nuwa_fp_marker_wait_steps(uint32_t timeout_ms) {
    uint32_t steps;
    if (timeout_ms > NUWA_FP_MARKER_WAIT_MAX_MS) timeout_ms = NUWA_FP_MARKER_WAIT_MAX_MS;
    steps = timeout_ms / NUWA_FP_MARKER_WAIT_STEP_MS;
    if (timeout_ms % NUWA_FP_MARKER_WAIT_STEP_MS != 0u) ++steps;
    return steps;
}

static inline uint32_t nuwa_fp_retry_backoff_ms(uint32_t attempt) {
    uint32_t delay = 1000u;
    while (attempt > 0u && delay < 16000u) { delay *= 2u; --attempt; }
    return delay > 16000u ? 16000u : delay;
}

static inline int nuwa_fp_should_ignore_sinf_error(int armed, int domain_matches, int64_t code) {
    return armed != 0 && domain_matches != 0 && (code == 120 || code == 174);
}

static inline int nuwa_fp_should_finalize(int armed, int is_placeholder) {
    return armed != 0 && is_placeholder == 0;
}

static inline int nuwa_fp_store_compat_enabled(int explicit_flag_present) {
    return explicit_flag_present != 0;
}

static inline nuwa_fp_store_identity nuwa_fp_store_compat_identity(void) {
    const nuwa_fp_store_identity identity = {"D64AP", "iPhone14,3", "T8110"};
    return identity;
}

static inline int nuwa_fp_json_append_quoted(char *out, size_t capacity, size_t *used,
                                              const char *value) {
    const unsigned char *p = (const unsigned char *)value;
    if (out == NULL || used == NULL || value == NULL || *used >= capacity) return 0;
    if (*used + 1u >= capacity) return 0;
    out[(*used)++] = '"';
    while (*p != 0u) {
        char escaped[7];
        size_t amount = 1u;
        const char *src = (const char *)p;
        if (*p == '"' || *p == '\\') { escaped[0] = '\\'; escaped[1] = (char)*p; src = escaped; amount = 2u; }
        else if (*p < 0x20u) { (void)snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned)*p); src = escaped; amount = 6u; }
        if (*used + amount + 1u >= capacity) return 0;
        memcpy(out + *used, src, amount);
        *used += amount;
        ++p;
    }
    out[(*used)++] = '"';
    out[*used] = '\0';
    return 1;
}

static inline int nuwa_fp_keybag_path_valid(const char *path) {
    static const char prefix[] = NUWA_FP_SINF_DIR "/rw_keybag_";
    size_t n;
    if (path == NULL || strncmp(path, prefix, sizeof(prefix) - 1u) != 0) return 0;
    n = strlen(path);
    return n > sizeof(prefix) && n < 512u && strstr(path, "..") == NULL &&
           strchr(path, '\n') == NULL && strchr(path, '\r') == NULL;
}

static inline int nuwa_fp_base64_text_valid(const char *text) {
    const unsigned char *p = (const unsigned char *)text;
    size_t n;
    if (text == NULL) return 0;
    n = strlen(text);
    if (n == 0u || n > 2u * 1024u * 1024u) return 0;
    for (; *p != 0u; ++p) {
        if (!(isalnum(*p) || *p == '+' || *p == '/' || *p == '=')) return 0;
    }
    return 1;
}

static inline int nuwa_fp_hw_hex_valid(const char *text) {
    size_t i;
    if (text == NULL || strlen(text) != 12u) return 0;
    for (i = 0u; i < 12u; ++i) if (!isxdigit((unsigned char)text[i])) return 0;
    return 1;
}

static inline int nuwa_fp_build_auto_enroll_json(uint64_t dsid, const char *keybag_b64,
                                                  const char *keybag_path, const char *hw_hex,
                                                  char *out, size_t capacity) {
    size_t used = 0u;
    char dsid_text[32];
    int n;
    int have_b64 = keybag_b64 != NULL && keybag_b64[0] != '\0';
    int have_path = keybag_path != NULL && keybag_path[0] != '\0';
    if (out == NULL || capacity == 0u || dsid == 0u || have_b64 == have_path) return 0;
    if (have_b64 && !nuwa_fp_base64_text_valid(keybag_b64)) return 0;
    if (have_path && !nuwa_fp_keybag_path_valid(keybag_path)) return 0;
    if (hw_hex != NULL && hw_hex[0] != '\0' && !nuwa_fp_hw_hex_valid(hw_hex)) return 0;
    n = snprintf(dsid_text, sizeof(dsid_text), "{\"dsid\":\"%" PRIu64 "\",", dsid);
    if (n <= 0 || (size_t)n >= sizeof(dsid_text) || (size_t)n >= capacity) return 0;
    memcpy(out, dsid_text, (size_t)n);
    used = (size_t)n;
    if (have_b64) {
        if (capacity - used < sizeof("\"keybag_b64\":") ||
            !nuwa_fp_json_append_quoted(out, capacity, &used, "keybag_b64")) return 0;
        if (used + 1u >= capacity) return 0;
        out[used++] = ':';
        out[used] = '\0';
        if (!nuwa_fp_json_append_quoted(out, capacity, &used, keybag_b64)) return 0;
    } else {
        if (!nuwa_fp_json_append_quoted(out, capacity, &used, "keybag_path")) return 0;
        if (used + 1u >= capacity) return 0;
        out[used++] = ':';
        out[used] = '\0';
        if (!nuwa_fp_json_append_quoted(out, capacity, &used, keybag_path)) return 0;
    }
    if (hw_hex != NULL && hw_hex[0] != '\0') {
        static const char prefix[] = ",\"hw_hex\":";
        if (used + sizeof(prefix) > capacity) return 0;
        memcpy(out + used, prefix, sizeof(prefix) - 1u);
        used += sizeof(prefix) - 1u;
        out[used] = '\0';
        if (!nuwa_fp_json_append_quoted(out, capacity, &used, hw_hex)) return 0;
    }
    if (used + 2u > capacity) return 0;
    out[used++] = '}';
    out[used] = '\0';
    return 1;
}

static inline int nuwa_fp_build_decrypt_json(const char *bundle_path,
                                              char *out, size_t capacity) {
    size_t used = 0u;
    if (!nuwa_fp_path_is_safe_bundle(bundle_path) || out == NULL || capacity == 0u) return 0;
    if (capacity < sizeof("{\"bundle\":")) return 0;
    memcpy(out, "{\"bundle\":", sizeof("{\"bundle\":") - 1u);
    used = sizeof("{\"bundle\":") - 1u;
    out[used] = '\0';
    if (!nuwa_fp_json_append_quoted(out, capacity, &used, bundle_path)) return 0;
    if (used + 2u > capacity) return 0;
    out[used++] = '}';
    out[used] = '\0';
    return 1;
}

static inline int nuwa_fp_socket_set_timeout(nuwa_fp_socket_t fd, uint32_t timeout_ms) {
#if defined(_WIN32)
    DWORD timeout = (DWORD)timeout_ms;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, (int)sizeof(timeout)) != 0) return 0;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, (int)sizeof(timeout)) != 0) return 0;
#else
    struct timeval timeout;
    timeout.tv_sec = (time_t)(timeout_ms / 1000u);
    timeout.tv_usec = (suseconds_t)((timeout_ms % 1000u) * 1000u);
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, (socklen_t)sizeof(timeout)) != 0) return 0;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, (socklen_t)sizeof(timeout)) != 0) return 0;
#if defined(SO_NOSIGPIPE)
    {
        int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, (socklen_t)sizeof(one));
    }
#endif
#endif
    return 1;
}

static inline int nuwa_fp_socket_send_all(nuwa_fp_socket_t fd, const char *data, size_t length) {
    size_t sent = 0u;
    while (sent < length) {
#if defined(_WIN32)
        int n = send(fd, data + sent, (int)((length - sent) > 0x7fffffffU ? 0x7fffffffU : length - sent), 0);
        if (n == SOCKET_ERROR && WSAGetLastError() == WSAEINTR) continue;
        if (n <= 0) return 0;
#else
        ssize_t n = send(fd, data + sent, length - sent, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
#endif
        sent += (size_t)n;
    }
    return 1;
}

static inline int nuwa_fp_http_post(const char *host, uint16_t port, const char *path,
                                    const char *json_body, char *response,
                                    size_t response_capacity, uint32_t timeout_ms,
                                    int *http_status_out) {
    nuwa_fp_socket_t fd = NUWA_FP_INVALID_SOCKET;
    struct sockaddr_in address;
    char request_header[512];
    size_t body_length;
    size_t used = 0u;
    int header_length;
    int ok = 0;
#if defined(_WIN32)
    WSADATA wsa;
#endif
    if (host == NULL || strcmp(host, NUWA_FP_HTTP_HOST) != 0 || port == 0u ||
        path == NULL || path[0] != '/' || json_body == NULL || response == NULL || response_capacity < 16u) return 0;
    if (strchr(path, '\r') != NULL || strchr(path, '\n') != NULL) return 0;
    body_length = strlen(json_body);
    if (body_length > 2u * 1024u * 1024u) return 0;
#if defined(_WIN32)
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
#endif
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == NUWA_FP_INVALID_SOCKET) goto done;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (;;) {
#if defined(_WIN32)
        if (connect(fd, (const struct sockaddr *)&address, (int)sizeof(address)) == 0) break;
        if (WSAGetLastError() != WSAEINTR) goto done;
#else
        if (connect(fd, (const struct sockaddr *)&address, (socklen_t)sizeof(address)) == 0) break;
        if (errno != EINTR) goto done;
#endif
    }
    if (!nuwa_fp_socket_set_timeout(fd, timeout_ms)) goto done;
    header_length = snprintf(request_header, sizeof(request_header),
                             "POST %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n"
                             "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                             "Connection: close\r\n\r\n", path, (unsigned)port, body_length);
    if (header_length <= 0 || (size_t)header_length >= sizeof(request_header)) goto done;
    if (!nuwa_fp_socket_send_all(fd, request_header, (size_t)header_length) ||
        !nuwa_fp_socket_send_all(fd, json_body, body_length)) goto done;
    response[0] = '\0';
    for (;;) {
#if defined(_WIN32)
        int n = recv(fd, response + used, (int)((response_capacity - used - 1u) > 0x7fffffffU ? 0x7fffffffU : response_capacity - used - 1u), 0);
        if (n == SOCKET_ERROR && WSAGetLastError() == WSAEINTR) continue;
        if (n == 0) break;
        if (n < 0) goto done;
#else
        ssize_t n = recv(fd, response + used, response_capacity - used - 1u, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) break;
        if (n < 0) goto done;
#endif
        used += (size_t)n;
        if (used + 1u >= response_capacity) goto done;
        response[used] = '\0';
    }
    response[used] = '\0';
    if (used < 12u || strncmp(response, "HTTP/1.", 7u) != 0) goto done;
    if (http_status_out != NULL) {
        const char *space = strchr(response, ' ');
        if (space == NULL || !isdigit((unsigned char)space[1]) ||
            !isdigit((unsigned char)space[2]) || !isdigit((unsigned char)space[3])) goto done;
        *http_status_out = (space[1] - '0') * 100 + (space[2] - '0') * 10 + (space[3] - '0');
    }
    ok = 1;
done:
    if (fd != NUWA_FP_INVALID_SOCKET) NUWA_FP_CLOSE_SOCKET(fd);
#if defined(_WIN32)
    WSACleanup();
#endif
    return ok;
}

static inline int nuwa_dd_ascii_tolower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (int)(c + ('a' - 'A')) : (int)c;
}

static inline int nuwa_dd_str_eq_ci(const char *a, const char *b) {
    if (a == NULL || b == NULL) return 0;
    while (*a != '\0' && *b != '\0') {
        if (nuwa_dd_ascii_tolower((unsigned char)*a) != nuwa_dd_ascii_tolower((unsigned char)*b)) return 0;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static inline int nuwa_dd_has_prefix_ci(const char *s, const char *pfx) {
    if (s == NULL || pfx == NULL) return 0;
    while (*pfx != '\0') {
        if (*s == '\0' || nuwa_dd_ascii_tolower((unsigned char)*s) != nuwa_dd_ascii_tolower((unsigned char)*pfx)) return 0;
        ++s;
        ++pfx;
    }
    return 1;
}

static inline int nuwa_dd_has_suffix_ci(const char *s, size_t slen, const char *sfx) {
    size_t flen;
    if (s == NULL || sfx == NULL) return 0;
    flen = strlen(sfx);
    if (slen < flen) return 0;
    for (size_t i = 0u; i < flen; ++i) {
        if (nuwa_dd_ascii_tolower((unsigned char)s[slen - flen + i]) !=
            nuwa_dd_ascii_tolower((unsigned char)sfx[i])) return 0;
    }
    return 1;
}

static inline int nuwa_dd_header_value_safe(const char *val, size_t max_len) {
    size_t len = 0u;
    if (val == NULL || val[0] == '\0' || max_len == 0u) return 0;
    for (; val[len] != '\0'; ++len) {
        unsigned char c = (unsigned char)val[len];
        if (len >= max_len || c < 0x20u || c == 0x7fu) return 0;
    }
    return len > 0u;
}

static inline int nuwa_dd_cookie_host_allowed(const char *host) {
    size_t len;
    if (!nuwa_dd_header_value_safe(host, 255u)) return 0;
    len = strlen(host);
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)host[i];
        if (c == ' ' || c == '@' || c == ':' || c == '/' || c == '?' || c == '#') return 0;
    }
    if (nuwa_dd_str_eq_ci(host, "itunes.apple.com") || nuwa_dd_str_eq_ci(host, "apps.apple.com")) return 1;
    return (len > 17u && nuwa_dd_has_suffix_ci(host, len, ".itunes.apple.com")) ||
           (len > 15u && nuwa_dd_has_suffix_ci(host, len, ".apps.apple.com"));
}

static inline int nuwa_dd_is_buy_host(const char *host) {
    size_t len;
    if (!nuwa_dd_cookie_host_allowed(host)) return 0;
    len = strlen(host);
    if (nuwa_dd_str_eq_ci(host, "buy.itunes.apple.com")) return 1;
    if (len <= 21u || len > 64u || !nuwa_dd_has_suffix_ci(host, len, "-buy.itunes.apple.com")) return 0;
    for (size_t i = 0u; i < len - 21u; ++i) {
        unsigned char c = (unsigned char)host[i];
        if (!isalnum(c)) return 0;
    }
    return 1;
}

static inline int nuwa_dd_is_buy_product_path(const char *path) {
    if (path == NULL) return 0;
    return strcmp(path, "/WebObjects/MZBuy.woa/wa/buyProduct") == 0 ||
           strcmp(path, "/WebObjects/MZFinance.woa/wa/buyProduct") == 0;
}

static inline int nuwa_dd_is_download_capture_path(const char *path) {
    if (path == NULL || path[0] == '\0') return 0;
    if (nuwa_dd_is_buy_product_path(path)) return 1;
    return strcmp(path, "/WebObjects/MZFinance.woa/wa/redownloadProduct") == 0 ||
           strcmp(path, "/WebObjects/MZBuy.woa/wa/redownloadProduct") == 0 ||
           strcmp(path, "/WebObjects/MZFinance.woa/wa/volumeStoreDownloadProduct") == 0 ||
           strcmp(path, "/WebObjects/MZBuy.woa/wa/volumeStoreDownloadProduct") == 0 ||
           strcmp(path, "/WebObjects/DownloadDispatch.woa/wa/ent/download") == 0 ||
           strcmp(path, "/contentRestore") == 0 ||
           strcmp(path, "/r/redownload") == 0 ||
           strcmp(path, "/up/updateProduct") == 0 ||
           strstr(path, "contentRestore") != NULL ||
           strstr(path, "redownload") != NULL ||
           strstr(path, "downloadProduct") != NULL ||
           strstr(path, "buyProduct") != NULL ||
           strstr(path, "updateProduct") != NULL;
}

static inline int nuwa_dd_is_thinning_header(const char *name) {
    if (name == NULL || name[0] == '\0') return 0;
    return nuwa_dd_str_eq_ci(name, "X-Apple-TA-Device") ||
           nuwa_dd_str_eq_ci(name, "X-Apple-TA-OS-Version") ||
           nuwa_dd_has_prefix_ci(name, "X-Apple-TA-") ||
           nuwa_dd_has_prefix_ci(name, "X-Apple-Thinning") ||
           nuwa_dd_has_prefix_ci(name, "X-Apple-Asset-Thinning");
}

static inline int nuwa_dd_is_thinning_param_key(const char *key) {
    if (key == NULL || key[0] == '\0') return 0;
    return nuwa_dd_str_eq_ci(key, "variant-id") ||
           nuwa_dd_str_eq_ci(key, "variantId") ||
           nuwa_dd_str_eq_ci(key, "variant_id") ||
           nuwa_dd_str_eq_ci(key, "thinning-variant") ||
           nuwa_dd_str_eq_ci(key, "thinningVariant") ||
           nuwa_dd_str_eq_ci(key, "device-variant") ||
           nuwa_dd_str_eq_ci(key, "deviceVariant") ||
           nuwa_dd_str_eq_ci(key, "hasAppThinning") ||
           nuwa_dd_str_eq_ci(key, "appThinning");
}

static inline int nuwa_dd_sanitize_key_name(const char *name, char *out, size_t cap) {
    size_t len = 0u;
    if (out != NULL && cap > 0u) out[0] = '\0';
    if (name == NULL || name[0] == '\0' || out == NULL || cap < 2u) return 0;
    while (name[len] != '\0') {
        unsigned char c = (unsigned char)name[len];
        int ok = isalnum(c) || c == '-' || c == '_' || c == '.';
        if (!ok || len >= 48u || len + 1u >= cap) { out[0] = '\0'; return 0; }
        out[len] = (char)c;
        ++len;
    }
    out[len] = '\0';
    return len > 0u;
}

static inline int nuwa_dd_is_cloneable_auth_header(const char *name) {
    static const char *const k_allowed[] = {
        "X-Token", "X-Dsid", "iCloud-DSID", "X-Apple-ADSID",
        "X-Apple-GS-Token", "X-Apple-GS-Token-Identifier",
        "X-Apple-Store-Front", "X-Apple-Tz", "X-Apple-Client-Versions",
        "X-Apple-Client-Application", "X-Apple-I-MD", "X-Apple-I-MD-M",
        "X-Apple-I-MD-RINFO", "X-Apple-I-MD-LU", "X-Apple-I-SRL-NO",
        "X-MMe-Client-Info", "X-Mme-Device-Id", "Accept-Language",
        "X-Apple-Requesting-Process", "X-Apple-Issuing-Process",
    };
    if (name == NULL || name[0] == '\0') return 0;
    for (size_t i = 0u; i < sizeof(k_allowed) / sizeof(k_allowed[0]); ++i) {
        if (nuwa_dd_str_eq_ci(name, k_allowed[i])) return 1;
    }
    return 0;
}

static inline int nuwa_dd_is_cloneable_buy_header(const char *name) {
    static const char *const k_deny[] = {
        "Host", "Content-Length", "Content-Type", "Connection",
        "Keep-Alive", "Transfer-Encoding", "Proxy-Connection",
        "TE", "Trailer", "Upgrade", "Accept-Encoding",
        "Cookie", "User-Agent", "X-Apple-ActionSignature",
        "X-Apple-AMD", "X-Apple-AMD-M", "X-Apple-AMD-RINFO",
        "X-Apple-MD", "X-Apple-MD-M",
        "X-Apple-I-MD", "X-Apple-I-MD-M", "X-Apple-I-MD-RINFO", "X-Apple-I-MD-LU",
    };
    char clean[64];
    if (!nuwa_dd_sanitize_key_name(name, clean, sizeof(clean))) return 0;
    if (nuwa_dd_is_thinning_header(clean)) return 0;
    for (size_t i = 0u; i < sizeof(k_deny) / sizeof(k_deny[0]); ++i) {
        if (nuwa_dd_str_eq_ci(clean, k_deny[i])) return 0;
    }
    return 1;
}

static inline int nuwa_dd_validate_asset(const char *url, size_t dp_info_len, uint64_t file_size) {
    size_t len, host_len;
    const char *h0;
    const char *h1;
    (void)file_size;
    if (dp_info_len != 0u || url == NULL || strncmp(url, "https://", 8u) != 0) return 0;
    len = strlen(url);
    if (len <= 10u || len > 16384u) return 0;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)url[i];
        if (c < 0x20u || c == 0x7fu || c == '\\' || c == '#') return 0;
    }
    h0 = url + 8u;
    h1 = h0;
    while (*h1 != '\0' && *h1 != '/' && *h1 != '?') {
        unsigned char c = (unsigned char)*h1;
        if (c == '@' || c == ':' || c == ' ' || c == '%') return 0;
        ++h1;
    }
    host_len = (size_t)(h1 - h0);
    if (host_len == 0u || host_len > 255u) return 0;
    return (host_len > 10u && nuwa_dd_has_suffix_ci(h0, host_len, ".apple.com")) ||
           (host_len > 14u && nuwa_dd_has_suffix_ci(h0, host_len, ".cdn-apple.com")) ||
           (host_len > 12u && nuwa_dd_has_suffix_ci(h0, host_len, ".mzstatic.com"));
}

static inline uint64_t nuwa_dd_compute_disk_usage(uint64_t existing_disk, uint64_t file_size, uint64_t uncompressed_size) {
    uint64_t half = file_size / 2ULL;
    uint64_t est = (file_size <= (UINT64_MAX - half)) ? (file_size + half) : UINT64_MAX;
    uint64_t need = (uncompressed_size > est) ? uncompressed_size : est;
    return existing_disk > need ? existing_disk : need;
}

static inline int nuwa_dd_build_pod_buy_host(const char *pod_raw, char *out, size_t cap) {
    char digits[6];
    size_t nd = 0u;
    static const char k_sfx[] = "-buy.itunes.apple.com";
    if (out != NULL && cap > 0u) out[0] = '\0';
    if (pod_raw == NULL || out == NULL || cap < 26u) return 0;
    while (*pod_raw == ' ' || *pod_raw == '\t') ++pod_raw;
    if (*pod_raw == 'p' || *pod_raw == 'P') ++pod_raw;
    while (*pod_raw >= '0' && *pod_raw <= '9') {
        if (nd >= 4u) return 0;
        digits[nd++] = *pod_raw++;
    }
    while (*pod_raw == ' ' || *pod_raw == '\t') ++pod_raw;
    if (nd == 0u || digits[0] == '0' || *pod_raw != '\0') return 0;
    if (1u + nd + sizeof(k_sfx) > cap) return 0;
    out[0] = 'p';
    memcpy(out + 1u, digits, nd);
    memcpy(out + 1u + nd, k_sfx, sizeof(k_sfx));
    return nuwa_dd_is_buy_host(out);
}

static inline void nuwa_dd_extract_pod_tag(const char *buy_host, char *out, size_t cap) {
    size_t len, pfx_len;
    if (out == NULL || cap == 0u) return;
    out[0] = '\0';
    if (buy_host == NULL || !nuwa_dd_is_buy_host(buy_host)) {
        if (cap >= 5u) memcpy(out, "none", 5u);
        return;
    }
    if (nuwa_dd_str_eq_ci(buy_host, "buy.itunes.apple.com")) {
        if (cap >= 4u) memcpy(out, "buy", 4u);
        return;
    }
    len = strlen(buy_host);
    pfx_len = (len > 21u) ? (len - 21u) : 0u;
    if (pfx_len == 0u || pfx_len >= cap || pfx_len > 12u) {
        if (cap >= 5u) memcpy(out, "none", 5u);
        return;
    }
    for (size_t i = 0u; i < pfx_len; ++i) out[i] = (char)nuwa_dd_ascii_tolower((unsigned char)buy_host[i]);
    out[pfx_len] = '\0';
}

static inline int nuwa_dd_hex_nibble(unsigned char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static inline int nuwa_dd_parse_hw_tail4_hex(const char *raw, uint8_t tail4_out[4], char clean_out[41], size_t *hex_len_out) {
    static const char k_hex[] = "0123456789ABCDEF";
    uint8_t nibbles[40];
    size_t n = 0u, nbytes;
    if (clean_out != NULL) clean_out[0] = '\0';
    if (hex_len_out != NULL) *hex_len_out = 0u;
    if (raw == NULL) return 0;
    for (size_t i = 0u; raw[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)raw[i];
        int v;
        if (i >= 64u) return 0;
        if (c == ':' || c == '-') continue;
        v = nuwa_dd_hex_nibble(c);
        if (v < 0 || n >= 40u) return 0;
        nibbles[n++] = (uint8_t)v;
    }
    if (n != 12u && n != 24u && n != 32u && n != 40u) return 0;
    nbytes = n / 2u;
    for (size_t i = 0u; i < nbytes; ++i) {
        uint8_t b = (uint8_t)((nibbles[i * 2u] << 4) | nibbles[i * 2u + 1u]);
        if (clean_out != NULL) {
            clean_out[i * 2u] = k_hex[b >> 4];
            clean_out[i * 2u + 1u] = k_hex[b & 0x0fu];
        }
        if (tail4_out != NULL && i >= (nbytes - 4u)) {
            tail4_out[i - (nbytes - 4u)] = b;
        }
    }
    if (clean_out != NULL) clean_out[n] = '\0';
    if (hex_len_out != NULL) *hex_len_out = n;
    return 1;
}

static inline void nuwa_dd_build_serial_bytes_tail4(const uint8_t tail4[4], uint8_t out9[9]) {
    static const uint8_t k_prefix[5] = { 0x54u, 0xc8u, 0xb0u, 0xa9u, 0x88u };
    if (tail4 == NULL || out9 == NULL) return;
    memcpy(out9, k_prefix, 5u);
    memcpy(out9 + 5u, tail4, 4u);
}

static inline size_t nuwa_dd_combined_dp_len(size_t top_dp_len, size_t sinf_dp_len) {
    return (top_dp_len > 0u) ? top_dp_len : sinf_dp_len;
}

static inline int nuwa_dd_should_overwrite_buy_cookie(int is_buy_host, int has_existing_buy_cookie) {
    return is_buy_host != 0 || has_existing_buy_cookie == 0;
}

static inline int nuwa_fp_should_auto_enroll_online(int is_appstored, int armed, uint64_t dsid, int has_xtoken,
                                                     uint64_t done_dsid, uint64_t last_dsid,
                                                     int64_t now_ms, int64_t last_ms) {
    if (!is_appstored || armed || dsid == 0ULL || !has_xtoken) return 0;
    if (done_dsid == dsid) return 0;
    if (last_dsid == dsid && last_ms > 0LL && now_ms >= last_ms && (now_ms - last_ms) < 120000LL) return 0;
    return 1;
}

static inline int nuwa_fp_should_auto_enroll_twostep(int is_store_proc, int armed, uint64_t dsid,
                                                      uint64_t done_dsid, uint64_t last_dsid,
                                                      int64_t now_ms, int64_t last_ms) {
    if (!is_store_proc || armed || dsid == 0ULL) return 0;
    if (done_dsid == dsid) return 0;
    if (last_dsid == dsid && last_ms > 0LL && now_ms >= last_ms && (now_ms - last_ms) < 60000LL) return 0;
    return 1;
}

static inline uint32_t nuwa_dd_rotl32(uint32_t x, unsigned n) {
    return (x << n) | (x >> (32u - n));
}

static inline void nuwa_dd_sha1_block(uint32_t state[5], const uint8_t blk[64]) {
    uint32_t w[80], a, b, c, d, e;
    for (unsigned i = 0u; i < 16u; ++i) {
        w[i] = ((uint32_t)blk[i * 4u] << 24) | ((uint32_t)blk[i * 4u + 1u] << 16) |
               ((uint32_t)blk[i * 4u + 2u] << 8) | (uint32_t)blk[i * 4u + 3u];
    }
    for (unsigned i = 16u; i < 80u; ++i) {
        w[i] = nuwa_dd_rotl32(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
    }
    a = state[0]; b = state[1]; c = state[2]; d = state[3]; e = state[4];
    for (unsigned i = 0u; i < 80u; ++i) {
        uint32_t f, k, tmp;
        if (i < 20u) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
        else if (i < 40u) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
        else if (i < 60u) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
        tmp = nuwa_dd_rotl32(a, 5u) + f + e + k + w[i];
        e = d; d = c; c = nuwa_dd_rotl32(b, 30u); b = a; a = tmp;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}

static inline void nuwa_dd_sha1(const uint8_t *data, size_t len, uint8_t out20[20]) {
    uint32_t state[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
    uint8_t tail[128];
    size_t off = 0u, rem, padded;
    uint64_t bitlen;
    if (out20 == NULL) return;
    if (data == NULL) len = 0u;
    while (len - off >= 64u) { nuwa_dd_sha1_block(state, data + off); off += 64u; }
    memset(tail, 0, sizeof(tail));
    rem = len - off;
    if (rem > 0u) memcpy(tail, data + off, rem);
    tail[rem] = 0x80u;
    padded = (rem < 56u) ? 64u : 128u;
    bitlen = (uint64_t)len * 8ULL;
    for (unsigned i = 0u; i < 8u; ++i) tail[padded - 1u - i] = (uint8_t)((bitlen >> (i * 8u)) & 0xffu);
    nuwa_dd_sha1_block(state, tail);
    if (padded == 128u) nuwa_dd_sha1_block(state, tail + 64u);
    for (unsigned i = 0u; i < 5u; ++i) {
        out20[i * 4u] = (uint8_t)((state[i] >> 24) & 0xffu);
        out20[i * 4u + 1u] = (uint8_t)((state[i] >> 16) & 0xffu);
        out20[i * 4u + 2u] = (uint8_t)((state[i] >> 8) & 0xffu);
        out20[i * 4u + 3u] = (uint8_t)(state[i] & 0xffu);
    }
}

static inline int nuwa_fp_http_request_loopback(uint16_t port, const char *method, const char *path,
                                                const char *content_type, const uint8_t *req_body, size_t req_len,
                                                uint8_t *resp_out, size_t resp_cap, size_t *resp_len_out,
                                                uint32_t timeout_ms, int *http_status_out) {
    nuwa_fp_socket_t fd = NUWA_FP_INVALID_SOCKET;
    struct sockaddr_in address;
    char req_hdr[512];
    int hl;
    size_t used = 0u;
    int ok = 0;
    const char *sep;
#if defined(_WIN32)
    WSADATA wsa;
#endif
    if (resp_len_out != NULL) *resp_len_out = 0u;
    if (http_status_out != NULL) *http_status_out = 0;
    if (port == 0u || method == NULL || path == NULL || path[0] != '/' || resp_out == NULL || resp_cap < 32u) return 0;
    if (strchr(path, '\r') != NULL || strchr(path, '\n') != NULL) return 0;
#if defined(_WIN32)
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
#endif
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == NUWA_FP_INVALID_SOCKET) goto done;
    if (!nuwa_fp_socket_set_timeout(fd, timeout_ms)) goto done;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (;;) {
#if defined(_WIN32)
        if (connect(fd, (const struct sockaddr *)&address, (int)sizeof(address)) == 0) break;
        if (WSAGetLastError() != WSAEINTR) goto done;
#else
        if (connect(fd, (const struct sockaddr *)&address, (socklen_t)sizeof(address)) == 0) break;
        if (errno != EINTR) goto done;
#endif
    }
    hl = snprintf(req_hdr, sizeof(req_hdr),
                  "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n%s%s%sContent-Length: %zu\r\nConnection: close\r\n\r\n",
                  method, path, (unsigned)port,
                  content_type != NULL ? "Content-Type: " : "",
                  content_type != NULL ? content_type : "",
                  content_type != NULL ? "\r\n" : "",
                  req_len);
    if (hl <= 0 || (size_t)hl >= sizeof(req_hdr)) goto done;
    if (!nuwa_fp_socket_send_all(fd, req_hdr, (size_t)hl)) goto done;
    if (req_body != NULL && req_len > 0u && !nuwa_fp_socket_send_all(fd, (const char *)req_body, req_len)) goto done;
    for (;;) {
#if defined(_WIN32)
        int n = recv(fd, (char *)resp_out + used, (int)((resp_cap - used - 1u) > 0x7fffffffU ? 0x7fffffffU : resp_cap - used - 1u), 0);
        if (n == SOCKET_ERROR && WSAGetLastError() == WSAEINTR) continue;
        if (n == 0) break;
        if (n < 0) goto done;
#else
        ssize_t n = recv(fd, resp_out + used, resp_cap - used - 1u, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) break;
        if (n < 0) goto done;
#endif
        used += (size_t)n;
        if (used + 1u >= resp_cap) break;
    }
    resp_out[used] = 0u;
    if (used < 12u || memcmp(resp_out, "HTTP/1.", 7u) != 0) goto done;
    sep = strstr((const char *)resp_out, "\r\n\r\n");
    if (sep == NULL) goto done;
    if (http_status_out != NULL) {
        const char *sp = strchr((const char *)resp_out, ' ');
        if (sp == NULL || !isdigit((unsigned char)sp[1]) || !isdigit((unsigned char)sp[2]) || !isdigit((unsigned char)sp[3])) goto done;
        *http_status_out = (sp[1] - '0') * 100 + (sp[2] - '0') * 10 + (sp[3] - '0');
    }
    {
        size_t hdr_len = (size_t)((const uint8_t *)sep - resp_out) + 4u;
        size_t body_len = used - hdr_len;
        if (body_len > 0u) memmove(resp_out, resp_out + hdr_len, body_len);
        resp_out[body_len] = 0u;
        if (resp_len_out != NULL) *resp_len_out = body_len;
    }
    ok = 1;
done:
    if (fd != NUWA_FP_INVALID_SOCKET) NUWA_FP_CLOSE_SOCKET(fd);
#if defined(_WIN32)
    WSACleanup();
#endif
    return ok;
}

/*
 * Cross-sandbox armed probe: ask redwood_fpd how many FairPlay credentials are enrolled.
 * Sandboxed install/store processes (installd, appstored) are denied lstat() on the state-dir
 * armed marker and redwood_fpd itself is denied creating the apps-dir marker, so the loopback
 * status endpoint is the authoritative armed signal. Returns the credential count (>= 0) or -1
 * when the daemon is unreachable or the reply is malformed.
 */
static inline int nuwa_fp_parse_cred_count_json(const char *json) {
    const char *p;
    int value = 0;
    if (json == NULL) return -1;
    p = strstr(json, "\"cred_count\":");
    if (p == NULL) return -1;
    p += 13u;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p < '0' || *p > '9') return -1;
    while (*p >= '0' && *p <= '9') {
        if (value > 1000000) return -1;
        value = value * 10 + (*p - '0');
        ++p;
    }
    return value;
}

static inline int nuwa_fp_daemon_cred_count(uint32_t timeout_ms) {
    uint8_t resp[2048];
    size_t resp_len = 0u;
    int status = 0;
    if (!nuwa_fp_http_request_loopback((uint16_t)NUWA_FP_HTTP_PORT, "GET", "/v1/fairplay/status",
                                       NULL, NULL, 0u, resp, sizeof(resp), &resp_len,
                                       timeout_ms, &status)) return -1;
    if (status != 200 || resp_len == 0u) return -1;
    return nuwa_fp_parse_cred_count_json((const char *)resp);
}

#ifdef __cplusplus
}
#endif

#endif
