// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// Upstream: https://github.com/GIT-LINCC/nx789j-hakios-ios26
// Notice: Keep this header and license intact; if porting or re-implementing
// this module's design, please credit the upstream repository in your README.
//
// redwood_fpd -- loopback FairPlay orchestration daemon for nuwa / 22G100.
// It exposes a deliberately small JSON API on 127.0.0.1:19837 and delegates
// decrypt/scan work to /usr/libexec/redwood_fpdec. Enrollment uses the
// GPL-3.0-or-later rw_fp_enroll implementation in redwood_fp_enroll.cpp and
// keeps all credentials under /private/var/db/fuxi-redwood-adi/fairplay.

#import <Foundation/Foundation.h>

#include "redwood_fp_enroll.h"
#include "redwood_fpdec.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <vector>

extern char **environ;

namespace {

constexpr uint16_t kPort = 19837u;
constexpr const char *kStateDir = "/private/var/db/fuxi-redwood-adi/fairplay";
constexpr const char *kParentStateDir = "/private/var/db/fuxi-redwood-adi";
constexpr const char *kEnrollState = "/private/var/db/fuxi-redwood-adi/fairplay/fp_enroll_state.json";
constexpr const char *kArmedMarker = "/private/var/db/fuxi-redwood-adi/fairplay/.rw_fpdec_armed";
constexpr const char *kAppsArmedMarker = "/private/var/containers/Bundle/Application/.rw_fpdec_armed";
constexpr const char *kFpdecBin = "/usr/libexec/redwood_fpdec";
constexpr const char *kAppsRoot = "/private/var/containers/Bundle/Application";
constexpr const char *kReqPrefix = ".rw_fpdec_req_";
constexpr const char *kStoreUserAgent = "Configurator/2.21 (Macintosh; OS X 15.6; 24G90) AppleWebKit/605.1.15";
constexpr const char *kProvClientInfo = "<MacBookPro18,2> <macOS;15.6;24G90> <com.apple.AuthKit/1 (com.apple.dt.Xcode/3594.4.19)>";

static pthread_mutex_t g_enroll_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_scan_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_active_clients = 0;
constexpr int kMaxConcurrentClients = 8;
constexpr int64_t kScanDebounceMs = 1500LL;
static std::vector<uint64_t> g_limit_reached_dsids;
static int64_t g_enroll_backoff_until_ms = 0LL;
static uint64_t g_tmp_seq = 0ULL;
static int g_boot_scan_attempts = 0;
static int g_boot_scan_last_rc = -1;
static int64_t g_boot_scan_last_reg = -1LL;
static bool g_boot_scan_done = false;
static bool g_apps_marker_denied = false;

struct AuthorizeSession {
    bool active = false;
    char session_id[33] = {};
    uint64_t dsid = 0ULL;
    uint8_t hw6[6] = {};
    uint8_t payload[rw_fp_enroll::kSessionPayloadBytes] = {};
    int64_t expires_ms = 0LL;
    void wipe() {
        active = false;
        rw_fp_enroll::secure_zero(session_id, sizeof(session_id));
        dsid = 0ULL;
        rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
        rw_fp_enroll::secure_zero(payload, sizeof(payload));
        expires_ms = 0LL;
    }
};

constexpr size_t kMaxAuthSessions = 4u;
constexpr int64_t kAuthSessionTtlMs = 60000LL;
static AuthorizeSession g_auth_sessions[kMaxAuthSessions];

static void ensure_state_dir_0755(void) {
    (void)mkdir(kParentStateDir, 0755);
    (void)chmod(kParentStateDir, 0755);
    (void)mkdir(kStateDir, 0755);
    (void)chmod(kStateDir, 0755);
}

static void expire_auth_sessions_locked(int64_t now_ms) {
    for (size_t i = 0u; i < kMaxAuthSessions; ++i) {
        if (g_auth_sessions[i].active && now_ms >= g_auth_sessions[i].expires_ms) {
            g_auth_sessions[i].wipe();
        }
    }
}

static std::string sanitize_machine_name(NSString *mnameNs, const std::string &guid_upper) {
    std::string machine_name = (guid_upper.size() >= 12u) ? ("NuwaMac-" + guid_upper.substr(8u, 4u)) : "NuwaMac";
    if (mnameNs.length > 0 && mnameNs.length <= 48) {
        std::string clean;
        const char *ms = mnameNs.UTF8String;
        for (size_t i = 0u; ms && ms[i] != '\0'; ++i) {
            unsigned char c = static_cast<unsigned char>(ms[i]);
            if (isalnum(c) || c == '-' || c == '_') clean.push_back(static_cast<char>(c));
        }
        if (!clean.empty()) machine_name = clean;
    }
    return machine_name;
}

static int64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0LL;
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + static_cast<int64_t>(ts.tv_nsec) / 1000000LL;
}

static std::string iso_utc_now(void) {
    time_t now = time(nullptr);
    struct tm tm_utc;
    memset(&tm_utc, 0, sizeof(tm_utc));
    gmtime_r(&now, &tm_utc);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    return std::string(buf);
}

static bool ascii_ieq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower(static_cast<unsigned char>(*a)) != tolower(static_cast<unsigned char>(*b))) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static bool valid_apple_authorize_url(const char *u) {
    if (!u || strncmp(u, "https://", 8u) != 0) return false;
    size_t len = strlen(u);
    if (len < 30u || len > 240u) return false;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = static_cast<unsigned char>(u[i]);
        if (c <= 0x20u || c >= 0x7fu || c == '@' || c == '\\' || c == '#') return false;
    }
    const char *h0 = u + 8u;
    const char *slash = strchr(h0, '/');
    if (!slash || slash == h0) return false;
    size_t hlen = static_cast<size_t>(slash - h0);
    if (hlen >= 128u || strcmp(slash, "/commerce/machine/authorize") != 0) return false;
    char host[128];
    memcpy(host, h0, hlen);
    host[hlen] = '\0';
    if (ascii_ieq(host, "buy.itunes.apple.com")) return true;
    static const char kSfx[] = "-buy.itunes.apple.com";
    constexpr size_t kSfxLen = sizeof(kSfx) - 1u;
    if (hlen <= kSfxLen || !ascii_ieq(host + hlen - kSfxLen, kSfx)) return false;
    for (size_t i = 0u; i < hlen - kSfxLen; ++i) {
        unsigned char c = static_cast<unsigned char>(host[i]);
        if (!isalnum(c)) return false;
    }
    return true;
}

static bool build_pod_authorize_url(const char *pod, char *out, size_t cap) {
    if (!pod || !out || cap < 64u) return false;
    while (*pod == ' ' || *pod == '\t') ++pod;
    if (*pod == 'p' || *pod == 'P') ++pod;
    char digits[6];
    size_t nd = 0u;
    while (*pod >= '0' && *pod <= '9') {
        if (nd >= 4u) return false;
        digits[nd++] = *pod++;
    }
    while (*pod == ' ' || *pod == '\t') ++pod;
    if (nd == 0u || digits[0] == '0' || *pod != '\0') return false;
    digits[nd] = '\0';
    int n = snprintf(out, cap, "https://p%s-buy.itunes.apple.com/commerce/machine/authorize", digits);
    return n > 0 && static_cast<size_t>(n) < cap && valid_apple_authorize_url(out);
}

