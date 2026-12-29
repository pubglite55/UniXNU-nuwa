// SPDX-License-Identifier: MIT
// fuxi-anisetted: Native arm64e iOS 27 loopback Anisette / Store AMD / Store MD / KBSYNC daemon.
//
// Powered by clean-room MIT apple-auth (v0.1.6 + store-v1-md patch, C++20) + MbedTLS v3.6.2:
//   - Zero proprietary Apple binaries, zero Unicorn CPU emulation, zero JIT entitlements.
//   - Binds strictly to 127.0.0.1:<port> (default 6969, INADDR_LOOPBACK only).
//   - Zero boot-time network I/O: provisions lazily on first request, persists encrypted ADI
//     profiles atomically (0600 tmp+fsync+rename) under /private/var/db/fuxi-redwood-adi,
//     and serves all subsequent OTPs offline (<0.2 ms).
//   - Defaults to native iOS ADI (platform=3, iPhone14,3 / iOS 18.6.2 / 22G100), auto-detects
//     any existing persisted Mac profile.bin losslessly via profile->platform(), and supports
//     /private/var/db/fuxi-redwood-adi/adi_platform.txt or /reprovision?platform=iphone|mac.
//   - Endpoints:
//       GET  /  |  /v1/headers  |  /anisette  |  /reprovision   -> GSA Anisette (dsid=-2)
//       GET  /login_code                                          -> 6-digit self-2FA OTP code
//       GET  /store  |  POST /store/start  |  POST /store/finish  |  GET /store/erase -> Store AMD (dsid=-1)
//       GET  /md?dsid=N  |  DELETE /md?dsid=N  |  POST /md/start?dsid=N  |  POST /md/finish?dsid=N&session_id=S  |  GET /md/erase?dsid=N
//       GET  /kbsync?dsid=N[&hw=12or40hex]                       -> 212-byte FairPlay kbsync packet
//       GET  /health                                              -> daemon & profile status

#import <Foundation/Foundation.h>
#include <Security/Security.h>
#include <apple_auth/core.hpp>
#include <apple_auth/store_core.hpp>
#include <os/log.h>

#include "fuxi-anisetted-http.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#define FUXI_ANI_DEFAULT_STATE_DIR "/private/var/db/fuxi-redwood-adi"
#define FUXI_ANI_PLATFORM_PATH     "/private/var/db/fuxi-redwood-adi/adi_platform.txt"
#define FUXI_ANI_PROFILE_NAME      "adi.pb"
#define FUXI_ANI_STORE_PROF_NAME   "adi.pb"
#define FUXI_ANI_PROV_USER_AGENT   "akd/1.0 CFNetwork/811.5.4 Darwin/16.7.0"
#define FUXI_ANI_PROV_APP_NAME     "Setup"
#define FUXI_ANI_STORE_USER_AGENT  "Configurator/2.17 (Macintosh; OS X 15.2; 24C101) AppleWebKit/0620.1.16.11.6"
#define FUXI_ANI_STORE_FINISH_URL  "https://auth.itunes.apple.com/auth/v1/otp/1.5/finish"
#define FUXI_ANI_DEFAULT_RINFO     "17106176"

static volatile sig_atomic_t g_stop = 0;
static os_log_t g_log = NULL;

static void
handle_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void
fuxi_set_socket_flags(int fd)
{
    if (fd < 0) return;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
}

static int64_t
fuxi_monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return (int64_t)time(NULL) * 1000LL;
    }
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static NSString *
safe_nsstr(const char *s, NSString *fallback)
{
    if (s == NULL) return fallback;
    NSString *ns = [NSString stringWithUTF8String:s];
    return ns != nil ? ns : fallback;
}

static std::string
json_escape(const std::string &in)
{
    std::string out;
    out.reserve(in.size() + 8u);
    for (unsigned char c : in) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back((char)c);
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20u) {
            char buf[8];
            snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
            out += buf;
        } else {
            out.push_back((char)c);
        }
    }
    return out;
}

static std::string
bytes_to_hex(const uint8_t *buf, size_t len, bool upper)
{
    static const char lo[] = "0123456789abcdef";
    static const char hi[] = "0123456789ABCDEF";
    const char *lut = upper ? hi : lo;
    std::string out;
    out.reserve(len * 2u);
    for (size_t i = 0; i < len; i++) {
        out.push_back(lut[(buf[i] >> 4) & 0x0f]);
        out.push_back(lut[buf[i] & 0x0f]);
    }
    return out;
}

static bool
hex_to_bytes(const char *hex, uint8_t *out, size_t out_len)
{
    if (!hex || strlen(hex) != out_len * 2u) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < out_len; i++) {
        int a = nib(hex[i * 2u]);
        int b = nib(hex[i * 2u + 1u]);
        if (a < 0 || b < 0) return false;
        out[i] = (uint8_t)((a << 4) | b);
    }
    return true;
}

static std::string
iso_utc_now(void)
{
    time_t now = time(NULL);
    struct tm gmt;
    gmtime_r(&now, &gmt);
    char buf[32];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
             gmt.tm_year + 1900, gmt.tm_mon + 1, gmt.tm_mday,
             gmt.tm_hour, gmt.tm_min, gmt.tm_sec);
    return std::string(buf);
}

static bool
atomic_write_file(const std::string &path, const void *data, size_t len, mode_t mode)
{
    std::string tmp = path + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return false;
    const uint8_t *p = (const uint8_t *)data;
    size_t written = 0u;
    while (written < len) {
        ssize_t n = write(fd, p + written, len - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        written += (size_t)n;
    }
    (void)fchmod(fd, mode);
    (void)fsync(fd);
    close(fd);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

static bool
read_whole_file(const std::string &path, std::vector<uint8_t> &out, size_t max_bytes)
{
    out.clear();
    int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (size_t)st.st_size > max_bytes) {
        close(fd);
        return false;
    }
    out.resize((size_t)st.st_size);
    size_t got = 0u;
    while (got < out.size()) {
        ssize_t n = read(fd, out.data() + got, out.size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            out.clear();
            return false;
        }
        got += (size_t)n;
    }
    close(fd);
    return true;
}

static void
ensure_dir_tree(const std::string &dir)
{
    size_t slash = dir.rfind('/');
    if (slash != std::string::npos && slash > 0u) {
        std::string parent = dir.substr(0, slash);
        (void)mkdir(parent.c_str(), 0755);
    }
    (void)mkdir(dir.c_str(), 0700);
    (void)chmod(dir.c_str(), 0700);
}

// ============================================================================
// Multi-IPv4 Fast-Failover DNS + SecureTransport HTTPS Client (Apple Root CA)
// with NSURLSession fallback (for Wi-Fi HTTP proxy setups).
// ============================================================================
static void
push_unique_ip(std::vector<struct in_addr> &out, struct in_addr a)
{
    if (a.s_addr == 0u || a.s_addr == htonl(INADDR_LOOPBACK)) return;
    for (const auto &ex : out) {
        if (ex.s_addr == a.s_addr) return;
    }
    out.push_back(a);
}

static void
udp_dns_a_all(const char *server_ip, const char *host, std::vector<struct in_addr> &out)
{
    if (server_ip == NULL || host == NULL || host[0] == '\0' || strlen(host) > 200u) return;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return;
    fuxi_set_socket_flags(fd);
    struct timeval tv = { 2, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    if (inet_pton(AF_INET, server_ip, &sa.sin_addr) != 1) {
        close(fd);
        return;
    }

    uint8_t pkt[256];
    memset(pkt, 0, sizeof(pkt));
    uint16_t qid = (uint16_t)(arc4random() & 0xffffu);
    pkt[0] = (uint8_t)(qid >> 8);
    pkt[1] = (uint8_t)(qid & 0xffu);
    pkt[2] = 0x01;
    pkt[5] = 0x01;
    size_t pos = 12u;
    const char *p = host;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t l = dot ? (size_t)(dot - p) : strlen(p);
        if (l == 0u || l > 63u || pos + 1u + l + 5u > sizeof(pkt)) {
            close(fd);
            return;
        }
        pkt[pos++] = (uint8_t)l;
        memcpy(pkt + pos, p, l);
        pos += l;
        if (!dot) break;
        p = dot + 1;
    }
    pkt[pos++] = 0;
    pkt[pos++] = 0; pkt[pos++] = 1;
    pkt[pos++] = 0; pkt[pos++] = 1;

    if (sendto(fd, pkt, pos, 0, (struct sockaddr *)&sa, sizeof(sa)) != (ssize_t)pos) {
        close(fd);
        return;
    }
    int64_t dns_deadline = fuxi_monotonic_ms() + 1800LL;
    ssize_t n = -1;
    uint8_t resp[512];
    while (!g_stop) {
        int64_t rem = dns_deadline - fuxi_monotonic_ms();
        if (rem <= 0) break;
        int wait_ms = (rem < 250LL) ? (int)rem : 250;
        struct pollfd dpfd;
        dpfd.fd = fd;
        dpfd.events = POLLIN;
        dpfd.revents = 0;
        int pr = poll(&dpfd, 1, wait_ms);
        if (pr > 0 && (dpfd.revents & POLLIN) != 0) {
            n = recvfrom(fd, resp, sizeof(resp), 0, NULL, NULL);
            break;
        }
        if (pr < 0 && errno != EINTR) break;
    }
    close(fd);
    if (n < 12 || resp[0] != pkt[0] || resp[1] != pkt[1] || (resp[2] & 0x80u) == 0u) return;

    size_t rlen_total = (size_t)n;
    uint16_t qdcount = (uint16_t)((resp[4] << 8) | resp[5]);
    uint16_t ancount = (uint16_t)((resp[6] << 8) | resp[7]);
    size_t off = 12u;
    for (uint16_t q = 0u; q < qdcount; q++) {
        if (!fuxi_ani_skip_dns_name(resp, rlen_total, off, &off) || off + 4u > rlen_total) {
            return;
        }
        off += 4u;
    }
    for (uint16_t i = 0u; i < ancount && off < rlen_total; i++) {
        if (!fuxi_ani_skip_dns_name(resp, rlen_total, off, &off)) break;
        if (off + 10u > rlen_total) break;
        uint16_t rtype = (uint16_t)((resp[off] << 8) | resp[off + 1]);
        uint16_t rlen = (uint16_t)((resp[off + 8] << 8) | resp[off + 9]);
        off += 10u;
        if (rlen > rlen_total - off) break;
        if (rtype == 1u && rlen == 4u) {
            struct in_addr a;
            memcpy(&a.s_addr, resp + off, 4);
            push_unique_ip(out, a);
        }
        off += rlen;
    }
}

typedef const void *(*fuxi_sc_create_t)(CFAllocatorRef, CFStringRef, void *, void *);
typedef CFPropertyListRef (*fuxi_sc_copy_t)(const void *, CFStringRef);

static pthread_once_t g_sc_once = PTHREAD_ONCE_INIT;
static fuxi_sc_create_t g_sc_create = NULL;
static fuxi_sc_copy_t g_sc_copy = NULL;

static void
fuxi_resolve_sc_once(void)
{
    void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration",
                      RTLD_LAZY | RTLD_LOCAL);
    if (sc != NULL) {
        g_sc_create = (fuxi_sc_create_t)dlsym(sc, "SCDynamicStoreCreate");
        g_sc_copy = (fuxi_sc_copy_t)dlsym(sc, "SCDynamicStoreCopyValue");
    }
}

static std::vector<std::string>
discover_ipv4_dns_servers(void)
{
    std::vector<std::string> servers;
    auto add_v4 = [&](const char *s) {
        struct in_addr tmp;
        if (!s || inet_pton(AF_INET, s, &tmp) != 1) return;
        std::string ss(s);
        for (const auto &e : servers) if (e == ss) return;
        servers.push_back(ss);
    };

    (void)pthread_once(&g_sc_once, fuxi_resolve_sc_once);
    if (g_sc_create != NULL && g_sc_copy != NULL) {
        const void *store = g_sc_create(NULL, CFSTR("fuxi_anisetted"), NULL, NULL);
        if (store) {
            CFPropertyListRef gd = g_sc_copy(store, CFSTR("State:/Network/Global/DNS"));
            if (gd && CFGetTypeID(gd) == CFDictionaryGetTypeID()) {
                NSDictionary *d = (__bridge NSDictionary *)gd;
                NSArray *addrs = d[@"ServerAddresses"];
                if ([addrs isKindOfClass:[NSArray class]]) {
                    for (id item in addrs) {
                        if ([item isKindOfClass:[NSString class]]) add_v4([(NSString *)item UTF8String]);
                    }
                }
            }
            if (gd) CFRelease(gd);

            CFPropertyListRef g4 = g_sc_copy(store, CFSTR("State:/Network/Global/IPv4"));
            if (g4 && CFGetTypeID(g4) == CFDictionaryGetTypeID()) {
                NSDictionary *d = (__bridge NSDictionary *)g4;
                NSString *router = d[@"Router"];
                if ([router isKindOfClass:[NSString class]]) add_v4(router.UTF8String);
            }
            if (g4) CFRelease(g4);
            CFRelease(store);
        }
    }
    // Public DNS supplements mitigate dead ISP Apple edge IPs without waiting 60s on NSURLSession.
    add_v4("223.5.5.5");
    add_v4("119.29.29.29");
    add_v4("1.1.1.1");
    return servers;
}

