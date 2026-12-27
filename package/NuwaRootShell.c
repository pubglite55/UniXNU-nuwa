// SPDX-License-Identifier: MIT
// unixnu-shd: root loopback TCP shell daemon for nuwa iOS 18.6.2 (label org.unixnu.shell).
//
// Stock iOS 18.6.2 22G100 has no /bin/sh, /usr/bin/ls, /usr/bin/cat, or sshd. This daemon therefore
// provides a small built-in command set (ls/cat/stat/mkdir/rm/chmod/put/...) plus exec and PTY
// shell spawning when a shell is installed under /private/var/jb or elsewhere.
//
// Listens on 127.0.0.1:2223 by default (override with --port/--bind or UNIXNU_SHELL_PORT/UNIXNU_SHELL_BIND).
// Port 2222 is left free for the bootstrap Dropbear listener.
// Optional fixed token auth: --token, --token-file, UNIXNU_SHELL_TOKEN, or /private/var/ngpu/etc/shell.token
// (empty token disables auth; loopback-only binding avoids LAN exposure).
// Each accepted connection runs in its own pthread session so disconnects, blocking exec calls, and
// multiple clients are isolated without fork(); external programs use posix_spawn. Large buffers are
// heap-allocated to keep stack frames shallow.

#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include "NuwaRootShellCore.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <dlfcn.h>
#include <os/log.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 1024
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

#define NUWA_SH_LOG_TAG "org.unixnu.shell"

typedef struct unixnu_sh_config {
    char bind_addr[INET_ADDRSTRLEN];
    uint16_t port;
    char token[NUWA_SH_MAX_TOKEN_BYTES + 1u];
    bool auth_required;
    char shell_path[PATH_MAX];
    size_t max_clients;
    size_t session_timeout_sec;
} unixnu_sh_config_t;

typedef struct client {
    int fd;
    const unixnu_sh_config_t *cfg;
    nuwa_sh_reader_t reader;
    nuwa_sh_writer_t writer;
    bool io_error;
} client_t;

typedef struct pty_bridge {
    unsigned char c2p[4096];
    size_t c2p_len;
    unsigned char p2c[4096];
    size_t p2c_len;
} pty_bridge_t;

static unixnu_sh_config_t g_cfg;
static volatile sig_atomic_t g_stop = 0;
static pthread_mutex_t g_sessions_lock = PTHREAD_MUTEX_INITIALIZER;
static size_t g_active_sessions = 0u;
static pthread_mutex_t g_exec_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_exec_pids[NUWA_SH_MAX_CLIENTS_LIMIT];
static pthread_mutex_t g_env_lock = PTHREAD_MUTEX_INITIALIZER;

#ifdef __APPLE__
static os_log_t g_os_log;
#endif

#if defined(__GNUC__) || defined(__clang__)
#define NUWA_SH_PRINTF_LIKE(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define NUWA_SH_PRINTF_LIKE(fmt_idx, arg_idx)
#endif

static void sh_log(const char *fmt, ...) NUWA_SH_PRINTF_LIKE(1, 2);
static void sh_log_info(const char *fmt, ...) NUWA_SH_PRINTF_LIKE(1, 2);

static void
sh_log_emit(bool is_error, const char *fmt, va_list ap)
{
    char msg[384];
    int n = vsnprintf(msg, sizeof msg, fmt, ap);
    if (n < 0) return;
    msg[sizeof msg - 1u] = '\0';
#ifdef __APPLE__
    if (g_os_log != NULL) {
        if (is_error) os_log_error(g_os_log, "[%{public}s] %{public}s", NUWA_SH_LOG_TAG, msg);
        else os_log_info(g_os_log, "[%{public}s] %{public}s", NUWA_SH_LOG_TAG, msg);
    }
#else
    (void)is_error;
    fprintf(stderr, "[%s] %s\n", NUWA_SH_LOG_TAG, msg);
#endif
}

static void
sh_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sh_log_emit(true, fmt, ap);
    va_end(ap);
}

static void
sh_log_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    sh_log_emit(false, fmt, ap);
    va_end(ap);
}

static void
sh_log_init(void)
{
#ifdef __APPLE__
    g_os_log = os_log_create(NUWA_SH_LOG_TAG, "daemon");
#endif
}

static bool
copy_str(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0u || src == NULL) return false;
    size_t n = strlen(src);
    if (n >= cap) return false;
    memcpy(dst, src, n + 1u);
    return true;
}

static char *
dup_str(const char *s)
{
    if (s == NULL) return NULL;
    size_t n = strlen(s) + 1u;
    char *p = malloc(n);
    if (p != NULL) memcpy(p, s, n);
    return p;
}

static void
sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    (void)nanosleep(&ts, NULL);
}

typedef struct path_vec {
    char **items;
    size_t len;
    size_t cap;
} path_vec_t;

static void
path_vec_clear(path_vec_t *v)
{
    if (v->items != NULL) {
        for (size_t i = 0u; i < v->len; i++) free(v->items[i]);
        free(v->items);
    }
    v->items = NULL;
    v->len = 0u;
    v->cap = 0u;
}

static bool
path_vec_push_owned(path_vec_t *v, char *owned)
{
    if (owned == NULL) return false;
    if (v->len == v->cap) {
        size_t next = v->cap == 0u ? 64u : v->cap * 2u;
        if (next < v->cap) {
            free(owned);
            return false;
        }
        char **items = realloc(v->items, next * sizeof *items);
        if (items == NULL) {
            free(owned);
            return false;
        }
        v->items = items;
        v->cap = next;
    }
    v->items[v->len++] = owned;
    return true;
}

static bool
path_vec_push_copy(path_vec_t *v, const char *s)
{
    return path_vec_push_owned(v, dup_str(s));
}

static char *
path_join_child(const char *dir, const char *name)
{
    size_t dl = strlen(dir);
    size_t nl = strlen(name);
    bool slash = dl > 0u && dir[dl - 1u] == '/';
    size_t need = dl + (slash ? 0u : 1u) + nl + 1u;
    char *out = malloc(need);
    if (out == NULL) return NULL;
    memcpy(out, dir, dl);
    size_t pos = dl;
    if (!slash) out[pos++] = '/';
    memcpy(out + pos, name, nl);
    out[pos + nl] = '\0';
    return out;
}

// Iteratively collect root and all descendants (pre-order, heap vector, never follows symlinks).
static int
collect_tree(const char *root, path_vec_t *out)
{
    if (!path_vec_push_copy(out, root)) {
        errno = ENOMEM;
        return -1;
    }
    for (size_t i = 0u; i < out->len; i++) {
        struct stat st;
        if (lstat(out->items[i], &st) != 0) return -1;
        if (!S_ISDIR(st.st_mode)) continue;
        DIR *dir = opendir(out->items[i]);
        if (dir == NULL) return -1;
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char *child = path_join_child(out->items[i], de->d_name);
            if (child == NULL) {
                closedir(dir);
                errno = ENOMEM;
                return -1;
            }
            if (!path_vec_push_owned(out, child)) {
                closedir(dir);
                errno = ENOMEM;
                return -1;
            }
        }
        closedir(dir);
    }
    return 0;
}

static bool
recursive_path_forbidden(const char *p)
{
    return nuwa_sh_recursive_path_forbidden(p);
}

static void
on_stop_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void
set_socket_flags(int fd)
{
    if (fd < 0) return;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
#ifdef TCP_NODELAY
    int nodelay = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof nodelay);
#endif
}

static int
set_nonblock(int fd, bool on)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    if (on) flags |= O_NONBLOCK;
    else flags &= ~O_NONBLOCK;
    return fcntl(fd, F_SETFL, flags);
}

static int
fd_write_all(int fd, const unsigned char *buf, size_t len)
{
    size_t off = 0u;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            if (poll(&pfd, 1, 1000) > 0) continue;
            return -1;
        }
        return -1;
    }
    return 0;
}

static int
fd_writer_cb(void *ctx, const unsigned char *buf, size_t len)
{
    int fd = *(const int *)ctx;
    return fd_write_all(fd, buf, len);
}

static int
wait_readable_timeout(int fd, size_t timeout_sec)
{
    if (timeout_sec == 0u) return 1;
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int ms = timeout_sec > (size_t)(INT_MAX / 1000) ? INT_MAX : (int)(timeout_sec * 1000u);
    for (;;) {
        int pr = poll(&pfd, 1, ms);
        if (pr < 0 && errno == EINTR) continue;
        if (pr < 0) return -1;
        return pr == 0 ? 0 : 1;
    }
}

