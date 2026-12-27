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
#define NUWA_FP_HTTP_HOST "127.0.0.1"
#define NUWA_FP_HTTP_PORT 19837u
#define NUWA_FP_HTTP_TIMEOUT_MS 5000u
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

static inline int nuwa_fp_format_sinf_path(uint64_t item_id, char *out, size_t capacity) {
    int n;
    if (item_id == 0u || out == NULL || capacity == 0u) return 0;
    n = snprintf(out, capacity, NUWA_FP_SINF_DIR "/rw_sinf_%" PRIu64 ".bin", item_id);
    return n > 0 && (size_t)n < capacity;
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

#ifdef __cplusplus
}
#endif

#endif