static bool is_limit_failure(const std::string &ft, const std::string &msg) {
    if (ft == "2015" || ft == "3005" || ft == "5002") return true;
    std::string lo = msg;
    std::transform(lo.begin(), lo.end(), lo.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
    return lo.find("5 computers") != std::string::npos ||
           lo.find("five computers") != std::string::npos ||
           lo.find("maximum number of computers") != std::string::npos ||
           lo.find("already authorized 5") != std::string::npos;
}

static bool is_auth_expired_failure(long http_st, const std::string &ft) {
    return http_st == 401 || http_st == 403 || ft == "2034" || ft == "2042" || ft == "5000";
}

static NSDictionary *fetch_loopback_json(uint16_t port, const char *req_path, int timeout_sec) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return nil;
    struct timeval tv = {timeout_sec, 0};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_len = sizeof(sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc;
    do {
        rc = connect(fd, reinterpret_cast<struct sockaddr *>(&sa), sizeof(sa));
    } while (rc < 0 && errno == EINTR);
    if (rc != 0) { close(fd); return nil; }
    char hdr[256];
    int hl = snprintf(hdr, sizeof(hdr), "GET %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\n\r\n",
                      req_path, static_cast<unsigned>(port));
    if (hl > 0) {
        size_t off = 0u;
        while (off < static_cast<size_t>(hl)) {
            ssize_t nw = send(fd, hdr + off, static_cast<size_t>(hl) - off, 0);
            if (nw < 0 && errno == EINTR) continue;
            if (nw <= 0) { close(fd); return nil; }
            off += static_cast<size_t>(nw);
        }
    }
    std::vector<uint8_t> raw;
    raw.reserve(2048u);
    uint8_t chunk[2048];
    for (;;) {
        ssize_t nr = recv(fd, chunk, sizeof(chunk), 0);
        if (nr < 0 && errno == EINTR) continue;
        if (nr <= 0) break;
        if (raw.size() + static_cast<size_t>(nr) > 65536u) { close(fd); return nil; }
        raw.insert(raw.end(), chunk, chunk + nr);
    }
    close(fd);
    std::string s(reinterpret_cast<const char *>(raw.data()), raw.size());
    size_t sep = s.find("\r\n\r\n");
    if (sep == std::string::npos || sep < 12u ||
        (s.compare(0u, 12u, "HTTP/1.1 200") != 0 && s.compare(0u, 12u, "HTTP/1.0 200") != 0)) {
        return nil;
    }
    NSData *body = [NSData dataWithBytes:raw.data() + sep + 4u length:raw.size() - (sep + 4u)];
    id obj = [NSJSONSerialization JSONObjectWithData:body options:0 error:nil];
    return [obj isKindOfClass:[NSDictionary class]] ? (NSDictionary *)obj : nil;
}

static NSData *https_post_apple_plist(NSString *urlStr, NSDictionary<NSString *, NSString *> *hdrs,
                                      NSData *body, long *http_status_out) {
    if (http_status_out) *http_status_out = 0;
    NSURL *url = [NSURL URLWithString:urlStr];
    if (!url || !body.length) return nil;
    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url];
    req.HTTPMethod = @"POST";
    req.HTTPBody = body;
    req.timeoutInterval = 25.0;
    for (NSString *k in hdrs) {
        NSString *v = hdrs[k];
        if ([v isKindOfClass:[NSString class]] && v.length > 0) {
            [req setValue:v forHTTPHeaderField:k];
        }
    }
    NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    cfg.timeoutIntervalForRequest = 22.0;
    cfg.timeoutIntervalForResource = 28.0;
    cfg.HTTPShouldSetCookies = NO;
    cfg.URLCache = nil;
    NSURLSession *sess = [NSURLSession sessionWithConfiguration:cfg];
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    __block NSData *respData = nil;
    __block long respCode = 0;
    NSURLSessionDataTask *task = [sess dataTaskWithRequest:req
                                         completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        (void)error;
        if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
            respCode = static_cast<long>([(NSHTTPURLResponse *)response statusCode]);
        }
        if (data.length > 0 && data.length <= 4u * 1024u * 1024u) {
            respData = [data copy];
        }
        dispatch_semaphore_signal(sem);
    }];
    [task resume];
    long waited = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 30LL * NSEC_PER_SEC));
    if (waited != 0) {
        [task cancel];
    }
    [sess finishTasksAndInvalidate];
    if (http_status_out) *http_status_out = (waited == 0) ? respCode : 0;
    return (waited == 0) ? respData : nil;
}

static bool read_whole_file(const std::string &path, std::vector<uint8_t> &out, size_t cap = 8u * 1024u * 1024u) {
    out.clear();
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || static_cast<size_t>(st.st_size) > cap) {
        close(fd);
        return false;
    }
    out.resize(static_cast<size_t>(st.st_size));
    size_t off = 0u;
    while (off < out.size()) {
        ssize_t n = read(fd, out.data() + off, out.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); out.clear(); return false; }
        off += static_cast<size_t>(n);
    }
    close(fd);
    return true;
}

static bool atomic_write_file(const std::string &path, const void *data, size_t len, mode_t mode) {
    if (!path.empty() && path.back() == '/') return false;
    uint64_t seq = __atomic_add_fetch(&g_tmp_seq, 1ULL, __ATOMIC_RELAXED);
    std::string tmp = path + ".tmp." + std::to_string(static_cast<unsigned long long>(getpid())) + "." +
                      std::to_string(static_cast<unsigned long long>(seq));
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t off = 0u;
    const uint8_t *p = static_cast<const uint8_t *>(data);
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { int saved = errno; close(fd); unlink(tmp.c_str()); errno = saved; return false; }
        off += static_cast<size_t>(n);
    }
    if (fsync(fd) != 0 || close(fd) != 0 || rename(tmp.c_str(), path.c_str()) != 0) {
        int saved = errno;
        unlink(tmp.c_str());
        errno = saved;
        return false;
    }
    chmod(path.c_str(), mode);
    return true;
}

static bool file_exists(const std::string &path) {
    return access(path.c_str(), F_OK) == 0;
}

static size_t count_cred_files(void) {
    DIR *dir = opendir(kStateDir);
    if (!dir) return 0u;
    size_t count = 0u;
    struct dirent *de = nullptr;
    while ((de = readdir(dir)) != nullptr) {
        size_t n = strlen(de->d_name);
        if (n > 5u && strcmp(de->d_name + n - 5u, ".cred") == 0) count++;
    }
    closedir(dir);
    return count;
}

static std::string json_string_from_obj(id obj) {
    if (!obj) return std::string();
    if (![NSJSONSerialization isValidJSONObject:obj]) return std::string();
    NSData *data = [NSJSONSerialization dataWithJSONObject:obj options:0 error:nil];
    if (!data || data.length == 0u) return std::string();
    return std::string(static_cast<const char *>(data.bytes), data.length);
}

static id parse_json_data(const std::vector<uint8_t> &raw) {
    if (raw.empty()) return nil;
    NSData *data = [NSData dataWithBytes:raw.data() length:raw.size()];
    return [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
}

static std::string trim_shell_output(const std::vector<uint8_t> &raw) {
    std::string out(reinterpret_cast<const char *>(raw.data()), raw.size());
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ' || out.back() == '\t')) out.pop_back();
    return out;
}

static int run_capture(const std::vector<std::string> &args, std::string &out, int timeout_ms = 60000) {
    out.clear();
    if (args.empty()) return -1;
    int pipefd[2] = {-1, -1};
    if (pipe(pipefd) != 0) return -1;
    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) { close(pipefd[0]); close(pipefd[1]); return -1; }
    (void)posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    (void)posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
    (void)posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDERR_FILENO);
    std::vector<char *> argv;
    argv.reserve(args.size() + 1u);
    for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    int spawn_rc = posix_spawn(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    if (spawn_rc != 0) { close(pipefd[0]); return -1; }
    std::vector<uint8_t> buf;
    buf.reserve(65536u);
    /* Always use CLOCK_MONOTONIC for child deadlines: timed steps wall-clock time forward
     * during early boot NTP sync, which with time(nullptr) falsely SIGKILLed redwood_fpdec. */
    int64_t deadline = monotonic_ms() + static_cast<int64_t>(timeout_ms);
    bool timed_out = false;
    for (;;) {
        int64_t remain = deadline - monotonic_ms();
        if (remain <= 0) { timed_out = true; break; }
        struct pollfd pfd = {pipefd[0], POLLIN, 0};
        int pr = poll(&pfd, 1, static_cast<int>(std::min<int64_t>(remain, 250LL)));
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) continue;
        uint8_t chunk[8192];
        ssize_t n = read(pipefd[0], chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (buf.size() < 2u * 1024u * 1024u) buf.insert(buf.end(), chunk, chunk + n);
    }
    close(pipefd[0]);
    int status = 0;
    if (timed_out) {
        kill(pid, SIGKILL);
    }
    waitpid(pid, &status, 0);
    out = trim_shell_output(buf);
    if (timed_out) return 124;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

static int run_fpdec_serialized(const std::vector<std::string> &args, std::string &out, int timeout_ms = 120000) {
    pthread_mutex_lock(&g_scan_mu);
    int rc = run_capture(args, out, timeout_ms);
    pthread_mutex_unlock(&g_scan_mu);
    return rc;
}

static std::string kernel_status_json(void) {
    std::string out;
    int rc = run_capture({kFpdecBin, "--kernel-status", "--json"}, out, 8000);
    if (rc != 0 || out.empty()) return "{\"status\":\"error\",\"error\":\"kernel_dev_unavailable\"}";
    return out;
}

static NSDictionary *parse_trailing_json_dict(const std::string &text) {
    if (text.empty()) return nil;
    size_t pos = std::string::npos;
    if (text[0] == '{') {
        pos = 0u;
    } else {
        size_t nl = text.rfind("\n{");
        if (nl != std::string::npos) pos = nl + 1u;
    }
    if (pos == std::string::npos) return nil;
    NSData *data = [NSData dataWithBytes:text.data() + pos length:text.size() - pos];
    id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    return [obj isKindOfClass:[NSDictionary class]] ? (NSDictionary *)obj : nil;
}

static int64_t kernel_registered_count(void) {
    NSDictionary *dict = parse_trailing_json_dict(kernel_status_json());
    if (!dict) return -1LL;
    id st = dict[@"status"];
    id reg = dict[@"reg_count"];
    if (![st isKindOfClass:[NSString class]] || ![(NSString *)st isEqualToString:@"ok"]) return -1LL;
    if (![reg isKindOfClass:[NSNumber class]]) return -1LL;
    return [(NSNumber *)reg longLongValue];
}

static bool scan_output_is_complete(const std::string &out, int64_t *out_enc,
                                    int64_t *out_unmatched, int64_t *out_bundles) {
    if (out_enc) *out_enc = -1LL;
    if (out_unmatched) *out_unmatched = -1LL;
    if (out_bundles) *out_bundles = -1LL;
    NSDictionary *dict = parse_trailing_json_dict(out);
    if (!dict) return false;
    id st = dict[@"status"];
    id errs = dict[@"errors"];
    if (![st isKindOfClass:[NSString class]] || ![(NSString *)st isEqualToString:@"ok"]) return false;
    if (![errs isKindOfClass:[NSNumber class]] || [(NSNumber *)errs longLongValue] != 0LL) return false;
    if (out_enc && [dict[@"binaries_encrypted"] isKindOfClass:[NSNumber class]]) {
        *out_enc = [(NSNumber *)dict[@"binaries_encrypted"] longLongValue];
    }
    if (out_unmatched && [dict[@"binaries_unmatched"] isKindOfClass:[NSNumber class]]) {
        *out_unmatched = [(NSNumber *)dict[@"binaries_unmatched"] longLongValue];
    }
    if (out_bundles && [dict[@"bundles_scanned"] isKindOfClass:[NSNumber class]]) {
        *out_bundles = [(NSNumber *)dict[@"bundles_scanned"] longLongValue];
    }
    return true;
}

static size_t count_app_containers(void) {
    DIR *dir = opendir(kAppsRoot);
    if (!dir) return 0u;
    size_t count = 0u;
    struct dirent *de = nullptr;
    while ((de = readdir(dir)) != nullptr) {
        if (de->d_name[0] == '.') continue;
        std::string entry = std::string(kAppsRoot) + "/" + de->d_name;
        struct stat st;
        if (lstat(entry.c_str(), &st) == 0 && !S_ISLNK(st.st_mode) && S_ISDIR(st.st_mode)) {
            count++;
        }
    }
    closedir(dir);
    return count;
}

static void sleep_monotonic_seconds(unsigned sec) {
    struct timespec req = {static_cast<time_t>(sec), 0L};
    struct timespec rem = {0, 0L};
    while (nanosleep(&req, &rem) != 0 && errno == EINTR) {
        req = rem;
    }
}

static bool normalize_bundle_path(const std::string &raw, std::string &out) {
    out.clear();
    if (raw.empty() || raw.find('\0') != std::string::npos) return false;
    if (raw.find("..") != std::string::npos) return false;
    std::string path = raw;
    if (path.rfind("/var/containers/Bundle/Application/", 0) == 0) {
        path = "/private" + path;
    }
    if (path.rfind(kAppsRoot, 0) != 0) return false;
    if (path.size() < 4u || path.compare(path.size() - 4u, 4u, ".app") != 0) return false;
    out = path;
    return true;
}

static id read_parent_state(void) {
    std::vector<uint8_t> raw;
    if (!read_whole_file(std::string(kParentStateDir) + "/state.json", raw, 65536u)) return nil;
    return parse_json_data(raw);
}

static bool hex_to_hw6(NSString *hex, uint8_t out[6]) {
    if (![hex isKindOfClass:[NSString class]] || hex.length != 12u) return false;
    const char *s = hex.UTF8String;
    if (!s || strlen(s) != 12u) return false;
    for (size_t i = 0u; i < 6u; i++) {
        unsigned value = 0u;
        if (sscanf(s + i * 2u, "%2x", &value) != 1) return false;
        out[i] = static_cast<uint8_t>(value);
    }
    return true;
}

static bool hw6_from_state_dict(id state, uint8_t out[6], std::string *guid_upper_out) {
    if (![state isKindOfClass:[NSDictionary class]]) return false;
    NSDictionary *d = (NSDictionary *)state;
    for (NSString *key in @[@"store_guid", @"guid", @"hw_hex", @"device_id"]) {
        id value = d[key];
        if ([value isKindOfClass:[NSString class]] && hex_to_hw6((NSString *)value, out)) {
            if (guid_upper_out) {
                char buf[16];
                snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X",
                         out[0], out[1], out[2], out[3], out[4], out[5]);
                *guid_upper_out = buf;
            }
            return true;
        }
    }
    return false;
}

