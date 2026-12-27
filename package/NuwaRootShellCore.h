// SPDX-License-Identifier: MIT
// Pure C11 protocol, framing, argument tokenizer, and auth helpers for unixnu-shd (package/NuwaRootShell.c).
// Shared between the arm64e iOS root daemon and package/tests/nuwa_root_shell_host.c.
//
// Wire protocol (TCP, default 127.0.0.1:2223 on nuwa iOS 18.6.2; 2222 is reserved for Dropbear):
//   server -> client: "__READY__ unixnu-shd/1 uid=<uid> gid=<gid> auth=<0|1>\n"
//   if auth=1: client sends "AUTH <token>\n"; server answers "__AUTH__ ok\n" or "__AUTH__ denied\n"
//   command:   one LF-terminated line (CRLF accepted); command output bytes are followed by
//              "__DONE__ <rc>\n" where <rc> is 0..255. Unknown commands return rc=127.
//   put <path> <nbytes>:
//              after the command line's terminating '\n', the client writes exactly <nbytes> raw
//              bytes (decimal uint64, at most NUWA_SH_MAX_PUT_BYTES = 64 MiB). The daemon reads
//              them from the same stream (including any bytes already buffered after the line),
//              writes <path> with O_TRUNC|O_CREAT 0644, emits "OK put <path> <nbytes>\n" and
//              "__DONE__ 0\n". A short read/read error closes the session. Use "mv" for atomic
//              replacement of an existing path after putting a temporary file.
//   Deploy built-ins:
//     mkdir -p <dir...>                     create directories, ignoring existing dirs
//     put <path> <nbytes>                   raw file upload as above
//     mv <src> <dst>                        rename() (same filesystem)
//     ln [-sf] <target> <link>              symlink (-s) or hardlink; -f unlinks existing link; -- ends options
//     symlink [-f] <target> <link>          symlink alias
//     chown [-R] <uid>[:<gid>] <path...>    lchown(); numeric or root/mobile/wheel/staff/_sshd
//     chmod <octal> <path...>               mode accepts 755 or 0o755; numeric/sticky bits allowed
//     rm [-rf] <path...>                    -r removes directory trees iteratively (never '/' or '.'/'..' components)
//     stat <path>                           lstat mode/octal/uid/gid/size/nlink
//     mkdir -p, chown -R and rm -r use heap path vectors, not recursion or large stack frames.
//   Everything is executed by the root daemon; this is a loopback-only administrative shell channel.
#ifndef NUWA_ROOT_SHELL_CORE_H
#define NUWA_ROOT_SHELL_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NUWA_SH_PROTOCOL_VERSION "1"
#define NUWA_SH_READY_BANNER "__READY__ unixnu-shd/" NUWA_SH_PROTOCOL_VERSION
#define NUWA_SH_DEFAULT_BIND "127.0.0.1"
#define NUWA_SH_DEFAULT_PORT 2223u
#define NUWA_SH_DEFAULT_MAX_CLIENTS 8u
#define NUWA_SH_MAX_CLIENTS_LIMIT 32u
#define NUWA_SH_DEFAULT_SESSION_TIMEOUT_SEC 0u
#define NUWA_SH_MAX_SESSION_TIMEOUT_SEC 86400u
#define NUWA_SH_MAX_LINE_BYTES 4096u
#define NUWA_SH_MAX_ARGS 32u
#define NUWA_SH_MAX_TOKEN_BYTES 128u
#define NUWA_SH_MAX_PUT_BYTES (64ULL * 1024ULL * 1024ULL)
#define NUWA_SH_DEFAULT_TOKEN_FILE "/private/var/ngpu/etc/shell.token"
#define NUWA_SH_READER_BUFFER 1024u
#define NUWA_SH_AUTH_OK_LINE "__AUTH__ ok\n"
#define NUWA_SH_AUTH_DENIED_LINE "__AUTH__ denied\n"
#define NUWA_SH_BUSY_LINE "__BUSY__ max_clients\n"

static inline int
nuwa_sh_ascii_tolower(int c)
{
    return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c;
}

