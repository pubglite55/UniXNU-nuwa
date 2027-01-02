/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Userspace cellular network service agent for iOS 18/27.
 * Publishes pdp_ip0 IPv4/DNS state via SCDynamicStore session keys with
 * PrimaryRank=Last so Wi-Fi stays preferred and cellular seamlessly takes over
 * when Wi-Fi disconnects. Automatically withdraws keys on teardown/exit.
 */
#import <Foundation/Foundation.h>
#import <CoreTelephony/CTTelephonyNetworkInfo.h>
#import <CoreTelephony/CTSubscriberInfo.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <grp.h>
#include "../commcenter/MarbleCellularService.h"
#include "../commcenter/MarbleCellularProbe.h"
#include "QcomBbfwStage.h"

extern "C" {
typedef const struct __SCDynamicStore *Store;
Store SCDynamicStoreCreateWithOptions(CFAllocatorRef, CFStringRef, CFDictionaryRef, void *, void *);
Boolean SCDynamicStoreSetMultiple(Store, CFDictionaryRef, CFArrayRef, CFArrayRef);
CFPropertyListRef SCDynamicStoreCopyValue(Store, CFStringRef);
int SCError(void);
extern const CFStringRef kSCDynamicStoreUseSessionKeys;
extern const CFStringRef kSCEntNetService;
extern const CFStringRef kSCPropNetServicePrimaryRank;
extern const CFStringRef kSCValNetServicePrimaryRankLast;
#ifdef QCOM_CELLULAR_LINK_IOKIT
uint32_t IORegistryEntryFromPath(uint32_t mainPort, const char *path);
CFTypeRef IORegistryEntryCreateCFProperty(uint32_t entry, CFStringRef key,
                                          CFAllocatorRef allocator, uint32_t options);
int IOObjectRelease(uint32_t object);
#endif
}

static void logLine(const char *msg) {
    if (!msg || !msg[0]) return;
    const size_t len = strlen(msg);
    fprintf(stderr, "%s", msg);
    /* Mirror into kernel msgbuf (when hw.unixnu_console_log exists) so persistent boot logs
     * capture userspace cellular staging status alongside /dev/console output. */
    (void)sysctlbyname("hw.unixnu_console_log", nullptr, nullptr, const_cast<char *>(msg), len);
    const int cfd = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);
    if (cfd >= 0) {
        (void)write(cfd, msg, len);
        close(cfd);
    }
}

#ifndef QCOM_CELLULAR_AGENT_LABEL
#define QCOM_CELLULAR_AGENT_LABEL "org.unixnu.qcom.cellular"
#endif
#ifndef QCOM_CELLULAR_AGENT_PATH
#define QCOM_CELLULAR_AGENT_PATH "/usr/libexec/qcom-cellular"
#endif
#ifndef QCOM_BBFW_MANIFEST_PATH
#define QCOM_BBFW_MANIFEST_PATH "/private/var/ngpu/bbfw/manifest.hex"
#endif
#ifndef QCOM_BBFW_APTICKET_PATH
#define QCOM_BBFW_APTICKET_PATH "/private/var/ngpu/bbfw/apticket.der"
#endif
#ifndef QCOM_BBFW_DEFAULT_CHIP_ID
#define QCOM_BBFW_DEFAULT_CHIP_ID 0x8150u
#endif
#ifndef QCOM_BBFW_DEFAULT_BOARD_ID
#define QCOM_BBFW_DEFAULT_BOARD_ID 0x08u
#endif