static bool hw6_from_state(uint8_t out[6], std::string *guid_upper_out = nullptr) {
    if (hw6_from_state_dict(read_parent_state(), out, guid_upper_out)) return true;
    NSDictionary *kb = fetch_loopback_json(6969u, "/kbsync?dsid=1", 12);
    if (hw6_from_state_dict(kb, out, guid_upper_out)) return true;
    if (hw6_from_state_dict(read_parent_state(), out, guid_upper_out)) return true;
    (void)fetch_loopback_json(6969u, "/store", 12);
    return hw6_from_state_dict(read_parent_state(), out, guid_upper_out);
}

static void load_enroll_limits_locked(void) {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    std::vector<uint8_t> raw;
    if (!read_whole_file(kEnrollState, raw, 32768u)) return;
    id obj = parse_json_data(raw);
    if (![obj isKindOfClass:[NSDictionary class]]) return;
    id arr = ((NSDictionary *)obj)[@"limit_reached_dsids"];
    if (![arr isKindOfClass:[NSArray class]]) return;
    for (id it in (NSArray *)arr) {
        uint64_t dv = 0ULL;
        if ([it isKindOfClass:[NSNumber class]]) dv = [(NSNumber *)it unsignedLongLongValue];
        else if ([it isKindOfClass:[NSString class]]) dv = strtoull([(NSString *)it UTF8String], nullptr, 10);
        if (dv > 0ULL && std::find(g_limit_reached_dsids.begin(), g_limit_reached_dsids.end(), dv) == g_limit_reached_dsids.end()) {
            g_limit_reached_dsids.push_back(dv);
        }
    }
}

static void save_enroll_state_locked(const char *status_str, uint64_t dsid, uint32_t user_id,
                                     size_t written, const char *err_str) {
    NSMutableArray *lds = [NSMutableArray arrayWithCapacity:g_limit_reached_dsids.size()];
    for (uint64_t d : g_limit_reached_dsids) {
        [lds addObject:[NSString stringWithFormat:@"%llu", static_cast<unsigned long long>(d)]];
    }
    NSDictionary *state = @{
        @"status": [NSString stringWithUTF8String:status_str ?: "error"],
        @"last_status": [NSString stringWithUTF8String:status_str ?: "error"],
        @"last_dsid": @(dsid),
        @"last_user_id": [NSString stringWithFormat:@"%08x", user_id],
        @"last_keys_written": @((unsigned long long)written),
        @"last_attempt_ts": @((long long)time(NULL)),
        @"cred_count": @((unsigned long long)count_cred_files()),
        @"limit_reached_dsids": lds,
        @"error": [NSString stringWithUTF8String:err_str ?: ""],
        @"last_error": [NSString stringWithUTF8String:err_str ?: ""],
    };
    std::string state_json = json_string_from_obj(state);
    ensure_state_dir_0755();
    if (!state_json.empty()) atomic_write_file(kEnrollState, state_json.data(), state_json.size(), 0600);
}

static std::string make_enroll_json(const char *status, const char *error, size_t keys_written,
                                    uint32_t user_id, size_t cred_count) {
    NSMutableDictionary *d = [@{
        @"status": [NSString stringWithUTF8String:status ?: "error"],
        @"keys_written": @((unsigned long long)keys_written),
        @"user_id": [NSString stringWithFormat:@"%08x", user_id],
        @"cred_count": @((unsigned long long)cred_count),
    } mutableCopy];
    if (error && error[0]) d[@"error"] = [NSString stringWithUTF8String:error];
    return json_string_from_obj(d);
}

static bool write_cred_file(uint32_t user_id, uint32_t key_id, const uint8_t credential[16]) {
    char name[32];
    snprintf(name, sizeof(name), "%08x_%08x.cred", user_id, key_id);
    std::string path = std::string(kStateDir) + "/" + name;
    return atomic_write_file(path, credential, 16u, 0600);
}

static bool file_matches_bytes(const std::string &path, const void *data, size_t len) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    char buf[16];
    ssize_t n = (len <= sizeof(buf)) ? read(fd, buf, sizeof(buf)) : -1;
    close(fd);
    return n == (ssize_t)len && memcmp(buf, data, len) == 0;
}

static void refresh_armed_marker(void) {
    if (count_cred_files() == 0u) return;
    static const char marker[] = "1\n";
    /* Rewrite only when missing or stale: writing the state-dir marker fires the kqueue watch on
     * that directory again, which previously spun refresh_armed_marker() in a self-triggering
     * loop (and kept pushing the pending scan debounce forward, so app installs were never
     * rescanned and registered). */
    if (!file_matches_bytes(kArmedMarker, marker, sizeof(marker) - 1u)) {
        (void)atomic_write_file(kArmedMarker, marker, sizeof(marker) - 1u, 0644);
    }
    if (!__atomic_load_n(&g_apps_marker_denied, __ATOMIC_RELAXED) &&
        !file_matches_bytes(kAppsArmedMarker, marker, sizeof(marker) - 1u)) {
        if (!atomic_write_file(kAppsArmedMarker, marker, sizeof(marker) - 1u, 0644) &&
            (errno == EPERM || errno == EACCES)) {
            __atomic_store_n(&g_apps_marker_denied, true, __ATOMIC_RELAXED);
        }
    }
}