static inline bool
nuwa_sh_secure_eq_n(const char *a, size_t alen, const char *b, size_t blen)
{
    if (a == NULL || b == NULL) return false;
    size_t diff = alen ^ blen;
    size_t n = alen > blen ? alen : blen;
    for (size_t i = 0u; i < n; i++) {
        unsigned char ca = i < alen ? (unsigned char)a[i] : 0u;
        unsigned char cb = i < blen ? (unsigned char)b[i] : 0u;
        diff |= (size_t)(ca ^ cb);
    }
    return diff == 0u;
}

static inline bool
nuwa_sh_secure_eq(const char *a, const char *b)
{
    if (a == NULL || b == NULL) return false;
    return nuwa_sh_secure_eq_n(a, strlen(a), b, strlen(b));
}

// A configured token must be printable non-whitespace ASCII (empty string disables auth).
static inline bool
nuwa_sh_token_is_valid(const char *token)
{
    if (token == NULL) return true;
    size_t len = 0u;
    for (const unsigned char *p = (const unsigned char *)token; *p != '\0'; p++, len++) {
        if (len >= NUWA_SH_MAX_TOKEN_BYTES) return false;
        if (*p <= 0x20u || *p == 0x7fu) return false;
    }
    return true;
}

typedef enum nuwa_sh_auth_result {
    NUWA_SH_AUTH_BAD_FORMAT = -1,
    NUWA_SH_AUTH_DENIED = 0,
    NUWA_SH_AUTH_OK = 1
} nuwa_sh_auth_result_t;

// Verify the first line of an authenticated session: "AUTH <token>" (case-insensitive keyword,
// surrounding horizontal whitespace ignored). The token itself never contains whitespace.
static inline nuwa_sh_auth_result_t
nuwa_sh_auth_verify(const char *line, const char *token)
{
    if (line == NULL || token == NULL || token[0] == '\0') return NUWA_SH_AUTH_DENIED;
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (nuwa_sh_ascii_tolower((unsigned char)p[0]) != 'a' ||
        nuwa_sh_ascii_tolower((unsigned char)p[1]) != 'u' ||
        nuwa_sh_ascii_tolower((unsigned char)p[2]) != 't' ||
        nuwa_sh_ascii_tolower((unsigned char)p[3]) != 'h') {
        return NUWA_SH_AUTH_BAD_FORMAT;
    }
    if (p[4] != ' ' && p[4] != '\t') return NUWA_SH_AUTH_BAD_FORMAT;
    p += 4;
    while (*p == ' ' || *p == '\t') p++;
    const char *start = p;
    while (*p != '\0') p++;
    const char *end = p;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
    if (end == start) return NUWA_SH_AUTH_BAD_FORMAT;
    size_t clen = (size_t)(end - start);
    if (clen != strlen(token)) return NUWA_SH_AUTH_DENIED;
    return nuwa_sh_secure_eq_n(start, clen, token, clen) ? NUWA_SH_AUTH_OK : NUWA_SH_AUTH_DENIED;
}

typedef struct nuwa_sh_reader {
    // fill returns > 0 bytes read, 0 on clean EOF, or -1 on I/O error.
    int (*fill)(void *ctx, unsigned char *buf, size_t cap);
    void *ctx;
    unsigned char buf[NUWA_SH_READER_BUFFER];
    size_t pos;
    size_t len;
} nuwa_sh_reader_t;

static inline void
nuwa_sh_reader_init(nuwa_sh_reader_t *r, int (*fill)(void *, unsigned char *, size_t), void *ctx)
{
    if (r == NULL) return;
    memset(r, 0, sizeof *r);
    r->fill = fill;
    r->ctx = ctx;
}