static bool readChosenBbfwIdentity(char manifestHexOut[97], uint32_t &boardIdOut,
                                   uint32_t &chipIdOut, uint64_t &ecidOut, bool &haveEcidOut) {
    manifestHexOut[0] = '\0';
    boardIdOut = QCOM_BBFW_DEFAULT_BOARD_ID;
    chipIdOut = QCOM_BBFW_DEFAULT_CHIP_ID;
    ecidOut = 0;
    haveEcidOut = false;

    using EntryFromPathFn = uint32_t (*)(uint32_t, const char *);
    using CreatePropFn = CFTypeRef (*)(uint32_t, CFStringRef, CFAllocatorRef, uint32_t);
    using ReleaseFn = int (*)(uint32_t);
#ifdef QCOM_CELLULAR_LINK_IOKIT
    EntryFromPathFn entryFromPath = &IORegistryEntryFromPath;
    CreatePropFn createProp = &IORegistryEntryCreateCFProperty;
    ReleaseFn releaseObj = &IOObjectRelease;
#else
    /* Prefer directly linked/loaded IOKit symbols via RTLD_DEFAULT before dlopen fallback. */
    auto entryFromPath = reinterpret_cast<EntryFromPathFn>(dlsym(RTLD_DEFAULT, "IORegistryEntryFromPath"));
    auto createProp = reinterpret_cast<CreatePropFn>(dlsym(RTLD_DEFAULT, "IORegistryEntryCreateCFProperty"));
    auto releaseObj = reinterpret_cast<ReleaseFn>(dlsym(RTLD_DEFAULT, "IOObjectRelease"));
    if (!entryFromPath || !createProp || !releaseObj) {
        void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_LAZY);
        if (!iokit) iokit = dlopen("/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit", RTLD_LAZY);
        if (!iokit) return false;
        if (!entryFromPath) entryFromPath = reinterpret_cast<EntryFromPathFn>(dlsym(iokit, "IORegistryEntryFromPath"));
        if (!createProp) createProp = reinterpret_cast<CreatePropFn>(dlsym(iokit, "IORegistryEntryCreateCFProperty"));
        if (!releaseObj) releaseObj = reinterpret_cast<ReleaseFn>(dlsym(iokit, "IOObjectRelease"));
    }
    if (!entryFromPath || !createProp || !releaseObj) return false;
#endif

    const uint32_t chosen = entryFromPath(0u, "IODeviceTree:/chosen");
    if (!chosen) return false;

    bool haveManifest = false;
    if (CFTypeRef val = createProp(chosen, CFSTR("boot-manifest-hash"), kCFAllocatorDefault, 0u)) {
        if (CFGetTypeID(val) == CFDataGetTypeID() && CFDataGetLength((CFDataRef)val) == 48) {
            const uint8_t *b = CFDataGetBytePtr((CFDataRef)val);
            static const char kHex[] = "0123456789ABCDEF";
            for (unsigned i = 0; i < 48u; ++i) {
                manifestHexOut[i * 2u] = kHex[(b[i] >> 4) & 0xfu];
                manifestHexOut[i * 2u + 1u] = kHex[b[i] & 0xfu];
            }
            manifestHexOut[96] = '\0';
            haveManifest = true;
        }
        CFRelease(val);
    }
    if (CFTypeRef val = createProp(chosen, CFSTR("board-id"), kCFAllocatorDefault, 0u)) {
        if (CFGetTypeID(val) == CFDataGetTypeID() && CFDataGetLength((CFDataRef)val) >= 4) {
            uint32_t w = 0;
            memcpy(&w, CFDataGetBytePtr((CFDataRef)val), 4u);
            boardIdOut = w;
        }
        CFRelease(val);
    }
    if (CFTypeRef val = createProp(chosen, CFSTR("chip-id"), kCFAllocatorDefault, 0u)) {
        if (CFGetTypeID(val) == CFDataGetTypeID() && CFDataGetLength((CFDataRef)val) >= 4) {
            uint32_t w = 0;
            memcpy(&w, CFDataGetBytePtr((CFDataRef)val), 4u);
            if (w) chipIdOut = w;
        }
        CFRelease(val);
    }
    if (CFTypeRef val = createProp(chosen, CFSTR("unique-chip-id"), kCFAllocatorDefault, 0u)) {
        if (CFGetTypeID(val) == CFDataGetTypeID() && CFDataGetLength((CFDataRef)val) >= 8) {
            uint64_t w = 0;
            memcpy(&w, CFDataGetBytePtr((CFDataRef)val), 8u);
            if (w) {
                ecidOut = w;
                haveEcidOut = true;
            }
        }
        CFRelease(val);
    }
    releaseObj(chosen);
    return haveManifest;
}