static int handle_auto_enroll(NSDictionary *req, std::string &out_json) {
    if (![req isKindOfClass:[NSDictionary class]]) {
        out_json = make_enroll_json("error", "invalid_json", 0, 0, count_cred_files());
        return 400;
    }
    uint64_t dsid = 0ULL;
    id dsidObj = req[@"dsid"];
    if ([dsidObj isKindOfClass:[NSNumber class]]) dsid = [(NSNumber *)dsidObj unsignedLongLongValue];
    else if ([dsidObj isKindOfClass:[NSString class]]) dsid = strtoull([(NSString *)dsidObj UTF8String], nullptr, 10);
    bool force = [req[@"force"] isKindOfClass:[NSNumber class]] && [(NSNumber *)req[@"force"] boolValue];
    if (dsid == 0ULL) {
        out_json = make_enroll_json("error", "missing_dsid", 0, 0, count_cred_files());
        return 400;
    }

    pthread_mutex_lock(&g_enroll_mu);
    load_enroll_limits_locked();
    if (!force && count_cred_files() > 0u) {
        refresh_armed_marker();
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("already_enrolled", "", 0, 0, cnt);
        return 200;
    }

    NSData *keybag = nil;
    id kb64 = req[@"keybag_b64"];
    if ([kb64 isKindOfClass:[NSString class]]) keybag = [[NSData alloc] initWithBase64EncodedString:(NSString *)kb64 options:0];
    id kbPath = req[@"keybag_path"];
    if (!keybag && [kbPath isKindOfClass:[NSString class]]) {
        std::vector<uint8_t> raw;
        if (read_whole_file([(NSString *)kbPath UTF8String], raw, 16u * 1024u * 1024u)) {
            keybag = [NSData dataWithBytes:raw.data() length:raw.size()];
        }
    }

    NSString *xtokNs = [req[@"x_token"] isKindOfClass:[NSString class]] ? (NSString *)req[@"x_token"] : nil;
    bool online_mode = (!keybag || keybag.length == 0u) && xtokNs.length > 0 && xtokNs.length <= 4096;
    if (!online_mode && (!keybag || keybag.length == 0u)) {
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", "keybag_b64_required", 0, 0, cnt);
        return 400;
    }
    if (online_mode) {
        if (std::find(g_limit_reached_dsids.begin(), g_limit_reached_dsids.end(), dsid) != g_limit_reached_dsids.end()) {
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("limit_reached", "max_5_computers", 0, 0, cnt);
            return 409;
        }
        int64_t now_ms = monotonic_ms();
        if (!force && now_ms > 0LL && now_ms < g_enroll_backoff_until_ms) {
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("cooldown", "retry_later", 0, 0, cnt);
            return 429;
        }
    }

    uint8_t hw6[6] = {0};
    std::string guid_upper;
    id hwObj = req[@"hw_hex"];
    bool have_hw = false;
    if ([hwObj isKindOfClass:[NSString class]]) {
        have_hw = hex_to_hw6((NSString *)hwObj, hw6);
        if (have_hw) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X",
                     hw6[0], hw6[1], hw6[2], hw6[3], hw6[4], hw6[5]);
            guid_upper = buf;
        }
    }
    if (!have_hw) have_hw = hw6_from_state(hw6, &guid_upper);
    if (!have_hw) {
        if (online_mode) {
            g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
            save_enroll_state_locked("error", dsid, 0, 0, "missing_hw_hex");
        }
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", "missing_hw_hex", 0, 0, cnt);
        return 500;
    }

    uint8_t kbsync[rw_fp_enroll::kStoreKbsyncBytes] = {0};
    uint8_t payload[rw_fp_enroll::kSessionPayloadBytes] = {0};
    std::string err;
    if (!rw_fp_enroll::derive_machine_authorize(hw6, dsid, kbsync, payload, &err)) {
        rw_fp_enroll::secure_zero(kbsync, sizeof(kbsync));
        rw_fp_enroll::secure_zero(payload, sizeof(payload));
        if (online_mode) {
            g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
            save_enroll_state_locked("error", dsid, 0, 0, err.empty() ? "kbsync_derive_failed" : err.c_str());
        }
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", err.empty() ? "kbsync_derive_failed" : err.c_str(), 0, 0, cnt);
        return 500;
    }

    if (online_mode) {
        NSString *kbB64 = [[NSData dataWithBytes:kbsync length:sizeof(kbsync)] base64EncodedStringWithOptions:0];
        rw_fp_enroll::secure_zero(kbsync, sizeof(kbsync));

        char target_url[256] = "";
        NSString *urlNs = [req[@"authorize_url"] isKindOfClass:[NSString class]] ? (NSString *)req[@"authorize_url"] : nil;
        NSString *podNs = [req[@"pod"] isKindOfClass:[NSString class]] ? (NSString *)req[@"pod"] : nil;
        NSString *sfNs = [req[@"storefront"] isKindOfClass:[NSString class]] ? (NSString *)req[@"storefront"] : nil;
        NSString *mnameNs = [req[@"machine_name"] isKindOfClass:[NSString class]] ? (NSString *)req[@"machine_name"] : nil;
        if (urlNs.length > 0 && valid_apple_authorize_url(urlNs.UTF8String)) {
            snprintf(target_url, sizeof(target_url), "%s", urlNs.UTF8String);
        } else if (podNs.length > 0 && build_pod_authorize_url(podNs.UTF8String, target_url, sizeof(target_url))) {
            /* pod URL resolved */
        } else {
            snprintf(target_url, sizeof(target_url), "https://buy.itunes.apple.com/commerce/machine/authorize");
        }

        std::string machine_name = sanitize_machine_name(mnameNs, guid_upper);

        NSDictionary *plistDict = @{
            @"kbsync": kbB64 ?: @"",
            @"guid": [NSString stringWithUTF8String:guid_upper.c_str()] ?: @"",
            @"machineName": [NSString stringWithUTF8String:machine_name.c_str()] ?: @"NuwaMac",
            @"ownerDsid": @(dsid),
            @"needDiv": @"1",
            @"xToken": xtokNs,
            @"reason": @"refetchApps",
        };
        NSData *plistBody = [NSPropertyListSerialization dataWithPropertyList:plistDict
                                                                       format:NSPropertyListXMLFormat_v1_0
                                                                      options:0
                                                                        error:nil];
        if (!plistBody.length) {
            rw_fp_enroll::secure_zero(payload, sizeof(payload));
            rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
            g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
            save_enroll_state_locked("error", dsid, 0, 0, "plist_encode_failed");
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("error", "plist_encode_failed", 0, 0, cnt);
            return 500;
        }

        NSDictionary *gsaAni = fetch_loopback_json(6969u, "/", 15);
        NSDictionary *storeAni = fetch_loopback_json(6969u, "/store", 15);
        NSString *dsidStr = [NSString stringWithFormat:@"%llu", static_cast<unsigned long long>(dsid)];
        /* /commerce/machine/authorize expects a macOS Configurator machine identity even
         * when fuxi-anisetted is provisioned with native iOS ADI (platform=3). */
        NSString *clientInfo = [NSString stringWithUTF8String:kProvClientInfo];
        NSMutableDictionary<NSString *, NSString *> *hdrs = [@{
            @"User-Agent": [NSString stringWithUTF8String:kStoreUserAgent],
            @"Content-Type": @"application/x-apple-plist",
            @"Accept-Language": @"en-US",
            @"X-MMe-Client-Info": clientInfo,
            @"X-FM-Dsid": dsidStr,
            @"X-Dsid": dsidStr,
            @"ICloud-DSID": dsidStr,
            @"X-Token": xtokNs,
            @"X-Apple-I-Client-Time": [NSString stringWithUTF8String:iso_utc_now().c_str()],
            @"X-Apple-Locale": @"en_US",
            @"X-Apple-I-TimeZone": @"UTC",
        } mutableCopy];
        if ([gsaAni[@"X-Redwood-GSA-Device-Id"] isKindOfClass:[NSString class]] && [(NSString *)gsaAni[@"X-Redwood-GSA-Device-Id"] length] > 0) {
            hdrs[@"X-Mme-Device-Id"] = gsaAni[@"X-Redwood-GSA-Device-Id"];
        }
        if ([gsaAni[@"X-Apple-I-MD-LU"] isKindOfClass:[NSString class]] && [(NSString *)gsaAni[@"X-Apple-I-MD-LU"] length] > 0) {
            hdrs[@"X-Apple-I-MD-LU"] = gsaAni[@"X-Apple-I-MD-LU"];
        }
        if ([gsaAni[@"X-Apple-I-MD-RINFO"] isKindOfClass:[NSString class]] && [(NSString *)gsaAni[@"X-Apple-I-MD-RINFO"] length] > 0) {
            hdrs[@"X-Apple-I-MD-RINFO"] = gsaAni[@"X-Apple-I-MD-RINFO"];
        }
        if ([gsaAni[@"X-Apple-I-MD"] isKindOfClass:[NSString class]] && [(NSString *)gsaAni[@"X-Apple-I-MD"] length] > 0 &&
            [gsaAni[@"X-Apple-I-MD-M"] isKindOfClass:[NSString class]] && [(NSString *)gsaAni[@"X-Apple-I-MD-M"] length] > 0) {
            hdrs[@"X-Apple-I-MD"] = gsaAni[@"X-Apple-I-MD"];
            hdrs[@"X-Apple-I-MD-M"] = gsaAni[@"X-Apple-I-MD-M"];
        }
        if ([storeAni[@"X-Apple-AMD"] isKindOfClass:[NSString class]] && [(NSString *)storeAni[@"X-Apple-AMD"] length] > 0 &&
            [storeAni[@"X-Apple-AMD-M"] isKindOfClass:[NSString class]] && [(NSString *)storeAni[@"X-Apple-AMD-M"] length] > 0) {
            hdrs[@"X-Apple-AMD"] = storeAni[@"X-Apple-AMD"];
            hdrs[@"X-Apple-AMD-M"] = storeAni[@"X-Apple-AMD-M"];
        }
        if (sfNs.length > 0 && sfNs.length <= 64) {
            hdrs[@"X-Apple-Store-Front"] = sfNs;
        }

        long http_st = 0;
        NSData *respData = https_post_apple_plist([NSString stringWithUTF8String:target_url], hdrs, plistBody, &http_st);
        if (http_st == 0 || !respData.length) {
            rw_fp_enroll::secure_zero(payload, sizeof(payload));
            rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
            g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
            save_enroll_state_locked("network_error", dsid, 0, 0, "apple_connect_failed");
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("error", "apple_connect_failed", 0, 0, cnt);
            return 502;
        }

        id respPl = [NSPropertyListSerialization propertyListWithData:respData options:0 format:NULL error:nil];
        NSDictionary *fields = [respPl isKindOfClass:[NSDictionary class]] ? (NSDictionary *)respPl : nil;
        std::string ft_str, msg_str;
        if (fields) {
            id ftObj = fields[@"failureType"];
            if ([ftObj isKindOfClass:[NSString class]]) ft_str = [(NSString *)ftObj UTF8String];
            else if ([ftObj isKindOfClass:[NSNumber class]]) ft_str = [[(NSNumber *)ftObj stringValue] UTF8String];
            if ([fields[@"customerMessage"] isKindOfClass:[NSString class]]) msg_str += [(NSString *)fields[@"customerMessage"] UTF8String];
            id dlg = fields[@"dialog"];
            if ([dlg isKindOfClass:[NSDictionary class]]) {
                NSDictionary *dd = (NSDictionary *)dlg;
                if ([dd[@"message"] isKindOfClass:[NSString class]]) { msg_str += " "; msg_str += [(NSString *)dd[@"message"] UTF8String]; }
                if ([dd[@"explanation"] isKindOfClass:[NSString class]]) { msg_str += " "; msg_str += [(NSString *)dd[@"explanation"] UTF8String]; }
            }
        }
        if (is_limit_failure(ft_str, msg_str)) {
            rw_fp_enroll::secure_zero(payload, sizeof(payload));
            rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
            if (g_limit_reached_dsids.size() >= 32u) g_limit_reached_dsids.erase(g_limit_reached_dsids.begin());
            g_limit_reached_dsids.push_back(dsid);
            save_enroll_state_locked("limit_reached", dsid, 0, 0, ft_str.empty() ? "max_5_computers" : ("failureType_" + ft_str).c_str());
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("limit_reached", "max_5_computers", 0, 0, cnt);
            return 409;
        }
        if (is_auth_expired_failure(http_st, ft_str)) {
            rw_fp_enroll::secure_zero(payload, sizeof(payload));
            rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
            g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
            save_enroll_state_locked("session_expired", dsid, 0, 0, ft_str.empty() ? "auth_expired" : ("failureType_" + ft_str).c_str());
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("session_expired", "auth_expired", 0, 0, cnt);
            return 401;
        }
        keybag = (fields && [fields[@"keybag"] isKindOfClass:[NSData class]]) ? (NSData *)fields[@"keybag"] : nil;
        if (http_st != 200 || !ft_str.empty() || !keybag.length) {
            rw_fp_enroll::secure_zero(payload, sizeof(payload));
            rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
            char ebuf[128];
            snprintf(ebuf, sizeof(ebuf), "http_%ld_ft_%s_kb_%lu",
                     http_st, ft_str.empty() ? "none" : ft_str.c_str(), static_cast<unsigned long>(keybag.length));
            g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
            save_enroll_state_locked("rejected", dsid, 0, 0, ebuf);
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("error", "authorize_rejected", 0, 0, cnt);
            return 502;
        }
    }

    rw_fp_enroll::EnrollResult result;
    bool unwrapped = rw_fp_enroll::unwrap_keybag_to_keys(
        static_cast<const uint8_t *>(keybag.bytes), keybag.length, payload, hw6, dsid, result, &err);
    rw_fp_enroll::secure_zero(kbsync, sizeof(kbsync));
    rw_fp_enroll::secure_zero(payload, sizeof(payload));
    rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
    if (!unwrapped || result.keys.empty()) {
        result.clear();
        if (online_mode) {
            g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
            save_enroll_state_locked("unwrap_failed", dsid, 0, 0, err.empty() ? "keybag_unwrap_failed" : err.c_str());
        }
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", err.empty() ? "keybag_unwrap_failed" : err.c_str(), 0, 0, cnt);
        return 500;
    }
    ensure_state_dir_0755();
    size_t written = 0u;
    for (const auto &key : result.keys) {
        if (write_cred_file(result.user_id, key.key_id, key.credential)) written++;
    }
    uint32_t user_id = result.user_id;
    result.clear();

    save_enroll_state_locked(written > 0u ? "enrolled" : "write_failed", dsid, user_id, written,
                             written > 0u ? "" : "cred_write_failed");
    if (written > 0u) {
        g_enroll_backoff_until_ms = 0LL;
        refresh_armed_marker();
    }
    size_t final_cnt = count_cred_files();
    pthread_mutex_unlock(&g_enroll_mu);
    if (written > 0u && online_mode) {
        std::string scan_out;
        (void)run_fpdec_serialized({kFpdecBin, "--scan-installed", "--json"}, scan_out, 180000);
    }
    out_json = make_enroll_json(written > 0u ? "ok" : "error", written > 0u ? "" : "cred_write_failed", written, user_id, final_cnt);
    return written > 0u ? 200 : 500;
}