static int
client_fill(void *ctx, unsigned char *buf, size_t cap)
{
    client_t *c = ctx;
    for (;;) {
        int ready = wait_readable_timeout(c->fd, c->cfg != NULL ? c->cfg->session_timeout_sec : 0u);
        if (ready == 0) {
            sh_log_info("session idle timeout after %u s", (unsigned)c->cfg->session_timeout_sec);
            return 0;
        }
        if (ready < 0) return -1;
        ssize_t n = read(c->fd, buf, cap);
        if (n >= 0) {
            if ((unsigned long long)n > (unsigned long long)INT_MAX) return -1;
            return (int)n;
        }
        if (errno == EINTR) continue;
        return -1;
    }
}

static int
client_writer_cb(void *ctx, const unsigned char *buf, size_t len)
{
    client_t *c = ctx;
    if (c->io_error) return -1;
    int r = fd_write_all(c->fd, buf, len);
    if (r != 0) c->io_error = true;
    return r;
}

static bool
client_send(client_t *c, const void *data, size_t len)
{
    return nuwa_sh_writer_write(&c->writer, data, len);
}

static bool
client_send_str(client_t *c, const char *s)
{
    return nuwa_sh_writer_str(&c->writer, s);
}

static bool client_send_fmt(client_t *c, const char *fmt, ...) NUWA_SH_PRINTF_LIKE(2, 3);

static bool
client_send_fmt(client_t *c, const char *fmt, ...)
{
    if (c->io_error) return false;
    char small[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    if (n < 0) return false;
    if ((size_t)n < sizeof small) return client_send(c, small, (size_t)n);
    char *big = malloc((size_t)n + 1u);
    if (big == NULL) return false;
    va_start(ap, fmt);
    int m = vsnprintf(big, (size_t)n + 1u, fmt, ap);
    va_end(ap);
    bool ok = m == n && client_send(c, big, (size_t)n);
    free(big);
    return ok;
}

static int
option_value(int argc, char **argv, int *index, const char *name, const char **value)
{
    const char *arg = argv[*index];
    size_t n = strlen(name);
    if (strcmp(arg, name) == 0) {
        if (*index + 1 >= argc) return -1;
        *index += 1;
        *value = argv[*index];
        return 1;
    }
    if (strncmp(arg, name, n) == 0 && arg[n] == '=') {
        *value = arg + n + 1u;
        return 1;
    }
    return 0;
}

static void
print_usage(FILE *out)
{
    fprintf(out,
        "usage: unixnu-shd [--port N] [--bind IP] [--token TOKEN | --token-file PATH]\n"
        "                  [--shell PATH] [--max-clients N] [--session-timeout SEC]\n"
        "                  [--version] [--help]\n"
        "defaults: bind=127.0.0.1 port=2223 max-clients=8 auth=disabled session-timeout=0\n");
}

static int
read_token_file(const char *path, char *out, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[NUWA_SH_MAX_TOKEN_BYTES + 8u];
    ssize_t n = read(fd, buf, sizeof buf - 1u);
    close(fd);
    if (n <= 0) return 0;
    if ((size_t)n == sizeof buf - 1u && buf[n - 1] != '\n' && buf[n - 1] != '\r') return -1;
    buf[n] = '\0';
    size_t len = 0u;
    while (len < (size_t)n && buf[len] != '\n' && buf[len] != '\r' && buf[len] != '\0') len++;
    while (len > 0u && (buf[len - 1u] == ' ' || buf[len - 1u] == '\t')) len--;
    if (len == 0u || len > NUWA_SH_MAX_TOKEN_BYTES || len >= cap) return -1;
    memcpy(out, buf, len);
    out[len] = '\0';
    return 1;
}

static bool
load_config(int argc, char **argv)
{
    memset(&g_cfg, 0, sizeof g_cfg);
    if (!copy_str(g_cfg.bind_addr, sizeof g_cfg.bind_addr, NUWA_SH_DEFAULT_BIND)) return false;
    g_cfg.port = NUWA_SH_DEFAULT_PORT;
    g_cfg.max_clients = NUWA_SH_DEFAULT_MAX_CLIENTS;
    g_cfg.session_timeout_sec = NUWA_SH_DEFAULT_SESSION_TIMEOUT_SEC;

    const char *env = getenv("UNIXNU_SHELL_PORT");
    if (env == NULL) env = getenv("NUWA_SHELL_PORT");
    if (env != NULL && env[0] != '\0') {
        uint16_t p = 0u;
        if (nuwa_sh_parse_port(env, &p)) g_cfg.port = p;
        else sh_log("ignoring invalid port in environment");
    }

    env = getenv("UNIXNU_SHELL_BIND");
    if (env == NULL) env = getenv("NUWA_SHELL_BIND");
    if (env != NULL && env[0] != '\0') {
        struct in_addr addr;
        if (inet_pton(AF_INET, env, &addr) == 1 && copy_str(g_cfg.bind_addr, sizeof g_cfg.bind_addr, env)) {
            /* applied */
        } else {
            sh_log("ignoring invalid bind address in environment");
        }
    }

    env = getenv("UNIXNU_SHELL_MAX_CLIENTS");
    if (env == NULL) env = getenv("NUWA_SHELL_MAX_CLIENTS");
    if (env != NULL && env[0] != '\0') {
        uint64_t v = 0u;
        if (nuwa_sh_parse_u64_dec(env, &v) && v >= 1u && v <= NUWA_SH_MAX_CLIENTS_LIMIT) {
            g_cfg.max_clients = (size_t)v;
        } else {
            sh_log("ignoring invalid max-clients in environment");
        }
    }

    env = getenv("UNIXNU_SHELL_PATH");
    if (env == NULL) env = getenv("NUWA_SHELL_PATH");
    if (env != NULL && env[0] != '\0' && !copy_str(g_cfg.shell_path, sizeof g_cfg.shell_path, env)) {
        sh_log("shell path from environment is too long");
        return false;
    }

    env = getenv("UNIXNU_SHELL_SESSION_TIMEOUT");
    if (env == NULL) env = getenv("NUWA_SHELL_SESSION_TIMEOUT");
    if (env != NULL && env[0] != '\0') {
        uint64_t v = 0u;
        if (nuwa_sh_parse_u64_dec(env, &v) && v <= NUWA_SH_MAX_SESSION_TIMEOUT_SEC) {
            g_cfg.session_timeout_sec = (size_t)v;
        } else {
            sh_log("ignoring invalid session timeout in environment");
        }
    }

    bool token_set = false;
    env = getenv("UNIXNU_SHELL_TOKEN");
    if (env == NULL) env = getenv("NUWA_SHELL_TOKEN");
    if (env != NULL && env[0] != '\0') {
        if (!copy_str(g_cfg.token, sizeof g_cfg.token, env) || !nuwa_sh_token_is_valid(g_cfg.token)) {
            sh_log("invalid token in environment");
            return false;
        }
        token_set = true;
    }

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        const char *val = NULL;
        int m = 0;
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(stdout);
            exit(0);
        }
        if (strcmp(arg, "--version") == 0) {
            printf("unixnu-shd %s (%s)\n", NUWA_SH_PROTOCOL_VERSION, NUWA_SH_LOG_TAG);
            exit(0);
        }
        if ((m = option_value(argc, argv, &i, "--port", &val)) != 0) {
            if (m < 0 || !nuwa_sh_parse_port(val, &g_cfg.port)) {
                sh_log("invalid --port");
                return false;
            }
        } else if ((m = option_value(argc, argv, &i, "--bind", &val)) != 0) {
            struct in_addr addr;
            if (m < 0 || inet_pton(AF_INET, val, &addr) != 1 ||
                !copy_str(g_cfg.bind_addr, sizeof g_cfg.bind_addr, val)) {
                sh_log("invalid --bind");
                return false;
            }
        } else if ((m = option_value(argc, argv, &i, "--token", &val)) != 0) {
            if (m < 0 || !copy_str(g_cfg.token, sizeof g_cfg.token, val) ||
                !nuwa_sh_token_is_valid(g_cfg.token)) {
                sh_log("invalid --token");
                return false;
            }
            token_set = true;
        } else if ((m = option_value(argc, argv, &i, "--token-file", &val)) != 0) {
            if (m < 0) {
                sh_log("missing --token-file value");
                return false;
            }
            int r = read_token_file(val, g_cfg.token, sizeof g_cfg.token);
            if (r != 1) {
                sh_log("cannot read valid token from --token-file");
                return false;
            }
            token_set = true;
        } else if ((m = option_value(argc, argv, &i, "--shell", &val)) != 0) {
            if (m < 0 || !copy_str(g_cfg.shell_path, sizeof g_cfg.shell_path, val)) {
                sh_log("invalid --shell path");
                return false;
            }
        } else if ((m = option_value(argc, argv, &i, "--max-clients", &val)) != 0) {
            uint64_t v = 0u;
            if (m < 0 || !nuwa_sh_parse_u64_dec(val, &v) || v < 1u || v > NUWA_SH_MAX_CLIENTS_LIMIT) {
                sh_log("invalid --max-clients");
                return false;
            }
            g_cfg.max_clients = (size_t)v;
        } else if ((m = option_value(argc, argv, &i, "--session-timeout", &val)) != 0) {
            uint64_t v = 0u;
            if (m < 0 || !nuwa_sh_parse_u64_dec(val, &v) || v > NUWA_SH_MAX_SESSION_TIMEOUT_SEC) {
                sh_log("invalid --session-timeout");
                return false;
            }
            g_cfg.session_timeout_sec = (size_t)v;
        } else {
            sh_log("unknown option");
            return false;
        }
    }

    if (!token_set) {
        int r = read_token_file(NUWA_SH_DEFAULT_TOKEN_FILE, g_cfg.token, sizeof g_cfg.token);
        if (r < 0) sh_log("ignoring invalid default token file");
    }
    if (!nuwa_sh_token_is_valid(g_cfg.token)) {
        sh_log("invalid token");
        return false;
    }
    g_cfg.auth_required = g_cfg.token[0] != '\0';

    (void)unsetenv("UNIXNU_SHELL_TOKEN");
    (void)unsetenv("NUWA_SHELL_TOKEN");
    (void)setenv("PATH", "/private/var/jb/usr/bin:/private/var/jb/bin:/usr/bin:/bin:/usr/sbin:/sbin", 1);
    if (getenv("HOME") == NULL) (void)setenv("HOME", "/private/var/root", 1);
    return true;
}