// Read one LF-terminated line, stripping the LF and an optional preceding CR.
// Returns 1 on a line (including an empty line), 0 on clean EOF before any byte,
// -1 if the line exceeds cap - 1 bytes (rest of stream remains unconsumed), -2 on error.
static inline int
nuwa_sh_read_line(nuwa_sh_reader_t *r, char *out, size_t cap, size_t *out_len)
{
    if (out_len != NULL) *out_len = 0u;
    if (r == NULL || out == NULL || cap == 0u || r->fill == NULL) return -2;
    size_t used = 0u;
    bool saw_any = false;
    for (;;) {
        if (r->pos < r->len) {
            const unsigned char *chunk = r->buf + r->pos;
            size_t avail = r->len - r->pos;
            const unsigned char *nl = memchr(chunk, '\n', avail);
            size_t take = nl != NULL ? (size_t)(nl - chunk) : avail;
            if (take > cap - 1u - used) return -1;
            if (take > 0u) {
                memcpy(out + used, chunk, take);
                used += take;
                saw_any = true;
            }
            r->pos += take;
            if (nl != NULL) {
                r->pos += 1u;
                if (used > 0u && out[used - 1u] == '\r') used -= 1u;
                out[used] = '\0';
                if (out_len != NULL) *out_len = used;
                return 1;
            }
            if (r->pos == r->len) {
                r->pos = 0u;
                r->len = 0u;
            }
            continue;
        }
        int n = r->fill(r->ctx, r->buf, sizeof r->buf);
        if (n < 0) return -2;
        if (n == 0) {
            if (!saw_any && used == 0u) {
                out[0] = '\0';
                return 0;
            }
            if (used > 0u && out[used - 1u] == '\r') used -= 1u;
            out[used] = '\0';
            if (out_len != NULL) *out_len = used;
            return 1;
        }
        if ((size_t)n > sizeof r->buf) return -2;
        r->pos = 0u;
        r->len = (size_t)n;
    }
}

// Read exactly len bytes, consuming any bytes already buffered by nuwa_sh_read_line.
// Returns 0 on success, -1 on unexpected EOF, -2 on invalid arguments or I/O error.
static inline int
nuwa_sh_read_exact(nuwa_sh_reader_t *r, unsigned char *out, size_t len)
{
    if (r == NULL || (out == NULL && len > 0u) || r->fill == NULL) return -2;
    size_t got = 0u;
    while (got < len) {
        if (r->pos < r->len) {
            size_t avail = r->len - r->pos;
            size_t take = len - got < avail ? len - got : avail;
            memcpy(out + got, r->buf + r->pos, take);
            r->pos += take;
            got += take;
            if (r->pos == r->len) {
                r->pos = 0u;
                r->len = 0u;
            }
            continue;
        }
        int n = r->fill(r->ctx, r->buf, sizeof r->buf);
        if (n < 0) return -2;
        if (n == 0) return -1;
        if ((size_t)n > sizeof r->buf) return -2;
        r->pos = 0u;
        r->len = (size_t)n;
    }
    return 0;
}

typedef struct nuwa_sh_writer {
    // write must send all len bytes and return 0, or return -1 on I/O error.
    int (*write)(void *ctx, const unsigned char *buf, size_t len);
    void *ctx;
} nuwa_sh_writer_t;

static inline bool
nuwa_sh_writer_write(nuwa_sh_writer_t *w, const void *data, size_t len)
{
    if (w == NULL || w->write == NULL) return false;
    if (len == 0u) return true;
    return w->write(w->ctx, (const unsigned char *)data, len) == 0;
}

static inline bool
nuwa_sh_writer_str(nuwa_sh_writer_t *w, const char *s)
{
    return s != NULL && nuwa_sh_writer_write(w, s, strlen(s));
}

static inline bool
nuwa_sh_send_ready(nuwa_sh_writer_t *w, unsigned long uid, unsigned long gid, bool auth_required)
{
    char line[128];
    int n = snprintf(line, sizeof line, NUWA_SH_READY_BANNER " uid=%lu gid=%lu auth=%u\n",
                     uid, gid, auth_required ? 1u : 0u);
    if (n <= 0 || (size_t)n >= sizeof line) return false;
    return nuwa_sh_writer_write(w, line, (size_t)n);
}