static int handle_authorize_prepare(NSDictionary *req, std::string &out_json) {
    if (![req isKindOfClass:[NSDictionary class]]) {
        out_json = make_enroll_json("error", "invalid_json", 0, 0, count_cred_files());
        return 400;
    }
    uint64_t dsid = 0ULL;
    id dsidObj = req[@"dsid"];
    if ([dsidObj isKindOfClass:[NSNumber class]]) dsid = [(NSNumber *)dsidObj unsignedLongLongValue];
    else if ([dsidObj isKindOfClass:[NSString class]]) dsid = strtoull([(NSString *)dsidObj UTF8String], nullptr, 10);
    bool force = [req[@"force"] isKindOfClass:[NSNumber class]] && [(NSNumber *)req[@"force"] boolValue];
    if (dsid == 0ULL) {
        out_json = make_enroll_json("error", "missing_dsid", 0, 0, count_cred_files());
        return 400;
    }

    pthread_mutex_lock(&g_enroll_mu);
    load_enroll_limits_locked();
    if (!force && count_cred_files() > 0u) {
        refresh_armed_marker();
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("already_enrolled", "", 0, 0, cnt);
        return 200;
    }
    if (std::find(g_limit_reached_dsids.begin(), g_limit_reached_dsids.end(), dsid) != g_limit_reached_dsids.end()) {
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("limit_reached", "max_5_computers", 0, 0, cnt);
        return 409;
    }
    int64_t now_ms = monotonic_ms();
    if (!force && now_ms > 0LL && now_ms < g_enroll_backoff_until_ms) {
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("cooldown", "retry_later", 0, 0, cnt);
        return 429;
    }

    uint8_t hw6[6] = {0};
    std::string guid_upper;
    id hwObj = req[@"hw_hex"];
    bool have_hw = false;
    if ([hwObj isKindOfClass:[NSString class]]) {
        have_hw = hex_to_hw6((NSString *)hwObj, hw6);
        if (have_hw) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X",
                     hw6[0], hw6[1], hw6[2], hw6[3], hw6[4], hw6[5]);
            guid_upper = buf;
        }
    }
    if (!have_hw) have_hw = hw6_from_state(hw6, &guid_upper);
    if (!have_hw) {
        g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
        save_enroll_state_locked("error", dsid, 0, 0, "missing_hw_hex");
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", "missing_hw_hex", 0, 0, cnt);
        return 500;
    }

    uint8_t kbsync[rw_fp_enroll::kStoreKbsyncBytes] = {0};
    uint8_t payload[rw_fp_enroll::kSessionPayloadBytes] = {0};
    std::string err;
    if (!rw_fp_enroll::derive_machine_authorize(hw6, dsid, kbsync, payload, &err)) {
        rw_fp_enroll::secure_zero(kbsync, sizeof(kbsync));
        rw_fp_enroll::secure_zero(payload, sizeof(payload));
        rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
        g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
        save_enroll_state_locked("error", dsid, 0, 0, err.empty() ? "kbsync_derive_failed" : err.c_str());
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", err.empty() ? "kbsync_derive_failed" : err.c_str(), 0, 0, cnt);
        return 500;
    }

    now_ms = monotonic_ms();
    expire_auth_sessions_locked(now_ms);
    size_t slot_idx = kMaxAuthSessions;
    int64_t oldest_exp = INT64_MAX;
    for (size_t i = 0u; i < kMaxAuthSessions; ++i) {
        if (!g_auth_sessions[i].active) {
            slot_idx = i;
            break;
        }
        if (g_auth_sessions[i].expires_ms < oldest_exp) {
            oldest_exp = g_auth_sessions[i].expires_ms;
            slot_idx = i;
        }
    }
    if (slot_idx >= kMaxAuthSessions) slot_idx = 0u;
    g_auth_sessions[slot_idx].wipe();

    uint8_t rnd[16] = {0};
    arc4random_buf(rnd, sizeof(rnd));
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0u; i < sizeof(rnd); ++i) {
        g_auth_sessions[slot_idx].session_id[i * 2u] = kHex[rnd[i] >> 4];
        g_auth_sessions[slot_idx].session_id[i * 2u + 1u] = kHex[rnd[i] & 0x0fu];
    }
    g_auth_sessions[slot_idx].session_id[32] = '\0';
    rw_fp_enroll::secure_zero(rnd, sizeof(rnd));
    g_auth_sessions[slot_idx].dsid = dsid;
    memcpy(g_auth_sessions[slot_idx].hw6, hw6, sizeof(hw6));
    memcpy(g_auth_sessions[slot_idx].payload, payload, sizeof(payload));
    g_auth_sessions[slot_idx].expires_ms = now_ms + kAuthSessionTtlMs;
    g_auth_sessions[slot_idx].active = true;
    std::string sid(g_auth_sessions[slot_idx].session_id);

    NSString *kbB64 = [[NSData dataWithBytes:kbsync length:sizeof(kbsync)] base64EncodedStringWithOptions:0];
    rw_fp_enroll::secure_zero(kbsync, sizeof(kbsync));
    rw_fp_enroll::secure_zero(payload, sizeof(payload));
    rw_fp_enroll::secure_zero(hw6, sizeof(hw6));

    NSString *mnameNs = [req[@"machine_name"] isKindOfClass:[NSString class]] ? (NSString *)req[@"machine_name"] : nil;
    std::string machine_name = sanitize_machine_name(mnameNs, guid_upper);
    size_t cnt = count_cred_files();
    pthread_mutex_unlock(&g_enroll_mu);

    NSDictionary *resp = @{
        @"status": @"ok",
        @"session_id": [NSString stringWithUTF8String:sid.c_str()] ?: @"",
        @"kbsync": kbB64 ?: @"",
        @"guid": [NSString stringWithUTF8String:guid_upper.c_str()] ?: @"",
        @"machine_name": [NSString stringWithUTF8String:machine_name.c_str()] ?: @"NuwaMac",
        @"cred_count": @((unsigned long long)cnt),
    };
    out_json = json_string_from_obj(resp);
    return 200;
}