static bool isBasebandRespawnTarget(const char *comm) {
    return comm && (strcmp(comm, "CommCenter") == 0 || strcmp(comm, "abm-helper") == 0);
}

static bool pidIsRunningTarget(pid_t pid) {
    if (pid <= 1) return false;
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    struct kinfo_proc kp = {};
    size_t size = sizeof(kp);
    if (sysctl(mib, 4u, &kp, &size, nullptr, 0u) != 0 || size < sizeof(kp)) return false;
    return kp.kp_proc.p_pid == pid && isBasebandRespawnTarget(kp.kp_proc.p_comm) &&
           kp.kp_proc.p_stat != SZOMB;
}

static void restartCommCenterIfRunning() {
    int mib[3] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL };
    size_t size = 0;
    if (sysctl(mib, 3u, nullptr, &size, nullptr, 0u) != 0 || size < sizeof(struct kinfo_proc)) return;
    size += sizeof(struct kinfo_proc) * 16u;
    auto *procs = static_cast<struct kinfo_proc *>(malloc(size));
    if (!procs) return;
    pid_t pids[16] = {};
    char names[16][MAXCOMLEN + 1] = {};
    size_t pidCount = 0;
    if (sysctl(mib, 3u, procs, &size, nullptr, 0u) == 0) {
        const size_t count = size / sizeof(struct kinfo_proc);
        for (size_t i = 0; i < count && pidCount < 16u; ++i) {
            if (isBasebandRespawnTarget(procs[i].kp_proc.p_comm) &&
                procs[i].kp_proc.p_pid > 1 && procs[i].kp_proc.p_stat != SZOMB) {
                pids[pidCount] = procs[i].kp_proc.p_pid;
                strlcpy(names[pidCount], procs[i].kp_proc.p_comm, sizeof(names[pidCount]));
                ++pidCount;
            }
        }
    }
    free(procs);
    if (!pidCount) return;

    for (size_t i = 0; i < pidCount; ++i) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "[qcom-cellular] sending SIGTERM to %s[%d] after Preboot bbfw staging\n",
                 names[i], (int)pids[i]);
        logLine(msg);
        (void)kill(pids[i], SIGTERM);
    }

    /* Poll up to ~2.0 s for graceful exit before escalating to SIGKILL on any survivor. */
    for (unsigned poll = 0; poll < 40u; ++poll) {
        bool anyAlive = false;
        for (size_t i = 0; i < pidCount; ++i) {
            if (pidIsRunningTarget(pids[i])) {
                anyAlive = true;
                break;
            }
        }
        if (!anyAlive) return;
        usleep(50000u);
    }

    for (size_t i = 0; i < pidCount; ++i) {
        if (pidIsRunningTarget(pids[i])) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "[qcom-cellular] escalating SIGKILL to %s[%d] for Preboot respawn\n",
                     names[i], (int)pids[i]);
            logLine(msg);
            (void)kill(pids[i], SIGKILL);
        }
    }
}

static NSString *const serviceID = @"60130F87-05D3-4D77-B852-E65898B33A18";
static NSString *const iface = @"pdp_ip0";

static NSString *serviceKey(NSString *entity) {
    return [NSString stringWithFormat:@"State:/Network/Service/%@/%@", serviceID, entity];
}

static NSString *ipString(uint32_t value) {
    struct in_addr addr = { htonl(value) };
    char buf[INET_ADDRSTRLEN];
    return inet_ntop(AF_INET, &addr, buf, sizeof buf) ? [NSString stringWithUTF8String:buf] : nil;
}

static id copyValue(Store s, NSString *key) {
    return CFBridgingRelease(SCDynamicStoreCopyValue(s, (__bridge CFStringRef)key));
}

static uint32_t localAddress() {
    struct ifaddrs *items = nullptr;
    if (getifaddrs(&items)) return 0;
    uint32_t found = 0;
    for (auto *i = items; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || strcmp(i->ifa_name, "pdp_ip0") ||
            (i->ifa_flags & (IFF_RUNNING | IFF_UP)) != (IFF_RUNNING | IFF_UP))
            continue;
        auto *v = reinterpret_cast<const sockaddr_in *>(i->ifa_addr);
        found = ntohl(v->sin_addr.s_addr);
        break;
    }
    freeifaddrs(items);
    return found;
}