static inline bool
nuwa_sh_send_auth(nuwa_sh_writer_t *w, bool ok)
{
    return nuwa_sh_writer_str(w, ok ? NUWA_SH_AUTH_OK_LINE : NUWA_SH_AUTH_DENIED_LINE);
}

static inline bool
nuwa_sh_send_done(nuwa_sh_writer_t *w, int rc)
{
    char line[32];
    int n = snprintf(line, sizeof line, "__DONE__ %d\n", rc);
    if (n <= 0 || (size_t)n >= sizeof line) return false;
    return nuwa_sh_writer_write(w, line, (size_t)n);
}

// Split a mutable command line in-place into argv tokens (space/tab separated, single/double
// quotes, and backslash escapes outside single quotes). argv must hold max_args + 1 pointers.
// Returns 0 on success, -1 on too many arguments, -2 on unterminated quote/trailing backslash.
static inline int
nuwa_sh_split_args(char *line, char **argv, size_t max_args, size_t *argc_out)
{
    if (argc_out != NULL) *argc_out = 0u;
    if (line == NULL || argv == NULL || max_args == 0u || argc_out == NULL) return -2;
    size_t argc = 0u;
    char *p = line;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (*p == '\0') break;
        if (argc >= max_args) return -1;
        char *dst = p;
        argv[argc++] = dst;
        bool in_single = false;
        bool in_double = false;
        bool done = false;
        while (!done) {
            char c = *p;
            if (c == '\0') {
                if (in_single || in_double) return -2;
                done = true;
            } else if (!in_single && !in_double && (c == ' ' || c == '\t' || c == '\r' || c == '\n')) {
                p++;
                done = true;
            } else if (!in_double && c == '\'') {
                in_single = !in_single;
                p++;
            } else if (!in_single && c == '"') {
                in_double = !in_double;
                p++;
            } else if (!in_single && c == '\\') {
                p++;
                if (*p == '\0') return -2;
                *dst++ = *p++;
            } else {
                *dst++ = c;
                p++;
            }
        }
        *dst = '\0';
    }
    argv[argc] = NULL;
    *argc_out = argc;
    return 0;
}

static inline bool
nuwa_sh_parse_u64_dec(const char *s, uint64_t *out)
{
    if (out != NULL) *out = 0ULL;
    if (s == NULL || *s == '\0') return false;
    uint64_t val = 0ULL;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
        uint64_t d = (uint64_t)(*p - '0');
        if (val > (UINT64_MAX - d) / 10ULL) return false;
        val = val * 10ULL + d;
    }
    if (out != NULL) *out = val;
    return true;
}

static inline bool
nuwa_sh_parse_port(const char *s, uint16_t *out)
{
    if (out != NULL) *out = 0u;
    uint64_t v = 0ULL;
    if (!nuwa_sh_parse_u64_dec(s, &v) || v == 0ULL || v > 65535ULL) return false;
    if (out != NULL) *out = (uint16_t)v;
    return true;
}

static inline bool
nuwa_sh_parse_octal_mode(const char *s, uint32_t *out)
{
    if (out != NULL) *out = 0u;
    if (s == NULL || *s == '\0') return false;
    if (s[0] == '0' && (s[1] == 'o' || s[1] == 'O')) s += 2;
    if (*s == '\0') return false;
    uint32_t val = 0u;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '7') return false;
        uint32_t d = (uint32_t)(*p - '0');
        if (val > (07777u - d) / 8u) return false;
        val = val * 8u + d;
    }
    if (out != NULL) *out = val;
    return true;
}

static inline bool
nuwa_sh_parse_uid_or_name(const char *s, size_t len, int64_t *out)
{
    if (out != NULL) *out = -1;
    if (s == NULL || len == 0u) return false;
    if ((len == 4u && strncmp(s, "root", 4u) == 0) || (len == 5u && strncmp(s, "wheel", 5u) == 0)) {
        if (out != NULL) *out = 0;
        return true;
    }
    if (len == 6u && strncmp(s, "mobile", 6u) == 0) {
        if (out != NULL) *out = 501;
        return true;
    }
    if (len == 5u && strncmp(s, "staff", 5u) == 0) {
        if (out != NULL) *out = 20;
        return true;
    }
    if (len == 5u && strncmp(s, "_sshd", 5u) == 0) {
        if (out != NULL) *out = 75;
        return true;
    }
    uint64_t val = 0ULL;
    for (size_t i = 0u; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        uint64_t d = (uint64_t)(s[i] - '0');
        if (val > (UINT64_MAX - d) / 10ULL) return false;
        val = val * 10ULL + d;
    }
    if (val > 0xffffffffULL) return false;
    if (out != NULL) *out = (int64_t)val;
    return true;
}