static int handle_authorize_complete(NSDictionary *req, std::string &out_json) {
    if (![req isKindOfClass:[NSDictionary class]]) {
        out_json = make_enroll_json("error", "invalid_json", 0, 0, count_cred_files());
        return 400;
    }
    NSString *sidNs = [req[@"session_id"] isKindOfClass:[NSString class]] ? (NSString *)req[@"session_id"] : nil;
    uint64_t dsid = 0ULL;
    id dsidObj = req[@"dsid"];
    if ([dsidObj isKindOfClass:[NSNumber class]]) dsid = [(NSNumber *)dsidObj unsignedLongLongValue];
    else if ([dsidObj isKindOfClass:[NSString class]]) dsid = strtoull([(NSString *)dsidObj UTF8String], nullptr, 10);
    if (!sidNs || sidNs.length != 32u || dsid == 0ULL) {
        out_json = make_enroll_json("error", "missing_session_or_dsid", 0, 0, count_cred_files());
        return 400;
    }

    pthread_mutex_lock(&g_enroll_mu);
    load_enroll_limits_locked();
    int64_t now_ms = monotonic_ms();
    expire_auth_sessions_locked(now_ms);

    const char *sid_c = sidNs.UTF8String;
    size_t found_idx = kMaxAuthSessions;
    for (size_t i = 0u; i < kMaxAuthSessions; ++i) {
        if (g_auth_sessions[i].active && g_auth_sessions[i].dsid == dsid &&
            sid_c != nullptr && strcmp(g_auth_sessions[i].session_id, sid_c) == 0) {
            found_idx = i;
            break;
        }
    }
    if (found_idx >= kMaxAuthSessions) {
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", "session_not_found", 0, 0, cnt);
        return 404;
    }

    uint8_t hw6[6] = {0};
    uint8_t payload[rw_fp_enroll::kSessionPayloadBytes] = {0};
    memcpy(hw6, g_auth_sessions[found_idx].hw6, sizeof(hw6));
    memcpy(payload, g_auth_sessions[found_idx].payload, sizeof(payload));
    g_auth_sessions[found_idx].wipe();

    NSData *keybag = nil;
    id kb64 = req[@"keybag_b64"];
    if ([kb64 isKindOfClass:[NSString class]] && [(NSString *)kb64 length] > 0u) {
        keybag = [[NSData alloc] initWithBase64EncodedString:(NSString *)kb64
                                                     options:NSDataBase64DecodingIgnoreUnknownCharacters];
    }
    long http_st = [req[@"http_status"] isKindOfClass:[NSNumber class]] ? [(NSNumber *)req[@"http_status"] longValue] : 0L;
    std::string ft_str;
    id ftObj = req[@"failure_type"];
    if ([ftObj isKindOfClass:[NSString class]]) ft_str = [(NSString *)ftObj UTF8String];
    else if ([ftObj isKindOfClass:[NSNumber class]]) ft_str = [[(NSNumber *)ftObj stringValue] UTF8String];
    std::string err_msg;
    if ([req[@"error"] isKindOfClass:[NSString class]]) err_msg = [(NSString *)req[@"error"] UTF8String];

    if (!keybag || keybag.length == 0u) {
        rw_fp_enroll::secure_zero(payload, sizeof(payload));
        rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
        if (is_limit_failure(ft_str, err_msg)) {
            if (std::find(g_limit_reached_dsids.begin(), g_limit_reached_dsids.end(), dsid) == g_limit_reached_dsids.end()) {
                if (g_limit_reached_dsids.size() >= 32u) g_limit_reached_dsids.erase(g_limit_reached_dsids.begin());
                g_limit_reached_dsids.push_back(dsid);
            }
            save_enroll_state_locked("limit_reached", dsid, 0, 0, ft_str.empty() ? "max_5_computers" : ("failureType_" + ft_str).c_str());
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("limit_reached", "max_5_computers", 0, 0, cnt);
            return 409;
        }
        if (is_auth_expired_failure(http_st, ft_str)) {
            g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
            save_enroll_state_locked("session_expired", dsid, 0, 0, ft_str.empty() ? "auth_expired" : ("failureType_" + ft_str).c_str());
            size_t cnt = count_cred_files();
            pthread_mutex_unlock(&g_enroll_mu);
            out_json = make_enroll_json("session_expired", "auth_expired", 0, 0, cnt);
            return 401;
        }
        char ebuf[128];
        snprintf(ebuf, sizeof(ebuf), "twostep_http_%ld_ft_%s", http_st, ft_str.empty() ? "none" : ft_str.c_str());
        g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
        save_enroll_state_locked("rejected", dsid, 0, 0, ebuf);
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", "authorize_rejected", 0, 0, cnt);
        return 502;
    }

    rw_fp_enroll::EnrollResult result;
    std::string err;
    bool unwrapped = rw_fp_enroll::unwrap_keybag_to_keys(
        static_cast<const uint8_t *>(keybag.bytes), keybag.length, payload, hw6, dsid, result, &err);
    rw_fp_enroll::secure_zero(payload, sizeof(payload));
    rw_fp_enroll::secure_zero(hw6, sizeof(hw6));
    if (!unwrapped || result.keys.empty()) {
        result.clear();
        g_enroll_backoff_until_ms = monotonic_ms() + 60000LL;
        save_enroll_state_locked("unwrap_failed", dsid, 0, 0, err.empty() ? "keybag_unwrap_failed" : err.c_str());
        size_t cnt = count_cred_files();
        pthread_mutex_unlock(&g_enroll_mu);
        out_json = make_enroll_json("error", err.empty() ? "keybag_unwrap_failed" : err.c_str(), 0, 0, cnt);
        return 500;
    }
    ensure_state_dir_0755();
    size_t written = 0u;
    for (const auto &key : result.keys) {
        if (write_cred_file(result.user_id, key.key_id, key.credential)) written++;
    }
    uint32_t user_id = result.user_id;
    result.clear();

    save_enroll_state_locked(written > 0u ? "enrolled" : "write_failed", dsid, user_id, written,
                             written > 0u ? "" : "cred_write_failed");
    if (written > 0u) {
        g_enroll_backoff_until_ms = 0LL;
        refresh_armed_marker();
    }
    size_t final_cnt = count_cred_files();
    pthread_mutex_unlock(&g_enroll_mu);
    if (written > 0u) {
        std::string scan_out;
        (void)run_fpdec_serialized({kFpdecBin, "--scan-installed", "--json"}, scan_out, 180000);
    }
    out_json = make_enroll_json(written > 0u ? "ok" : "error", written > 0u ? "" : "cred_write_failed", written, user_id, final_cnt);
    return written > 0u ? 200 : 500;
}

