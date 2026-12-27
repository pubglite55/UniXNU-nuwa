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
constexpr const char *kFpdecBin = "/usr/libexec/redwood_fpdec";
constexpr const char *kAppsRoot = "/private/var/containers/Bundle/Application";
constexpr const char *kReqPrefix = ".rw_fpdec_req_";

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
    std::string tmp = path + ".tmp." + std::to_string(static_cast<unsigned long long>(getpid())) + "." +
                      std::to_string(static_cast<unsigned long long>(time(nullptr)));
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return false;
    size_t off = 0u;
    const uint8_t *p = static_cast<const uint8_t *>(data);
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); unlink(tmp.c_str()); return false; }
        off += static_cast<size_t>(n);
    }
    if (fsync(fd) != 0 || close(fd) != 0 || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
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
    int64_t deadline = static_cast<int64_t>(time(nullptr)) * 1000LL + timeout_ms;
    bool timed_out = false;
    for (;;) {
        int64_t remain = deadline - static_cast<int64_t>(time(nullptr)) * 1000LL;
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

static std::string kernel_status_json(void) {
    std::string out;
    int rc = run_capture({kFpdecBin, "--kernel-status", "--json"}, out, 8000);
    if (rc != 0 || out.empty()) return "{\"status\":\"error\",\"error\":\"kernel_dev_unavailable\"}";
    return out;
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

static bool hw6_from_state(uint8_t out[6]) {
    id state = read_parent_state();
    if (![state isKindOfClass:[NSDictionary class]]) return false;
    NSDictionary *d = (NSDictionary *)state;
    for (NSString *key in @[@"hw_hex", @"device_id"]) {
        id value = d[key];
        if ([value isKindOfClass:[NSString class]] && hex_to_hw6((NSString *)value, out)) return true;
    }
    return false;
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

static void refresh_armed_marker(void) {
    if (count_cred_files() == 0u) return;
    static const char marker[] = "1\n";
    (void)atomic_write_file(kArmedMarker, marker, sizeof(marker) - 1u, 0644);
}

static std::string handle_auto_enroll(NSDictionary *req) {
    if (![req isKindOfClass:[NSDictionary class]]) return make_enroll_json("error", "invalid_json", 0, 0, count_cred_files());
    uint64_t dsid = 0ULL;
    id dsidObj = req[@"dsid"];
    if ([dsidObj isKindOfClass:[NSNumber class]]) dsid = [(NSNumber *)dsidObj unsignedLongLongValue];
    else if ([dsidObj isKindOfClass:[NSString class]]) dsid = strtoull([(NSString *)dsidObj UTF8String], nullptr, 10);
    bool force = [req[@"force"] isKindOfClass:[NSNumber class]] && [(NSNumber *)req[@"force"] boolValue];
    if (dsid == 0ULL) return make_enroll_json("error", "missing_dsid", 0, 0, count_cred_files());
    if (!force && count_cred_files() > 0u) return make_enroll_json("already_enrolled", "", 0, 0, count_cred_files());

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
    if (!keybag || keybag.length == 0u) {
        return make_enroll_json("error", "keybag_b64_required", 0, 0, count_cred_files());
    }

    uint8_t hw6[6] = {0};
    id hwObj = req[@"hw_hex"];
    bool have_hw = false;
    if ([hwObj isKindOfClass:[NSString class]]) have_hw = hex_to_hw6((NSString *)hwObj, hw6);
    if (!have_hw) have_hw = hw6_from_state(hw6);
    if (!have_hw) return make_enroll_json("error", "missing_hw_hex", 0, 0, count_cred_files());

    uint8_t kbsync[rw_fp_enroll::kStoreKbsyncBytes] = {0};
    uint8_t payload[rw_fp_enroll::kSessionPayloadBytes] = {0};
    std::string err;
    if (!rw_fp_enroll::derive_machine_authorize(hw6, dsid, kbsync, payload, &err)) {
        rw_fp_enroll::secure_zero(kbsync, sizeof(kbsync));
        rw_fp_enroll::secure_zero(payload, sizeof(payload));
        return make_enroll_json("error", err.empty() ? "kbsync_derive_failed" : err.c_str(), 0, 0, count_cred_files());
    }
    rw_fp_enroll::EnrollResult result;
    bool unwrapped = rw_fp_enroll::unwrap_keybag_to_keys(
        static_cast<const uint8_t *>(keybag.bytes), keybag.length, payload, hw6, dsid, result, &err);
    rw_fp_enroll::secure_zero(kbsync, sizeof(kbsync));
    rw_fp_enroll::secure_zero(payload, sizeof(payload));
    if (!unwrapped || result.keys.empty()) {
        result.clear();
        return make_enroll_json("error", err.empty() ? "keybag_unwrap_failed" : err.c_str(), 0, 0, count_cred_files());
    }
    (void)mkdir(kStateDir, 0700);
    size_t written = 0u;
    for (const auto &key : result.keys) {
        if (write_cred_file(result.user_id, key.key_id, key.credential)) written++;
    }
    uint32_t user_id = result.user_id;
    result.clear();

    NSMutableDictionary *state = [@{
        @"status": written > 0u ? @"enrolled" : @"write_failed",
        @"last_dsid": @(dsid),
        @"last_user_id": [NSString stringWithFormat:@"%08x", user_id],
        @"last_keys_written": @((unsigned long long)written),
        @"last_attempt_ts": @((long long)time(NULL)),
        @"cred_count": @((unsigned long long)count_cred_files()),
        @"error": written > 0u ? @"" : @"cred_write_failed",
    } mutableCopy];
    std::string state_json = json_string_from_obj(state);
    if (!state_json.empty()) atomic_write_file(kEnrollState, state_json.data(), state_json.size(), 0600);
    if (written > 0u) refresh_armed_marker();
    return make_enroll_json(written > 0u ? "ok" : "error", written > 0u ? "" : "cred_write_failed", written, user_id, count_cred_files());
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
    const char *reason = status == 200 ? "OK" : status == 400 ? "Bad Request" : status == 404 ? "Not Found" : status == 405 ? "Method Not Allowed" : "Internal Server Error";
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
            send_json(fd, 200, handle_auto_enroll((NSDictionary *)obj));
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
                int rc = run_capture({kFpdecBin, "--bundle", bundle, "--kernel-register", "--json"}, out, 120000);
                send_json(fd, rc == 0 ? 200 : 500, out.empty() ? "{\"status\":\"error\",\"error\":\"redwood_fpdec_failed\"}" : out);
            }
        }
    } else if (method == "POST" && path == "/v1/fairplay/scan") {
        std::string out;
        int rc = run_capture({kFpdecBin, "--scan-installed", "--json"}, out, 120000);
        send_json(fd, rc == 0 ? 200 : 500, out.empty() ? "{\"status\":\"error\",\"error\":\"redwood_fpdec_failed\"}" : out);
    } else if (method == "GET" && path == "/v1/fairplay/kernel_status") {
        send_json(fd, 200, kernel_status_json());
    } else if (method == "GET" && path == "/v1/fairplay/kernel_flush") {
        std::string out;
        int rc = run_capture({kFpdecBin, "--kernel-flush", "--json"}, out, 8000);
        send_json(fd, rc == 0 ? 200 : 500, out.empty() ? "{\"status\":\"error\",\"error\":\"kernel_dev_unavailable\"}" : out);
    } else {
        send_json(fd, 404, "{\"status\":\"error\",\"error\":\"not_found\"}");
    }
    close(fd);
}

static void *scan_thread(void *) {
    std::string out;
    (void)run_capture({kFpdecBin, "--scan-installed", "--json"}, out, 120000);
    return nullptr;
}

static void *kqueue_thread(void *arg) {
    (void)arg;
    int kq = kqueue();
    if (kq < 0) return nullptr;
    int dfd = open(kAppsRoot, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    if (dfd < 0) { close(kq); return nullptr; }
    struct kevent change;
    EV_SET(&change, dfd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB, 0, nullptr);
    if (kevent(kq, &change, 1, nullptr, 0, nullptr) != 0) { close(dfd); close(kq); return nullptr; }
    for (;;) {
        struct kevent event;
        struct timespec ts = {1, 0};
        int n = kevent(kq, nullptr, 0, &event, 1, &ts);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) continue;
        DIR *dir = opendir(kAppsRoot);
        if (!dir) continue;
        std::vector<std::string> requests;
        struct dirent *de = nullptr;
        while ((de = readdir(dir)) != nullptr) {
            if (strncmp(de->d_name, kReqPrefix, strlen(kReqPrefix)) == 0) requests.emplace_back(de->d_name);
        }
        closedir(dir);
        for (const auto &name : requests) {
            std::string path = std::string(kAppsRoot) + "/" + name;
            std::vector<uint8_t> body;
            std::string out;
            if (read_whole_file(path, body, 65536u)) {
                std::string content(reinterpret_cast<const char *>(body.data()), body.size());
                while (!content.empty() && (content.back() == '\n' || content.back() == '\r' || content.back() == ' ')) content.pop_back();
                if (!content.empty() && normalize_bundle_path(content, out)) {
                    (void)run_capture({kFpdecBin, "--bundle", out, "--kernel-register", "--json"}, out, 120000);
                } else {
                    (void)run_capture({kFpdecBin, "--scan-installed", "--json"}, out, 120000);
                }
            }
            unlink(path.c_str());
        }
    }
}

}  // namespace

int main(int argc, char **argv) {
    @autoreleasepool {
        (void)argc;
        (void)argv;
        signal(SIGPIPE, SIG_IGN);
        (void)mkdir(kParentStateDir, 0700);
        (void)mkdir(kStateDir, 0700);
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
            struct timeval tv = {30, 0};
            setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            handle_client(cfd);
        }
        close(s);
    }
    return 0;
}