static void
format_mode(mode_t mode, char out[11])
{
    char type = '?';
    if (S_ISREG(mode)) type = '-';
    else if (S_ISDIR(mode)) type = 'd';
    else if (S_ISLNK(mode)) type = 'l';
    else if (S_ISCHR(mode)) type = 'c';
    else if (S_ISBLK(mode)) type = 'b';
    else if (S_ISFIFO(mode)) type = 'p';
    else if (S_ISSOCK(mode)) type = 's';
    static const char rwx[10] = "rwxrwxrwx";
    static const mode_t bits[9] = {
        S_IRUSR, S_IWUSR, S_IXUSR,
        S_IRGRP, S_IWGRP, S_IXGRP,
        S_IROTH, S_IWOTH, S_IXOTH
    };
    out[0] = type;
    for (int i = 0; i < 9; i++) out[1 + i] = (mode & bits[i]) != 0 ? rwx[i] : '-';
    out[10] = '\0';
}

static int
do_ls_one(client_t *c, bool long_fmt, bool show_all, const char *path)
{
    struct stat st;
    if (lstat(path, &st) == 0 && !S_ISDIR(st.st_mode)) {
        if (long_fmt) {
            char ms[11];
            format_mode(st.st_mode, ms);
            return client_send_fmt(c, "%s %8llu %s\n", ms, (unsigned long long)st.st_size, path) ? 0 : 1;
        }
        return client_send_fmt(c, "%s\n", path) ? 0 : 1;
    }
    DIR *dir = opendir(path);
    if (dir == NULL) {
        (void)client_send_fmt(c, "ERR ls: %s: %s\n", path, strerror(errno));
        return 1;
    }
    int rc = 0;
    size_t plen = strlen(path);
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        const char *name = de->d_name;
        if (!show_all && (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)) continue;
        if (!long_fmt) {
            if (!client_send_fmt(c, "%s\n", name)) { rc = 1; break; }
            continue;
        }
        size_t nlen = strlen(name);
        size_t need = plen + nlen + 2u;
        char *full = malloc(need);
        if (full == NULL) {
            (void)client_send_str(c, "ERR ls: out of memory\n");
            rc = 1;
            break;
        }
        size_t pos = plen;
        memcpy(full, path, plen);
        if (pos == 0u || full[pos - 1u] != '/') full[pos++] = '/';
        memcpy(full + pos, name, nlen);
        full[pos + nlen] = '\0';
        struct stat est;
        char ms[11];
        format_mode(0, ms);
        unsigned long long size = 0ULL;
        if (lstat(full, &est) == 0) {
            format_mode(est.st_mode, ms);
            size = (unsigned long long)est.st_size;
        }
        free(full);
        if (!client_send_fmt(c, "%s %8llu %s\n", ms, size, name)) { rc = 1; break; }
    }
    closedir(dir);
    return rc;
}

static int
cmd_ls(client_t *c, int argc, char **argv)
{
    bool lflag = false;
    bool aflag = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        for (const char *p = argv[i] + 1; *p != '\0'; p++) {
            if (*p == 'l') lflag = true;
            else if (*p == 'a') aflag = true;
            else {
                (void)client_send_fmt(c, "ERR usage: ls [-la] [path...]\n");
                return 2;
            }
        }
        i++;
    }
    if (i >= argc) return do_ls_one(c, lflag, aflag, ".");
    int rc = 0;
    for (; i < argc; i++) {
        if (do_ls_one(c, lflag, aflag, argv[i]) != 0) rc = 1;
    }
    return rc;
}

static int
cmd_cat(client_t *c, int argc, char **argv)
{
    if (argc < 2) {
        (void)client_send_fmt(c, "ERR usage: cat <path...>\n");
        return 2;
    }
    unsigned char *buf = malloc(8192u);
    if (buf == NULL) {
        (void)client_send_str(c, "ERR cat: out of memory\n");
        return 1;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            (void)client_send_fmt(c, "ERR cat: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        for (;;) {
            ssize_t n = read(fd, buf, 8192u);
            if (n > 0) {
                if (!client_send(c, buf, (size_t)n)) { rc = 1; break; }
            } else if (n == 0) {
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                (void)client_send_fmt(c, "ERR cat: %s: %s\n", argv[i], strerror(errno));
                rc = 1;
                break;
            }
        }
        close(fd);
        if (c->io_error) break;
    }
    free(buf);
    return rc;
}