struct BadIpEntry {
    uint32_t addr;
    int64_t  until_ms;
};
static BadIpEntry g_bad_ips[16];
static pthread_mutex_t g_bad_ip_mu = PTHREAD_MUTEX_INITIALIZER;

static bool
is_bad_ip(struct in_addr a)
{
    int64_t now_ms = fuxi_monotonic_ms();
    bool bad = false;
    pthread_mutex_lock(&g_bad_ip_mu);
    for (size_t i = 0; i < sizeof(g_bad_ips) / sizeof(g_bad_ips[0]); i++) {
        if (g_bad_ips[i].addr == a.s_addr && g_bad_ips[i].until_ms > now_ms) {
            bad = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_bad_ip_mu);
    return bad;
}

static void
mark_bad_ip(struct in_addr a)
{
    int64_t now_ms = fuxi_monotonic_ms();
    pthread_mutex_lock(&g_bad_ip_mu);
    size_t slot = 0;
    int64_t oldest_until = INT64_MAX;
    for (size_t i = 0; i < sizeof(g_bad_ips) / sizeof(g_bad_ips[0]); i++) {
        if (g_bad_ips[i].addr == a.s_addr || g_bad_ips[i].until_ms <= now_ms) {
            slot = i;
            break;
        }
        if (g_bad_ips[i].until_ms < oldest_until) {
            oldest_until = g_bad_ips[i].until_ms;
            slot = i;
        }
    }
    g_bad_ips[slot].addr = a.s_addr;
    g_bad_ips[slot].until_ms = now_ms + 600000LL;
    pthread_mutex_unlock(&g_bad_ip_mu);
}

static int
connect_nonblock_ms(struct in_addr addr, uint16_t port, int timeout_ms)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    fuxi_set_socket_flags(fd);
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0) {
        close(fd);
        return -1;
    }
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port);
    sin.sin_addr = addr;

    int rc = connect(fd, (struct sockaddr *)&sin, sizeof(sin));
    if (rc != 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    if (rc != 0) {
        int64_t deadline = fuxi_monotonic_ms() + (int64_t)timeout_ms;
        for (;;) {
            if (g_stop) {
                close(fd);
                return -1;
            }
            int64_t rem = deadline - fuxi_monotonic_ms();
            if (rem <= 0) {
                close(fd);
                return -1;
            }
            int slice = (rem < 250LL) ? (int)rem : 250;
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, slice);
            if (pr < 0 && errno == EINTR) continue;
            if (pr == 0) continue;
            if (pr < 0) {
                close(fd);
                return -1;
            }
            break;
        }
        int so_err = 0;
        socklen_t elen = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &elen) != 0 || so_err != 0) {
            close(fd);
            return -1;
        }
    }
    (void)fcntl(fd, F_SETFL, fl);
    struct timeval tv = { 10, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static OSStatus
st_read(SSLConnectionRef conn, void *data, size_t *len)
{
    int fd = *(const int *)conn;
    size_t want = *len, got = 0;
    while (got < want) {
        ssize_t n = recv(fd, (uint8_t *)data + got, want - got, 0);
        if (n > 0) got += (size_t)n;
        else if (n == 0) { *len = got; return errSSLClosedGraceful; }
        else if (errno == EINTR) continue;
        else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            *len = got;
            return got > 0 ? noErr : errSSLClosedAbort;
        } else {
            *len = got;
            return errSSLClosedAbort;
        }
    }
    *len = got;
    return noErr;
}

static OSStatus
st_write(SSLConnectionRef conn, const void *data, size_t *len)
{
    int fd = *(const int *)conn;
    size_t want = *len, sent = 0;
    while (sent < want) {
        ssize_t n = send(fd, (const uint8_t *)data + sent, want - sent, 0);
        if (n > 0) sent += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else { *len = sent; return errSSLClosedAbort; }
    }
    *len = sent;
    return noErr;
}

static NSData *
https_apple_ipv4(NSString *method, NSURL *u, NSDictionary<NSString *, NSString *> *hdrs,
                 NSData *body, long *statusOut)
{
    NSString *host = u.host;
    NSString *path = u.path.length ? u.path : @"/";
    if (u.query.length) path = [path stringByAppendingFormat:@"?%@", u.query];

    std::vector<struct in_addr> ips;
    auto servers = discover_ipv4_dns_servers();
    for (const auto &srv : servers) {
        if (g_stop) return nil;
        udp_dns_a_all(srv.c_str(), host.UTF8String, ips);
        size_t good = 0;
        for (const auto &ip : ips) {
            if (!is_bad_ip(ip)) good++;
        }
        if (good >= 2u) break;
    }
    if (g_stop) return nil;
    if (ips.empty()) {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.UTF8String, "443", &hints, &res) == 0 && res) {
            for (struct addrinfo *p = res; p; p = p->ai_next) {
                push_unique_ip(ips, ((struct sockaddr_in *)p->ai_addr)->sin_addr);
            }
            freeaddrinfo(res);
        }
    }

    int fd = -1;
    SSLContextRef ssl = NULL;
    char ipbuf[64] = "";
    int tls_attempts = 0;
    for (int pass = 0; pass < 2 && ssl == NULL && !g_stop; pass++) {
        for (const auto &ip : ips) {
            if (g_stop || tls_attempts >= 4) break;
            bool bad = is_bad_ip(ip);
            if ((pass == 0 && bad) || (pass == 1 && !bad)) continue;
            inet_ntop(AF_INET, &ip, ipbuf, sizeof(ipbuf));
            int cand_fd = connect_nonblock_ms(ip, 443, 1800);
            if (cand_fd < 0) {
                if (pass == 0) mark_bad_ip(ip);
                continue;
            }
            tls_attempts++;
            SSLContextRef cand_ssl = SSLCreateContext(NULL, kSSLClientSide, kSSLStreamType);
            if (!cand_ssl) {
                close(cand_fd);
                continue;
            }
            fd = cand_fd;
            SSLSetIOFuncs(cand_ssl, st_read, st_write);
            SSLSetConnection(cand_ssl, &fd);
            SSLSetPeerDomainName(cand_ssl, host.UTF8String, strlen(host.UTF8String));
            OSStatus hs = SSLHandshake(cand_ssl);
            if (hs != noErr) {
                os_log_error(g_log, "fuxi-anisetted: TLS handshake %{public}@ (%{public}s) err=%d",
                             host, ipbuf, (int)hs);
                CFRelease(cand_ssl);
                close(fd);
                fd = -1;
                if (pass == 0) mark_bad_ip(ip);
                continue;
            }
            ssl = cand_ssl;
            break;
        }
    }
    if (fd < 0 || ssl == NULL) {
        os_log_error(g_log, "fuxi-anisetted: direct IPv4 connect/TLS failed for %{public}@ (%zu candidates)",
                     host, ips.size());
        return nil;
    }

    NSMutableString *req = [NSMutableString stringWithFormat:@"%@ %@ HTTP/1.1\r\nHost: %@\r\nConnection: close\r\n",
                            method ?: @"GET", path, host];
    for (NSString *k in hdrs) {
        [req appendFormat:@"%@: %@\r\n", k, hdrs[k]];
    }
    if (body) {
        [req appendFormat:@"Content-Length: %lu\r\n", (unsigned long)body.length];
    }
    [req appendString:@"\r\n"];

    NSData *reqHdr = [req dataUsingEncoding:NSUTF8StringEncoding];
    size_t processed = 0;
    if (!reqHdr.length || SSLWrite(ssl, reqHdr.bytes, reqHdr.length, &processed) != noErr) {
        SSLClose(ssl); CFRelease(ssl); close(fd); return nil;
    }
    if (body.length > 0 && SSLWrite(ssl, body.bytes, body.length, &processed) != noErr) {
        SSLClose(ssl); CFRelease(ssl); close(fd); return nil;
    }

    NSMutableData *raw = [NSMutableData data];
    uint8_t buf[4096];
    int64_t read_deadline = fuxi_monotonic_ms() + 18000LL;
    for (;;) {
        if (g_stop || fuxi_monotonic_ms() >= read_deadline) break;
        size_t n = 0;
        OSStatus r = SSLRead(ssl, buf, sizeof(buf), &n);
        if (n > 0) {
            if (raw.length + n > 1048576u) break;
            [raw appendBytes:buf length:n];
        }
        if (r != noErr) break;
    }
    SSLClose(ssl);
    CFRelease(ssl);
    close(fd);

    const char *bytes = (const char *)raw.bytes;
    size_t len = raw.length;
    size_t hdr_end = 0u;
    if (!fuxi_ani_find_hdr_end(bytes, len, &hdr_end) || hdr_end < 4u) return nil;
    const char *sep = bytes + (hdr_end - 4u);
    long code = 0;
    if (!fuxi_ani_parse_http_status_line(bytes, (size_t)(sep - bytes), &code)) return nil;
    if (statusOut) *statusOut = code;
    NSString *hdrStr = [[NSString alloc] initWithBytes:bytes length:(size_t)(sep - bytes)
                                              encoding:NSISOLatin1StringEncoding];
    const uint8_t *bptr = (const uint8_t *)(sep + 4);
    size_t blen = len - hdr_end;
    NSData *outBody = nil;
    if ([hdrStr.lowercaseString containsString:@"transfer-encoding: chunked"]) {
        std::vector<uint8_t> unchunked(blen > 0u ? blen : 1u);
        size_t out_len = 0u;
        if (!fuxi_ani_decode_chunked_bounds(bptr, blen, unchunked.data(), unchunked.size(), &out_len)) {
            return nil;
        }
        outBody = [NSData dataWithBytes:unchunked.data() length:out_len];
    } else {
        outBody = [NSData dataWithBytes:bptr length:blen];
    }
    os_log_error(g_log, "fuxi-anisetted: HTTPS %{public}@ %{public}@ via %{public}s -> HTTP %ld (%lu B)",
                 method ?: @"GET", host, ipbuf, code, (unsigned long)outBody.length);
    return outBody;
}
#pragma clang diagnostic pop

// Fallback for Wi-Fi HTTP proxy setups where direct port-443 sockets cannot reach Apple directly.
static NSData *
https_apple_nsurlsession(NSString *method, NSURL *u, NSDictionary<NSString *, NSString *> *hdrs,
                         NSData *body, long *statusOut)
{
    static NSURLSession *s_session = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = 10.0;
        cfg.timeoutIntervalForResource = 15.0;
        cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        cfg.HTTPCookieAcceptPolicy = NSHTTPCookieAcceptPolicyNever;
        s_session = [NSURLSession sessionWithConfiguration:cfg];
    });

    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:u];
    req.HTTPMethod = method ?: @"GET";
    for (NSString *k in hdrs) {
        [req setValue:hdrs[k] forHTTPHeaderField:k];
    }
    if (body.length > 0) {
        req.HTTPBody = body;
    }

    __block NSData *respData = nil;
    __block long respCode = 0;
    __block NSError *respErr = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    NSURLSessionDataTask *task = [s_session dataTaskWithRequest:req
                                              completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
        if ([resp isKindOfClass:[NSHTTPURLResponse class]]) {
            respCode = (long)[(NSHTTPURLResponse *)resp statusCode];
        }
        respData = data;
        respErr = err;
        dispatch_semaphore_signal(sem);
    }];
    [task resume];
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 16LL * NSEC_PER_SEC)) != 0) {
        [task cancel];
        os_log_error(g_log, "fuxi-anisetted: NSURLSession timeout %{public}@ %{public}@", method, u.host ?: @"");
        return nil;
    }
    if (respErr) {
        os_log_error(g_log, "fuxi-anisetted: NSURLSession error %{public}@ %{public}@ err=%{public}@",
                     method, u.host ?: @"", respErr.localizedDescription ?: @"");
    }
    if (statusOut) *statusOut = respCode;
    return respData;
}