static bool matchingInterface(const MarbleCellConfig &c) {
    return c.active == 1 && c.address && c.dns1 && c.gateway && c.mask && c.index &&
        c.mtu >= 1280 && c.mtu <= 1500 && if_nametoindex("pdp_ip0") == c.index &&
        localAddress() == c.address;
}

static NSDictionary *serviceValues(const MarbleCellConfig &c) {
    NSArray *dns = c.dns2 ? @[ipString(c.dns1), ipString(c.dns2)] : @[ipString(c.dns1)];
    return @{
        serviceKey((__bridge NSString *)kSCEntNetService): @{
            (__bridge NSString *)kSCPropNetServicePrimaryRank:
                (__bridge NSString *)kSCValNetServicePrimaryRankLast
        },
        serviceKey(@"IPv4"): @{
            @"InterfaceName": iface,
            @"Addresses": @[ipString(c.address)],
            @"SubnetMasks": @[ipString(c.mask)],
            @"DestAddresses": @[ipString(c.gateway)],
            @"Router": ipString(c.gateway)
        },
        serviceKey(@"DNS"): @{
            @"InterfaceName": iface,
            @"ServerAddresses": dns
        }
    };
}

static int readConfig(MarbleCellConfig &c) {
    size_t n = sizeof c;
    c = {};
    if (sysctlbyname(MARBLE_NET_CONFIG, &c, &n, nullptr, 0)) return errno;
    return n == sizeof c && c.version == MARBLE_NET_VERSION ? 0 : EPROTO;
}

static void reportConfig(MarbleCellReport &r) {
    static bool legacySize = false;
    const size_t bytes = legacySize ? (MARBLE_NET_REPORT_BASE_WORDS * sizeof(int32_t)) : sizeof(r);
    if (sysctlbyname(MARBLE_NET_REPORT, nullptr, nullptr, &r, bytes)) {
        if (!legacySize && errno == EINVAL) {
            legacySize = true;
            if (!sysctlbyname(MARBLE_NET_REPORT, nullptr, nullptr, &r,
                              MARBLE_NET_REPORT_BASE_WORDS * sizeof(int32_t)))
                return;
        }
        static bool seen = false;
        if (!seen) { fprintf(stderr, "cellular report error %d\n", errno); seen = true; }
    }
}

static int primaryInterface(id dict) {
    if (![dict isKindOfClass:NSDictionary.class]) return 0;
    NSString *name = dict[@"PrimaryInterface"];
    return [name isEqual:iface] ? 1 : ([name isEqual:@"en0"] ? 2 : (name ? 3 : 0));
}

static void observe(Store s, NSDictionary *values, MarbleCellReport &r) {
    bool exact = true;
    for (NSString *key in values) {
        if (![copyValue(s, key) isEqual:values[key]]) exact = false;
    }
    r.readback = exact;
    id global = copyValue(s, @"State:/Network/Global/IPv4");
    r.primary = primaryInterface(global);
    r.service_primary = r.primary && [global[@"PrimaryService"] isEqual:serviceID];
    id dns = copyValue(s, @"State:/Network/Global/DNS");
    r.dns_match = [dns isKindOfClass:NSDictionary.class] &&
        [dns[@"ServerAddresses"] isEqual:values[serviceKey(@"DNS")][@"ServerAddresses"]];
}