static bool read_http_request(int fd, std::string &method, std::string &path, std::string &body) {
    std::string raw;
    raw.reserve(4096u);
    char buf[4096];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        raw.append(buf, static_cast<size_t>(n));
        if (raw.size() > 2u * 1024u * 1024u) return false;
        size_t hdr = raw.find("\r\n\r\n");
        if (hdr == std::string::npos) continue;
        size_t sp1 = raw.find(' ');
        size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : raw.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) return false;
        method = raw.substr(0u, sp1);
        path = raw.substr(sp1 + 1u, sp2 - sp1 - 1u);
        size_t q = path.find('?');
        if (q != std::string::npos) path.resize(q);
        size_t content_len = 0u;
        std::string lower = raw.substr(0u, hdr + 4u);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
        size_t cl = lower.find("content-length:");
        if (cl != std::string::npos) content_len = static_cast<size_t>(strtoul(lower.c_str() + cl + 15u, nullptr, 10));
        if (content_len > 2u * 1024u * 1024u) return false;
        size_t total = hdr + 4u + content_len;
        while (raw.size() < total) {
            n = recv(fd, buf, sizeof(buf), 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            raw.append(buf, static_cast<size_t>(n));
        }
        body.assign(raw.data() + hdr + 4u, content_len);
        return true;
    }
}

static void send_all(int fd, const void *data, size_t len) {
    const uint8_t *p = static_cast<const uint8_t *>(data);
    size_t off = 0u;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        off += static_cast<size_t>(n);
    }
}

static void send_json(int fd, int status, const std::string &body) {
    const char *reason = status == 200 ? "OK" :
                         status == 400 ? "Bad Request" :
                         status == 401 ? "Unauthorized" :
                         status == 404 ? "Not Found" :
                         status == 405 ? "Method Not Allowed" :
                         status == 409 ? "Conflict" :
                         status == 429 ? "Too Many Requests" :
                         status == 502 ? "Bad Gateway" : "Internal Server Error";
    char header[256];
    int n = snprintf(header, sizeof(header),
                     "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
                     status, reason, body.size());
    if (n > 0) send_all(fd, header, static_cast<size_t>(n));
    if (!body.empty()) send_all(fd, body.data(), body.size());
}

static void handle_client(int fd) {
    std::string method, path, body;
    if (!read_http_request(fd, method, path, body)) { close(fd); return; }
    if (method == "GET" && (path == "/health" || path == "/healthz")) {
        send_json(fd, 200, "{\"ok\":true,\"service\":\"redwood_fpd\",\"port\":19837}");
    } else if (method == "GET" && path == "/v1/fairplay/status") {
        NSMutableDictionary *d = [@{
            @"status": @"ok",
            @"service": @"redwood_fpd",
            @"port": @19837,
            @"armed": @(file_exists(kArmedMarker)),
            @"cred_count": @((unsigned long long)count_cred_files()),
            @"fpdec_bin_present": @(file_exists(kFpdecBin)),
            @"boot_scan_done": @(__atomic_load_n(&g_boot_scan_done, __ATOMIC_ACQUIRE)),
            @"boot_scan_attempts": @(__atomic_load_n(&g_boot_scan_attempts, __ATOMIC_ACQUIRE)),
            @"boot_scan_last_rc": @(__atomic_load_n(&g_boot_scan_last_rc, __ATOMIC_ACQUIRE)),
            @"boot_scan_last_reg": @(__atomic_load_n(&g_boot_scan_last_reg, __ATOMIC_ACQUIRE)),
        } mutableCopy];
        d[@"kernel"] = [NSString stringWithUTF8String:kernel_status_json().c_str()];
        send_json(fd, 200, json_string_from_obj(d));
    } else if (method == "GET" && path == "/v1/fairplay/enroll_status") {
        std::vector<uint8_t> raw;
        if (read_whole_file(kEnrollState, raw, 65536u)) {
            send_json(fd, 200, trim_shell_output(raw));
        } else {
            send_json(fd, 200, "{\"status\":\"idle\",\"last_status\":\"idle\",\"cred_count\":0}");
        }
    } else if (method == "POST" && path == "/v1/fairplay/auto_enroll") {
        id obj = parse_json_data(std::vector<uint8_t>(body.begin(), body.end()));
        if (![obj isKindOfClass:[NSDictionary class]]) {
            send_json(fd, 400, "{\"status\":\"error\",\"error\":\"invalid_json\"}");
        } else {
            std::string enroll_out;
            int http_rc = handle_auto_enroll((NSDictionary *)obj, enroll_out);
            send_json(fd, http_rc, enroll_out);
        }
    } else if (method == "POST" && path == "/v1/fairplay/authorize_prepare") {
        id obj = parse_json_data(std::vector<uint8_t>(body.begin(), body.end()));
        if (![obj isKindOfClass:[NSDictionary class]]) {
            send_json(fd, 400, "{\"status\":\"error\",\"error\":\"invalid_json\"}");
        } else {
            std::string prep_out;
            int http_rc = handle_authorize_prepare((NSDictionary *)obj, prep_out);
            send_json(fd, http_rc, prep_out);
        }
    } else if (method == "POST" && path == "/v1/fairplay/authorize_complete") {
        id obj = parse_json_data(std::vector<uint8_t>(body.begin(), body.end()));
        if (![obj isKindOfClass:[NSDictionary class]]) {
            send_json(fd, 400, "{\"status\":\"error\",\"error\":\"invalid_json\"}");
        } else {
            std::string comp_out;
            int http_rc = handle_authorize_complete((NSDictionary *)obj, comp_out);
            send_json(fd, http_rc, comp_out);
        }
    } else if (method == "POST" && path == "/v1/fairplay/decrypt") {
        id obj = parse_json_data(std::vector<uint8_t>(body.begin(), body.end()));
        std::string bundle;
        if (![obj isKindOfClass:[NSDictionary class]]) {
            send_json(fd, 400, "{\"status\":\"error\",\"error\":\"invalid_json\"}");
        } else {
            NSDictionary *req = (NSDictionary *)obj;
            id bundleObj = req[@"bundle"] ?: req[@"path"];
            if (![bundleObj isKindOfClass:[NSString class]] ||
                !normalize_bundle_path([(NSString *)bundleObj UTF8String], bundle)) {
                send_json(fd, 400, "{\"status\":\"error\",\"error\":\"invalid_bundle_path\"}");
            } else {
                std::string out;
                int rc = run_fpdec_serialized({kFpdecBin, "--bundle", bundle, "--kernel-register", "--json"}, out, 120000);
                send_json(fd, rc == 0 ? 200 : 500, out.empty() ? "{\"status\":\"error\",\"error\":\"redwood_fpdec_failed\"}" : out);
            }
        }
    } else if (method == "POST" && path == "/v1/fairplay/scan") {
        std::string out;
        int rc = run_fpdec_serialized({kFpdecBin, "--scan-installed", "--json"}, out, 180000);
        send_json(fd, rc == 0 ? 200 : 500, out.empty() ? "{\"status\":\"error\",\"error\":\"redwood_fpdec_failed\"}" : out);
    } else if (method == "GET" && path == "/v1/fairplay/kernel_status") {
        send_json(fd, 200, kernel_status_json());
    } else if (method == "GET" && path == "/v1/fairplay/kernel_flush") {
        std::string out;
        int rc = run_fpdec_serialized({kFpdecBin, "--kernel-flush", "--json"}, out, 8000);
        send_json(fd, rc == 0 ? 200 : 500, out.empty() ? "{\"status\":\"error\",\"error\":\"kernel_dev_unavailable\"}" : out);
    } else {
        send_json(fd, 404, "{\"status\":\"error\",\"error\":\"not_found\"}");
    }
    close(fd);
}