static NSData *
https_apple_request(NSString *method, NSString *urlStr, NSDictionary<NSString *, NSString *> *hdrs,
                    NSData *body, long *statusOut)
{
    if (statusOut) *statusOut = 0;
    NSURL *u = [NSURL URLWithString:urlStr];
    NSString *host = u.host;
    if (!u || !host.length) return nil;
    NSString *lh = host.lowercaseString;
    if (![lh hasSuffix:@".apple.com"] && ![lh isEqualToString:@"apple.com"]) {
        os_log_error(g_log, "fuxi-anisetted: REFUSE non-apple host %{public}@", host);
        return nil;
    }
    NSData *res = https_apple_ipv4(method, u, hdrs, body, statusOut);
    if (res != nil) return res;
    if (g_stop) return nil;
    return https_apple_nsurlsession(method, u, hdrs, body, statusOut);
}

// ============================================================================
// Persistent Clean-Room ADI / Store AMD / Store MD / KBSYNC State Manager
// ============================================================================
struct AnisetteState {
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    std::string state_dir = FUXI_ANI_DEFAULT_STATE_DIR;
    apple_auth::HardwareId hw{};
    std::string device_id;
    std::string local_user_hash;
    std::string serial_number;
    std::string store_guid;
    std::string routing_info = FUXI_ANI_DEFAULT_RINFO;
    std::unique_ptr<apple_auth::Profile> profile;
    std::unique_ptr<apple_auth::Profile> store_profile;
    std::unordered_map<uint64_t, std::unique_ptr<apple_auth::Profile>> md_profiles;
    fuxi_prov_slot_meta_t prov_meta[FUXI_ANI_MAX_PROV_SESSIONS] = {};
    std::unique_ptr<apple_auth::ProvisioningSession> prov_sessions[FUXI_ANI_MAX_PROV_SESSIONS];
    uint32_t next_prov_sid = 1u;
    fuxi_ani_backoff_t gsa_backoff = {0u, 0LL};
    fuxi_ani_backoff_t store_backoff = {0u, 0LL};
    uint64_t gsa_hits = 0ULL;
    uint64_t store_hits = 0ULL;
    uint64_t kbsync_hits = 0ULL;

    std::string meta_path(void) const { return state_dir + "/state.json"; }
    std::string prof_path(void) const { return state_dir + "/profile.bin"; }
    std::string store_prof_path(void) const { return state_dir + "/store_profile.bin"; }
    std::string md_prof_path(uint64_t dsid) const {
        char buf[64];
        snprintf(buf, sizeof(buf), "/md_%llu.bin", (unsigned long long)dsid);
        return state_dir + std::string(buf);
    }

    void sweep_prov_locked(int64_t now) {
        for (size_t i = 0u; i < FUXI_ANI_MAX_PROV_SESSIONS; i++) {
            if (fuxi_prov_slot_is_expired(&prov_meta[i], now)) {
                prov_meta[i].active = false;
                prov_meta[i].session_id = 0u;
                prov_meta[i].dsid = 0ULL;
                prov_sessions[i].reset();
            }
        }
    }