static int radioReport(bool asStatus = false, bool countSubscribers = false) {
    alarm(12);
    if (setgroups(0, nullptr) || setgid(501) || setuid(501) || geteuid() != 501 || getuid() != 501)
        return 10;
    @autoreleasepool {
        CTTelephonyNetworkInfo *info = [CTTelephonyNetworkInfo new];
        for (int i = 0; i < 3; ++i) {
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:1.0]];
            NSDictionary<NSString *, NSString *> *services = info.serviceCurrentRadioAccessTechnology;
            NSString *active = info.dataServiceIdentifier;
            NSString *rat = active.length ? services[active] : nil;
            if (countSubscribers) {
                if (i < 2) continue;
                NSArray<CTSubscriber *> *lines = [CTSubscriberInfo subscribers];
                printf("CoreTelephony subscribers=%ld services=%ld selected=%d matched=%d\n",
                       lines ? (long)lines.count : -1L, services ? (long)services.count : -1L,
                       active.length > 0, rat.length > 0);
                return lines ? 0 : 2;
            }
            if (asStatus) {
                if (!rat.length && i < 2) continue;
                const int code = [rat isEqual:CTRadioAccessTechnologyLTE] ? 1 :
                    [rat isEqual:CTRadioAccessTechnologyNRNSA] ? 2 :
                    [rat isEqual:CTRadioAccessTechnologyNR] ? 3 : (rat.length ? 4 : 0);
                return 0x80 | int(MIN(services.count, 7UL)) | (active.length ? 8 : 0) | (code << 4);
            }
            const char *name = [rat isEqual:CTRadioAccessTechnologyNR] ? "NR" :
                [rat isEqual:CTRadioAccessTechnologyNRNSA] ? "NRNSA" :
                [rat isEqual:CTRadioAccessTechnologyLTE] ? "LTE" : (rat.length ? "other" : "none");
            printf("CoreTelephony services=%lu selected=%d rat=%s\n",
                   (unsigned long)services.count, active.length > 0, name);
            if (rat.length) return 0;
        }
    }
    return 2;
}