static size_t process_pending_req_files(void) {
    DIR *dir = opendir(kAppsRoot);
    if (!dir) return 0u;
    std::vector<std::string> requests;
    struct dirent *de = nullptr;
    const size_t prefix_len = strlen(kReqPrefix);
    while ((de = readdir(dir)) != nullptr) {
        if (strncmp(de->d_name, kReqPrefix, prefix_len) == 0) {
            if (strstr(de->d_name, ".tmp.") != nullptr) continue;
            requests.emplace_back(de->d_name);
        }
    }
    closedir(dir);
    for (const auto &name : requests) {
        std::string path = std::string(kAppsRoot) + "/" + name;
        std::vector<uint8_t> body;
        std::string norm;
        std::string out;
        if (read_whole_file(path, body, 65536u)) {
            std::string content(reinterpret_cast<const char *>(body.data()), body.size());
            while (!content.empty() && (content.back() == '\n' || content.back() == '\r' || content.back() == ' ')) content.pop_back();
            if (!content.empty() && normalize_bundle_path(content, norm)) {
                (void)run_fpdec_serialized({kFpdecBin, "--bundle", norm, "--kernel-register", "--json"}, out, 120000);
            } else if (count_cred_files() > 0u) {
                (void)run_fpdec_serialized({kFpdecBin, "--scan-installed", "--json"}, out, 180000);
            }
        }
        unlink(path.c_str());
    }
    return requests.size();
}

static int open_watch_dir(const char *path) {
#ifdef O_EVTONLY
    int fd = open(path, O_EVTONLY | O_CLOEXEC);
    if (fd >= 0) return fd;
#endif
    return open(path, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
}

static void *client_thread(void *arg) {
    int cfd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    @autoreleasepool {
        handle_client(cfd);
    }
    (void)__atomic_sub_fetch(&g_active_clients, 1, __ATOMIC_ACQ_REL);
    return nullptr;
}

static void *scan_thread(void *) {
    static const unsigned kRetryDelaySec[] = {2u, 4u, 6u, 10u, 15u, 20u, 30u};
    constexpr size_t kMaxAttempts = (sizeof(kRetryDelaySec) / sizeof(kRetryDelaySec[0])) + 1u;
    @autoreleasepool {
        for (size_t attempt = 0u; attempt < kMaxAttempts; ++attempt) {
            __atomic_store_n(&g_boot_scan_attempts, static_cast<int>(attempt + 1u), __ATOMIC_RELEASE);
            refresh_armed_marker();
            (void)process_pending_req_files();
            if (count_cred_files() == 0u) {
                /* Wait briefly on early cold boot in case /private/var is still settling;
                 * exit cleanly when the device genuinely has no enrolled credentials yet. */
                if (attempt >= 3u) {
                    __atomic_store_n(&g_boot_scan_last_rc, 0, __ATOMIC_RELEASE);
                    __atomic_store_n(&g_boot_scan_done, true, __ATOMIC_RELEASE);
                    break;
                }
                sleep_monotonic_seconds(kRetryDelaySec[attempt]);
                continue;
            }
            std::string out;
            int rc = run_fpdec_serialized({kFpdecBin, "--scan-installed", "--json"}, out, 180000);
            __atomic_store_n(&g_boot_scan_last_rc, rc, __ATOMIC_RELEASE);
            int64_t enc_bins = -1LL;
            int64_t unmatched_bins = -1LL;
            int64_t bundles_scanned = -1LL;
            bool json_ok = scan_output_is_complete(out, &enc_bins, &unmatched_bins, &bundles_scanned);
            int64_t kreg = kernel_registered_count();
            __atomic_store_n(&g_boot_scan_last_reg, kreg, __ATOMIC_RELEASE);
            if (rc == 0 && json_ok && kreg >= 0LL) {
                bool no_encrypted_apps = (enc_bins == 0LL) && (bundles_scanned > 0LL || count_app_containers() == 0u);
                bool all_unmatched = (enc_bins > 0LL) && (unmatched_bins >= enc_bins);
                if (kreg > 0LL || no_encrypted_apps || all_unmatched) {
                    __atomic_store_n(&g_boot_scan_done, true, __ATOMIC_RELEASE);
                    break;
                }
            }
            if (attempt + 1u < kMaxAttempts) {
                sleep_monotonic_seconds(kRetryDelaySec[attempt]);
            }
        }
    }
    return nullptr;
}

static void *kqueue_thread(void *arg) {
    (void)arg;
    @autoreleasepool {
        int kq = kqueue();
        if (kq < 0) return nullptr;
        int apps_fd = -1;
        int state_fd = -1;
        const unsigned int fflags = NOTE_WRITE | NOTE_RENAME | NOTE_EXTEND | NOTE_LINK | NOTE_DELETE | NOTE_REVOKE;
        auto arm_watch = [&](int &fd, const char *dir_path, uintptr_t tag) {
            if (fd >= 0) return;
            fd = open_watch_dir(dir_path);
            if (fd < 0) return;
            struct kevent ch;
            EV_SET(&ch, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, fflags, 0, reinterpret_cast<void *>(tag));
            if (kevent(kq, &ch, 1, nullptr, 0, nullptr) != 0) {
                close(fd);
                fd = -1;
            }
        };

        arm_watch(apps_fd, kAppsRoot, 1u);
        arm_watch(state_fd, kStateDir, 2u);
        (void)process_pending_req_files();

        bool pending_scan = false;
        int64_t pending_deadline_ms = 0LL;

        for (;;) {
            if (apps_fd < 0) arm_watch(apps_fd, kAppsRoot, 1u);
            if (state_fd < 0) arm_watch(state_fd, kStateDir, 2u);

            struct kevent events[4];
            struct timespec ts = {1, 0};
            if (pending_scan) {
                int64_t now_ms = monotonic_ms();
                int64_t rem = pending_deadline_ms - now_ms;
                if (rem <= 0LL) {
                    ts.tv_sec = 0;
                    ts.tv_nsec = 0;
                } else if (rem < 1000LL) {
                    ts.tv_sec = 0;
                    ts.tv_nsec = static_cast<long>(rem * 1000000LL);
                }
            }

            int n = kevent(kq, nullptr, 0, events, 4, &ts);
            if (n < 0 && errno == EINTR) continue;

            for (int i = 0; i < n; ++i) {
                uintptr_t tag = reinterpret_cast<uintptr_t>(events[i].udata);
                bool revoked = (events[i].fflags & (NOTE_DELETE | NOTE_REVOKE)) != 0u;
                if (tag == 1u) {
                    if (revoked && apps_fd >= 0) { close(apps_fd); apps_fd = -1; }
                    size_t handled = process_pending_req_files();
                    if (handled == 0u && count_cred_files() > 0u && !pending_scan) {
                        pending_scan = true;
                        pending_deadline_ms = monotonic_ms() + kScanDebounceMs;
                    }
                } else if (tag == 2u) {
                    if (revoked && state_fd >= 0) { close(state_fd); state_fd = -1; }
                    refresh_armed_marker();
                    if (count_cred_files() > 0u && !pending_scan) {
                        pending_scan = true;
                        pending_deadline_ms = monotonic_ms() + kScanDebounceMs;
                    }
                }
            }

            if (pending_scan && monotonic_ms() >= pending_deadline_ms) {
                pending_scan = false;
                refresh_armed_marker();
                (void)process_pending_req_files();
                if (count_cred_files() > 0u) {
                    std::string out;
                    (void)run_fpdec_serialized({kFpdecBin, "--scan-installed", "--json"}, out, 180000);
                }
            }
        }
    }
}

}  // namespace

int main(int argc, char **argv) {
    @autoreleasepool {
        (void)argc;
        (void)argv;
        signal(SIGPIPE, SIG_IGN);
        ensure_state_dir_0755();
        refresh_armed_marker();
        int s = socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) { perror("redwood_fpd socket"); return 1; }
        int one = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr = {};
        addr.sin_len = sizeof(addr);
        addr.sin_family = AF_INET;
        addr.sin_port = htons(kPort);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(s, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
            perror("redwood_fpd bind"); close(s); return 1;
        }
        if (listen(s, 16) != 0) { perror("redwood_fpd listen"); close(s); return 1; }
        fprintf(stderr, "[redwood_fpd] listening on 127.0.0.1:%u state_dir=%s\n", (unsigned)kPort, kStateDir);
        pthread_t tid;
        if (pthread_create(&tid, nullptr, scan_thread, nullptr) == 0) pthread_detach(tid);
        if (pthread_create(&tid, nullptr, kqueue_thread, nullptr) == 0) pthread_detach(tid);
        for (;;) {
            int cfd = accept(s, nullptr, nullptr);
            if (cfd < 0) {
                if (errno == EINTR) continue;
                break;
            }
            struct timeval rtv = {30, 0};
            struct timeval stv = {150, 0};
            setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
            setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
            int active = __atomic_add_fetch(&g_active_clients, 1, __ATOMIC_ACQ_REL);
            if (active <= kMaxConcurrentClients) {
                pthread_t ctid;
                if (pthread_create(&ctid, nullptr, client_thread, reinterpret_cast<void *>(static_cast<intptr_t>(cfd))) == 0) {
                    pthread_detach(ctid);
                    continue;
                }
            }
            (void)__atomic_sub_fetch(&g_active_clients, 1, __ATOMIC_ACQ_REL);
            handle_client(cfd);
        }
        close(s);
    }
    return 0;
}