// Parse chown-style "uid[:gid]" / "uid.gid" (numeric or root/mobile/staff/wheel/_sshd).
// Either side may be omitted (":gid" or "uid:"); omitted sides produce -1 ("unchanged").
// Returns false for empty specs, unknown names, or values above 32 bits.
static inline bool
nuwa_sh_parse_owner_spec(const char *spec, int64_t *uid_out, int64_t *gid_out)
{
    if (uid_out != NULL) *uid_out = -1;
    if (gid_out != NULL) *gid_out = -1;
    if (spec == NULL || *spec == '\0') return false;
    const char *sep = strchr(spec, ':');
    if (sep == NULL) sep = strchr(spec, '.');
    if (sep == NULL) {
        int64_t uid = -1;
        if (!nuwa_sh_parse_uid_or_name(spec, strlen(spec), &uid)) return false;
        if (uid_out != NULL) *uid_out = uid;
        return true;
    }
    if (strchr(sep + 1, ':') != NULL || strchr(sep + 1, '.') != NULL) return false;
    int64_t uid = -1;
    int64_t gid = -1;
    size_t ulen = (size_t)(sep - spec);
    size_t glen = strlen(sep + 1);
    if (ulen == 0u && glen == 0u) return false;
    if (ulen > 0u && !nuwa_sh_parse_uid_or_name(spec, ulen, &uid)) return false;
    if (glen > 0u && !nuwa_sh_parse_uid_or_name(sep + 1, glen, &gid)) return false;
    if (uid_out != NULL) *uid_out = uid;
    if (gid_out != NULL) *gid_out = gid;
    return true;
}

// Recursive rm/chown must never accept an empty/all-slash path or any "." / ".."
// component: otherwise a path such as "/private/var/jb/.." would walk out of the
// requested subtree and delete or re-own its parent.
static inline bool
nuwa_sh_recursive_path_forbidden(const char *path)
{
    if (path == NULL || path[0] == '\0') return true;
    bool any = false;
    const char *p = path;
    while (*p != '\0') {
        while (*p == '/') p++;
        if (*p == '\0') break;
        any = true;
        const char *start = p;
        while (*p != '\0' && *p != '/') p++;
        size_t len = (size_t)(p - start);
        if ((len == 1u && start[0] == '.') ||
            (len == 2u && start[0] == '.' && start[1] == '.')) {
            return true;
        }
    }
    return !any;
}

static inline size_t
nuwa_sh_base64_encode(const unsigned char *src, size_t len, char *out, size_t cap)
{
    static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (out == NULL || cap == 0u) return 0u;
    size_t need = ((len + 2u) / 3u) * 4u;
    if (need + 1u > cap) return 0u;
    size_t j = 0u;
    for (size_t i = 0u; i < len; i += 3u) {
        uint32_t v = (uint32_t)src[i] << 16u;
        if (i + 1u < len) v |= (uint32_t)src[i + 1u] << 8u;
        if (i + 2u < len) v |= (uint32_t)src[i + 2u];
        out[j++] = kB64[(v >> 18u) & 0x3fu];
        out[j++] = kB64[(v >> 12u) & 0x3fu];
        out[j++] = (i + 1u < len) ? kB64[(v >> 6u) & 0x3fu] : '=';
        out[j++] = (i + 2u < len) ? kB64[v & 0x3fu] : '=';
    }
    out[j] = '\0';
    return j;
}

#endif /* NUWA_ROOT_SHELL_CORE_H */