static void observeRadio(const MarbleCellConfig &c, MarbleCellReport &r, const char *selfPath) {
    static pid_t child = 0;
    static uint32_t wake = 0, generation = 0, rat = 0;
    static bool sampled = false;
    static int next = 10;
    if (child) {
        int status = 0;
        const pid_t rc = waitpid(child, &status, WNOHANG);
        if (!rc || (rc < 0 && errno == EINTR)) return;
        child = 0;
        if (!r.config_error && wake == c.wake && generation == c.generation) {
            const int code = (rc > 0 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
            r.ct_services = r.ct_selected = r.ct_rat = -1;
            r.ct_status = EPROTO;
            if (code >= 128 && code < 208) {
                r.ct_services = code & 7; r.ct_selected = (code >> 3) & 1; r.ct_rat = (code >> 4) & 7;
                r.ct_status = 0;
                sampled = true;
            }
            ++r.ct_samples;
            r.ct_at_read = r.reads; r.ct_wake = int(wake); r.ct_generation = int(generation);
            next = r.reads + 25;
        } else {
            next = r.reads + 2;
        }
    }
    if (r.config_error || r.reads < next) return;
    // Each sample launches a CoreTelephony client, so take one per wake, configuration and radio technology.
    if (sampled && wake == c.wake && generation == c.generation && rat == c.rat) return;
    char path[256];
    strlcpy(path, (selfPath && selfPath[0]) ? selfPath : QCOM_CELLULAR_AGENT_PATH, sizeof path);
    char arg[] = "--radio-status";
    char *args[] = { path, arg, nullptr }, *env[] = { nullptr };
    wake = c.wake; generation = c.generation; rat = c.rat;
    sampled = false;
    pid_t pid = 0;
    const int error = posix_spawn(&pid, path, nullptr, nullptr, args, env);
    if (!error) child = pid;
    else { r.ct_status = error; next = r.reads + 25; }
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc == 2 && !strcmp(argv[1], "--radio")) return radioReport();
    if (argc == 2 && !strcmp(argv[1], "--subscriptions")) return radioReport(false, true);
    if (argc == 2 && !strcmp(argv[1], "--radio-status")) return radioReport(true);
    if (argc != 1 || geteuid() != 0) return 1;
    MarbleCellReport r = {};
    r.version = MARBLE_NET_VERSION;
    {
        char chosenHex[97];
        uint32_t boardId = QCOM_BBFW_DEFAULT_BOARD_ID;
        uint32_t chipId = QCOM_BBFW_DEFAULT_CHIP_ID;
        uint64_t ecid = 0;
        bool haveEcid = false;
        const bool haveManifest = readChosenBbfwIdentity(chosenHex, boardId, chipId, ecid, haveEcid);

        uint8_t im4mBuf[512];
        size_t im4mLen = 0;
        if (haveEcid) {
            if (qcom_bbfw_build_im4m(boardId, chipId, ecid, im4mBuf, sizeof(im4mBuf), &im4mLen) != 0)
                im4mLen = 0;
        }

        struct qcom_bbfw_stage_result bbfw = {};
        const int src = qcom_bbfw_stage_preboot_ex(
            haveManifest ? chosenHex : nullptr,
            QCOM_BBFW_MANIFEST_PATH,
            im4mLen ? im4mBuf : nullptr,
            im4mLen,
            QCOM_BBFW_APTICKET_PATH,
            "/usr/standalone/update",
            "/private/var/ngpu/preboot",
            &bbfw);
        r.bbfw_reported = 1;
        r.bbfw_rc = src;
        r.bbfw_total = int32_t(bbfw.total_entries);
        r.bbfw_present = int32_t(bbfw.already_present);
        r.bbfw_extracted = int32_t(bbfw.extracted);
        r.bbfw_ticket = bbfw.apticket_staged;
        r.bbfw_chosen = haveManifest ? 1 : 0;
        r.bbfw_active_written = bbfw.active_written;
        reportConfig(r);
        {
            char msg[256];
            snprintf(msg, sizeof(msg),
                "[qcom-cellular] preboot bbfw rc=%d total=%u present=%u extracted=%u ticket=%d(wr=%d) active=%d(wr=%d) chosen=%d ecid=%#llx\n",
                src, bbfw.total_entries, bbfw.already_present, bbfw.extracted,
                bbfw.apticket_staged, bbfw.apticket_written,
                bbfw.active_staged, bbfw.active_written,
                haveManifest ? 1 : 0, (unsigned long long)ecid);
            logLine(msg);
        }
        if (bbfw.extracted > 0u || bbfw.apticket_written || bbfw.active_written) {
            restartCommCenterIfRunning();
        }
    }
    Store s = nullptr;
    NSDictionary *values = nil;
    int retry = 0;
    for (;;) {
        @autoreleasepool {
            MarbleCellConfig c = {};
            r.config_error = readConfig(c);
            ++r.reads;
            r.active = !r.config_error && c.active;
            r.interface_ok = r.active && matchingInterface(c);
            if (s && (!r.interface_ok || uint32_t(r.generation) != c.generation)) {
                CFRelease(s); s = nullptr; values = nil;
                ++r.withdrawals; r.store = r.posted = r.readback = 0;
                r.primary = r.service_primary = r.dns_match = r.verified = 0;
                retry = 0;
            }
            r.generation = int(c.generation);
            if (!s && r.interface_ok && retry <= 0) {
                NSDictionary *options = @{ (__bridge NSString *)kSCDynamicStoreUseSessionKeys: @YES };
                s = SCDynamicStoreCreateWithOptions(nullptr, CFSTR(QCOM_CELLULAR_AGENT_LABEL),
                                                    (__bridge CFDictionaryRef)options, nullptr, nullptr);
                r.store = s != nullptr;
                if (s) {
                    values = serviceValues(c);
                    bool freeKeys = true;
                    for (NSString *key in values) if (copyValue(s, key)) freeKeys = false;
                    r.posted = freeKeys && SCDynamicStoreSetMultiple(s, (__bridge CFDictionaryRef)values, nullptr, nullptr);
                    r.post_error = r.posted ? 0 : (freeKeys ? SCError() : EEXIST);
                    if (!r.posted) { CFRelease(s); s = nullptr; values = nil; }
                } else {
                    r.post_error = SCError();
                }
                retry = 10;
            }
            if (retry > 0) --retry;
            if (s && r.posted) {
                observe(s, values, r);
                if (!r.readback && !retry) {
                    CFRelease(s); s = nullptr; values = nil;
                    r.posted = 0; r.store = 0; retry = 3;
                }
            }
            observeRadio(c, r, argv[0]);
            reportConfig(r);
        }
        sleep(1);
    }
}