    static fuxi_ani_platform_t configured_platform(void) {
        int fd = open(FUXI_ANI_PLATFORM_PATH, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) return FUXI_ANI_PLAT_IPHONE;
        fuxi_ani_platform_t plat = FUXI_ANI_PLAT_IPHONE;
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
            (st.st_mode & (S_IWGRP | S_IWOTH)) == 0 &&
            st.st_size >= 0 && st.st_size <= FUXI_ANI_PLATFORM_MAX_BYTES) {
            char raw[FUXI_ANI_PLATFORM_MAX_BYTES + 1];
            ssize_t n;
            do {
                n = read(fd, raw, (size_t)FUXI_ANI_PLATFORM_MAX_BYTES);
            } while (n < 0 && errno == EINTR);
            if (n > 0) {
                raw[n] = '\0';
                plat = fuxi_ani_parse_platform_flag(raw, (size_t)n);
            }
        }
        close(fd);
        return plat;
    }

    static fuxi_ani_platform_t platform_of_profile(const apple_auth::Profile &p) {
        return (p.platform() == apple_auth::ProfilePlatform::iphone)
            ? FUXI_ANI_PLAT_IPHONE
            : FUXI_ANI_PLAT_MAC;
    }

    static std::string generate_synthetic_serial(void) {
        static const char kAlpha[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        uint8_t rnd[10];
        arc4random_buf(rnd, sizeof(rnd));
        std::string s;
        s.reserve(10u);
        for (size_t i = 0u; i < sizeof(rnd); i++) {
            s.push_back(kAlpha[rnd[i] & 31u]);
        }
        return s;
    }

    void ensure_identity_locked(void) {
        if (device_id.empty() || local_user_hash.empty()) {
            arc4random_buf(hw.data(), hw.size());
            device_id = [[[NSUUID UUID] UUIDString] UTF8String];
            NSData *didBytes = [NSData dataWithBytes:device_id.data() length:device_id.size()];
            NSString *b64 = [didBytes base64EncodedStringWithOptions:0];
            if (b64.length > 0) {
                local_user_hash = b64.UTF8String;
            } else {
                uint8_t lu_raw[32];
                arc4random_buf(lu_raw, sizeof(lu_raw));
                local_user_hash = bytes_to_hex(lu_raw, sizeof(lu_raw), true);
            }
            routing_info = FUXI_ANI_DEFAULT_RINFO;
        }
        if (!fuxi_ani_serial_is_valid(serial_number.c_str(), serial_number.size())) {
            serial_number = generate_synthetic_serial();
        }
        if (store_guid.empty()) {
            uint8_t g_raw[6];
            arc4random_buf(g_raw, sizeof(g_raw));
            store_guid = bytes_to_hex(g_raw, sizeof(g_raw), true);
        }
    }

    bool save_meta_locked(void) const {
        NSMutableDictionary *d = [@{
            @"hw_hex": safe_nsstr(bytes_to_hex(hw.data(), hw.size(), false).c_str(), @""),
            @"device_id": safe_nsstr(device_id.c_str(), @""),
            @"local_user_hash": safe_nsstr(local_user_hash.c_str(), @""),
            @"store_guid": safe_nsstr(store_guid.c_str(), @""),
            @"rinfo": safe_nsstr(routing_info.c_str(), @FUXI_ANI_DEFAULT_RINFO),
        } mutableCopy];
        if (fuxi_ani_serial_is_valid(serial_number.c_str(), serial_number.size())) {
            d[@"serial_number"] = safe_nsstr(serial_number.c_str(), @"");
        }
        NSData *json = [NSJSONSerialization dataWithJSONObject:d options:0 error:nil];
        if (!json.length) return false;
        return atomic_write_file(meta_path(), json.bytes, json.length, 0600);
    }

    void load_from_disk_locked(void) {
        std::vector<uint8_t> mb;
        if (!read_whole_file(meta_path(), mb, 16384u)) return;
        id obj = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:mb.data() length:mb.size()]
                                                 options:0
                                                   error:nil];
        if (![obj isKindOfClass:[NSDictionary class]]) return;
        NSDictionary *d = (NSDictionary *)obj;
        NSString *hwHex = d[@"hw_hex"];
        NSString *devId = d[@"device_id"];
        NSString *lu = d[@"local_user_hash"];
        NSString *sn = d[@"serial_number"];
        NSString *sg = d[@"store_guid"];
        NSString *ri = d[@"rinfo"];
        if (![hwHex isKindOfClass:[NSString class]] ||
            ![devId isKindOfClass:[NSString class]] ||
            ![lu isKindOfClass:[NSString class]]) {
            return;
        }
        apple_auth::HardwareId parsed_hw{};
        if (!hex_to_bytes(hwHex.UTF8String, parsed_hw.data(), parsed_hw.size())) return;
        hw = parsed_hw;
        device_id = devId.UTF8String;
        local_user_hash = lu.UTF8String;
        if ([sn isKindOfClass:[NSString class]] && sn.UTF8String != NULL &&
            fuxi_ani_serial_is_valid(sn.UTF8String, strlen(sn.UTF8String))) {
            serial_number = sn.UTF8String;
        }
        if ([sg isKindOfClass:[NSString class]] && sg.length > 0) {
            store_guid = sg.UTF8String;
        }
        if ([ri isKindOfClass:[NSString class]] && ri.length > 0) {
            routing_info = ri.UTF8String;
        }

        std::vector<uint8_t> pb;
        if (read_whole_file(prof_path(), pb, 65536u)) {
            try {
                auto p = apple_auth::Profile::import_file(
                    apple_auth::ByteView(pb.data(), pb.size()), hw, FUXI_ANI_PROFILE_NAME);
                fuxi_ani_platform_t loaded_plat = platform_of_profile(p);
                profile = std::make_unique<apple_auth::Profile>(std::move(p));
                os_log_error(g_log, "fuxi-anisetted: loaded persisted GSA profile (%zu B, plat=%{public}s, rinfo=%{public}s, dev=%{public}s)",
                             pb.size(), fuxi_ani_platform_name(loaded_plat), routing_info.c_str(), device_id.c_str());
            } catch (const std::exception &e) {
                os_log_error(g_log, "fuxi-anisetted: persisted GSA profile invalid (%{public}s), will re-provision", e.what());
                profile.reset();
            }
        }

        std::vector<uint8_t> spb;
        if (read_whole_file(store_prof_path(), spb, 65536u)) {
            try {
                auto sp = apple_auth::Profile::import_file(
                    apple_auth::ByteView(spb.data(), spb.size()), hw, FUXI_ANI_STORE_PROF_NAME);
                store_profile = std::make_unique<apple_auth::Profile>(std::move(sp));
                os_log_error(g_log, "fuxi-anisetted: loaded persisted Store AMD profile (%zu B)", spb.size());
            } catch (const std::exception &e) {
                os_log_error(g_log, "fuxi-anisetted: persisted Store profile invalid (%{public}s), will re-provision", e.what());
                store_profile.reset();
            }
        }
    }

    bool provision_locked(bool force_reset, int plat_override = 0) {
        if (force_reset) {
            profile.reset();
            unlink(prof_path().c_str());
            fuxi_ani_backoff_on_success(&gsa_backoff);
        }
        if (profile) return true;
        int64_t now_ms = fuxi_monotonic_ms();
        if (!force_reset && fuxi_ani_backoff_is_open(&gsa_backoff, now_ms)) {
            return false;
        }

        ensure_dir_tree(state_dir);
        ensure_identity_locked();

        fuxi_ani_platform_t target_plat = configured_platform();
        if (plat_override == FUXI_ANI_PLAT_MAC || plat_override == FUXI_ANI_PLAT_IPHONE) {
            target_plat = (fuxi_ani_platform_t)plat_override;
        }
        if (force_reset && target_plat == FUXI_ANI_PLAT_IPHONE && local_user_hash.size() == 64u && !device_id.empty()) {
            NSData *didBytes = [NSData dataWithBytes:device_id.data() length:device_id.size()];
            NSString *b64 = [didBytes base64EncodedStringWithOptions:0];
            if (b64.length > 0) {
                local_user_hash = b64.UTF8String;
            }
        }
        const char *ci_str = fuxi_ani_client_info_for_platform(target_plat);
        apple_auth::ProfilePlatform aa_plat = (target_plat == FUXI_ANI_PLAT_IPHONE)
            ? apple_auth::ProfilePlatform::iphone
            : apple_auth::ProfilePlatform::mac;

        NSMutableDictionary<NSString *, NSString *> *hdrs = [@{
            @"User-Agent": (target_plat == FUXI_ANI_PLAT_IPHONE) ? @"akd/1.0" : @FUXI_ANI_PROV_USER_AGENT,
            @"Content-Type": @"application/x-www-form-urlencoded",
            @"X-Mme-Device-Id": safe_nsstr(device_id.c_str(), @""),
            @"X-Apple-I-MD-LU": safe_nsstr(local_user_hash.c_str(), @""),
            @"X-MMe-Client-Info": safe_nsstr(ci_str, @FUXI_ANI_PROV_CLIENT_INFO_MAC),
            @"X-Apple-Client-App-Name": (target_plat == FUXI_ANI_PLAT_IPHONE) ? @"akd" : @FUXI_ANI_PROV_APP_NAME,
            @"X-Apple-I-Client-Time": safe_nsstr(iso_utc_now().c_str(), @""),
            @"X-Apple-I-TimeZone": @"UTC",
        } mutableCopy];
        if (target_plat == FUXI_ANI_PLAT_IPHONE) {
            hdrs[@"X-Apple-I-Locale"] = @"en_US";
        } else {
            hdrs[@"X-Apple-Locale"] = @"en_US";
        }
        if (fuxi_ani_serial_is_valid(serial_number.c_str(), serial_number.size())) {
            hdrs[@"X-Apple-I-SRL-NO"] = safe_nsstr(serial_number.c_str(), @"");
        }

        long st = 0;
        NSData *bagData = https_apple_request(@"GET", @"https://gsa.apple.com/grandslam/GsService2/lookup", hdrs, nil, &st);
        if (st != 200 || !bagData.length) {
            int64_t dms = fuxi_ani_backoff_on_failure(&gsa_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            os_log_error(g_log, "fuxi-anisetted: GSA lookup failed http=%ld backoff=%lldms", st, (long long)dms);
            return false;
        }
        NSDictionary *bagPl = [NSPropertyListSerialization propertyListWithData:bagData options:0 format:NULL error:nil];
        NSDictionary *urls = [bagPl isKindOfClass:[NSDictionary class]] ? bagPl[@"urls"] : nil;
        NSString *startUrl = [urls isKindOfClass:[NSDictionary class]] ? urls[@"midStartProvisioning"] : nil;
        NSString *endUrl = [urls isKindOfClass:[NSDictionary class]] ? urls[@"midFinishProvisioning"] : nil;
        if (![startUrl isKindOfClass:[NSString class]] || !startUrl.length ||
            ![endUrl isKindOfClass:[NSString class]] || !endUrl.length) {
            (void)fuxi_ani_backoff_on_failure(&gsa_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            os_log_error(g_log, "fuxi-anisetted: GSA lookup missing provisioning URLs");
            return false;
        }

        hdrs[@"X-Apple-I-Client-Time"] = safe_nsstr(iso_utc_now().c_str(), @"");
        NSString *startXml = @"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict><key>Header</key><dict/><key>Request</key><dict/></dict></plist>";
        NSData *spimResp = https_apple_request(@"POST", startUrl, hdrs,
                                               [startXml dataUsingEncoding:NSUTF8StringEncoding], &st);
        if (st != 200 || !spimResp.length) {
            (void)fuxi_ani_backoff_on_failure(&gsa_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            os_log_error(g_log, "fuxi-anisetted: midStartProvisioning failed http=%ld", st);
            return false;
        }
        NSDictionary *spimPl = [NSPropertyListSerialization propertyListWithData:spimResp options:0 format:NULL error:nil];
        NSDictionary *spimRespDict = [spimPl isKindOfClass:[NSDictionary class]] ? spimPl[@"Response"] : nil;
        NSString *spimB64 = [spimRespDict isKindOfClass:[NSDictionary class]] ? spimRespDict[@"spim"] : nil;
        NSData *spim = [spimB64 isKindOfClass:[NSString class]]
            ? [[NSData alloc] initWithBase64EncodedString:spimB64 options:0] : nil;
        if (!spim.length) {
            (void)fuxi_ani_backoff_on_failure(&gsa_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            os_log_error(g_log, "fuxi-anisetted: midStartProvisioning missing spim");
            return false;
        }

        try {
            apple_auth::ProvisioningSession ps(
                apple_auth::ByteView((const uint8_t *)spim.bytes, spim.length),
                hw, (uint32_t)time(NULL), aa_plat);
            std::string cpimB64 = apple_auth::base64(ps.request());

            hdrs[@"X-Apple-I-Client-Time"] = safe_nsstr(iso_utc_now().c_str(), @"");
            NSString *endXml = [NSString stringWithFormat:
                @"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                "<plist version=\"1.0\"><dict><key>Header</key><dict/><key>Request</key><dict>"
                "<key>cpim</key><string>%s</string></dict></dict></plist>", cpimB64.c_str()];
            NSData *endResp = https_apple_request(@"POST", endUrl, hdrs,
                                                  [endXml dataUsingEncoding:NSUTF8StringEncoding], &st);
            if (st != 200 || !endResp.length) {
                (void)fuxi_ani_backoff_on_failure(&gsa_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
                os_log_error(g_log, "fuxi-anisetted: midFinishProvisioning failed http=%ld", st);
                return false;
            }
            NSDictionary *endPl = [NSPropertyListSerialization propertyListWithData:endResp options:0 format:NULL error:nil];
            NSDictionary *er = [endPl isKindOfClass:[NSDictionary class]] ? endPl[@"Response"] : nil;
            NSString *ptmB64 = [er isKindOfClass:[NSDictionary class]] ? er[@"ptm"] : nil;
            NSString *tkB64 = [er isKindOfClass:[NSDictionary class]] ? er[@"tk"] : nil;
            NSString *ri = [er isKindOfClass:[NSDictionary class]] ? er[@"X-Apple-I-MD-RINFO"] : nil;
            NSData *ptm = [ptmB64 isKindOfClass:[NSString class]]
                ? [[NSData alloc] initWithBase64EncodedString:ptmB64 options:0] : nil;
            NSData *tk = [tkB64 isKindOfClass:[NSString class]]
                ? [[NSData alloc] initWithBase64EncodedString:tkB64 options:0] : nil;
            if (!ptm.length || tk.length != 16) {
                (void)fuxi_ani_backoff_on_failure(&gsa_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
                os_log_error(g_log, "fuxi-anisetted: midFinishProvisioning invalid ptm=%lu tk=%lu",
                             (unsigned long)ptm.length, (unsigned long)tk.length);
                return false;
            }

            apple_auth::Block tkBlk{};
            memcpy(tkBlk.data(), tk.bytes, 16);
            auto p = ps.finish(apple_auth::ByteView((const uint8_t *)ptm.bytes, ptm.length), tkBlk);
            auto blob = p.export_file(hw, FUXI_ANI_PROFILE_NAME);

            if ([ri isKindOfClass:[NSString class]] && ri.length > 0) {
                routing_info = ri.UTF8String;
            } else {
                routing_info = FUXI_ANI_DEFAULT_RINFO;
            }
            (void)save_meta_locked();
            (void)atomic_write_file(prof_path(), blob.data(), blob.size(), 0600);
            profile = std::make_unique<apple_auth::Profile>(std::move(p));
            fuxi_ani_backoff_on_success(&gsa_backoff);
            os_log_error(g_log, "fuxi-anisetted: provisioned GSA OK (plat=%{public}s, blob=%zu B, rinfo=%{public}s, dev=%{public}s)",
                         fuxi_ani_platform_name(target_plat), blob.size(), routing_info.c_str(), device_id.c_str());
            return true;
        } catch (const std::exception &e) {
            (void)fuxi_ani_backoff_on_failure(&gsa_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            os_log_error(g_log, "fuxi-anisetted: GSA provision exception: %{public}s", e.what());
            return false;
        }
    }

    std::string build_headers_json(bool force_reprovision, int plat_override = 0) {
        pthread_mutex_lock(&mu);
        bool ok = provision_locked(force_reprovision, plat_override);
        std::string out;
        if (ok && profile) {
            try {
                fuxi_ani_platform_t active_plat = platform_of_profile(*profile);
                const char *ci_str = fuxi_ani_client_info_for_platform(active_plat);
                std::string mid = profile->machine_id_header();
                std::string otp = profile->otp_header(apple_auth::time_counter(time(NULL)));
                std::string now = iso_utc_now();
                gsa_hits++;
                if (gsa_hits <= 5 || (gsa_hits % 25) == 0) {
                    os_log_error(g_log, "fuxi-anisetted: served GSA OTP #%llu (plat=%{public}s mdLen=%zu mdmLen=%zu rinfo=%{public}s)",
                                 (unsigned long long)gsa_hits, fuxi_ani_platform_name(active_plat),
                                 otp.size(), mid.size(), routing_info.c_str());
                }
                NSMutableDictionary *d = [@{
                    @"ok": @YES,
                    @"X-Apple-I-MD": safe_nsstr(otp.c_str(), @""),
                    @"X-Apple-I-MD-M": safe_nsstr(mid.c_str(), @""),
                    @"X-Apple-I-MD-RINFO": safe_nsstr(routing_info.c_str(), @FUXI_ANI_DEFAULT_RINFO),
                    @"X-Apple-I-MD-LU": safe_nsstr(local_user_hash.c_str(), @""),
                    @"X-Apple-I-SRL-NO": fuxi_ani_serial_is_valid(serial_number.c_str(), serial_number.size())
                        ? safe_nsstr(serial_number.c_str(), @"0") : @"0",
                    @"X-Apple-I-Client-Time": safe_nsstr(now.c_str(), @""),
                    @"X-Apple-I-TimeZone": @"UTC",
                    @"X-Apple-Locale": @"en_US",
                    @"X-Redwood-GSA-Client-Info": safe_nsstr(ci_str, @FUXI_ANI_PROV_CLIENT_INFO_MAC),
                    @"X-Redwood-GSA-Device-Id": safe_nsstr(device_id.c_str(), @""),
                    @"X-Redwood-ADI-Platform": safe_nsstr(fuxi_ani_platform_name(active_plat), @"mac"),
                } mutableCopy];
                if (active_plat == FUXI_ANI_PLAT_IPHONE) {
                    d[@"X-Apple-I-Locale"] = @"en_US";
                }
                NSData *json = [NSJSONSerialization dataWithJSONObject:d options:0 error:nil];
                if (json.length) {
                    out.assign((const char *)json.bytes, json.length);
                }
            } catch (const std::exception &e) {
                os_log_error(g_log, "fuxi-anisetted: GSA otp exception: %{public}s", e.what());
            }
        }
        pthread_mutex_unlock(&mu);
        return out;
    }

    std::string build_login_code_json(void) {
        pthread_mutex_lock(&mu);
        bool ok = provision_locked(false);
        std::string out;
        if (ok && profile) {
            try {
                int64_t now = (int64_t)time(NULL);
                if (now < 0LL) now = 0LL;
                uint32_t ctr = apple_auth::time_counter(now);
                uint32_t ttl = fuxi_ani_login_code_ttl_sec(now);
                apple_auth::Block otp16 = profile->otp(ctr);
                apple_auth::MachineId mid60 = profile->machine_id();
                uint32_t code = 0u;
                bool derived = fuxi_ani_derive_login_code(otp16.data(), mid60.data(), &code);
                volatile uint8_t *votp = otp16.data();
                for (size_t i = 0u; i < otp16.size(); i++) votp[i] = 0u;
                if (derived) {
                    const char *aplat = fuxi_ani_platform_name(platform_of_profile(*profile));
                    char buf[160];
                    int n = snprintf(buf, sizeof(buf),
                                     "{\"code\":%u,\"counter\":%u,\"ttl\":%u,\"adi_platform\":\"%s\"}",
                                     code, ctr, ttl, aplat);
                    if (n > 0 && (size_t)n < sizeof(buf)) {
                        out.assign(buf, (size_t)n);
                    }
                }
            } catch (const std::exception &e) {
                os_log_error(g_log, "fuxi-anisetted: login_code exception: %{public}s", e.what());
            }
        }
        pthread_mutex_unlock(&mu);
        return out;
    }

    bool provision_store_locked(bool force_reset) {
        if (force_reset) {
            store_profile.reset();
            unlink(store_prof_path().c_str());
            fuxi_ani_backoff_on_success(&store_backoff);
        }
        if (store_profile) return true;
        int64_t now_ms = fuxi_monotonic_ms();
        if (!force_reset && fuxi_ani_backoff_is_open(&store_backoff, now_ms)) {
            return false;
        }

        ensure_dir_tree(state_dir);
        ensure_identity_locked();

        NSMutableDictionary<NSString *, NSString *> *hdrs = [@{
            @"User-Agent": @FUXI_ANI_PROV_USER_AGENT,
            @"Content-Type": @"application/x-www-form-urlencoded",
            @"X-Mme-Device-Id": safe_nsstr(device_id.c_str(), @""),
            @"X-Apple-I-MD-LU": safe_nsstr(local_user_hash.c_str(), @""),
            @"X-MMe-Client-Info": @FUXI_ANI_PROV_CLIENT_INFO,
            @"X-Apple-Client-App-Name": @FUXI_ANI_PROV_APP_NAME,
            @"X-Apple-I-Client-Time": safe_nsstr(iso_utc_now().c_str(), @""),
            @"X-Apple-I-TimeZone": @"UTC",
            @"X-Apple-Locale": @"en_US",
        } mutableCopy];

        long st = 0;
        NSData *bagData = https_apple_request(@"GET", @"https://gsa.apple.com/grandslam/GsService2/lookup", hdrs, nil, &st);
        if (st != 200 || !bagData.length) {
            int64_t dms = fuxi_ani_backoff_on_failure(&store_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            os_log_error(g_log, "fuxi-anisetted: store lookup failed http=%ld backoff=%lldms", st, (long long)dms);
            return false;
        }
        NSDictionary *bagPl = [NSPropertyListSerialization propertyListWithData:bagData options:0 format:NULL error:nil];
        NSDictionary *urls = [bagPl isKindOfClass:[NSDictionary class]] ? bagPl[@"urls"] : nil;
        NSString *startUrl = [urls isKindOfClass:[NSDictionary class]] ? urls[@"midStartProvisioning"] : nil;
        if (![startUrl isKindOfClass:[NSString class]] || !startUrl.length) {
            (void)fuxi_ani_backoff_on_failure(&store_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            return false;
        }

        hdrs[@"X-Apple-I-Client-Time"] = safe_nsstr(iso_utc_now().c_str(), @"");
        NSString *startXml = @"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\"><dict><key>Header</key><dict/><key>Request</key><dict/></dict></plist>";
        NSData *spimResp = https_apple_request(@"POST", startUrl, hdrs,
                                               [startXml dataUsingEncoding:NSUTF8StringEncoding], &st);
        if (st != 200 || !spimResp.length) {
            (void)fuxi_ani_backoff_on_failure(&store_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            os_log_error(g_log, "fuxi-anisetted: store midStartProvisioning failed http=%ld", st);
            return false;
        }
        NSDictionary *spimPl = [NSPropertyListSerialization propertyListWithData:spimResp options:0 format:NULL error:nil];
        NSDictionary *spimRespDict = [spimPl isKindOfClass:[NSDictionary class]] ? spimPl[@"Response"] : nil;
        NSString *spimB64 = [spimRespDict isKindOfClass:[NSDictionary class]] ? spimRespDict[@"spim"] : nil;
        NSData *spim = [spimB64 isKindOfClass:[NSString class]]
            ? [[NSData alloc] initWithBase64EncodedString:spimB64 options:0] : nil;
        if (!spim.length) {
            (void)fuxi_ani_backoff_on_failure(&store_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            return false;
        }

        try {
            apple_auth::ProvisioningSession ps(
                apple_auth::ByteView((const uint8_t *)spim.bytes, spim.length),
                hw, (uint32_t)time(NULL), apple_auth::ProfileKind::store);
            std::string cpimB64 = apple_auth::base64(ps.request());

            NSDictionary<NSString *, NSString *> *storeHdrs = @{
                @"User-Agent": @FUXI_ANI_STORE_USER_AGENT,
                @"Content-Type": @"application/x-apple-plist",
                @"Accept-Language": @"en-US",
            };
            NSString *endXml = [NSString stringWithFormat:
                @"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                "<plist version=\"1.0\"><dict>"
                "<key>clientData</key><string>%s</string>"
                "<key>guid</key><string>%s</string>"
                "</dict></plist>", cpimB64.c_str(), store_guid.c_str()];
            NSData *endResp = https_apple_request(@"POST", @FUXI_ANI_STORE_FINISH_URL, storeHdrs,
                                                  [endXml dataUsingEncoding:NSUTF8StringEncoding], &st);
            if (st != 200 || !endResp.length) {
                (void)fuxi_ani_backoff_on_failure(&store_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
                os_log_error(g_log, "fuxi-anisetted: store finish failed http=%ld", st);
                return false;
            }
            NSDictionary *endPl = [NSPropertyListSerialization propertyListWithData:endResp options:0 format:NULL error:nil];
            NSString *siB64 = [endPl isKindOfClass:[NSDictionary class]] ? endPl[@"settingInfo"] : nil;
            NSString *tkB64 = [endPl isKindOfClass:[NSDictionary class]] ? endPl[@"transportKey"] : nil;
            NSData *si = [siB64 isKindOfClass:[NSString class]]
                ? [[NSData alloc] initWithBase64EncodedString:siB64 options:0] : nil;
            NSData *tk = [tkB64 isKindOfClass:[NSString class]]
                ? [[NSData alloc] initWithBase64EncodedString:tkB64 options:0] : nil;
            if (!si.length || tk.length != 16) {
                (void)fuxi_ani_backoff_on_failure(&store_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
                os_log_error(g_log, "fuxi-anisetted: store invalid settingInfo/transportKey");
                return false;
            }

            apple_auth::Block tkBlk{};
            memcpy(tkBlk.data(), tk.bytes, 16);
            auto p = ps.finish(apple_auth::ByteView((const uint8_t *)si.bytes, si.length), tkBlk);
            auto blob = p.export_file(hw, FUXI_ANI_STORE_PROF_NAME);
            (void)save_meta_locked();
            (void)atomic_write_file(store_prof_path(), blob.data(), blob.size(), 0600);
            store_profile = std::make_unique<apple_auth::Profile>(std::move(p));
            fuxi_ani_backoff_on_success(&store_backoff);
            os_log_error(g_log, "fuxi-anisetted: provisioned Store AMD OK (blob=%zu B)", blob.size());
            return true;
        } catch (const std::exception &e) {
            (void)fuxi_ani_backoff_on_failure(&store_backoff, fuxi_monotonic_ms(), 2000LL, 30000LL);
            os_log_error(g_log, "fuxi-anisetted: store provision exception: %{public}s", e.what());
            return false;
        }
    }

    std::string build_store_headers_json(bool force_reprovision) {
        pthread_mutex_lock(&mu);
        bool ok = provision_store_locked(force_reprovision);
        std::string out;
        if (ok && store_profile) {
            try {
                std::string mid = store_profile->machine_id_header();
                std::string otp = store_profile->otp_header(apple_auth::time_counter(time(NULL)));
                store_hits++;
                if (store_hits <= 5 || (store_hits % 25) == 0) {
                    os_log_error(g_log, "fuxi-anisetted: served Store AMD #%llu (amdLen=%zu amdMLen=%zu)",
                                 (unsigned long long)store_hits, otp.size(), mid.size());
                }
                /* Store AMD is ADI v1 (ProfileKind::store, 32-byte OTP); always advertise v1 routing info
                 * (17106176 = 0x01050000), never the GSA v3 routing_info (50660608 = 0x03050000). */
                NSDictionary *d = @{
                    @"ok": @YES,
                    @"X-Apple-AMD": safe_nsstr(otp.c_str(), @""),
                    @"X-Apple-AMD-M": safe_nsstr(mid.c_str(), @""),
                    @"X-Apple-AMD-RINFO": @FUXI_ANI_DEFAULT_RINFO,
                };
                NSData *json = [NSJSONSerialization dataWithJSONObject:d options:0 error:nil];
                if (json.length) {
                    out.assign((const char *)json.bytes, json.length);
                }
            } catch (const std::exception &e) {
                os_log_error(g_log, "fuxi-anisetted: store otp exception: %{public}s", e.what());
            }
        }
        pthread_mutex_unlock(&mu);
        return out;
    }

    std::string build_kbsync_json(uint64_t dsid, const std::string &hw_hex_opt) {
        if (dsid == 0ULL) return "";
        std::string guid_hex;
        pthread_mutex_lock(&mu);
        bool had_guid = !store_guid.empty();
        ensure_identity_locked();
        if (!had_guid) {
            ensure_dir_tree(state_dir);
            (void)save_meta_locked();
        }
        guid_hex = store_guid;
        kbsync_hits++;
        uint64_t hit = kbsync_hits;
        pthread_mutex_unlock(&mu);

        std::vector<uint8_t> hw_bytes;
        std::string used_hex;
        if (fuxi_ani_is_valid_hw_hex(hw_hex_opt.c_str(), hw_hex_opt.size())) {
            hw_bytes.resize(hw_hex_opt.size() / 2u);
            if (hex_to_bytes(hw_hex_opt.c_str(), hw_bytes.data(), hw_bytes.size())) {
                used_hex = hw_hex_opt;
            } else {
                hw_bytes.clear();
            }
        }
        if (hw_bytes.empty()) {
            hw_bytes.resize(6u);
            if (!hex_to_bytes(guid_hex.c_str(), hw_bytes.data(), 6u)) {
                return "";
            }
            used_hex = guid_hex;
        }
        try {
            auto pkt = apple_auth::generate_kbsync(dsid, apple_auth::ByteView(hw_bytes.data(), hw_bytes.size()));
            std::string b64 = apple_auth::base64(pkt);
            if (hit <= 5 || (hit % 25) == 0) {
                os_log_error(g_log, "fuxi-anisetted: served kbsync #%llu (dsid=%llu bytes=%zu)",
                             (unsigned long long)hit, (unsigned long long)dsid, pkt.size());
            }
            NSDictionary *d = @{
                @"ok": @YES,
                @"kbsync": safe_nsstr(b64.c_str(), @""),
                @"bytes": @(pkt.size()),
                @"dsid": [NSString stringWithFormat:@"%llu", (unsigned long long)dsid],
                @"guid": safe_nsstr(used_hex.c_str(), @""),
            };
            NSData *json = [NSJSONSerialization dataWithJSONObject:d options:0 error:nil];
            if (json.length) {
                return std::string((const char *)json.bytes, json.length);
            }
        } catch (const std::exception &e) {
            os_log_error(g_log, "fuxi-anisetted: kbsync exception: %{public}s", e.what());
        }
        return "";
    }

    apple_auth::Profile *load_md_profile_locked(uint64_t dsid) {
        if (dsid == 0ULL || dsid == UINT64_MAX || dsid == (UINT64_MAX - 1ULL)) return nullptr;
        auto it = md_profiles.find(dsid);
        if (it != md_profiles.end() && it->second) {
            return it->second.get();
        }
        std::vector<uint8_t> mb;
        if (!read_whole_file(md_prof_path(dsid), mb, 65536u)) {
            return nullptr;
        }
        try {
            auto p = apple_auth::Profile::import_file(
                apple_auth::ByteView(mb.data(), mb.size()), hw, FUXI_ANI_STORE_PROF_NAME);
            if (md_profiles.size() >= FUXI_ANI_MAX_MD_CACHE) {
                md_profiles.erase(md_profiles.begin());
            }
            auto up = std::make_unique<apple_auth::Profile>(std::move(p));
            apple_auth::Profile *raw = up.get();
            md_profiles[dsid] = std::move(up);
            return raw;
        } catch (const std::exception &e) {
            os_log_error(g_log, "fuxi-anisetted: persisted MD profile invalid dsid=%llu (%{public}s)",
                         (unsigned long long)dsid, e.what());
            unlink(md_prof_path(dsid).c_str());
            return nullptr;
        }
    }

    int build_md_headers_json(uint64_t dsid, std::string &out_json) {
        out_json.clear();
        pthread_mutex_lock(&mu);
        apple_auth::Profile *p = load_md_profile_locked(dsid);
        if (!p) {
            pthread_mutex_unlock(&mu);
            out_json = "{\"provisioned\":false}";
            return 404;
        }
        int status = 500;
        try {
            std::string mid = p->machine_id_header();
            std::string otp = p->otp_header(apple_auth::time_counter(time(NULL)));
            NSDictionary *d = @{
                @"ok": @YES,
                @"X-Apple-MD": safe_nsstr(otp.c_str(), @""),
                @"X-Apple-MD-M": safe_nsstr(mid.c_str(), @""),
            };
            NSData *json = [NSJSONSerialization dataWithJSONObject:d options:0 error:nil];
            if (json.length) {
                out_json.assign((const char *)json.bytes, json.length);
                status = 200;
            }
        } catch (const std::exception &e) {
            os_log_error(g_log, "fuxi-anisetted: md otp exception dsid=%llu (%{public}s)",
                         (unsigned long long)dsid, e.what());
            out_json = "{\"error\":\"md_otp_failed\"}";
        }
        pthread_mutex_unlock(&mu);
        return status;
    }

    int start_provisioning_json(uint64_t dsid, bool is_store_amd,
                                const std::vector<uint8_t> &req_body, std::string &out_json) {
        out_json.clear();
        std::vector<uint8_t> spim_bytes;
        if (req_body.empty()) {
            out_json = "{\"error\":\"empty_spim\"}";
            return 400;
        }
        if (req_body[0] == '{') {
            NSData *raw = [NSData dataWithBytes:req_body.data() length:req_body.size()];
            id obj = [NSJSONSerialization JSONObjectWithData:raw options:0 error:nil];
            NSString *b64 = [obj isKindOfClass:[NSDictionary class]] ? ((NSDictionary *)obj)[@"spim"] : nil;
            NSData *dec = [b64 isKindOfClass:[NSString class]]
                ? [[NSData alloc] initWithBase64EncodedString:b64 options:NSDataBase64DecodingIgnoreUnknownCharacters] : nil;
            if (dec.length == 0) {
                out_json = "{\"error\":\"invalid_spim_json\"}";
                return 400;
            }
            spim_bytes.assign((const uint8_t *)dec.bytes, (const uint8_t *)dec.bytes + dec.length);
        } else {
            spim_bytes = req_body;
        }
        if (spim_bytes.size() < 64u || spim_bytes.size() > 4096u) {
            out_json = "{\"error\":\"invalid_spim_size\"}";
            return 400;
        }

        pthread_mutex_lock(&mu);
        ensure_dir_tree(state_dir);
        bool had_id = !device_id.empty();
        ensure_identity_locked();
        if (!had_id) (void)save_meta_locked();
        int64_t now = (int64_t)time(NULL);
        sweep_prov_locked(now);
        uint64_t eff_dsid = is_store_amd ? UINT64_MAX : dsid;
        int status = 500;
        try {
            auto ps = std::make_unique<apple_auth::ProvisioningSession>(
                apple_auth::ByteView(spim_bytes.data(), spim_bytes.size()),
                hw, (uint32_t)now, eff_dsid);
            std::string cpim_b64 = apple_auth::base64(ps->request());
            size_t slot = fuxi_prov_pick_slot(prov_meta, FUXI_ANI_MAX_PROV_SESSIONS, now);
            uint32_t sid = fuxi_prov_next_sid(&next_prov_sid);
            prov_sessions[slot].reset();
            prov_sessions[slot] = std::move(ps);
            prov_meta[slot].session_id = sid;
            prov_meta[slot].dsid = eff_dsid;
            prov_meta[slot].created_at = now;
            prov_meta[slot].is_store_amd = is_store_amd;
            prov_meta[slot].active = true;

            NSDictionary *d = @{
                @"session_id": @(sid),
                @"cpim": safe_nsstr(cpim_b64.c_str(), @""),
            };
            NSData *json = [NSJSONSerialization dataWithJSONObject:d options:0 error:nil];
            if (json.length) {
                out_json.assign((const char *)json.bytes, json.length);
                status = 200;
                os_log_error(g_log, "fuxi-anisetted: %{public}s start OK (dsid=%llu sid=%u spim=%zu B)",
                             is_store_amd ? "store" : "md", (unsigned long long)eff_dsid, sid, spim_bytes.size());
            }
        } catch (const std::exception &e) {
            os_log_error(g_log, "fuxi-anisetted: %{public}s start exception dsid=%llu: %{public}s",
                         is_store_amd ? "store" : "md", (unsigned long long)eff_dsid, e.what());
            NSDictionary *ed = @{
                @"error": @"start_failed",
                @"detail": safe_nsstr(e.what(), @"exception"),
            };
            NSData *ej = [NSJSONSerialization dataWithJSONObject:ed options:0 error:nil];
            out_json = ej.length ? std::string((const char *)ej.bytes, ej.length) : "{\"error\":\"start_failed\"}";
            status = 400;
        }
        pthread_mutex_unlock(&mu);
        return status;
    }

    int finish_provisioning_json(uint64_t dsid, bool is_store_amd, uint32_t sid,
                                 const std::vector<uint8_t> &req_body, std::string &out_json) {
        out_json.clear();
        if (req_body.empty()) {
            out_json = "{\"error\":\"empty_body\"}";
            return 400;
        }
        NSData *raw = [NSData dataWithBytes:req_body.data() length:req_body.size()];
        id obj = [NSJSONSerialization JSONObjectWithData:raw options:0 error:nil];
        if (![obj isKindOfClass:[NSDictionary class]]) {
            out_json = "{\"error\":\"invalid_json\"}";
            return 400;
        }
        NSDictionary *dict = (NSDictionary *)obj;
        NSString *siB64 = [dict[@"settingInfo"] isKindOfClass:[NSString class]] ? dict[@"settingInfo"] : nil;
        NSString *tkB64 = [dict[@"transportKey"] isKindOfClass:[NSString class]] ? dict[@"transportKey"] : nil;
        NSData *si = siB64.length
            ? [[NSData alloc] initWithBase64EncodedString:siB64 options:NSDataBase64DecodingIgnoreUnknownCharacters] : nil;
        NSData *tk = tkB64.length
            ? [[NSData alloc] initWithBase64EncodedString:tkB64 options:NSDataBase64DecodingIgnoreUnknownCharacters] : nil;
        if (!si.length || tk.length != 16) {
            out_json = "{\"error\":\"invalid_settingInfo_or_transportKey\"}";
            return 400;
        }
        apple_auth::Block tkBlk{};
        memcpy(tkBlk.data(), tk.bytes, 16);

        pthread_mutex_lock(&mu);
        int64_t now = (int64_t)time(NULL);
        sweep_prov_locked(now);
        uint64_t eff_dsid = is_store_amd ? UINT64_MAX : dsid;
        int idx = fuxi_prov_find_slot(prov_meta, FUXI_ANI_MAX_PROV_SESSIONS, sid, eff_dsid, is_store_amd, now);
        if (idx < 0 || !prov_sessions[idx]) {
            pthread_mutex_unlock(&mu);
            out_json = "{\"error\":\"session_not_found\"}";
            return 404;
        }
        int status = 500;
        try {
            auto p = prov_sessions[idx]->finish(
                apple_auth::ByteView((const uint8_t *)si.bytes, si.length), tkBlk);
            auto blob = p.export_file(hw, FUXI_ANI_STORE_PROF_NAME);
            (void)save_meta_locked();
            if (is_store_amd) {
                (void)atomic_write_file(store_prof_path(), blob.data(), blob.size(), 0600);
                store_profile = std::make_unique<apple_auth::Profile>(std::move(p));
            } else {
                (void)atomic_write_file(md_prof_path(dsid), blob.data(), blob.size(), 0600);
                if (md_profiles.size() >= FUXI_ANI_MAX_MD_CACHE && md_profiles.find(dsid) == md_profiles.end()) {
                    md_profiles.erase(md_profiles.begin());
                }
                md_profiles[dsid] = std::make_unique<apple_auth::Profile>(std::move(p));
            }
            prov_sessions[idx].reset();
            prov_meta[idx].active = false;
            prov_meta[idx].session_id = 0u;
            prov_meta[idx].dsid = 0ULL;
            os_log_error(g_log, "fuxi-anisetted: %{public}s finish OK (dsid=%llu sid=%u blob=%zu B)",
                         is_store_amd ? "store" : "md", (unsigned long long)eff_dsid, sid, blob.size());
            out_json = "{\"status\":\"ok\"}";
            status = 200;
        } catch (const std::exception &e) {
            os_log_error(g_log, "fuxi-anisetted: %{public}s finish exception dsid=%llu sid=%u: %{public}s",
                         is_store_amd ? "store" : "md", (unsigned long long)eff_dsid, sid, e.what());
            prov_sessions[idx].reset();
            prov_meta[idx].active = false;
            prov_meta[idx].session_id = 0u;
            prov_meta[idx].dsid = 0ULL;
            NSDictionary *ed = @{
                @"error": @"finish_failed",
                @"detail": safe_nsstr(e.what(), @"exception"),
            };
            NSData *ej = [NSJSONSerialization dataWithJSONObject:ed options:0 error:nil];
            out_json = ej.length ? std::string((const char *)ej.bytes, ej.length) : "{\"error\":\"finish_failed\"}";
            status = 500;
        }
        pthread_mutex_unlock(&mu);
        return status;
    }

    void erase_md_profile(uint64_t dsid) {
        pthread_mutex_lock(&mu);
        md_profiles.erase(dsid);
        unlink(md_prof_path(dsid).c_str());
        for (size_t i = 0u; i < FUXI_ANI_MAX_PROV_SESSIONS; i++) {
            if (prov_meta[i].active && !prov_meta[i].is_store_amd && prov_meta[i].dsid == dsid) {
                prov_meta[i].active = false;
                prov_meta[i].session_id = 0u;
                prov_meta[i].dsid = 0ULL;
                prov_sessions[i].reset();
            }
        }
        pthread_mutex_unlock(&mu);
        os_log_error(g_log, "fuxi-anisetted: erased MD profile dsid=%llu", (unsigned long long)dsid);
    }

    void erase_store_profile(void) {
        pthread_mutex_lock(&mu);
        store_profile.reset();
        unlink(store_prof_path().c_str());
        fuxi_ani_backoff_on_success(&store_backoff);
        for (size_t i = 0u; i < FUXI_ANI_MAX_PROV_SESSIONS; i++) {
            if (prov_meta[i].active && prov_meta[i].is_store_amd) {
                prov_meta[i].active = false;
                prov_meta[i].session_id = 0u;
                prov_meta[i].dsid = 0ULL;
                prov_sessions[i].reset();
            }
        }
        pthread_mutex_unlock(&mu);
        os_log_error(g_log, "fuxi-anisetted: erased Store AMD profile");
    }

    std::string build_health_json(void) {
        pthread_mutex_lock(&mu);
        bool prov = (profile != nullptr);
        bool sprov = (store_profile != nullptr);
        size_t md_cnt = md_profiles.size();
        const char *aplat = prov ? fuxi_ani_platform_name(platform_of_profile(*profile)) : "none";
        std::string ri = json_escape(routing_info);
        uint64_t gh = gsa_hits, sh = store_hits, kh = kbsync_hits;
        pthread_mutex_unlock(&mu);
        std::string ver = json_escape(apple_auth::version() ? apple_auth::version() : "unknown");
        char buf[640];
        snprintf(buf, sizeof(buf),
                 "{\"status\":\"ok\",\"engine\":\"redwood-apple-auth\","
                 "\"provisioned\":%s,\"adi_platform\":\"%s\",\"store_provisioned\":%s,"
                 "\"md_v1\":true,\"md_count\":%zu,\"kbsync\":true,\"login_code\":true,"
                 "\"gsa_hits\":%llu,\"store_hits\":%llu,\"kbsync_hits\":%llu,"
                 "\"rinfo\":\"%s\",\"version\":\"%s\"}",
                 prov ? "true" : "false", aplat, sprov ? "true" : "false", md_cnt,
                 (unsigned long long)gh, (unsigned long long)sh, (unsigned long long)kh,
                 ri.c_str(), ver.c_str());
        return std::string(buf);
    }
};

static AnisetteState g_state;

// ============================================================================
// Minimal Hardened Loopback HTTP/1.1 Server
// ============================================================================
static void
send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0u;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

static void
send_http_json(int cfd, int status, const char *reason, const std::string &body)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: application/json\r\n"
                     "Content-Length: %zu\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n\r\n",
                     status, reason, body.size());
    if (n > 0) send_all(cfd, hdr, (size_t)n);
    if (!body.empty()) send_all(cfd, body.data(), body.size());
}

static void
send_http_binary(int cfd, int status, const char *reason, const uint8_t *data, size_t len)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: application/octet-stream\r\n"
                     "Content-Length: %zu\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n\r\n",
                     status, reason, len);
    if (n > 0) send_all(cfd, hdr, (size_t)n);
    if (data && len > 0u) send_all(cfd, data, len);
}

static bool
absinthe_relay_load(char *host_out, size_t host_cap, uint16_t *port_out)
{
    if (host_out && host_cap > 0u) host_out[0] = 0;
    if (port_out) *port_out = 16969u;
    static const char *const kPaths[] = {
        "/private/var/mobile/Media/fuxi-absinthe-relay.txt",
        "/private/var/db/fuxi-absinthe-relay.txt",
        "/private/var/ngpu/etc/absinthe-relay.txt",
    };
    for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); ++i) {
        FILE *f = fopen(kPaths[i], "r");
        if (!f) continue;
        char line[128] = {0};
        const char *got = fgets(line, sizeof(line), f);
        fclose(f);
        if (!got) continue;
        line[strcspn(line, "\r\n \t#")] = 0;
        if (!line[0]) continue;
        uint16_t port = 16969u;
        char *colon = strchr(line, ':');
        if (colon) {
            *colon = 0;
            unsigned long p = strtoul(colon + 1, NULL, 10);
            if (p > 0ul && p <= 65535ul) port = (uint16_t)p;
        }
        if (!line[0]) continue;
        if (host_out && host_cap > 0u) strlcpy(host_out, line, host_cap);
        if (port_out) *port_out = port;
        return true;
    }
    return false;
}

static int
absinthe_connect_timeout(const char *host, uint16_t port, int timeout_ms, int *err_out)
{
    if (err_out) *err_out = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        if (err_out) *err_out = errno;
        return -1;
    }
    fuxi_set_socket_flags(fd);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        if (err_out) *err_out = EINVAL;
        close(fd);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        if (err_out) *err_out = errno;
        close(fd);
        return -1;
    }
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc != 0) {
        if (errno != EINPROGRESS) {
            if (err_out) *err_out = errno;
            close(fd);
            return -1;
        }
        struct pollfd pfd = { fd, POLLOUT, 0 };
        int pr;
        do {
            pr = poll(&pfd, 1, timeout_ms);
        } while (pr < 0 && errno == EINTR);
        int so_err = 0;
        socklen_t so_len = sizeof(so_err);
        if (pr <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
            if (err_out) *err_out = (pr == 0) ? ETIMEDOUT : (so_err ? so_err : errno);
            close(fd);
            return -1;
        }
    }
    (void)fcntl(fd, F_SETFL, flags);
    return fd;
}

static int64_t g_local_sapd_dead_until_ms = 0LL;

static bool
http_forward_to_host(const char *host, uint16_t port,
                     const char *method, const char *req_path,
                     const uint8_t *req_body, size_t req_len,
                     int conn_timeout_ms, int io_timeout_sec,
                     bool retry_timeout,
                     std::vector<uint8_t> &resp_body_out, int *err_out)
{
    resp_body_out.clear();
    if (err_out) *err_out = 0;
    int err = 0;
    int fd = absinthe_connect_timeout(host, port, conn_timeout_ms, &err);
    if (fd < 0 && retry_timeout && err == ETIMEDOUT) {
        fd = absinthe_connect_timeout(host, port, conn_timeout_ms, &err);
    }
    if (fd < 0) {
        if (err_out) *err_out = err;
        return false;
    }
    struct timeval tv = { io_timeout_sec, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    char hdr[256];
    int hl = snprintf(hdr, sizeof(hdr),
                      "%s %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: application/octet-stream\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                      method, req_path, host, (unsigned)port, req_len);
    if (hl > 0) send_all(fd, hdr, (size_t)hl);
    if (req_body && req_len > 0u) send_all(fd, req_body, req_len);

    std::vector<uint8_t> raw;
    raw.reserve(2048u);
    uint8_t chunk[2048];
    bool overflow = false;
    for (;;) {
        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n < 0 && raw.empty()) err = errno;
            break;
        }
        if (raw.size() + (size_t)n > 262144u) {
            overflow = true;
            break;
        }
        raw.insert(raw.end(), chunk, chunk + n);
    }
    close(fd);
    if (overflow) {
        if (err_out) *err_out = EMSGSIZE;
        return false;
    }

    size_t hdr_end = 0u;
    if (!fuxi_ani_find_hdr_end((const char *)raw.data(), raw.size(), &hdr_end)) {
        if (err_out) *err_out = err ? err : EPROTO;
        return false;
    }
    if (hdr_end < 12u ||
        (memcmp(raw.data(), "HTTP/1.1 200", 12u) != 0 && memcmp(raw.data(), "HTTP/1.0 200", 12u) != 0)) {
        if (err_out) *err_out = EIO;
        return false;
    }
    resp_body_out.assign(raw.begin() + (ptrdiff_t)hdr_end, raw.end());
    return !resp_body_out.empty();
}

static bool
absinthe_forward_http(const char *method, const char *req_path,
                      const uint8_t *req_body, size_t req_len,
                      int conn_timeout_ms, int io_timeout_sec,
                      bool retry_timeout,
                      std::vector<uint8_t> &resp_body_out, int *err_out)
{
    resp_body_out.clear();
    if (err_out) *err_out = 0;
    char host[64] = {0};
    uint16_t port = 16969u;
    if (!absinthe_relay_load(host, sizeof(host), &port)) {
        if (err_out) *err_out = ENOENT;
        return false;
    }
    int err = 0;
    int fd = absinthe_connect_timeout(host, port, conn_timeout_ms, &err);
    if (fd < 0 && retry_timeout && err == ETIMEDOUT) {
        fd = absinthe_connect_timeout(host, port, conn_timeout_ms, &err);
    }
    if (fd < 0) {
        if (err_out) *err_out = err;
        return false;
    }
    struct timeval tv = { io_timeout_sec, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    char hdr[256];
    int hl = snprintf(hdr, sizeof(hdr),
                      "%s %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                      method, req_path, host, (unsigned)port, req_len);
    if (hl > 0) send_all(fd, hdr, (size_t)hl);
    if (req_body && req_len > 0u) send_all(fd, req_body, req_len);

    std::vector<uint8_t> raw;
    raw.reserve(2048u);
    uint8_t chunk[2048];
    bool overflow = false;
    for (;;) {
        ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n < 0 && raw.empty()) err = errno;
            break;
        }
        if (raw.size() + (size_t)n > 262144u) {
            overflow = true;
            break;
        }
        raw.insert(raw.end(), chunk, chunk + n);
    }
    close(fd);
    if (overflow) {
        if (err_out) *err_out = EMSGSIZE;
        return false;
    }

    size_t hdr_end = 0u;
    if (!fuxi_ani_find_hdr_end((const char *)raw.data(), raw.size(), &hdr_end)) {
        if (err_out) *err_out = err ? err : EPROTO;
        return false;
    }
    if (hdr_end < 12u ||
        (memcmp(raw.data(), "HTTP/1.1 200", 12u) != 0 && memcmp(raw.data(), "HTTP/1.0 200", 12u) != 0)) {
        if (err_out) *err_out = EIO;
        return false;
    }
    resp_body_out.assign(raw.begin() + (ptrdiff_t)hdr_end, raw.end());
    return !resp_body_out.empty();
}

static const char *
http_reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default:  return "Error";
    }
}

static bool
recv_http_request(int cfd, std::string &method_out, std::string &path_out,
                  std::vector<uint8_t> &body_out, int &err_status_out)
{
    method_out.clear();
    path_out.clear();
    body_out.clear();
    err_status_out = 400;

    std::vector<uint8_t> raw;
    raw.reserve(1024u);
    size_t hdr_end = 0u;
    char chunk[2048];

    while (!fuxi_ani_find_hdr_end((const char *)raw.data(), raw.size(), &hdr_end)) {
        if (raw.size() >= FUXI_ANI_MAX_HDR_BYTES) {
            err_status_out = 400;
            return false;
        }
        size_t want = sizeof(chunk);
        if (raw.size() + want > FUXI_ANI_MAX_HDR_BYTES) {
            want = FUXI_ANI_MAX_HDR_BYTES - raw.size();
        }
        ssize_t n = recv(cfd, chunk, want, 0);
        if (n < 0 && errno == EINTR) {
            if (g_stop) { err_status_out = 0; return false; }
            continue;
        }
        if (n <= 0) {
            err_status_out = (n == 0 && raw.empty()) ? 0 : 400;
            return false;
        }
        raw.insert(raw.end(), (const uint8_t *)chunk, (const uint8_t *)chunk + n);
    }

    size_t rl_end = 0u;
    while (rl_end + 1u < hdr_end && !(raw[rl_end] == '\r' && raw[rl_end + 1u] == '\n')) {
        unsigned char c = raw[rl_end];
        if (c < 0x20u || c == 0x7fu) { err_status_out = 400; return false; }
        rl_end++;
    }
    const char *rl = (const char *)raw.data();
    size_t sp1 = 0u;
    while (sp1 < rl_end && rl[sp1] != ' ') sp1++;
    if (sp1 == 0u || sp1 > 15u || sp1 + 1u >= rl_end) { err_status_out = 400; return false; }
    size_t pstart = sp1 + 1u;
    size_t sp2 = pstart;
    while (sp2 < rl_end && rl[sp2] != ' ') sp2++;
    size_t plen = sp2 - pstart;
    if (plen == 0u || plen > 255u || rl[pstart] != '/') { err_status_out = 400; return false; }
    if (sp2 < rl_end) {
        size_t vstart = sp2 + 1u;
        if (rl_end - vstart < 7u || memcmp(rl + vstart, "HTTP/1.", 7u) != 0) {
            err_status_out = 400;
            return false;
        }
    }
    method_out.assign(rl, sp1);
    path_out.assign(rl + pstart, plen);

    size_t content_len = 0u;
    if (!fuxi_ani_parse_content_length((const char *)raw.data(), hdr_end, &content_len, &err_status_out)) {
        return false;
    }

    size_t total_need = hdr_end + content_len;
    while (raw.size() < total_need) {
        size_t remain = total_need - raw.size();
        size_t want = remain < sizeof(chunk) ? remain : sizeof(chunk);
        ssize_t n = recv(cfd, chunk, want, 0);
        if (n < 0 && errno == EINTR) {
            if (g_stop) { err_status_out = 0; return false; }
            continue;
        }
        if (n <= 0) { err_status_out = 400; return false; }
        raw.insert(raw.end(), (const uint8_t *)chunk, (const uint8_t *)chunk + n);
    }
    if (content_len > 0u) {
        body_out.assign(raw.begin() + (ptrdiff_t)hdr_end, raw.begin() + (ptrdiff_t)total_need);
    }
    return true;
}

static void
parse_query_params(const char *path, uint64_t *dsid_out, uint32_t *sid_out, std::string *hw_out)
{
    if (dsid_out) *dsid_out = 0ULL;
    if (sid_out) *sid_out = 0u;
    if (hw_out) hw_out->clear();
    const char *q = strchr(path, '?');
    if (!q) return;
    q++;
    while (*q != '\0') {
        const char *amp = strchr(q, '&');
        size_t plen = amp ? (size_t)(amp - q) : strlen(q);
        if (plen > 5u && strncmp(q, "dsid=", 5u) == 0 && dsid_out) {
            uint64_t v = 0ULL;
            if (fuxi_ani_parse_positive_dsid(q + 5u, plen - 5u, &v)) *dsid_out = v;
        } else if (plen > 11u && strncmp(q, "session_id=", 11u) == 0 && sid_out) {
            uint32_t s = 0u;
            if (fuxi_ani_parse_u32_nonzero(q + 11u, plen - 11u, &s)) *sid_out = s;
        } else if (plen > 3u && strncmp(q, "hw=", 3u) == 0 && hw_out) {
            size_t vlen = plen - 3u;
            if (fuxi_ani_is_valid_hw_hex(q + 3u, vlen)) hw_out->assign(q + 3u, vlen);
        }
        if (!amp) break;
        q = amp + 1;
    }
}

static void
handle_client(int cfd)
{
    @autoreleasepool {
        struct timeval tv = {5, 0};
        (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        std::string method_str, path_str;
        std::vector<uint8_t> req_body;
        int err_st = 400;
        if (!recv_http_request(cfd, method_str, path_str, req_body, err_st)) {
            if (err_st != 0) {
                send_http_json(cfd, err_st, http_reason(err_st),
                               err_st == 413 ? "{\"error\":\"payload_too_large\"}" : "{\"error\":\"bad_request\"}");
            }
            close(cfd);
            return;
        }
        const char *method = method_str.c_str();
        const char *path = path_str.c_str();

        if (strcmp(path, "/health") == 0) {
            send_http_json(cfd, 200, "OK", g_state.build_health_json());
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/mescal-sign")) {
            if (strcmp(method, "POST") != 0) {
                send_http_json(cfd, 405, "Method Not Allowed", "{\"error\":\"method_not_allowed\"}");
                close(cfd);
                return;
            }
            std::vector<uint8_t> sig;
            int err = 0;
            const char *src = "none";
            int64_t now_ms = fuxi_monotonic_ms();
            if (now_ms >= __atomic_load_n(&g_local_sapd_dead_until_ms, __ATOMIC_RELAXED)) {
                if (http_forward_to_host("127.0.0.1", 8099u, "POST", "/sign",
                                         req_body.data(), req_body.size(),
                                         500, 35, false, sig, &err)) {
                    src = "sapd";
                } else {
                    __atomic_store_n(&g_local_sapd_dead_until_ms, fuxi_monotonic_ms() + 5000LL, __ATOMIC_RELAXED);
                }
            }
            if (sig.empty()) {
                if (absinthe_forward_http("POST", "/mescal-sign", req_body.data(), req_body.size(),
                                          3000, 15, true, sig, &err)) {
                    src = "relay";
                }
            }
            if (!sig.empty()) {
                os_log_error(g_log, "fuxi-anisetted: proxied /mescal-sign %zu B -> sig=%zu B (src=%{public}s)",
                             req_body.size(), sig.size(), src);
                send_http_binary(cfd, 200, "OK", sig.data(), sig.size());
            } else {
                os_log_error(g_log, "fuxi-anisetted: /mescal-sign failed (%zu B, errno=%d)",
                             req_body.size(), err);
                send_http_json(cfd, 503, "Service Unavailable", "{\"error\":\"mescal_sign_failed\"}");
            }
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/absinthe-healthz")) {
            std::vector<uint8_t> resp_body;
            int err = 0;
            bool ok = absinthe_forward_http("GET", "/healthz", NULL, 0u, 2500, 4, false, resp_body, &err);
            if (!ok) {
                ok = http_forward_to_host("127.0.0.1", 19836u, "GET", "/healthz",
                                          NULL, 0u, 1500, 4, false, resp_body, &err);
            }
            if (ok) {
                send_http_json(cfd, 200, "OK", std::string((const char *)resp_body.data(), resp_body.size()));
            } else {
                char ebuf[128];
                snprintf(ebuf, sizeof(ebuf), "{\"error\":\"%s\",\"errno\":%d}",
                         err == ENOENT ? "relay_not_configured" : "relay_unreachable", err);
                send_http_json(cfd, 503, "Service Unavailable", ebuf);
            }
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/absinthe-sign")) {
            if (strcmp(method, "POST") != 0) {
                send_http_json(cfd, 405, "Method Not Allowed", "{\"error\":\"method_not_allowed\"}");
                close(cfd);
                return;
            }
            struct timeval stv = {55, 0};
            (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
            std::vector<uint8_t> sig;
            int err = 0;
            bool ok = absinthe_forward_http("POST", "/absinthe-sign", req_body.data(), req_body.size(),
                                            3000, 50, true, sig, &err);
            if (!ok) {
                ok = http_forward_to_host("127.0.0.1", 19836u, "POST", "/absinthe-sign",
                                          req_body.data(), req_body.size(),
                                          2000, 50, true, sig, &err);
            }
            if (ok) {
                os_log_error(g_log, "fuxi-anisetted: proxied /absinthe-sign %zu B -> sig=%zu B",
                             req_body.size(), sig.size());
                send_http_binary(cfd, 200, "OK", sig.data(), sig.size());
            } else {
                os_log_error(g_log, "fuxi-anisetted: /absinthe-sign proxy failed (%zu B, errno=%d)",
                             req_body.size(), err);
                send_http_json(cfd, 503, "Service Unavailable",
                               err == ENOENT ? "{\"error\":\"relay_not_configured\"}" : "{\"error\":\"absinthe_proxy_failed\"}");
            }
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/kbsync")) {
            uint64_t dsid = 0ULL;
            std::string hw_opt;
            parse_query_params(path, &dsid, NULL, &hw_opt);
            if (dsid == 0ULL) {
                send_http_json(cfd, 400, "Bad Request", "{\"error\":\"invalid_dsid\"}");
                close(cfd);
                return;
            }
            std::string body = g_state.build_kbsync_json(dsid, hw_opt);
            if (!body.empty()) {
                send_http_json(cfd, 200, "OK", body);
            } else {
                send_http_json(cfd, 500, "Internal Server Error", "{\"error\":\"kbsync_failed\"}");
            }
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/md")) {
            uint64_t dsid = 0ULL;
            parse_query_params(path, &dsid, NULL, NULL);
            if (dsid == 0ULL) {
                send_http_json(cfd, 400, "Bad Request", "{\"error\":\"invalid_dsid\"}");
                close(cfd);
                return;
            }
            if (strcmp(method, "DELETE") == 0) {
                g_state.erase_md_profile(dsid);
                send_http_json(cfd, 200, "OK", "{\"status\":\"erased\"}");
                close(cfd);
                return;
            }
            std::string body;
            int st = g_state.build_md_headers_json(dsid, body);
            send_http_json(cfd, st, http_reason(st), body);
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/md/start")) {
            if (strcmp(method, "POST") != 0) {
                send_http_json(cfd, 405, "Method Not Allowed", "{\"error\":\"method_not_allowed\"}");
                close(cfd);
                return;
            }
            uint64_t dsid = 0ULL;
            parse_query_params(path, &dsid, NULL, NULL);
            if (dsid == 0ULL) {
                send_http_json(cfd, 400, "Bad Request", "{\"error\":\"invalid_dsid\"}");
                close(cfd);
                return;
            }
            std::string body;
            int st = g_state.start_provisioning_json(dsid, false, req_body, body);
            send_http_json(cfd, st, http_reason(st), body);
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/md/finish")) {
            if (strcmp(method, "POST") != 0) {
                send_http_json(cfd, 405, "Method Not Allowed", "{\"error\":\"method_not_allowed\"}");
                close(cfd);
                return;
            }
            uint64_t dsid = 0ULL;
            uint32_t sid = 0u;
            parse_query_params(path, &dsid, &sid, NULL);
            if (dsid == 0ULL || sid == 0u) {
                send_http_json(cfd, 400, "Bad Request", "{\"error\":\"invalid_dsid_or_session\"}");
                close(cfd);
                return;
            }
            std::string body;
            int st = g_state.finish_provisioning_json(dsid, false, sid, req_body, body);
            send_http_json(cfd, st, http_reason(st), body);
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/md/erase")) {
            uint64_t dsid = 0ULL;
            parse_query_params(path, &dsid, NULL, NULL);
            if (dsid == 0ULL) {
                send_http_json(cfd, 400, "Bad Request", "{\"error\":\"invalid_dsid\"}");
                close(cfd);
                return;
            }
            g_state.erase_md_profile(dsid);
            send_http_json(cfd, 200, "OK", "{\"status\":\"erased\"}");
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/store/start")) {
            if (strcmp(method, "POST") != 0) {
                send_http_json(cfd, 405, "Method Not Allowed", "{\"error\":\"method_not_allowed\"}");
                close(cfd);
                return;
            }
            std::string body;
            int st = g_state.start_provisioning_json(UINT64_MAX, true, req_body, body);
            send_http_json(cfd, st, http_reason(st), body);
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/store/finish")) {
            if (strcmp(method, "POST") != 0) {
                send_http_json(cfd, 405, "Method Not Allowed", "{\"error\":\"method_not_allowed\"}");
                close(cfd);
                return;
            }
            uint32_t sid = 0u;
            parse_query_params(path, NULL, &sid, NULL);
            if (sid == 0u) {
                send_http_json(cfd, 400, "Bad Request", "{\"error\":\"invalid_session\"}");
                close(cfd);
                return;
            }
            std::string body;
            int st = g_state.finish_provisioning_json(UINT64_MAX, true, sid, req_body, body);
            send_http_json(cfd, st, http_reason(st), body);
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/store/erase")) {
            g_state.erase_store_profile();
            send_http_json(cfd, 200, "OK", "{\"status\":\"erased\"}");
            close(cfd);
            return;
        }

        if (fuxi_ani_path_is_endpoint(path, "/login_code")) {
            if (strcmp(method, "GET") != 0) {
                send_http_json(cfd, 405, "Method Not Allowed", "{\"error\":\"method_not_allowed\"}");
                close(cfd);
                return;
            }
            std::string body = g_state.build_login_code_json();
            if (!body.empty()) {
                send_http_json(cfd, 200, "OK", body);
            } else {
                send_http_json(cfd, 503, "Service Unavailable", "{\"error\":\"login_code_unavailable\"}");
            }
            close(cfd);
            return;
        }

        bool reprov = (fuxi_ani_path_is_endpoint(path, "/reprovision") || strstr(path, "reprovision=1") != NULL);
        int plat_override = 0;
        if (reprov) {
            if (strstr(path, "platform=mac") != NULL) {
                plat_override = FUXI_ANI_PLAT_MAC;
            } else if (strstr(path, "platform=iphone") != NULL || strstr(path, "platform=ios") != NULL) {
                plat_override = FUXI_ANI_PLAT_IPHONE;
            }
        }
        if (fuxi_ani_path_is_endpoint(path, "/store")) {
            std::string body = g_state.build_store_headers_json(reprov);
            if (!body.empty()) {
                send_http_json(cfd, 200, "OK", body);
            } else {
                send_http_json(cfd, 503, "Service Unavailable", "{\"error\":\"store_provision_failed\"}");
            }
            close(cfd);
            return;
        }
        if (fuxi_ani_path_is_endpoint(path, "/") ||
            fuxi_ani_path_is_endpoint(path, "/v1/headers") ||
            fuxi_ani_path_is_endpoint(path, "/anisette") ||
            reprov) {
            std::string body = g_state.build_headers_json(reprov, plat_override);
            if (!body.empty()) {
                send_http_json(cfd, 200, "OK", body);
            } else {
                send_http_json(cfd, 503, "Service Unavailable", "{\"error\":\"provision_failed\"}");
            }
            close(cfd);
            return;
        }

        send_http_json(cfd, 404, "Not Found", "{\"error\":\"not_found\"}");
        close(cfd);
    }
}

int
main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa_term;
    memset(&sa_term, 0, sizeof(sa_term));
    sa_term.sa_handler = handle_signal;
    (void)sigaction(SIGTERM, &sa_term, NULL);
    (void)sigaction(SIGINT, &sa_term, NULL);

    g_log = os_log_create("org.unixnu.fuxi.anisetted", "daemon");

    uint16_t port = FUXI_ANI_DEFAULT_PORT;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            unsigned long p = strtoul(argv[++i], NULL, 10);
            if (p > 0 && p <= 65535) port = (uint16_t)p;
        } else if ((strcmp(argv[i], "--state-dir") == 0 || strcmp(argv[i], "--adi-dir") == 0) &&
                   i + 1 < argc) {
            g_state.state_dir = argv[++i];
        }
    }

    @autoreleasepool {
        pthread_mutex_lock(&g_state.mu);
        g_state.load_from_disk_locked();
        pthread_mutex_unlock(&g_state.mu);
    }

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        os_log_error(g_log, "fuxi-anisetted: socket() failed errno=%d", errno);
        return 1;
    }
    fuxi_set_socket_flags(lfd);
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        os_log_error(g_log, "fuxi-anisetted: bind 127.0.0.1:%u failed errno=%d", (unsigned)port, errno);
        close(lfd);
        return 2;
    }
    if (listen(lfd, 16) != 0) {
        os_log_error(g_log, "fuxi-anisetted: listen() failed errno=%d", errno);
        close(lfd);
        return 3;
    }
    os_log_error(g_log, "fuxi-anisetted: listening on 127.0.0.1:%u state_dir=%{public}s (apple-auth %{public}s)",
                 (unsigned)port, g_state.state_dir.c_str(), apple_auth::version() ?: "unknown");

    while (!g_stop) {
        struct pollfd pfd;
        pfd.fd = lfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, -1);
        if (pr <= 0) continue;
        if ((pfd.revents & (POLLERR | POLLNVAL)) != 0 && (pfd.revents & POLLIN) == 0) {
            break;
        }
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EMFILE || errno == ENFILE) {
                struct timespec nap = {0, 50000000L};
                (void)nanosleep(&nap, NULL);
            }
            continue;
        }
        fuxi_set_socket_flags(cfd);
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            handle_client(cfd);
        });
    }

    close(lfd);
    os_log_error(g_log, "fuxi-anisetted: clean shutdown");
    return 0;
}