static int
cmd_stat(client_t *c, int argc, char **argv)
{
    if (argc != 2) {
        (void)client_send_fmt(c, "ERR usage: stat <path>\n");
        return 2;
    }
    struct stat st;
    if (lstat(argv[1], &st) != 0) {
        (void)client_send_fmt(c, "ERR stat: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    char ms[11];
    format_mode(st.st_mode, ms);
    bool ok = client_send_fmt(c, "path=%s mode=%s octal=0%o uid=%lu gid=%lu size=%llu nlink=%lu\n",
                              argv[1], ms, (unsigned)(st.st_mode & 07777u),
                              (unsigned long)st.st_uid, (unsigned long)st.st_gid,
                              (unsigned long long)st.st_size, (unsigned long)st.st_nlink);
    return ok ? 0 : 1;
}

static int
mkdir_parents(const char *path)
{
    char *copy = dup_str(path);
    if (copy == NULL) {
        errno = ENOMEM;
        return -1;
    }
    size_t n = strlen(copy);
    while (n > 1u && copy[n - 1u] == '/') copy[--n] = '\0';
    for (size_t i = 1u; i < n; i++) {
        if (copy[i] == '/') {
            copy[i] = '\0';
            if (mkdir(copy, 0755) != 0) {
                int e = errno;
                struct stat st;
                if (stat(copy, &st) != 0 || !S_ISDIR(st.st_mode)) {
                    free(copy);
                    errno = e;
                    return -1;
                }
            }
            copy[i] = '/';
        }
    }
    int r = mkdir(copy, 0755);
    if (r != 0) {
        int e = errno;
        struct stat st;
        if (stat(copy, &st) == 0 && S_ISDIR(st.st_mode)) {
            r = 0;
        } else {
            errno = e;
        }
    }
    int e = errno;
    free(copy);
    errno = e;
    return r;
}

static int
cmd_mkdir(client_t *c, int argc, char **argv)
{
    bool parents = false;
    int i = 1;
    if (i < argc && strcmp(argv[i], "-p") == 0) {
        parents = true;
        i++;
    }
    if (i >= argc) {
        (void)client_send_fmt(c, "ERR usage: mkdir [-p] <dir...>\n");
        return 2;
    }
    int rc = 0;
    for (; i < argc; i++) {
        int r = parents ? mkdir_parents(argv[i]) : mkdir(argv[i], 0755);
        if (r != 0) {
            (void)client_send_fmt(c, "ERR mkdir: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static int
cmd_rmdir(client_t *c, int argc, char **argv)
{
    if (argc < 2) {
        (void)client_send_fmt(c, "ERR usage: rmdir <dir...>\n");
        return 2;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        if (rmdir(argv[i]) != 0) {
            (void)client_send_fmt(c, "ERR rmdir: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static int
cmd_rm(client_t *c, int argc, char **argv)
{
    bool force = false;
    bool recursive = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        for (const char *p = argv[i] + 1; *p != '\0'; p++) {
            if (*p == 'f') force = true;
            else if (*p == 'r' || *p == 'R') recursive = true;
            else {
                (void)client_send_fmt(c, "ERR usage: rm [-rf] <path...>\n");
                return 2;
            }
        }
        i++;
    }
    if (i >= argc) {
        (void)client_send_fmt(c, "ERR usage: rm [-rf] <path...>\n");
        return 2;
    }
    int rc = 0;
    for (; i < argc; i++) {
        const char *path = argv[i];
        if (recursive) {
            if (recursive_path_forbidden(path)) {
                (void)client_send_fmt(c, "ERR rm: refusing recursive removal of %s\n", path);
                rc = 1;
                continue;
            }
            path_vec_t v;
            memset(&v, 0, sizeof v);
            if (collect_tree(path, &v) != 0) {
                int e = errno;
                path_vec_clear(&v);
                if (force && e == ENOENT) continue;
                (void)client_send_fmt(c, "ERR rm: %s: %s\n", path, strerror(e));
                rc = 1;
                continue;
            }
            for (size_t k = v.len; k > 0u; k--) {
                const char *p = v.items[k - 1u];
                struct stat st;
                bool is_dir = lstat(p, &st) == 0 && S_ISDIR(st.st_mode);
                if ((is_dir ? rmdir(p) : unlink(p)) != 0) {
                    int e = errno;
                    if (force && e == ENOENT) continue;
                    (void)client_send_fmt(c, "ERR rm: %s: %s\n", p, strerror(e));
                    rc = 1;
                    break;
                }
            }
            path_vec_clear(&v);
            continue;
        }
        if (unlink(path) == 0) continue;
        int err = errno;
        if (err == EISDIR || err == EPERM) {
            struct stat st;
            if (lstat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
                if (rmdir(path) == 0) continue;
                err = errno;
            }
        }
        if (force && err == ENOENT) continue;
        (void)client_send_fmt(c, "ERR rm: %s: %s\n", path, strerror(err));
        rc = 1;
    }
    return rc;
}

static int
cmd_touch(client_t *c, int argc, char **argv)
{
    if (argc < 2) {
        (void)client_send_fmt(c, "ERR usage: touch <path...>\n");
        return 2;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) {
            (void)client_send_fmt(c, "ERR touch: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        (void)futimens(fd, NULL);
        close(fd);
    }
    return rc;
}

static int
cmd_chmod(client_t *c, int argc, char **argv)
{
    if (argc < 3) {
        (void)client_send_fmt(c, "ERR usage: chmod <octal> <path...>\n");
        return 2;
    }
    uint32_t mode = 0u;
    if (!nuwa_sh_parse_octal_mode(argv[1], &mode)) {
        (void)client_send_fmt(c, "ERR chmod: invalid mode %s\n", argv[1]);
        return 2;
    }
    int rc = 0;
    for (int i = 2; i < argc; i++) {
        if (chmod(argv[i], (mode_t)mode) != 0) {
            (void)client_send_fmt(c, "ERR chmod: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

static int
cmd_ln(client_t *c, int argc, char **argv)
{
    bool symbolic = strcmp(argv[0], "symlink") == 0;
    bool force = false;
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        for (const char *p = argv[i] + 1; *p != '\0'; p++) {
            if (*p == 's') symbolic = true;
            else if (*p == 'f') force = true;
            else {
                (void)client_send_fmt(c, "ERR usage: ln [-sf] [--] <target> <link> | symlink [-f] [--] <target> <link>\n");
                return 2;
            }
        }
        i++;
    }
    if (argc - i != 2 || argv[i][0] == '\0' || argv[i + 1][0] == '\0') {
        (void)client_send_fmt(c, "ERR usage: ln [-sf] [--] <target> <link> | symlink [-f] [--] <target> <link>\n");
        return 2;
    }
    const char *target = argv[i];
    const char *linkpath = argv[i + 1];
    if (force) {
        if (unlink(linkpath) != 0 && errno != ENOENT) {
            (void)client_send_fmt(c, "ERR ln: %s: %s\n", linkpath, strerror(errno));
            return 1;
        }
    }
    int r = symbolic ? symlink(target, linkpath) : link(target, linkpath);
    if (r != 0) {
        (void)client_send_fmt(c, "ERR %s: %s: %s\n", argv[0], linkpath, strerror(errno));
        return 1;
    }
    return 0;
}

static int
cmd_chown(client_t *c, int argc, char **argv)
{
    bool recursive = false;
    int i = 1;
    if (i < argc && strcmp(argv[i], "-R") == 0) {
        recursive = true;
        i++;
    }
    if (argc - i < 2) {
        (void)client_send_fmt(c, "ERR usage: chown [-R] <uid>[:<gid>] <path...>\n");
        return 2;
    }
    int64_t uid_i = -1;
    int64_t gid_i = -1;
    if (!nuwa_sh_parse_owner_spec(argv[i], &uid_i, &gid_i)) {
        (void)client_send_fmt(c, "ERR chown: invalid owner/group: %s\n", argv[i]);
        return 2;
    }
    uid_t uid = uid_i < 0 ? (uid_t)-1 : (uid_t)uid_i;
    gid_t gid = gid_i < 0 ? (gid_t)-1 : (gid_t)gid_i;
    int rc = 0;
    for (i++; i < argc; i++) {
        const char *path = argv[i];
        if (!recursive) {
            if (lchown(path, uid, gid) != 0) {
                (void)client_send_fmt(c, "ERR chown: %s: %s\n", path, strerror(errno));
                rc = 1;
            }
            continue;
        }
        if (recursive_path_forbidden(path)) {
            (void)client_send_fmt(c, "ERR chown: refusing recursive chown on %s\n", path);
            rc = 1;
            continue;
        }
        path_vec_t v;
        memset(&v, 0, sizeof v);
        if (collect_tree(path, &v) != 0) {
            int e = errno;
            path_vec_clear(&v);
            (void)client_send_fmt(c, "ERR chown: %s: %s\n", path, strerror(e));
            rc = 1;
            continue;
        }
        for (size_t k = 0u; k < v.len; k++) {
            if (lchown(v.items[k], uid, gid) != 0) {
                (void)client_send_fmt(c, "ERR chown: %s: %s\n", v.items[k], strerror(errno));
                rc = 1;
                break;
            }
        }
        path_vec_clear(&v);
    }
    return rc;
}

static int
cmd_mv(client_t *c, int argc, char **argv)
{
    if (argc != 3 || argv[1][0] == '\0' || argv[2][0] == '\0') {
        (void)client_send_fmt(c, "ERR usage: mv <src> <dst>\n");
        return 2;
    }
    if (rename(argv[1], argv[2]) != 0) {
        (void)client_send_fmt(c, "ERR mv: %s -> %s: %s\n", argv[1], argv[2], strerror(errno));
        return 1;
    }
    return 0;
}

static int
cmd_put(client_t *c, int argc, char **argv, bool *close_after)
{
    if (argc != 3) {
        (void)client_send_fmt(c, "ERR usage: put <path> <nbytes>\n");
        return 2;
    }
    uint64_t total = 0u;
    if (!nuwa_sh_parse_u64_dec(argv[2], &total) || total > NUWA_SH_MAX_PUT_BYTES) {
        (void)client_send_fmt(c, "ERR put: invalid size (max %llu)\n",
                              (unsigned long long)NUWA_SH_MAX_PUT_BYTES);
        return 2;
    }
    int fd = open(argv[1], O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    int saved_err = fd < 0 ? errno : 0;
    bool write_failed = fd < 0;
    bool read_failed = false;
    bool non_regular = false;
    if (fd >= 0) {
        struct stat st;
        int fr = fstat(fd, &st);
        if (fr != 0 || !S_ISREG(st.st_mode)) {
            saved_err = fr == 0 ? EINVAL : errno;
            write_failed = true;
            non_regular = true;
        }
    }
    unsigned char *buf = malloc(8192u);
    if (buf == NULL) {
        if (fd >= 0) close(fd);
        (void)client_send_fmt(c, "ERR put: out of memory\n");
        *close_after = true;
        return 1;
    }
    uint64_t remaining = total;
    while (remaining > 0u) {
        size_t chunk = remaining > 8192u ? 8192u : (size_t)remaining;
        int rr = nuwa_sh_read_exact(&c->reader, buf, chunk);
        if (rr != 0) {
            read_failed = true;
            break;
        }
        remaining -= (uint64_t)chunk;
        if (write_failed) continue;
        size_t off = 0u;
        while (off < chunk) {
            ssize_t w = write(fd, buf + off, chunk - off);
            if (w > 0) {
                off += (size_t)w;
                continue;
            }
            if (w < 0 && errno == EINTR) continue;
            saved_err = w < 0 ? errno : EIO;
            write_failed = true;
            close(fd);
            fd = -1;
            break;
        }
    }
    if (fd >= 0) {
        if (close(fd) != 0 && !write_failed) {
            saved_err = errno;
            write_failed = true;
        }
    }
    free(buf);
    if (read_failed) {
        (void)client_send_str(c, "ERR put: short read or read error\n");
        *close_after = true;
        return 1;
    }
    if (write_failed) {
        (void)client_send_fmt(c, "ERR put: %s: %s\n", argv[1],
                              non_regular ? "not a regular file" : strerror(saved_err));
        return 1;
    }
    if (!client_send_fmt(c, "OK put %s %llu\n", argv[1], (unsigned long long)total)) return 1;
    return 0;
}

static int
cmd_exit(client_t *c, int argc, char **argv, bool *close_after)
{
    int code = 0;
    if (argc > 1) {
        uint64_t v = 0u;
        if (argc != 2 || !nuwa_sh_parse_u64_dec(argv[1], &v) || v > 255u) {
            (void)client_send_fmt(c, "ERR usage: exit [0-255]\n");
            return 2;
        }
        code = (int)v;
    }
    *close_after = true;
    return code;
}

static int
cmd_id(client_t *c)
{
    return client_send_fmt(c, "uid=%lu gid=%lu euid=%lu egid=%lu\n",
                           (unsigned long)getuid(), (unsigned long)getgid(),
                           (unsigned long)geteuid(), (unsigned long)getegid()) ? 0 : 1;
}

static int
cmd_whoami(client_t *c)
{
    if (geteuid() == 0) return client_send_str(c, "root\n") ? 0 : 1;
    return client_send_fmt(c, "%lu\n", (unsigned long)geteuid()) ? 0 : 1;
}

static int
cmd_uname(client_t *c)
{
    struct utsname u;
    if (uname(&u) != 0) {
        (void)client_send_fmt(c, "ERR uname: %s\n", strerror(errno));
        return 1;
    }
    return client_send_fmt(c, "%s %s %s %s %s\n", u.sysname, u.nodename, u.release, u.version, u.machine) ? 0 : 1;
}

/* Read-only. Stock 22G100 has no /usr/sbin/sysctl; supports plain values up to 256 KiB and
 * `-b64` binary dumps up to 8 MiB (e.g. kern.unixnu_prev_log SHLOG001) without writing to disk. */
static int
cmd_sysctl(client_t *c, int argc, char **argv)
{
    bool as_b64 = false;
    const char *name = NULL;
    if (argc == 2) {
        name = argv[1];
    } else if (argc == 3 && argv[1] != NULL && strcmp(argv[1], "-b64") == 0) {
        as_b64 = true;
        name = argv[2];
    }
    if (name == NULL || name[0] == '\0' || name[0] == '-' || strchr(name, '=') != NULL) {
        (void)client_send_fmt(c, "ERR usage: sysctl [-b64] <name>\n");
        return 2;
    }
    size_t len = 0u;
    if (sysctlbyname(name, NULL, &len, NULL, 0) != 0) {
        (void)client_send_fmt(c, "ERR sysctl: %s: %s\n", name, strerror(errno));
        return 1;
    }
    const size_t max_len = as_b64 ? (8u * 1024u * 1024u) : (256u * 1024u);
    if (len > max_len) {
        (void)client_send_fmt(c, "ERR sysctl: %s: value too large (%zu bytes)\n", name, len);
        return 1;
    }
    unsigned char *buf = malloc(len ? len : 1u);
    if (buf == NULL) {
        (void)client_send_fmt(c, "ERR sysctl: out of memory\n");
        return 1;
    }
    size_t got = len;
    if (sysctlbyname(name, buf, &got, NULL, 0) != 0) {
        (void)client_send_fmt(c, "ERR sysctl: %s: %s\n", name, strerror(errno));
        free(buf);
        return 1;
    }
    int rc = 0;
    if (as_b64) {
        char line[80];
        for (size_t off = 0u; off < got; off += 57u) {
            size_t chunk = got - off;
            if (chunk > 57u) chunk = 57u;
            size_t n = nuwa_sh_base64_encode(buf + off, chunk, line, sizeof line - 1u);
            line[n++] = '\n';
            if (!client_send(c, line, n)) {
                rc = 1;
                break;
            }
        }
    } else if (got > 0u && buf[got - 1u] == 0u && memchr(buf, 0, got - 1u) == NULL) {
        int nl = got > 1u && buf[got - 2u] == (unsigned char)'\n';
        rc = client_send_fmt(c, nl ? "%s" : "%s\n", (char *)buf) ? 0 : 1;
    } else if (got == 4u) {
        int32_t v;
        memcpy(&v, buf, 4);
        rc = client_send_fmt(c, "%d\n", (int)v) ? 0 : 1;
    } else if (got == 8u) {
        int64_t v;
        memcpy(&v, buf, 8);
        rc = client_send_fmt(c, "%lld\n", (long long)v) ? 0 : 1;
    } else {
        rc = client_send_fmt(c, "ERR sysctl: %s: opaque %zu bytes\n", name, got) ? 0 : 1;
    }
    free(buf);
    return rc;
}

static int
cmd_pwd(client_t *c)
{
    char *buf = malloc(PATH_MAX);
    if (buf == NULL) {
        (void)client_send_fmt(c, "ERR pwd: out of memory\n");
        return 1;
    }
    if (getcwd(buf, PATH_MAX) == NULL) {
        (void)client_send_fmt(c, "ERR pwd: %s\n", strerror(errno));
        free(buf);
        return 1;
    }
    bool ok = client_send_fmt(c, "%s\n", buf);
    free(buf);
    return ok ? 0 : 1;
}

static int
cmd_cd(client_t *c, int argc, char **argv)
{
    const char *target = argc >= 2 ? argv[1] : "/";
    if (argc > 2) {
        (void)client_send_fmt(c, "ERR usage: cd [dir]\n");
        return 2;
    }
    if (chdir(target) != 0) {
        (void)client_send_fmt(c, "ERR cd: %s: %s\n", target, strerror(errno));
        return 1;
    }
    char *buf = malloc(PATH_MAX);
    if (buf != NULL) {
        if (getcwd(buf, PATH_MAX) != NULL) {
            (void)pthread_mutex_lock(&g_env_lock);
            (void)setenv("PWD", buf, 1);
            (void)pthread_mutex_unlock(&g_env_lock);
        }
        free(buf);
    }
    return 0;
}

static int
cmd_env(client_t *c)
{
    extern char **environ;
    if (environ == NULL) return 0;
    for (char **e = environ; *e != NULL; e++) {
        if (strstr(*e, "TOKEN") != NULL || strstr(*e, "SECRET") != NULL ||
            strstr(*e, "PASSWORD") != NULL) {
            continue;
        }
        if (!client_send_fmt(c, "%s\n", *e)) return 1;
    }
    return 0;
}

static int
cmd_help(client_t *c)
{
    static const char text[] =
        "commands:\n"
        "  help                         list commands\n"
        "  ping                         reply PONG\n"
        "  version                      protocol/daemon version\n"
        "  id | whoami                  uid/gid identity\n"
        "  uname                        kernel/system identity\n"
        "  sysctl [-b64] <name>         read one sysctl (no write; -b64 dumps binary up to 8 MiB)\n"
        "  pwd | cd [dir]               working directory\n"
        "  ls [-la] [path...]           list files\n"
        "  cat <path...>                print file contents\n"
        "  stat <path>                  lstat metadata\n"
        "  mkdir [-p] <dir...>          create directory (with parents with -p)\n"
        "  rmdir <dir...>               remove empty directory\n"
        "  rm [-rf] <path...>           remove file or directory tree (-r)\n"
        "  touch <path...>              create/update file\n"
        "  chmod <octal> <path...>      change mode (755 or 0o755)\n"
        "  chown [-R] <uid>[:<gid>] <path...>  change owner/group (numeric/root/mobile/staff/wheel/_sshd)\n"
        "  ln [-sf] <target> <link>     create symlink (-s) or hardlink; -f replaces link\n"
        "  symlink [-f] <target> <link> symlink alias\n"
        "  mv <src> <dst>               rename path\n"
        "  put <path> <nbytes>          write raw bytes from stream to file (64 MiB cap)\n"
        "  exec <program> [args...]     run command (stdin=/dev/null)\n"
        "  sh [args...] | pty [args...] spawn interactive shell on a PTY (if installed)\n"
        "  ps [args...]                 delegate to /bin/ps\n"
        "  env                          show environment (secrets filtered)\n"
        "  exit [0-255]                 close session\n";
    return client_send_str(c, text) ? 0 : 1;
}

static char *
resolve_program_path(const char *prog)
{
    if (prog == NULL || prog[0] == '\0') return NULL;
    if (strchr(prog, '/') != NULL) return dup_str(prog);
    const char *path = getenv("PATH");
    if (path == NULL || path[0] == '\0') path = "/usr/bin:/bin:/usr/sbin:/sbin";
    const char *p = path;
    while (*p != '\0') {
        const char *end = strchr(p, ':');
        size_t len = end == NULL ? strlen(p) : (size_t)(end - p);
        if (len > 0u) {
            size_t plen = strlen(prog);
            char *candidate = malloc(len + 1u + plen + 1u);
            if (candidate == NULL) return NULL;
            memcpy(candidate, p, len);
            candidate[len] = '/';
            memcpy(candidate + len + 1u, prog, plen + 1u);
            if (access(candidate, X_OK) == 0) return candidate;
            free(candidate);
        }
        if (end == NULL) break;
        p = end + 1;
    }
    return dup_str(prog);
}

static void
track_exec_pid(pid_t pid)
{
    (void)pthread_mutex_lock(&g_exec_lock);
    for (size_t i = 0u; i < NUWA_SH_MAX_CLIENTS_LIMIT; i++) {
        if (g_exec_pids[i] <= 0) {
            g_exec_pids[i] = pid;
            break;
        }
    }
    (void)pthread_mutex_unlock(&g_exec_lock);
}

static void
untrack_exec_pid(pid_t pid)
{
    (void)pthread_mutex_lock(&g_exec_lock);
    for (size_t i = 0u; i < NUWA_SH_MAX_CLIENTS_LIMIT; i++) {
        if (g_exec_pids[i] == pid) g_exec_pids[i] = 0;
    }
    (void)pthread_mutex_unlock(&g_exec_lock);
}

static int
run_external(client_t *c, int argc, char **argv)
{
    if (argc <= 0 || argv == NULL || argv[0] == NULL) return 0;
    extern char **environ;
    (void)pthread_mutex_lock(&g_env_lock);
    char *program = resolve_program_path(argv[0]);
    if (program == NULL) {
        (void)pthread_mutex_unlock(&g_env_lock);
        (void)client_send_fmt(c, "ERR exec: out of memory\n");
        return 126;
    }
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        (void)pthread_mutex_unlock(&g_env_lock);
        free(program);
        (void)client_send_fmt(c, "ERR exec: spawn init failed\n");
        return 126;
    }
    if (posix_spawnattr_init(&attr) != 0) {
        (void)pthread_mutex_unlock(&g_env_lock);
        posix_spawn_file_actions_destroy(&actions);
        free(program);
        (void)client_send_fmt(c, "ERR exec: spawn attr init failed\n");
        return 126;
    }
    short flags = (short)(POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    sigset_t empty_mask;
    sigemptyset(&empty_mask);
    sigset_t default_sigs;
    sigemptyset(&default_sigs);
    sigaddset(&default_sigs, SIGPIPE);
    sigaddset(&default_sigs, SIGINT);
    sigaddset(&default_sigs, SIGTERM);
    sigaddset(&default_sigs, SIGHUP);
    sigaddset(&default_sigs, SIGCHLD);
    sigaddset(&default_sigs, SIGQUIT);
    (void)posix_spawnattr_setflags(&attr, flags);
    (void)posix_spawnattr_setsigmask(&attr, &empty_mask);
    (void)posix_spawnattr_setsigdefault(&attr, &default_sigs);
    (void)posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    (void)posix_spawn_file_actions_adddup2(&actions, c->fd, 1);
    (void)posix_spawn_file_actions_adddup2(&actions, c->fd, 2);
    if (c->fd > 2) (void)posix_spawn_file_actions_addclose(&actions, c->fd);

    pid_t pid = 0;
    int sr = posix_spawn(&pid, program, &actions, &attr, argv, environ);
    (void)pthread_mutex_unlock(&g_env_lock);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (sr != 0) {
        (void)client_send_fmt(c, "ERR exec: %s: %s\n", argv[0], strerror(sr));
        free(program);
        return sr == ENOENT ? 127 : 126;
    }
    free(program);
    track_exec_pid(pid);

    int status = 0;
    bool wait_failed = false;
    for (;;) {
        pid_t w = waitpid(pid, &status, 0);
        if (w == pid) break;
        if (w < 0 && errno == EINTR) continue;
        wait_failed = true;
        break;
    }
    untrack_exec_pid(pid);
    if (wait_failed) return 126;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

static const char *
resolve_shell_path(void)
{
    static const char *const candidates[] = {
        "/private/var/jb/usr/bin/dash",
        "/private/var/jb/usr/bin/bash",
        "/private/var/jb/bin/sh",
        "/private/var/jb/usr/bin/sh",
        "/usr/bin/dash",
        "/bin/sh",
        "/usr/bin/sh",
        "/bin/bash",
        "/usr/bin/bash",
        "/usr/bin/zsh",
        "/bin/zsh"
    };
    if (g_cfg.shell_path[0] != '\0' && access(g_cfg.shell_path, X_OK) == 0) return g_cfg.shell_path;
    for (size_t i = 0u; i < sizeof candidates / sizeof candidates[0]; i++) {
        if (access(candidates[i], X_OK) == 0) return candidates[i];
    }
    return NULL;
}

static bool
pty_open_master(int *master_out, char *slave_path, size_t slave_cap)
{
    typedef int (*pty_int_fn)(int);
    typedef char *(*pty_name_fn)(int);
    pty_int_fn p_openpt = NULL;
    pty_int_fn p_grantpt = NULL;
    pty_int_fn p_unlockpt = NULL;
    pty_name_fn p_ptsname = NULL;
#ifdef __APPLE__
    // iPhoneOS SDK marks the legacy PTY helpers API-unavailable; resolve them at runtime.
    void *s_open = dlsym(RTLD_DEFAULT, "posix_openpt");
    void *s_grant = dlsym(RTLD_DEFAULT, "grantpt");
    void *s_unlock = dlsym(RTLD_DEFAULT, "unlockpt");
    void *s_name = dlsym(RTLD_DEFAULT, "ptsname");
    memcpy(&p_openpt, &s_open, sizeof p_openpt);
    memcpy(&p_grantpt, &s_grant, sizeof p_grantpt);
    memcpy(&p_unlockpt, &s_unlock, sizeof p_unlockpt);
    memcpy(&p_ptsname, &s_name, sizeof p_ptsname);
#else
    p_openpt = posix_openpt;
    p_grantpt = grantpt;
    p_unlockpt = unlockpt;
    p_ptsname = ptsname;
#endif
    if (p_openpt == NULL || p_grantpt == NULL || p_unlockpt == NULL || p_ptsname == NULL) {
        errno = ENOSYS;
        return false;
    }
    int master = p_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) return false;
    if (p_grantpt(master) != 0 || p_unlockpt(master) != 0) {
        close(master);
        return false;
    }
    const char *sname = p_ptsname(master);
    if (sname == NULL || !copy_str(slave_path, slave_cap, sname)) {
        close(master);
        errno = ENAMETOOLONG;
        return false;
    }
    *master_out = master;
    return true;
}

static int
run_pty_shell(client_t *c, int argc, char **argv)
{
    const char *shell = resolve_shell_path();
    if (shell == NULL) {
        (void)client_send_fmt(c,
            "ERR no shell found: stock iOS has no /bin/sh; use builtins/exec or install /private/var/jb/usr/bin/dash\n");
        return 127;
    }
    char *exec_argv[NUWA_SH_MAX_ARGS + 2u];
    size_t nargs = 0u;
    exec_argv[nargs++] = (char *)shell;
    for (int i = 1; i < argc && nargs < NUWA_SH_MAX_ARGS + 1u; i++) exec_argv[nargs++] = argv[i];
    exec_argv[nargs] = NULL;

    int master = -1;
    char slave_path[128];
    if (!pty_open_master(&master, slave_path, sizeof slave_path)) {
        (void)client_send_fmt(c, "ERR pty: open failed: %s\n", strerror(errno));
        return 1;
    }
    extern char **environ;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        (void)client_send_fmt(c, "ERR pty: spawn init failed\n");
        close(master);
        return 1;
    }
    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&actions);
        (void)client_send_fmt(c, "ERR pty: spawn attr init failed\n");
        close(master);
        return 1;
    }
    short flags = (short)(POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
#ifdef POSIX_SPAWN_SETSID
    flags = (short)(flags | POSIX_SPAWN_SETSID);
#endif
    sigset_t empty_mask;
    sigemptyset(&empty_mask);
    sigset_t default_sigs;
    sigemptyset(&default_sigs);
    sigaddset(&default_sigs, SIGPIPE);
    sigaddset(&default_sigs, SIGINT);
    sigaddset(&default_sigs, SIGTERM);
    sigaddset(&default_sigs, SIGHUP);
    sigaddset(&default_sigs, SIGCHLD);
    sigaddset(&default_sigs, SIGQUIT);
    (void)posix_spawnattr_setflags(&attr, flags);
    (void)posix_spawnattr_setsigmask(&attr, &empty_mask);
    (void)posix_spawnattr_setsigdefault(&attr, &default_sigs);
    (void)posix_spawn_file_actions_addopen(&actions, 0, slave_path, O_RDWR, 0);
    (void)posix_spawn_file_actions_adddup2(&actions, 0, 1);
    (void)posix_spawn_file_actions_adddup2(&actions, 0, 2);
    if (master > 2) (void)posix_spawn_file_actions_addclose(&actions, master);
    if (c->fd > 2) (void)posix_spawn_file_actions_addclose(&actions, c->fd);
    (void)pthread_mutex_lock(&g_env_lock);
    (void)setenv("TERM", "xterm-256color", 1);
    (void)setenv("SHELL", shell, 1);

    pid_t pid = 0;
    int sr = posix_spawn(&pid, shell, &actions, &attr, exec_argv, environ);
    (void)pthread_mutex_unlock(&g_env_lock);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    if (sr != 0) {
        (void)client_send_fmt(c, "ERR pty: %s: %s\n", shell, strerror(sr));
        close(master);
        return sr == ENOENT ? 127 : 126;
    }
    track_exec_pid(pid);

    (void)set_nonblock(master, true);
    int old_cfd_flags = fcntl(c->fd, F_GETFL, 0);
    (void)set_nonblock(c->fd, true);
    pty_bridge_t *b = calloc(1u, sizeof *b);
    if (b == NULL) {
        close(master);
        (void)kill(pid, SIGTERM);
        (void)waitpid(pid, NULL, 0);
        untrack_exec_pid(pid);
        if (old_cfd_flags >= 0) (void)fcntl(c->fd, F_SETFL, old_cfd_flags);
        (void)client_send_str(c, "ERR pty: out of memory\n");
        return 1;
    }
    size_t leftover = c->reader.len - c->reader.pos;
    if (leftover > sizeof b->c2p) leftover = sizeof b->c2p;
    if (leftover > 0u) memcpy(b->c2p, c->reader.buf + c->reader.pos, leftover);
    b->c2p_len = leftover;
    c->reader.pos = 0u;
    c->reader.len = 0u;

    bool child_done = false;
    bool master_eof = false;
    bool cfd_eof = false;
    int status = 0;
    for (;;) {
        if (!child_done) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno == ECHILD)) child_done = true;
        }
        if (child_done && master_eof && b->p2c_len == 0u) break;
        if (cfd_eof) break;
        struct pollfd pfds[2];
        pfds[0].fd = c->fd;
        pfds[0].events = 0;
        pfds[0].revents = 0;
        if (!cfd_eof && b->c2p_len < sizeof b->c2p) pfds[0].events |= POLLIN;
        if (b->p2c_len > 0u) pfds[0].events |= POLLOUT;
        pfds[1].fd = master;
        pfds[1].events = 0;
        pfds[1].revents = 0;
        if (!master_eof && b->p2c_len < sizeof b->p2c) pfds[1].events |= POLLIN;
        if (b->c2p_len > 0u) pfds[1].events |= POLLOUT;
        int pr = poll(pfds, 2, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        if ((pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            while (!master_eof && b->p2c_len < sizeof b->p2c) {
                ssize_t r = read(master, b->p2c + b->p2c_len, sizeof b->p2c - b->p2c_len);
                if (r > 0) {
                    b->p2c_len += (size_t)r;
                } else if (r == 0) {
                    master_eof = true;
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    master_eof = true;
                    break;
                }
            }
        }
        if ((pfds[1].revents & POLLOUT) != 0 && b->c2p_len > 0u) {
            ssize_t w = write(master, b->c2p, b->c2p_len);
            if (w > 0) {
                if ((size_t)w < b->c2p_len) memmove(b->c2p, b->c2p + w, b->c2p_len - (size_t)w);
                b->c2p_len -= (size_t)w;
            } else if (w < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                master_eof = true;
            }
        }
        if ((pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            while (!cfd_eof && b->c2p_len < sizeof b->c2p) {
                ssize_t r = recv(c->fd, b->c2p + b->c2p_len, sizeof b->c2p - b->c2p_len, 0);
                if (r > 0) {
                    b->c2p_len += (size_t)r;
                } else if (r == 0) {
                    cfd_eof = true;
                    break;
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    c->io_error = true;
                    cfd_eof = true;
                    break;
                }
            }
        }
        if ((pfds[0].revents & POLLOUT) != 0 && b->p2c_len > 0u) {
            ssize_t w = send(c->fd, b->p2c, b->p2c_len, 0);
            if (w > 0) {
                if ((size_t)w < b->p2c_len) memmove(b->p2c, b->p2c + w, b->p2c_len - (size_t)w);
                b->p2c_len -= (size_t)w;
            } else if (w < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                c->io_error = true;
                cfd_eof = true;
            }
        }
        if ((pfds[1].revents & POLLNVAL) != 0) master_eof = true;
        if ((pfds[0].revents & POLLNVAL) != 0) {
            c->io_error = true;
            cfd_eof = true;
        }
        if ((pfds[0].revents & POLLHUP) != 0) cfd_eof = true;
    }
    free(b);
    close(master);
    if (old_cfd_flags >= 0) (void)fcntl(c->fd, F_SETFL, old_cfd_flags);

    if (!child_done) {
        (void)kill(pid, SIGHUP);
        for (int i = 0; i < 20 && !child_done; i++) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno == ECHILD)) child_done = true;
            else sleep_ms(10);
        }
    }
    if (!child_done) {
        (void)kill(pid, SIGTERM);
        for (int i = 0; i < 20 && !child_done; i++) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno == ECHILD)) child_done = true;
            else sleep_ms(10);
        }
    }
    if (!child_done) {
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, &status, 0);
    }
    untrack_exec_pid(pid);
    if (c->io_error || cfd_eof) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

static int
run_command(client_t *c, int argc, char **argv, bool *close_after)
{
    *close_after = false;
    const char *cmd = argv[0];
    if (strcmp(cmd, "help") == 0) return cmd_help(c);
    if (strcmp(cmd, "ping") == 0) return client_send_str(c, "PONG\n") ? 0 : 1;
    if (strcmp(cmd, "version") == 0) {
        return client_send_fmt(c, "unixnu-shd %s (%s)\n", NUWA_SH_PROTOCOL_VERSION, NUWA_SH_LOG_TAG) ? 0 : 1;
    }
    if (strcmp(cmd, "id") == 0) return cmd_id(c);
    if (strcmp(cmd, "whoami") == 0) return cmd_whoami(c);
    if (strcmp(cmd, "uname") == 0) return cmd_uname(c);
    if (strcmp(cmd, "sysctl") == 0) return cmd_sysctl(c, argc, argv);
    if (strcmp(cmd, "pwd") == 0) return cmd_pwd(c);
    if (strcmp(cmd, "cd") == 0) return cmd_cd(c, argc, argv);
    if (strcmp(cmd, "ls") == 0) return cmd_ls(c, argc, argv);
    if (strcmp(cmd, "cat") == 0) return cmd_cat(c, argc, argv);
    if (strcmp(cmd, "stat") == 0) return cmd_stat(c, argc, argv);
    if (strcmp(cmd, "mkdir") == 0) return cmd_mkdir(c, argc, argv);
    if (strcmp(cmd, "rmdir") == 0) return cmd_rmdir(c, argc, argv);
    if (strcmp(cmd, "rm") == 0) return cmd_rm(c, argc, argv);
    if (strcmp(cmd, "touch") == 0) return cmd_touch(c, argc, argv);
    if (strcmp(cmd, "chmod") == 0) return cmd_chmod(c, argc, argv);
    if (strcmp(cmd, "chown") == 0) return cmd_chown(c, argc, argv);
    if (strcmp(cmd, "ln") == 0 || strcmp(cmd, "symlink") == 0) return cmd_ln(c, argc, argv);
    if (strcmp(cmd, "mv") == 0) return cmd_mv(c, argc, argv);
    if (strcmp(cmd, "put") == 0) return cmd_put(c, argc, argv, close_after);
    if (strcmp(cmd, "exit") == 0) return cmd_exit(c, argc, argv, close_after);
    if (strcmp(cmd, "env") == 0) return cmd_env(c);
    if (strcmp(cmd, "exec") == 0) {
        if (argc < 2) {
            (void)client_send_fmt(c, "ERR usage: exec <program> [args...]\n");
            return 2;
        }
        return run_external(c, argc - 1, argv + 1);
    }
    if (strcmp(cmd, "ps") == 0) {
        char *ps_argv[NUWA_SH_MAX_ARGS + 2u];
        int n = 0;
        ps_argv[n++] = "/bin/ps";
        for (int i = 1; i < argc && n <= (int)NUWA_SH_MAX_ARGS; i++) ps_argv[n++] = argv[i];
        ps_argv[n] = NULL;
        return run_external(c, n, ps_argv);
    }
    if (strcmp(cmd, "sh") == 0 || strcmp(cmd, "pty") == 0) {
        int r = run_pty_shell(c, argc, argv);
        if (r < 0) {
            *close_after = true;
            return 0;
        }
        return r;
    }
    (void)client_send_fmt(c, "ERR unknown command: %s (try help)\n", cmd);
    return 127;
}

static void
handle_client(client_t *c)
{
    c->reader.fill = client_fill;
    c->reader.ctx = c;
    c->writer.write = client_writer_cb;
    c->writer.ctx = c;

    if (!nuwa_sh_send_ready(&c->writer, (unsigned long)getuid(), (unsigned long)getgid(),
                            c->cfg->auth_required)) {
        return;
    }
    char *line = malloc(NUWA_SH_MAX_LINE_BYTES + 1u);
    if (line == NULL) return;

    if (c->cfg->auth_required) {
        size_t len = 0u;
        int rr = nuwa_sh_read_line(&c->reader, line, NUWA_SH_MAX_LINE_BYTES + 1u, &len);
        nuwa_sh_auth_result_t ar = rr == 1 ? nuwa_sh_auth_verify(line, c->cfg->token) : NUWA_SH_AUTH_DENIED;
        if (ar != NUWA_SH_AUTH_OK) {
            sh_log_info("auth denied result=%d", (int)ar);
            (void)nuwa_sh_send_auth(&c->writer, false);
            sleep_ms(50);
            free(line);
            return;
        }
        sh_log_info("auth accepted");
        if (!nuwa_sh_send_auth(&c->writer, true)) {
            free(line);
            return;
        }
    }

    char *argv[NUWA_SH_MAX_ARGS + 1u];
    for (;;) {
        if (c->io_error) break;
        size_t len = 0u;
        int rr = nuwa_sh_read_line(&c->reader, line, NUWA_SH_MAX_LINE_BYTES + 1u, &len);
        if (rr == 0) break;
        if (rr == -1) {
            (void)client_send_str(c, "ERR line too long\n");
            (void)nuwa_sh_send_done(&c->writer, 2);
            break;
        }
        if (rr < 0) break;
        size_t argc = 0u;
        int pr = nuwa_sh_split_args(line, argv, NUWA_SH_MAX_ARGS, &argc);
        bool close_after = false;
        int rc = 0;
        if (pr == -1) {
            (void)client_send_fmt(c, "ERR too many arguments (max %u)\n", (unsigned)NUWA_SH_MAX_ARGS);
            rc = 2;
        } else if (pr == -2) {
            (void)client_send_str(c, "ERR unterminated quote or trailing backslash\n");
            rc = 2;
        } else if (argc > 0u) {
            rc = run_command(c, (int)argc, argv, &close_after);
            if (rc != 0) {
                sh_log_info("cmd=%s argc=%u rc=%d", argv[0], (unsigned)argc, rc);
            }
        }
        if (!c->io_error) (void)nuwa_sh_send_done(&c->writer, rc);
        if (close_after) break;
    }
    free(line);
}

typedef struct session_arg {
    int fd;
} session_arg_t;

static void *
client_thread_main(void *arg)
{
    session_arg_t *sa = arg;
    int cfd = sa->fd;
    free(sa);
    client_t *c = calloc(1u, sizeof *c);
    if (c != NULL) {
        c->fd = cfd;
        c->cfg = &g_cfg;
        handle_client(c);
        free(c);
    }
    close(cfd);
    (void)pthread_mutex_lock(&g_sessions_lock);
    if (g_active_sessions > 0u) g_active_sessions--;
    (void)pthread_mutex_unlock(&g_sessions_lock);
    return NULL;
}

static size_t
active_sessions(void)
{
    size_t n;
    (void)pthread_mutex_lock(&g_sessions_lock);
    n = g_active_sessions;
    (void)pthread_mutex_unlock(&g_sessions_lock);
    return n;
}

static void
terminate_exec_child(void)
{
    (void)pthread_mutex_lock(&g_exec_lock);
    for (size_t i = 0u; i < NUWA_SH_MAX_CLIENTS_LIMIT; i++) {
        if (g_exec_pids[i] > 0) (void)kill(g_exec_pids[i], SIGTERM);
    }
    (void)pthread_mutex_unlock(&g_exec_lock);
}

int
main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    sh_log_init();

    if (!load_config(argc, argv)) {
        print_usage(stderr);
        return 2;
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGHUP, &sa, NULL);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        sh_log("socket failed errno=%d", errno);
        return 1;
    }
    set_socket_flags(lfd);
    int one = 1;
    if (setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0) {
        sh_log("SO_REUSEADDR failed errno=%d", errno);
    }
    struct sockaddr_in sa_in;
    memset(&sa_in, 0, sizeof sa_in);
#ifdef __APPLE__
    sa_in.sin_len = (uint8_t)sizeof sa_in;
#endif
    sa_in.sin_family = AF_INET;
    sa_in.sin_port = htons(g_cfg.port);
    if (inet_pton(AF_INET, g_cfg.bind_addr, &sa_in.sin_addr) != 1) {
        sh_log("invalid bind address %s", g_cfg.bind_addr);
        close(lfd);
        return 2;
    }
    if (bind(lfd, (struct sockaddr *)&sa_in, sizeof sa_in) != 0) {
        sh_log("bind %s:%u failed errno=%d", g_cfg.bind_addr, (unsigned)g_cfg.port, errno);
        close(lfd);
        return 2;
    }
    if (listen(lfd, 16) != 0) {
        sh_log("listen failed errno=%d", errno);
        close(lfd);
        return 3;
    }
    sh_log("listening on %s:%u auth=%s max_clients=%u uid=%lu gid=%lu",
           g_cfg.bind_addr, (unsigned)g_cfg.port, g_cfg.auth_required ? "on" : "off",
           (unsigned)g_cfg.max_clients, (unsigned long)getuid(), (unsigned long)getgid());

    while (!g_stop) {
        struct pollfd pfd;
        pfd.fd = lfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 1000);
        if (g_stop) break;
        if (pr < 0) {
            if (errno == EINTR) continue;
            sh_log("poll failed errno=%d", errno);
            break;
        }
        if (pr == 0) continue;
        if ((pfd.revents & (POLLERR | POLLNVAL | POLLHUP)) != 0) break;
        if ((pfd.revents & POLLIN) == 0) continue;

        struct sockaddr_in peer;
        socklen_t peer_len = (socklen_t)sizeof peer;
        memset(&peer, 0, sizeof peer);
        int cfd = accept(lfd, (struct sockaddr *)&peer, &peer_len);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
                sleep_ms(50);
                continue;
            }
            sh_log("accept failed errno=%d", errno);
            continue;
        }
        set_socket_flags(cfd);
        char peer_ip[INET_ADDRSTRLEN] = "?";
        (void)inet_ntop(AF_INET, &peer.sin_addr, peer_ip, sizeof peer_ip);
        if (active_sessions() >= g_cfg.max_clients) {
            int busy_fd = cfd;
            nuwa_sh_writer_t bw;
            bw.write = fd_writer_cb;
            bw.ctx = &busy_fd;
            (void)nuwa_sh_writer_str(&bw, NUWA_SH_BUSY_LINE);
            close(cfd);
            sh_log("rejected client %s:%u: max_clients=%u", peer_ip, (unsigned)ntohs(peer.sin_port),
                   (unsigned)g_cfg.max_clients);
            continue;
        }
        session_arg_t *sarg = malloc(sizeof *sarg);
        if (sarg == NULL) {
            close(cfd);
            sleep_ms(50);
            continue;
        }
        sarg->fd = cfd;
        (void)pthread_mutex_lock(&g_sessions_lock);
        g_active_sessions++;
        (void)pthread_mutex_unlock(&g_sessions_lock);
        pthread_t tid;
        if (pthread_create(&tid, NULL, client_thread_main, sarg) != 0) {
            (void)pthread_mutex_lock(&g_sessions_lock);
            if (g_active_sessions > 0u) g_active_sessions--;
            (void)pthread_mutex_unlock(&g_sessions_lock);
            free(sarg);
            close(cfd);
            sh_log("pthread_create failed");
            sleep_ms(50);
            continue;
        }
        (void)pthread_detach(tid);
        sh_log_info("accepted client from %s:%u", peer_ip, (unsigned)ntohs(peer.sin_port));
    }

    close(lfd);
    terminate_exec_child();
    for (int round = 0; round < 50 && active_sessions() > 0u; round++) sleep_ms(10);
    sh_log("clean shutdown");
    return 0;
}
