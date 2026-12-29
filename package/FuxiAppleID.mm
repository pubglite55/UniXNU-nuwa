// SPDX-License-Identifier: MIT
// Fuxi iOS 27 Apple ID / Activation / Keychain / AMS / Absinthe compatibility dylib.
// Injected into mobileactivationd, akd, accountsd, appleaccountd, appstored, itunesstored,
// amsaccountsd, jetpackassetd, Preferences, AppStore, MobileStore, Podcasts, and apsd via kernel FUXI_P_LCOMPAT.
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <os/lock.h>
#include <os/log.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "NuwaVcpCfgReady.h"
#include "fuxi-anisetted-http.h"

extern "C" CFTypeRef MGCopyAnswer(CFStringRef key);

enum : unsigned {
    kRoleNone       = 0,
    kRoleActivation = 1u << 0,
    kRoleKeychain   = 1u << 1,
    kRoleBagShim    = 1u << 2,
    kRoleFairPlayUA = 1u << 3,
    kRoleAbsinthe   = 1u << 4,
    kRoleAnisette     = 1u << 5,
    kRoleMescal       = 1u << 6,
    kRoleStoreCatalog = 1u << 7,
    kRolePush         = 1u << 8,
};

static unsigned gRoles = kRoleNone;
static os_unfair_lock gLock = OS_UNFAIR_LOCK_INIT;
static os_log_t gLog = NULL;

static const char *kAbsintheRequestsJson =
    "[{\"criteria\":{\"path\":\"/buyProduct\",\"buyParams\":{\"addFunds\":\"true\"},"
    "\"host\":\"buy.itunes.apple.com\"},\"body\":true},"
    "{\"headers\":[\"X-Apple-I-Client-Time\"],"
    "\"criteria\":{\"regex\":\"^https://.*-?buy[.]itunes[.]apple[.]com.*/offers/device($|[?].*)\"},\"body\":true},"
    "{\"criteria\":{\"regex\":\"^(http|https)://.*-?buy[.]itunes[.]apple[.]com/commerce/adoption/eligibility.*\"},"
    "\"body\":true},"
    "{\"criteria\":{\"regex\":\"^(http|https)://.*-?buy[.]itunes[.]apple[.]com/WebObjects/MZFinance[.]woa/wa"
    "((/com[.]apple[.]jingle[.]app[.]finance[.]DirectAction)?)/adopt.*\"},\"body\":false,"
    "\"params\":[\"udid\",\"serial-no\"]},"
    "{\"criteria\":{\"regex\":\"^(http|https)://play[.]itunes[.]apple[.]com/WebObjects/MZPlay[.]woa/wa/"
    "eligibility/deviceAccountCheck.*\"},\"body\":true},"
    "{\"criteria\":{\"regex\":\"^(http|https)://musicstatus[.]itunes[.]apple[.]com/v1/eligibility/"
    "deviceAccountCheck.*\"},\"body\":true},"
    "{\"criteria\":{\"regex\":\"^(http|https)://mzstorekit(-sb)?[.]itunes[.]apple[.]com/inApps/v1/refund.*\"},"
    "\"body\":false,\"params\":[\"guid\"]},"
    "{\"criteria\":{\"path\":\"/v1/owl/signToken\",\"host\":\"news-client.apple.com\","
    "\"params\":[\"udid\",\"serial-no\"]},\"body\":true},"
    "{\"criteria\":{\"path\":\"/account/reengagement/token/evaluate\"},\"body\":true},"
    "{\"criteria\":{\"path\":\"/adAttribution/reengagement/token/evaluate\"},\"body\":true},"
    "{\"criteria\":{\"regex\":\"^(http|https)://amp-api[.]apps-marketplace[.]apple[.]com/report/2/xp_app_install\"},"
    "\"body\":true}]";

// ============================================================================
// 1. Activation (mobileactivationd)
// ============================================================================
static CFTypeRef fuxi_mg_copy_answer(CFStringRef key) {
    if ((gRoles & kRoleActivation) && key) {
        char name[64];
        if (CFStringGetCString(key, name, sizeof(name), kCFStringEncodingUTF8)) {
            int val = -1;
            if (!strcmp(name, "CertificateProductionStatus") || !strcmp(name, "EffectiveProductionStatusAp")) {
                val = 0;
            } else if (!strcmp(name, "CertificateSecurityMode") || !strcmp(name, "EffectiveSecurityModeSEP")) {
                val = 1;
            }
            if (val >= 0) {
                return CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &val);
            }
        }
    }
    return MGCopyAnswer(key);
}

static BOOL fuxi_should_hactivate(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return YES;
}

// ============================================================================
// 2. Software Keychain Downgrade (akd, accountsd, appleaccountd, Preferences)
// ============================================================================
static CFDictionaryRef fuxi_downgrade_attrs(CFDictionaryRef attrs) {
    if (!attrs) return NULL;
    if (CFDictionaryGetValue(attrs, kSecAttrAccessControl) != NULL) {
        CFMutableDictionaryRef copy = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, attrs);
        if (!copy) return NULL;
        CFDictionaryRemoveValue(copy, kSecAttrAccessControl);
        CFDictionarySetValue(copy, kSecAttrAccessible, kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
        return copy;
    }
    CFTypeRef acc = CFDictionaryGetValue(attrs, kSecAttrAccessible);
    if (acc && CFGetTypeID(acc) == CFStringGetTypeID() &&
        CFEqual(acc, kSecAttrAccessibleWhenPasscodeSetThisDeviceOnly)) {
        CFMutableDictionaryRef copy = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, attrs);
        if (!copy) return NULL;
        CFDictionarySetValue(copy, kSecAttrAccessible, kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly);
        return copy;
    }
    return NULL;
}

static id fuxi_downgrade_dict(id dict) {
    if (![dict isKindOfClass:NSDictionary.class]) return dict;
    CFDictionaryRef fixed = fuxi_downgrade_attrs((__bridge CFDictionaryRef)dict);
    return fixed ? CFBridgingRelease(fixed) : dict;
}

static id fuxi_downgrade_acc(id acc) {
    if ([acc isKindOfClass:NSString.class] &&
        CFEqual((__bridge CFTypeRef)acc, kSecAttrAccessibleWhenPasscodeSetThisDeviceOnly)) {
        return (__bridge id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly;
    }
    return acc;
}

static OSStatus fuxi_sec_item_add(CFDictionaryRef attributes, CFTypeRef *result) {
    if (gRoles & kRoleKeychain) {
        CFDictionaryRef fixed = fuxi_downgrade_attrs(attributes);
        if (fixed) {
            OSStatus st = SecItemAdd(fixed, result);
            CFRelease(fixed);
            return st;
        }
    }
    return SecItemAdd(attributes, result);
}

static OSStatus fuxi_sec_item_update(CFDictionaryRef query, CFDictionaryRef attributesToUpdate) {
    if (gRoles & kRoleKeychain) {
        CFDictionaryRef fixed = fuxi_downgrade_attrs(attributesToUpdate);
        if (fixed) {
            OSStatus st = SecItemUpdate(query, fixed);
            CFRelease(fixed);
            return st;
        }
    }
    return SecItemUpdate(query, attributesToUpdate);
}

__attribute__((used)) static const struct {
    const void *replacement;
    const void *original;
} gInterpose[] __attribute__((section("__DATA,__interpose"))) = {
    {(const void *)fuxi_mg_copy_answer, (const void *)MGCopyAnswer},
    {(const void *)fuxi_sec_item_add, (const void *)SecItemAdd},
    {(const void *)fuxi_sec_item_update, (const void *)SecItemUpdate},
};

static IMP gOrigAcdAdd, gOrigAcdUpdate, gOrigAcdMgrAdd, gOrigAcdMgrSet;
static BOOL gHookedAcdAdd, gHookedAcdUpdate, gHookedAcdMgrAdd, gHookedAcdMgrSet;

static void fuxi_acd_add(id self, SEL _cmd, id svc, id user, id grp, id pwd, id opts, NSError **err) {
    auto orig = (void (*)(id, SEL, id, id, id, id, id, NSError **))gOrigAcdAdd;
    orig(self, _cmd, svc, user, grp, pwd, fuxi_downgrade_dict(opts), err);
}

static void fuxi_acd_update(id self, SEL _cmd, id svc, id user, id grp, id vals, id opts, NSError **err) {
    auto orig = (void (*)(id, SEL, id, id, id, id, id, NSError **))gOrigAcdUpdate;
    orig(self, _cmd, svc, user, grp, fuxi_downgrade_dict(vals), fuxi_downgrade_dict(opts), err);
}

static void fuxi_acd_mgr_add(id self, SEL _cmd, id item, id svc, id user, id grp, id acc, BOOL sync, BOOL touchID, NSError **err) {
    (void)touchID;
    auto orig = (void (*)(id, SEL, id, id, id, id, id, BOOL, BOOL, NSError **))gOrigAcdMgrAdd;
    orig(self, _cmd, item, svc, user, grp, fuxi_downgrade_acc(acc), sync, NO, err);
}

static void fuxi_acd_mgr_set(id self, SEL _cmd, id item, id svc, id user, id grp, id acc, BOOL sync, BOOL touchID, id opts, NSError **err) {
    (void)touchID;
    auto orig = (void (*)(id, SEL, id, id, id, id, id, BOOL, BOOL, id, NSError **))gOrigAcdMgrSet;
    orig(self, _cmd, item, svc, user, grp, fuxi_downgrade_acc(acc), sync, NO, fuxi_downgrade_dict(opts), err);
}

// ============================================================================
// 3. AMS Bag Shim (absinthe-requests) + AMSUserAgent FairPlay bypass
// ============================================================================
static IMP gOrigBagArray, gOrigBagValue, gFrozenBagImp;
static Class gBagValueClass, gFailingBagValueClass;
static BOOL gHookedBagArray, gHookedBagValue, gHookedFpUA;

static NSArray *fuxi_absinthe_requests(void) {
    static NSArray *cached;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSData *d = [NSData dataWithBytesNoCopy:(void *)kAbsintheRequestsJson length:strlen(kAbsintheRequestsJson) freeWhenDone:NO];
        id p = [NSJSONSerialization JSONObjectWithData:d options:0 error:nil];
        if ([p isKindOfClass:NSArray.class]) cached = p;
    });
    return cached;
}

static id fuxi_frozen_bag_value(id key, NSUInteger valueType) {
    if (valueType != 0 || !gBagValueClass || !gFrozenBagImp) return nil;
    NSArray *reqs = fuxi_absinthe_requests();
    if (!reqs) return nil;
    auto fn = (id (*)(id, SEL, id, id, NSUInteger))gFrozenBagImp;
    return fn(gBagValueClass, sel_registerName("frozenBagValueWithKey:value:valueType:"), key, reqs, valueType);
}

static BOOL fuxi_bag_missing(id r) {
    return !r || (gFailingBagValueClass && [r isKindOfClass:gFailingBagValueClass]);
}

static id fuxi_bag_array_for_key(id self, SEL _cmd, id key) {
    auto orig = (id (*)(id, SEL, id))gOrigBagArray;
    id r = orig(self, _cmd, key);
    if ([key isKindOfClass:NSString.class] && [key isEqualToString:@"absinthe-requests"] && fuxi_bag_missing(r)) {
        id frozen = fuxi_frozen_bag_value(key, 0);
        if (frozen) return frozen;
    }
    return r;
}

static id fuxi_bag_value_for_key(id self, SEL _cmd, id key, NSUInteger valueType) {
    auto orig = (id (*)(id, SEL, id, NSUInteger))gOrigBagValue;
    id r = orig(self, _cmd, key, valueType);
    if (valueType == 0 && [key isKindOfClass:NSString.class] && [key isEqualToString:@"absinthe-requests"] && fuxi_bag_missing(r)) {
        id frozen = fuxi_frozen_bag_value(key, valueType);
        if (frozen) return frozen;
    }
    return r;
}

static id fuxi_fp_device_type(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return nil;
}

// ============================================================================
// 4. Redwood Anisette Client (127.0.0.1:6969) + AppleAccount / Absinthe Hooks
// ============================================================================
static IMP gOrigAaSerial, gOrigAaResponseInit, gOrigAaResponseInitMedia, gOrigAaUrlRequest, gOrigAaSigner;
static BOOL gHookedAaSigner, gHookedAaAddAbsinthe, gHookedAaSerial, gHookedAaResponse, gHookedAaResponseInitMedia, gHookedAaUrlRequest;

static NSDictionary *fuxi_fetch_anisette(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return nil;
    struct timeval tv = { 20, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(6969);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int err = errno;
        close(fd);
        os_log_error(gLog, "FuxiAppleID: anisetted connect(127.0.0.1:6969) failed errno=%d", err);
        return nil;
    }
    const char *req = "GET / HTTP/1.1\r\nHost: 127.0.0.1:6969\r\nConnection: close\r\n\r\n";
    send(fd, req, strlen(req), 0);
    NSMutableData *resp = [NSMutableData data];
    char buf[1024];
    ssize_t n;
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0) {
        [resp appendBytes:buf length:(NSUInteger)n];
    }
    close(fd);
    NSData *sep = [@"\r\n\r\n" dataUsingEncoding:NSUTF8StringEncoding];
    NSRange r = [resp rangeOfData:sep options:0 range:NSMakeRange(0, resp.length)];
    if (r.location == NSNotFound) {
        os_log_error(gLog, "FuxiAppleID: anisetted / malformed resp len=%lu", (unsigned long)resp.length);
        return nil;
    }
    NSData *body = [resp subdataWithRange:NSMakeRange(NSMaxRange(r), resp.length - NSMaxRange(r))];
    id obj = [NSJSONSerialization JSONObjectWithData:body options:0 error:nil];
    if ([obj isKindOfClass:NSDictionary.class]) {
        NSDictionary *d = (NSDictionary *)obj;
        NSString *md = d[@"X-Apple-I-MD"];
        NSString *mdm = d[@"X-Apple-I-MD-M"];
        if ([md isKindOfClass:NSString.class] && md.length > 0 &&
            [mdm isKindOfClass:NSString.class] && mdm.length > 0) {
            return d;
        }
    }
    NSString *bodyPreview = [[NSString alloc] initWithData:body encoding:NSUTF8StringEncoding] ?: @"<binary>";
    if (bodyPreview.length > 160) bodyPreview = [bodyPreview substringToIndex:160];
    os_log_error(gLog, "FuxiAppleID: anisetted / not-ok body=%{public}@", bodyPreview);
    return nil;
}

static BOOL fuxi_trigger_anisette_reprovision(const char *reason) {
    static int64_t sLastMs = 0;
    struct timespec ts;
    int64_t nowMs = (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        ? ((int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL) : 0LL;
    if (nowMs > 0 && sLastMs > 0 && (nowMs - sLastMs) < 15000LL) {
        return fuxi_fetch_anisette() != nil;
    }
    sLastMs = nowMs;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NO;
    struct timeval tv = { 20, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(6969);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return NO;
    }
    const char *req = "GET /reprovision HTTP/1.1\r\nHost: 127.0.0.1:6969\r\nConnection: close\r\n\r\n";
    send(fd, req, strlen(req), 0);
    char buf[512];
    ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
    close(fd);
    BOOL ok = NO;
    if (n > 0) {
        buf[n] = '\0';
        ok = (strstr(buf, "200 OK") != NULL);
    }
    os_log_error(gLog, "FuxiAppleID: /reprovision(%{public}s) -> ok=%d", reason ?: "?", ok ? 1 : 0);
    return ok;
}

static NSString *fuxi_iso_utc_now(void) {
    NSDateFormatter *df = [[NSDateFormatter alloc] init];
    df.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    df.timeZone = [NSTimeZone timeZoneWithAbbreviation:@"UTC"];
    df.dateFormat = @"yyyy-MM-dd'T'HH:mm:ss'Z'";
    return [df stringFromDate:[NSDate date]];
}

static BOOL fuxi_proc_wants_icloud_align(void) {
    const char *p = getprogname();
    if (!p) return NO;
    return !strcmp(p, "akd") || !strcmp(p, "accountsd") ||
           !strcmp(p, "appleaccountd") || !strcmp(p, "Preferences") ||
           !strcmp(p, "ind") || !strcmp(p, "familycircled") || !strcmp(p, "cloudd") ||
           !strcmp(p, "cdpd") || !strcmp(p, "dataaccessd") || !strcmp(p, "bird") ||
           !strcmp(p, "cloudphotod") || !strcmp(p, "findmylocated") ||
           !strcmp(p, "com.apple.sbd") || !strcmp(p, "EscrowSecurityAlert") ||
           !strcmp(p, "ProtectedCloudKeySyncing") || !strcmp(p, "escrowsecurityalert") ||
           !strcmp(p, "photolibraryd") || !strcmp(p, "calaccessd") ||
           !strcmp(p, "syncdefaultsd") || !strcmp(p, "gamed") ||
           !strcmp(p, "icloudmailagent") || !strcmp(p, "mstreamd");
}

static BOOL fuxi_host_is_icloud(NSString *host) {
    if (!host || host.length == 0) return NO;
    NSString *lh = host.lowercaseString;
    return [lh isEqualToString:@"icloud.com"] || [lh hasSuffix:@".icloud.com"] ||
           [lh isEqualToString:@"icloud.com.cn"] || [lh hasSuffix:@".icloud.com.cn"];
}

static BOOL fuxi_url_is_icloud_for_proc(NSURL *url) {
    if (!url) return NO;
    NSString *abs = url.absoluteString;
    if (abs.length > 0 && abs.UTF8String != NULL) {
        if (fuxi_url_is_icloud_host_for_proc(getprogname(), abs.UTF8String)) {
            return YES;
        }
        /* Reject userinfo@ URLs for non-DAV daemons even if NSURL.host strips userinfo. */
        if (url.user.length > 0 || url.password.length > 0) {
            return NO;
        }
    }
    return fuxi_host_is_icloud(url.host ?: @"");
}

static NSString *fuxi_safe_url_for_log(NSURL *url) {
    NSString *raw = url.absoluteString ?: @"(nil)";
    if (!raw.UTF8String) return @"(nil)";
    char clean[512];
    fuxi_strip_url_userinfo(raw.UTF8String, clean, sizeof(clean));
    return [NSString stringWithUTF8String:clean] ?: @"(nil)";
}

static BOOL fuxi_host_is_gsa(NSString *host, NSString *urlStr) {
    NSString *lh = (host ?: @"").lowercaseString;
    if ([lh isEqualToString:@"gsa.apple.com"] || [lh hasSuffix:@".gsa.apple.com"] ||
        [lh isEqualToString:@"gsas.apple.com"] || [lh hasSuffix:@".gsas.apple.com"] ||
        [lh isEqualToString:@"gsa-gpk.apple.com"] || [lh hasSuffix:@".gsa-gpk.apple.com"] ||
        ([lh hasPrefix:@"gsa-"] && [lh hasSuffix:@".apple.com"]) ||
        [lh isEqualToString:@"idmsa.apple.com"] || [lh hasSuffix:@".idmsa.apple.com"] ||
        [lh isEqualToString:@"appleid.apple.com"] || [lh hasSuffix:@".appleid.apple.com"]) {
        return YES;
    }
    return [urlStr containsString:@"/grandslam/GsService2"];
}

static void fuxi_align_icloud_mreq(NSMutableURLRequest *mreq);

static NSURLRequest *fuxi_aa_url_request(id self, SEL _cmd) {
    auto orig = (NSURLRequest *(*)(id, SEL))gOrigAaUrlRequest;
    NSURLRequest *req = orig(self, _cmd);
    if (!req || !req.URL) return req;
    NSString *urlStr = req.URL.absoluteString ?: @"";
    BOOL isIcloud = fuxi_url_is_icloud_for_proc(req.URL);
    if (isIcloud || [urlStr containsString:@"apple.com"]) {
        NSMutableURLRequest *mreq = [req isKindOfClass:NSMutableURLRequest.class]
            ? (NSMutableURLRequest *)req : [req mutableCopy];
        if (fuxi_proc_wants_icloud_align() && isIcloud) {
            fuxi_align_icloud_mreq(mreq);
        }
        NSArray *hdrKeys = [mreq.allHTTPHeaderFields.allKeys sortedArrayUsingSelector:@selector(compare:)];
        NSString *bodyKeys = @"";
        if (mreq.HTTPBody.length > 0 && mreq.HTTPBody.length < 8192) {
            id plist = [NSPropertyListSerialization propertyListWithData:mreq.HTTPBody options:0 format:nil error:nil];
            if ([plist isKindOfClass:NSDictionary.class]) {
                NSArray *ks = [[(NSDictionary *)plist allKeys] sortedArrayUsingSelector:@selector(compare:)];
                bodyKeys = [ks componentsJoinedByString:@","];
            }
        }
        os_log_error(gLog, "FuxiAppleID: AARequest(aligned) method=%{public}@ bodyLen=%lu bodyKeys=%{public}@ url=%{public}@ hdrs=%{public}@",
               mreq.HTTPMethod ?: @"GET", (unsigned long)mreq.HTTPBody.length, bodyKeys,
               fuxi_safe_url_for_log(mreq.URL), [hdrKeys componentsJoinedByString:@","]);
        return mreq;
    }
    return req;
}

static BOOL fuxi_load_absinthe_relay(char *hostOut, size_t hostCap, uint16_t *portOut) {
    if (hostOut && hostCap > 0) hostOut[0] = 0;
    if (portOut) *portOut = 16969;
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
        uint16_t port = 16969;
        char *colon = strchr(line, ':');
        if (colon) {
            *colon = 0;
            unsigned long p = strtoul(colon + 1, NULL, 10);
            if (p > 0 && p <= 65535) port = (uint16_t)p;
        }
        if (!line[0]) continue;
        if (hostOut && hostCap > 0) strlcpy(hostOut, line, hostCap);
        if (portOut) *portOut = port;
        return YES;
    }
    return NO;
}

static BOOL fuxi_host_equals_localhost(const char *host) {
    static const char kName[] = "localhost";
    if (!host) return NO;
    for (size_t i = 0; i < sizeof(kName); ++i) {
        unsigned char c = (unsigned char)host[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        if (c != (unsigned char)kName[i]) return NO;
    }
    return YES;
}

static BOOL fuxi_is_loopback_host(const char *host) {
    if (!host || !host[0]) return NO;
    if (fuxi_host_equals_localhost(host)) return YES;
    struct in_addr v4 = {0};
    if (inet_pton(AF_INET, host, &v4) == 1) {
        return (ntohl(v4.s_addr) >> 24) == 127u;
    }
    struct in6_addr v6 = {0};
    return inet_pton(AF_INET6, host, &v6) == 1 && IN6_IS_ADDR_LOOPBACK(&v6);
}

static int fuxi_connect_timeout(const char *host, uint16_t port, int timeout_ms, int *errOut) {
    if (errOut) *errOut = 0;
    if (!host || !host[0]) {
        if (errOut) *errOut = EINVAL;
        return -1;
    }
    const BOOL loopback = fuxi_is_loopback_host(host);
    int family = AF_INET;
    struct sockaddr_storage storage = {0};
    socklen_t addrlen = 0;
    if (loopback) {
        if (fuxi_host_equals_localhost(host)) {
            struct sockaddr_in *a4 = (struct sockaddr_in *)&storage;
            a4->sin_len = sizeof(*a4);
            a4->sin_family = AF_INET;
            a4->sin_port = htons(port);
            a4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addrlen = sizeof(*a4);
        } else {
            struct in6_addr v6 = {0};
            if (inet_pton(AF_INET6, host, &v6) == 1) {
                struct sockaddr_in6 *a6 = (struct sockaddr_in6 *)&storage;
                a6->sin6_len = sizeof(*a6);
                a6->sin6_family = AF_INET6;
                a6->sin6_port = htons(port);
                a6->sin6_addr = v6;
                family = AF_INET6;
                addrlen = sizeof(*a6);
            } else {
                struct sockaddr_in *a4 = (struct sockaddr_in *)&storage;
                a4->sin_len = sizeof(*a4);
                a4->sin_family = AF_INET;
                a4->sin_port = htons(port);
                if (inet_pton(AF_INET, host, &a4->sin_addr) != 1) {
                    if (errOut) *errOut = EINVAL;
                    return -1;
                }
                addrlen = sizeof(*a4);
            }
        }
    } else {
        struct sockaddr_in *a4 = (struct sockaddr_in *)&storage;
        a4->sin_len = sizeof(*a4);
        a4->sin_family = AF_INET;
        a4->sin_port = htons(port);
        if (inet_pton(AF_INET, host, &a4->sin_addr) != 1) {
            if (errOut) *errOut = EINVAL;
            return -1;
        }
        addrlen = sizeof(*a4);
    }
    int fd = socket(family, SOCK_STREAM, 0);
    if (fd < 0) {
        if (errOut) *errOut = errno;
        return -1;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    if (loopback) {
        /* Sandboxed daemons such as accountsd deny the poll syscall (xnu syscall 230),
         * while blocking loopback connect is allowed and returns immediately. */
        if (timeout_ms <= 0) timeout_ms = 1;
        struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        if (tv.tv_sec == 0 && tv.tv_usec == 0) tv.tv_usec = 1000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int rc;
        do {
            rc = connect(fd, (struct sockaddr *)&storage, addrlen);
        } while (rc != 0 && errno == EINTR);
        if (rc != 0) {
            if (errOut) *errOut = errno;
            close(fd);
            return -1;
        }
        return fd;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        if (errOut) *errOut = errno;
        close(fd);
        return -1;
    }
    int rc = connect(fd, (struct sockaddr *)&storage, addrlen);
    if (rc != 0) {
        if (errno != EINPROGRESS) {
            if (errOut) *errOut = errno;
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
            if (errOut) *errOut = (pr == 0) ? ETIMEDOUT : (so_err ? so_err : errno);
            close(fd);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, flags);
    return fd;
}

static NSData *fuxi_http_request_raw(const char *host, uint16_t port, const char *method,
                                     const char *reqPath, NSData *payload,
                                     int connTimeoutMs, int ioTimeoutSec, int *statusOut, int *errOut) {
    if (statusOut) *statusOut = 0;
    if (errOut) *errOut = 0;
    int err = 0;
    int fd = fuxi_connect_timeout(host, port, connTimeoutMs, &err);
    if (fd < 0 && err == ETIMEDOUT && connTimeoutMs >= 2500) {
        fd = fuxi_connect_timeout(host, port, connTimeoutMs, &err);
    }
    if (fd < 0) {
        if (errOut) *errOut = err;
        return nil;
    }
    struct timeval tv = {ioTimeoutSec, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    char hdr[256];
    int hl = snprintf(hdr, sizeof(hdr),
                      "%s %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
                      method, reqPath, host, (unsigned)port, (unsigned long)payload.length);
    send(fd, hdr, (size_t)hl, 0);
    if (payload.length > 0) send(fd, payload.bytes, payload.length, 0);
    NSMutableData *resp = [NSMutableData data];
    char buf[2048];
    ssize_t n;
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0) {
        [resp appendBytes:buf length:(NSUInteger)n];
    }
    if (n < 0 && resp.length == 0 && errOut) *errOut = errno;
    close(fd);
    NSData *sep = [@"\r\n\r\n" dataUsingEncoding:NSUTF8StringEncoding];
    NSRange r = [resp rangeOfData:sep options:0 range:NSMakeRange(0, resp.length)];
    if (r.location == NSNotFound) {
        if (errOut && *errOut == 0) *errOut = EPROTO;
        return nil;
    }
    NSString *hdrStr = [[NSString alloc] initWithBytes:resp.bytes length:r.location encoding:NSUTF8StringEncoding] ?: @"";
    int code = 0;
    if (hdrStr.length >= 12) {
        const char *sp = strchr(hdrStr.UTF8String, ' ');
        if (sp) code = atoi(sp + 1);
    }
    if (statusOut) *statusOut = code;
    if (code != 200) return nil;
    return [resp subdataWithRange:NSMakeRange(NSMaxRange(r), resp.length - NSMaxRange(r))];
}

static BOOL fuxi_absinthe_relay_reachable(void) {
    static int64_t sLastCheckMs = 0;
    static BOOL sLastOk = NO;
    struct timespec ts;
    int64_t nowMs = (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        ? ((int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL) : 0LL;
    int64_t ttlMs = sLastOk ? 30000LL : 5000LL;
    if (nowMs > 0 && sLastCheckMs > 0 && (nowMs - sLastCheckMs) < ttlMs) {
        return sLastOk;
    }
    int st = 0, err = 0;
    /* Prefer unsandboxed local fuxi-anisetted proxy (127.0.0.1:6969/absinthe-healthz) so
     * sandboxed daemons like accountsd/cloudd/appstored never hit errno=1 (EPERM) on LAN. */
    NSData *body = fuxi_http_request_raw("127.0.0.1", 6969, "GET", "/absinthe-healthz", nil, 1000, 6, &st, &err);
    BOOL ok = (st == 200 && body.length > 0);
    if (!ok && (st == 0 || st == 404)) {
        char host[64] = {0};
        uint16_t port = 16969;
        if (fuxi_load_absinthe_relay(host, sizeof(host), &port)) {
            body = fuxi_http_request_raw(host, port, "GET", "/healthz", nil, 2500, 4, &st, &err);
            ok = (st == 200 && body.length > 0);
        } else {
            err = ENOENT;
        }
    }
    if (!ok) {
        body = fuxi_http_request_raw("127.0.0.1", 19836, "GET", "/healthz", nil, 1500, 4, &st, &err);
        ok = (st == 200 && body.length > 0);
    }
    sLastCheckMs = nowMs;
    sLastOk = ok;
    if (!ok) {
        os_log_error(gLog, "FuxiAppleID: absinthe relay /healthz unreachable (http=%d errno=%d)", st, err);
    } else {
        os_log_error(gLog, "FuxiAppleID: absinthe relay /healthz OK");
    }
    return ok;
}

static NSData *fuxi_relay_absinthe_sign(NSData *payload) {
    if (!payload) return nil;
    int st = 0, err = 0;
    NSData *sig = fuxi_http_request_raw("127.0.0.1", 6969, "POST", "/absinthe-sign", payload, 1500, 50, &st, &err);
    if (st == 200 && sig.length > 0) {
        return sig;
    }
    if (st == 0 || st == 404) {
        char host[64] = {0};
        uint16_t port = 16969;
        if (fuxi_load_absinthe_relay(host, sizeof(host), &port)) {
            sig = fuxi_http_request_raw(host, port, "POST", "/absinthe-sign", payload, 3000, 50, &st, &err);
            if (st == 200 && sig.length > 0) {
                return sig;
            }
        } else {
            err = ENOENT;
        }
    }
    sig = fuxi_http_request_raw("127.0.0.1", 19836, "POST", "/absinthe-sign", payload, 2000, 50, &st, &err);
    if (st == 200 && sig.length > 0) {
        return sig;
    }
    os_log_error(gLog, "FuxiAppleID: AAAbsintheSigner relay sign failed (http=%d errno=%d)", st, err);
    return nil;
}

static void fuxi_log_absinthe_result(const char *route, NSData *input, NSData *sig, NSError *err) {
    char inPreview[49] = {0};
    const uint8_t *inBytes = (const uint8_t *)input.bytes;
    NSUInteger nPrev = input.length < 24 ? input.length : 24;
    for (NSUInteger i = 0; i < nPrev; ++i) snprintf(inPreview + i * 2, 3, "%02x", inBytes[i]);
    unsigned sigType = (sig.length > 0) ? ((const uint8_t *)sig.bytes)[0] : 0u;
    os_log_error(gLog, "FuxiAppleID: AAAbsintheSigner %{public}s input=%lu bytes (hex=%{public}s) -> sigLen=%lu type=0x%02x err=%{public}@",
                 route, (unsigned long)input.length, inPreview, (unsigned long)sig.length, sigType,
                 err.description ?: @"(nil)");
}

static void fuxi_aa_signer_sig_for_data(id self, SEL _cmd, NSData *data, void (^completion)(NSData *sig, NSError *err)) {
    (void)self;
    (void)_cmd;
    NSData *copy = [data copy];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        BOOL relay = fuxi_absinthe_relay_reachable();
        NSData *sig = relay ? fuxi_relay_absinthe_sign(copy) : nil;
        if (sig.length > 0) {
            fuxi_log_absinthe_result("RELAY", copy, sig, nil);
            if (completion) completion(sig, nil);
            return;
        }
        /* Never fall back to Apple's on-device AAAbsintheSigner: without SEP it
         * returns poison -4403 / AAAbsintheError=-42184 (sigLen=0). Return nil
         * cleanly (relay unavailable/failed) so callers omit X-MMe-Nas-E. */
        fuxi_log_absinthe_result(relay ? "RELAY" : "UNAVAILABLE", copy, sig, nil);
        if (completion) completion(sig, nil);
    });
}

static void fuxi_req_add_absinthe_header(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    os_log(gLog, "FuxiAppleID: skipped aa_addAbsintheHeader");
}

static id fuxi_aa_serial_number(id self, SEL _cmd) {
    auto orig = (id (*)(id, SEL))gOrigAaSerial;
    id s = orig(self, _cmd);
    if ([s isKindOfClass:NSString.class] && [(NSString *)s length] > 0) return s;
    return @"NUWA22G100SM8550";
}

static void fuxi_log_aa_response(NSHTTPURLResponse *httpResp, NSData *data) {
    if (!httpResp || ![httpResp isKindOfClass:NSHTTPURLResponse.class]) return;
    NSString *urlStr = fuxi_safe_url_for_log(httpResp.URL);
    long code = (long)httpResp.statusCode;
    NSString *fullPreview = @"";
    if (data.length > 0 && data.length < 4096) {
        fullPreview = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] ?: @"<binary>";
        fullPreview = [[fullPreview stringByReplacingOccurrencesOfString:@"\n" withString:@" "]
                       stringByReplacingOccurrencesOfString:@"\r" withString:@" "];
    }
    NSString *preview = (fullPreview.length > 440) ? [fullPreview substringToIndex:440] : fullPreview;
    NSString *reason = httpResp.allHeaderFields[@"x-apple-reason-code"]
        ?: httpResp.allHeaderFields[@"X-Apple-Reason-Code"] ?: @"";
    os_log_error(gLog, "FuxiAppleID: AAResponse status=%ld reason=%{public}@ url=%{public}@ len=%lu body=%{public}@",
           code, reason, urlStr, (unsigned long)data.length, preview);
    if (code != 200 && fullPreview.length > 440) {
        for (NSUInteger off = 440; off < fullPreview.length && off < 1760; off += 440) {
            NSUInteger take = MIN((NSUInteger)440, fullPreview.length - off);
            NSString *chunk = [fullPreview substringWithRange:NSMakeRange(off, take)];
            os_log_error(gLog, "FuxiAppleID: AAResponse body[%lu]: %{public}@",
                   (unsigned long)off, chunk);
        }
    }
}

static id fuxi_aa_response_init(id self, SEL _cmd, NSHTTPURLResponse *httpResp, NSData *data, BOOL isPlist) {
    auto orig = (id (*)(id, SEL, NSHTTPURLResponse *, NSData *, BOOL))gOrigAaResponseInit;
    id r = orig ? orig(self, _cmd, httpResp, data, isPlist) : nil;
    fuxi_log_aa_response(httpResp, data);
    return r;
}

static id fuxi_aa_response_init_media(id self, SEL _cmd, NSHTTPURLResponse *httpResp, NSData *data, id mediaType) {
    auto orig = (id (*)(id, SEL, NSHTTPURLResponse *, NSData *, id))gOrigAaResponseInitMedia;
    id r = orig ? orig(self, _cmd, httpResp, data, mediaType) : nil;
    fuxi_log_aa_response(httpResp, data);
    return r;
}

static IMP gOrigAaLoginDelRespDsid;
static BOOL gHookedAaLoginDelRespDsid;

static id fuxi_aa_login_del_resp_dsid(id self, SEL _cmd) {
    id dsid = gOrigAaLoginDelRespDsid ? ((id (*)(id, SEL))gOrigAaLoginDelRespDsid)(self, _cmd) : nil;
    if (dsid != nil && dsid != NSNull.null) return dsid;
    if ([self respondsToSelector:sel_registerName("responseDictionary")]) {
        id respDict = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("responseDictionary"));
        if ([respDict isKindOfClass:NSDictionary.class]) {
            NSDictionary *rd = (NSDictionary *)respDict;
            id alt = rd[@"aDsID"] ?: rd[@"DSID"] ?: rd[@"dsId"];
            if (alt != nil && alt != NSNull.null) return alt;
        }
    }
    if ([self respondsToSelector:sel_registerName("responseParameters")]) {
        id params = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("responseParameters"));
        if ([params isKindOfClass:NSDictionary.class]) {
            id mm = ((NSDictionary *)params)[@"com.apple.mobileme"];
            id sd = [mm isKindOfClass:NSDictionary.class] ? ((NSDictionary *)mm)[@"service-data"] : nil;
            id acct = [sd isKindOfClass:NSDictionary.class] ? ((NSDictionary *)sd)[@"appleAccountInfo"] : nil;
            id adsid = [acct isKindOfClass:NSDictionary.class] ? ((NSDictionary *)acct)[@"aDsID"] : nil;
            if (adsid != nil && adsid != NSNull.null) return adsid;
        }
    }
    static uint32_t sLogCnt = 0;
    if (__atomic_fetch_add(&sLogCnt, 1u, __ATOMIC_RELAXED) < 4u) {
        os_log_error(gLog, "FuxiAppleID: AALoginDelegatesResponse.dsid nil; returning empty string to prevent NSInvalidArgumentException");
    }
    return @"";
}

// ============================================================================
// System-wide AuthKit Anisette (AKAnisetteProvisioningController + AKAppleIDSession)
// ============================================================================
static IMP gOrigAkAniErr, gOrigAkAniComp, gOrigAkAniReqErr, gOrigAkAniReqComp;
static IMP gOrigAkFetchErr, gOrigAkFetchComp, gOrigAkPrivFetchErr, gOrigAkPrivFetchComp;
static IMP gOrigAkNativeRinfo, gOrigAkNativeDsid, gOrigAkNativeBaa, gOrigAkNativeVmExempt;
static IMP gOrigAkNatFetch, gOrigAkNatProv, gOrigAkNatSync, gOrigAkNatErase, gOrigAkNatLegacy, gOrigAkNatAttReq;
static IMP gOrigAkDevStrongId, gOrigAkShouldExclBaa, gOrigAkBaaUpdate, gOrigAkBaaAllHdrs;
static IMP gOrigAiasReqWithUrl;
static IMP gOrigAkSessGenTask, gOrigAkSessGenReq;
static IMP gOrigNsDataTask, gOrigNsDataTaskComp, gOrigNsLocalDataTask, gOrigNsLocalDataTaskComp, gOrigAaDevProvAdd;
static IMP gOrigNsUploadData, gOrigNsUploadDataComp, gOrigNsUploadStream, gOrigNsUploadFile, gOrigNsUploadFileComp;
static IMP gOrigNsLocalUploadData, gOrigNsLocalUploadDataComp, gOrigNsLocalUploadStream, gOrigNsLocalUploadFile, gOrigNsLocalUploadFileComp;
static BOOL gHookedAkAniErr, gHookedAkAniComp, gHookedAkAniReqErr, gHookedAkAniReqComp;
static BOOL gHookedAkFetchErr, gHookedAkFetchComp, gHookedAkPrivFetchErr, gHookedAkPrivFetchComp;
static BOOL gHookedAkNativeRinfo, gHookedAkNativeDsid, gHookedAkNativeBaa, gHookedAkNativeVmExempt;
static BOOL gHookedAkNatFetch, gHookedAkNatProv, gHookedAkNatSync, gHookedAkNatErase, gHookedAkNatLegacy, gHookedAkNatAttReq;
static BOOL gHookedAkDevStrongId, gHookedAkShouldExclBaa, gHookedAkBaaUpdate, gHookedAkBaaAllHdrs;
static BOOL gHookedAiasReqWithUrl;
static BOOL gHookedAkSessGenTask, gHookedAkSessGenReq;
static BOOL gHookedNsDataTask, gHookedNsDataTaskComp, gHookedNsLocalDataTask, gHookedNsLocalDataTaskComp, gHookedAaDevProvAdd;
static BOOL gHookedNsUploadData, gHookedNsUploadDataComp, gHookedNsUploadStream, gHookedNsUploadFile, gHookedNsUploadFileComp;
static BOOL gHookedNsLocalUploadData, gHookedNsLocalUploadDataComp, gHookedNsLocalUploadStream, gHookedNsLocalUploadFile, gHookedNsLocalUploadFileComp;

/* 22G100 iCloud/AppleID hook state (declared before fuxi_install_hooks). */
static IMP gOrigAaDevProvInfo;
static BOOL gHookedAaDevProvInfo;
static IMP gOrigAkSvcFetch, gOrigAkSvcProv, gOrigAkSvcSync, gOrigAkSvcFetchDev, gOrigAkSvcProvDev;
static IMP gOrigAkSvcSyncDev, gOrigAkSvcEraseDev, gOrigAkSvcResetId, gOrigAkSvcSetTimeAdj;
static IMP gOrigAkSvcLegacyDev, gOrigAkSvcLegacyCtx, gOrigAkSvcAttReq, gOrigAkSvcAttDev, gOrigAkSvcRefreshBaa;
static BOOL gHookedAkSvcFetch, gHookedAkSvcProv, gHookedAkSvcSync, gHookedAkSvcFetchDev, gHookedAkSvcProvDev;
static BOOL gHookedAkSvcSyncDev, gHookedAkSvcEraseDev, gHookedAkSvcResetId, gHookedAkSvcSetTimeAdj;
static BOOL gHookedAkSvcLegacyDev, gHookedAkSvcLegacyCtx, gHookedAkSvcAttReq, gHookedAkSvcAttDev, gHookedAkSvcRefreshBaa;
static IMP gOrigAkAddAnisette, gOrigAkAddAttest, gOrigAkAddClientInfo, gOrigAkAddDevUDID, gOrigAkAddProvUDID;
static BOOL gHookedAkAddAnisette, gHookedAkAddAttest, gHookedAkAddClientInfo, gHookedAkAddDevUDID, gHookedAkAddProvUDID;
static IMP gOrigAiasReqWithUrl22;
static BOOL gHookedAiasReqWithUrl22;
static IMP gOrigAkBaaEncode;
static BOOL gHookedAkBaaEncode;
static IMP gOrigAkAttUpdate, gOrigAkAttEncode, gOrigAkAttAllHdrs;
static BOOL gHookedAkAttUpdate, gHookedAkAttEncode, gHookedAkAttAllHdrs;
static IMP gOrigAkShouldExclBaa22;
static BOOL gHookedAkShouldExclBaa22;

static NSString *const kFuxiMdLuFallback = @"53B61E30966EFBBD6F15539294FF5FA753B61E30966EFBBD6F15539294FF5FA7";
static NSString *const kFuxiClientInfoFallback = @FUXI_ANI_PROV_CLIENT_INFO_IOS;

static NSString *fuxi_ani_gsa_client_info(NSDictionary *ani) {
    NSString *ci = ani[@"X-Redwood-GSA-Client-Info"];
    if ([ci isKindOfClass:NSString.class] && ci.length > 0) return ci;
    ci = ani[@"X-MMe-Client-Info"];
    if ([ci isKindOfClass:NSString.class] && ci.length > 0) return ci;
    return kFuxiClientInfoFallback;
}

static NSString *fuxi_ani_gsa_device_id(NSDictionary *ani) {
    NSString *did = ani[@"X-Redwood-GSA-Device-Id"];
    if ([did isKindOfClass:NSString.class] && did.length > 0) return did;
    did = ani[@"X-Mme-Device-Id"];
    if ([did isKindOfClass:NSString.class] && did.length > 0) return did;
    return nil;
}

static void fuxi_strip_baa_keys(NSMutableDictionary *dict) {
    if (!dict) return;
    for (id k in [dict.allKeys copy]) {
        if (![k isKindOfClass:NSString.class]) continue;
        NSString *lk = [(NSString *)k lowercaseString];
        if ([lk hasPrefix:@"x-apple-baa"] || [lk isEqualToString:@"x-apple-i-device-type"]) {
            [dict removeObjectForKey:k];
        }
    }
}

static void fuxi_set_ci_dict_value(NSMutableDictionary *dict, NSString *canonicalKey, id value) {
    if (!dict || !canonicalKey || !value) return;
    NSString *target = canonicalKey.lowercaseString;
    for (id k in [dict.allKeys copy]) {
        if ([k isKindOfClass:NSString.class] && [[(NSString *)k lowercaseString] isEqualToString:target] &&
            ![(NSString *)k isEqualToString:canonicalKey]) {
            [dict removeObjectForKey:k];
        }
    }
    dict[canonicalKey] = value;
}

static id fuxi_get_ci_dict_value(NSDictionary *dict, NSString *key) {
    if (!dict || !key) return nil;
    id exact = dict[key];
    if (exact) return exact;
    NSString *target = key.lowercaseString;
    for (id k in dict.allKeys) {
        if ([k isKindOfClass:NSString.class] && [[(NSString *)k lowercaseString] isEqualToString:target]) {
            return dict[k];
        }
    }
    return nil;
}

static void fuxi_patch_gsa_header_dict(NSMutableDictionary *m, NSDictionary *ani, BOOL isGsa, BOOL isIcloudSetup) {
    if (!m) return;
    fuxi_strip_baa_keys(m);
    NSString *mdLu = ani[@"X-Apple-I-MD-LU"] ?: kFuxiMdLuFallback;
    NSString *clientInfo = fuxi_ani_gsa_client_info(ani);
    NSString *devId = fuxi_ani_gsa_device_id(ani);
    NSString *srlNo = [ani[@"X-Apple-I-SRL-NO"] isKindOfClass:NSString.class]
        ? (NSString *)ani[@"X-Apple-I-SRL-NO"] : nil;
    if (ani) {
        if (ani[@"X-Apple-I-MD"]) fuxi_set_ci_dict_value(m, @"X-Apple-I-MD", ani[@"X-Apple-I-MD"]);
        if (ani[@"X-Apple-I-MD-M"]) fuxi_set_ci_dict_value(m, @"X-Apple-I-MD-M", ani[@"X-Apple-I-MD-M"]);
        if (ani[@"X-Apple-I-MD-RINFO"]) fuxi_set_ci_dict_value(m, @"X-Apple-I-MD-RINFO", ani[@"X-Apple-I-MD-RINFO"]);
    }
    fuxi_set_ci_dict_value(m, @"X-Apple-I-MD-LU", mdLu);
    if (isGsa || isIcloudSetup) {
        if (srlNo.length > 0) fuxi_set_ci_dict_value(m, @"X-Apple-I-SRL-NO", srlNo);
        fuxi_set_ci_dict_value(m, @"X-MMe-Client-Info", clientInfo);
        if (isIcloudSetup && fuxi_get_ci_dict_value(m, @"X-Apple-Client-Info") != nil) {
            fuxi_set_ci_dict_value(m, @"X-Apple-Client-Info", clientInfo);
        }
        if (devId) {
            fuxi_set_ci_dict_value(m, @"X-Mme-Device-Id", devId);
            fuxi_set_ci_dict_value(m, @"X-Apple-I-Provisioning-Device-Id", devId);
            if (isIcloudSetup) {
                fuxi_set_ci_dict_value(m, @"Device-UDID", devId);
                fuxi_set_ci_dict_value(m, @"X-Apple-Device-Id", devId);
                if (fuxi_get_ci_dict_value(m, @"X-Client-UDID") != nil) {
                    fuxi_set_ci_dict_value(m, @"X-Client-UDID", devId);
                }
            }
        }
        if (isIcloudSetup && ani[@"X-Apple-I-MD"] && ani[@"X-Apple-I-MD-M"]) {
            fuxi_set_ci_dict_value(m, @"X-Apple-MD", ani[@"X-Apple-I-MD"]);
            fuxi_set_ci_dict_value(m, @"X-Apple-MD-M", ani[@"X-Apple-I-MD-M"]);
        }
    }
}

static IMP gOrigAaAddDevId, gOrigAaCtxAppleIdHdrs, gOrigAaCtxAbsintheHdrs, gOrigAaCtxAbsintheHdrs2;
static BOOL gHookedAaAddDevId, gHookedAaCtxAppleIdHdrs, gHookedAaCtxAbsintheHdrs, gHookedAaCtxAbsintheHdrs2;

static void fuxi_align_icloud_mreq(NSMutableURLRequest *mreq) {
    if (!mreq || !mreq.URL || !(gRoles & kRoleAnisette) || !fuxi_proc_wants_icloud_align()) return;
    if (!fuxi_url_is_icloud_for_proc(mreq.URL)) return;
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return;
    NSString *clientInfo = fuxi_ani_gsa_client_info(ani);
    NSString *devId = fuxi_ani_gsa_device_id(ani);
    NSString *mdLu = ani[@"X-Apple-I-MD-LU"] ?: kFuxiMdLuFallback;
    NSString *srlNo = [ani[@"X-Apple-I-SRL-NO"] isKindOfClass:NSString.class]
        ? (NSString *)ani[@"X-Apple-I-SRL-NO"] : nil;
    NSMutableDictionary *hdrs = mreq.allHTTPHeaderFields
        ? [mreq.allHTTPHeaderFields mutableCopy] : [NSMutableDictionary dictionary];
    fuxi_strip_baa_keys(hdrs);
    fuxi_set_ci_dict_value(hdrs, @"X-MMe-Client-Info", clientInfo);
    if (fuxi_get_ci_dict_value(hdrs, @"X-Apple-Client-Info") != nil) {
        fuxi_set_ci_dict_value(hdrs, @"X-Apple-Client-Info", clientInfo);
    }
    fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-MD-LU", mdLu);
    if (srlNo.length > 0) fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-SRL-NO", srlNo);
    if (devId) {
        fuxi_set_ci_dict_value(hdrs, @"X-Mme-Device-Id", devId);
        fuxi_set_ci_dict_value(hdrs, @"Device-UDID", devId);
        fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-Provisioning-Device-Id", devId);
        fuxi_set_ci_dict_value(hdrs, @"X-Apple-Device-Id", devId);
        if (fuxi_get_ci_dict_value(hdrs, @"X-Client-UDID") != nil) {
            fuxi_set_ci_dict_value(hdrs, @"X-Client-UDID", devId);
        }
    }
    if (ani[@"X-Apple-I-MD"]) fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-MD", ani[@"X-Apple-I-MD"]);
    if (ani[@"X-Apple-I-MD-M"]) fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-MD-M", ani[@"X-Apple-I-MD-M"]);
    if (ani[@"X-Apple-I-MD-RINFO"]) fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-MD-RINFO", ani[@"X-Apple-I-MD-RINFO"]);
    NSString *urlStr = mreq.URL.absoluteString ?: @"";
    if ([urlStr containsString:@"/setup/signin/v2/login"] ||
        [urlStr containsString:@"/setup/prefpane/"] ||
        [urlStr containsString:@"/setup/iosbuddy/"]) {
        if (ani[@"X-Apple-I-MD"] && ani[@"X-Apple-I-MD-M"]) {
            fuxi_set_ci_dict_value(hdrs, @"X-Apple-MD", ani[@"X-Apple-I-MD"]);
            fuxi_set_ci_dict_value(hdrs, @"X-Apple-MD-M", ani[@"X-Apple-I-MD-M"]);
        }
    }
    mreq.allHTTPHeaderFields = hdrs;
}

static BOOL fuxi_hdr_is_redwood_internal(NSString *key) {
    return [key isKindOfClass:NSString.class] && [key.lowercaseString hasPrefix:@"x-redwood-"];
}

static BOOL fuxi_mreq_wants_redwood_headers(NSMutableURLRequest *mreq) {
    if (!mreq || ![mreq isKindOfClass:NSMutableURLRequest.class] || !mreq.URL) return NO;
    NSString *host = mreq.URL.host ?: @"";
    NSString *urlStr = mreq.URL.absoluteString ?: @"";
    if (fuxi_host_is_gsa(host, urlStr) || fuxi_url_is_icloud_for_proc(mreq.URL)) return YES;
    if ([urlStr containsString:@"/setup/"] || [urlStr containsString:@"/appleaccount/"]) return YES;
    return NO;
}

static void fuxi_merge_anisette_public_headers(NSMutableDictionary *hdrs, NSDictionary *ani) {
    if (!hdrs || ![ani isKindOfClass:NSDictionary.class]) return;
    for (id k in ani) {
        if (![k isKindOfClass:NSString.class] || fuxi_hdr_is_redwood_internal((NSString *)k)) continue;
        id v = ani[k];
        if ([v isKindOfClass:NSString.class] && [(NSString *)v length] > 0) {
            fuxi_set_ci_dict_value(hdrs, (NSString *)k, v);
        }
    }
}

static void fuxi_ak_apply_identity_headers(NSMutableDictionary *hdrs, NSDictionary *ani, BOOL includeClientInfo) {
    if (!hdrs || ![ani isKindOfClass:NSDictionary.class]) return;
    NSString *mdLu = ani[@"X-Apple-I-MD-LU"];
    if (![mdLu isKindOfClass:NSString.class] || mdLu.length == 0) mdLu = kFuxiMdLuFallback;
    fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-MD-LU", mdLu);
    if (includeClientInfo) {
        fuxi_set_ci_dict_value(hdrs, @"X-MMe-Client-Info", fuxi_ani_gsa_client_info(ani));
    }
    id srlNo = ani[@"X-Apple-I-SRL-NO"];
    if ([srlNo isKindOfClass:NSString.class] && [(NSString *)srlNo length] > 0) {
        fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-SRL-NO", srlNo);
    }
    NSString *devId = fuxi_ani_gsa_device_id(ani);
    if (devId.length > 0) {
        fuxi_set_ci_dict_value(hdrs, @"X-Mme-Device-Id", devId);
        fuxi_set_ci_dict_value(hdrs, @"Device-UDID", devId);
        fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-Provisioning-Device-Id", devId);
        fuxi_set_ci_dict_value(hdrs, @"X-Apple-Device-Id", devId);
        if (fuxi_get_ci_dict_value(hdrs, @"X-Client-UDID") != nil) {
            fuxi_set_ci_dict_value(hdrs, @"X-Client-UDID", devId);
        }
    }
}

static NSMutableDictionary *fuxi_mreq_mutable_headers(NSMutableURLRequest *mreq) {
    NSMutableDictionary *hdrs = mreq.allHTTPHeaderFields
        ? [mreq.allHTTPHeaderFields mutableCopy] : [NSMutableDictionary dictionary];
    fuxi_strip_baa_keys(hdrs);
    return hdrs;
}

/* NSMutableURLRequest (AuthKit) -ak_add* hooks: merge Redwood anisette identity. */
static void fuxi_ak_add_anisette_headers(id self, SEL _cmd) {
    if (gOrigAkAddAnisette) ((void (*)(id, SEL))gOrigAkAddAnisette)(self, _cmd);
    if (!(gRoles & kRoleAnisette) || ![self isKindOfClass:NSMutableURLRequest.class]) return;
    NSMutableURLRequest *mreq = (NSMutableURLRequest *)self;
    if (!fuxi_mreq_wants_redwood_headers(mreq)) return;
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return;
    NSMutableDictionary *hdrs = fuxi_mreq_mutable_headers(mreq);
    fuxi_merge_anisette_public_headers(hdrs, ani);
    fuxi_ak_apply_identity_headers(hdrs, ani, YES);
    NSString *urlStr = mreq.URL.absoluteString ?: @"";
    if ([urlStr containsString:@"/setup/"]) {
        id md = ani[@"X-Apple-I-MD"];
        id mdm = ani[@"X-Apple-I-MD-M"];
        if ([md isKindOfClass:NSString.class] && [(NSString *)md length] > 0 &&
            [mdm isKindOfClass:NSString.class] && [(NSString *)mdm length] > 0) {
            fuxi_set_ci_dict_value(hdrs, @"X-Apple-MD", md);
            fuxi_set_ci_dict_value(hdrs, @"X-Apple-MD-M", mdm);
        }
    }
    mreq.allHTTPHeaderFields = hdrs;
}

static void fuxi_ak_add_attestation_data_headers(id self, SEL _cmd) {
    if (gOrigAkAddAttest) ((void (*)(id, SEL))gOrigAkAddAttest)(self, _cmd);
    if (!(gRoles & kRoleAnisette) || ![self isKindOfClass:NSMutableURLRequest.class]) return;
    NSMutableURLRequest *mreq = (NSMutableURLRequest *)self;
    if (!fuxi_mreq_wants_redwood_headers(mreq)) return;
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return;
    NSMutableDictionary *hdrs = fuxi_mreq_mutable_headers(mreq);
    static NSString *const kAttKeys[] = {
        @"X-Apple-I-MD", @"X-Apple-I-MD-M", @"X-Apple-I-MD-RINFO", @"X-Apple-I-MD-LU"
    };
    for (size_t i = 0; i < sizeof(kAttKeys) / sizeof(kAttKeys[0]); ++i) {
        id v = ani[kAttKeys[i]];
        if ([v isKindOfClass:NSString.class] && [(NSString *)v length] > 0) {
            fuxi_set_ci_dict_value(hdrs, kAttKeys[i], v);
        }
    }
    fuxi_ak_apply_identity_headers(hdrs, ani, YES);
    mreq.allHTTPHeaderFields = hdrs;
}

static void fuxi_ak_add_client_info_header(id self, SEL _cmd) {
    if (gOrigAkAddClientInfo) ((void (*)(id, SEL))gOrigAkAddClientInfo)(self, _cmd);
    if (!(gRoles & kRoleAnisette) || ![self isKindOfClass:NSMutableURLRequest.class]) return;
    NSMutableURLRequest *mreq = (NSMutableURLRequest *)self;
    if (!fuxi_mreq_wants_redwood_headers(mreq)) return;
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return;
    NSString *ci = fuxi_ani_gsa_client_info(ani);
    if (ci.length == 0) return;
    NSMutableDictionary *hdrs = fuxi_mreq_mutable_headers(mreq);
    fuxi_set_ci_dict_value(hdrs, @"X-MMe-Client-Info", ci);
    if (fuxi_url_is_icloud_for_proc(mreq.URL) && fuxi_get_ci_dict_value(hdrs, @"X-Apple-Client-Info") != nil) {
        fuxi_set_ci_dict_value(hdrs, @"X-Apple-Client-Info", ci);
    }
    mreq.allHTTPHeaderFields = hdrs;
}

static void fuxi_ak_add_device_udid_header(id self, SEL _cmd) {
    if (gOrigAkAddDevUDID) ((void (*)(id, SEL))gOrigAkAddDevUDID)(self, _cmd);
    if (!(gRoles & kRoleAnisette) || ![self isKindOfClass:NSMutableURLRequest.class]) return;
    NSMutableURLRequest *mreq = (NSMutableURLRequest *)self;
    if (!fuxi_mreq_wants_redwood_headers(mreq)) return;
    if (fuxi_proc_wants_icloud_align() && fuxi_url_is_icloud_for_proc(mreq.URL)) {
        fuxi_align_icloud_mreq(mreq);
        return;
    }
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return;
    NSMutableDictionary *hdrs = fuxi_mreq_mutable_headers(mreq);
    fuxi_ak_apply_identity_headers(hdrs, ani, YES);
    mreq.allHTTPHeaderFields = hdrs;
}

static void fuxi_ak_add_provisioning_udid_header(id self, SEL _cmd) {
    if (gOrigAkAddProvUDID) ((void (*)(id, SEL))gOrigAkAddProvUDID)(self, _cmd);
    if (!(gRoles & kRoleAnisette) || ![self isKindOfClass:NSMutableURLRequest.class]) return;
    NSMutableURLRequest *mreq = (NSMutableURLRequest *)self;
    if (!fuxi_mreq_wants_redwood_headers(mreq)) return;
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return;
    NSMutableDictionary *hdrs = fuxi_mreq_mutable_headers(mreq);
    fuxi_ak_apply_identity_headers(hdrs, ani, YES);
    mreq.allHTTPHeaderFields = hdrs;
}

static void fuxi_aa_add_devid_hdr(id self, SEL _cmd) {
    if (gOrigAaAddDevId) ((void (*)(id, SEL))gOrigAaAddDevId)(self, _cmd);
    if ([self isKindOfClass:NSMutableURLRequest.class]) {
        fuxi_align_icloud_mreq((NSMutableURLRequest *)self);
    }
}

static BOOL fuxi_absinthe_error_placeholder(id value) {
    if (!value || value == NSNull.null) return YES;
    if ([value isKindOfClass:NSString.class]) {
        NSString *s = [(NSString *)value stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
        if (s.length == 0 || [s caseInsensitiveCompare:@"null"] == NSOrderedSame ||
            [s caseInsensitiveCompare:@"(null)"] == NSOrderedSame) return YES;
        long long number = 0;
        NSScanner *scanner = [NSScanner scannerWithString:s];
        if ([scanner scanLongLong:&number] && scanner.isAtEnd) return number <= 0;
    }
    return NO;
}

static void fuxi_aa_ctx_absinthe_finish(NSDictionary *hdrsIn, NSError *err,
                                        void (^cb)(NSDictionary *, NSError *)) {
    if (hdrsIn && hdrsIn.count > 0) {
        NSMutableDictionary *clean = [hdrsIn mutableCopy];
        BOOL stripped = NO;
        BOOL validSignature = NO;
        for (id k in [clean.allKeys copy]) {
            if (![k isKindOfClass:NSString.class] ||
                ![[(NSString *)k lowercaseString] isEqualToString:@"x-mme-nas-e"]) continue;
            if (fuxi_absinthe_error_placeholder(clean[k])) {
                [clean removeObjectForKey:k];
                stripped = YES;
            } else {
                validSignature = YES;
            }
        }
        if (stripped) os_log_error(gLog, "FuxiAppleID: stripped invalid X-MMe-Nas-E placeholder in AAURLSessionContext");
        if (validSignature) os_log_error(gLog, "FuxiAppleID: preserved valid X-MMe-Nas-E in AAURLSessionContext");
        NSArray *ks = [clean.allKeys sortedArrayUsingSelector:@selector(compare:)];
        os_log_error(gLog, "FuxiAppleID: AAURLSessionContext Absinthe hdrs keys=%{public}@ err=%{public}@",
                     [ks componentsJoinedByString:@","], err.description ?: @"(nil)");
        cb(clean.count > 0 ? [clean copy] : nil, stripped ? nil : err);
        return;
    }
    os_log_error(gLog, "FuxiAppleID: AAURLSessionContext Absinthe hdrs empty err=%{public}@",
                 err.description ?: @"(nil)");
    cb(hdrsIn, err);
}

static void fuxi_aa_ctx_absinthe_hdrs(id self, SEL _cmd, id data, id flowID,
                                      void (^completion)(NSDictionary *, NSError *)) {
    auto orig = (void (*)(id, SEL, id, id, void (^)(NSDictionary *, NSError *)))gOrigAaCtxAbsintheHdrs;
    if (!orig) {
        if (completion) completion(nil, nil);
        return;
    }
    if (!completion) {
        orig(self, _cmd, data, flowID, completion);
        return;
    }
    if (!fuxi_absinthe_relay_reachable()) {
        os_log_error(gLog, "FuxiAppleID: AAURLSessionContext skip local Absinthe (relay unreachable; omit X-MMe-Nas-E)");
        void (^cb)(NSDictionary *, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            cb(nil, nil);
        });
        return;
    }
    void (^cb)(NSDictionary *, NSError *) = [completion copy];
    orig(self, _cmd, data, flowID, ^(NSDictionary *hdrsIn, NSError *err) {
        fuxi_aa_ctx_absinthe_finish(hdrsIn, err, cb);
    });
}

static void fuxi_aa_ctx_absinthe_hdrs_ios18(id self, SEL _cmd, id data,
                                            void (^completion)(NSDictionary *, NSError *)) {
    auto orig = (void (*)(id, SEL, id, void (^)(NSDictionary *, NSError *)))gOrigAaCtxAbsintheHdrs2;
    if (!orig) {
        if (completion) completion(nil, nil);
        return;
    }
    if (!completion) {
        orig(self, _cmd, data, completion);
        return;
    }
    if (!fuxi_absinthe_relay_reachable()) {
        os_log_error(gLog, "FuxiAppleID: AAURLSessionContext skip local Absinthe (relay unreachable; omit X-MMe-Nas-E)");
        void (^cb)(NSDictionary *, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            cb(nil, nil);
        });
        return;
    }
    void (^cb)(NSDictionary *, NSError *) = [completion copy];
    orig(self, _cmd, data, ^(NSDictionary *hdrsIn, NSError *err) {
        fuxi_aa_ctx_absinthe_finish(hdrsIn, err, cb);
    });
}

static void fuxi_aa_ctx_appleid_hdrs(id self, SEL _cmd, id session, id task, id response,
                                     void (^completionHandler)(BOOL, NSDictionary *)) {
    auto orig = (void (*)(id, SEL, id, id, id, void (^)(BOOL, NSDictionary *)))gOrigAaCtxAppleIdHdrs;
    if (!orig) {
        if (completionHandler) completionHandler(NO, nil);
        return;
    }
    NSURL *u = nil;
    if ([task respondsToSelector:@selector(currentRequest)]) {
        NSURLRequest *r = ((id (*)(id, SEL))objc_msgSend)(task, @selector(currentRequest));
        if ([r isKindOfClass:NSURLRequest.class]) u = r.URL;
    }
    if (!u && [task respondsToSelector:@selector(originalRequest)]) {
        NSURLRequest *r = ((id (*)(id, SEL))objc_msgSend)(task, @selector(originalRequest));
        if ([r isKindOfClass:NSURLRequest.class]) u = r.URL;
    }
    if (!fuxi_proc_wants_icloud_align() || !u || !fuxi_url_is_icloud_for_proc(u) || !completionHandler) {
        orig(self, _cmd, session, task, response, completionHandler);
        return;
    }
    void (^cb)(BOOL, NSDictionary *) = [completionHandler copy];
    orig(self, _cmd, session, task, response, ^(BOOL shouldRetry, NSDictionary *hdrsIn) {
        if (shouldRetry && (gRoles & kRoleAnisette)) {
            NSDictionary *ani = fuxi_fetch_anisette();
            if (ani) {
                NSMutableDictionary *m = hdrsIn ? [hdrsIn mutableCopy] : [NSMutableDictionary dictionary];
                fuxi_patch_gsa_header_dict(m, ani, NO, YES);
                cb(shouldRetry, [m copy]);
                return;
            }
        }
        cb(shouldRetry, hdrsIn);
    });
}

static BOOL fuxi_url_is_setup_login_delegates(NSString *urlStr) {
    if (!urlStr.length) return NO;
    return [urlStr containsString:@"/setup/iosbuddy/loginDelegates"] ||
           [urlStr containsString:@"/setup/prefpane/loginDelegates"] ||
           [urlStr containsString:@"/setup/signin/v2/login"] ||
           [urlStr containsString:@"/setup/login_or_create_account"];
}

static NSURLRequest *fuxi_apply_wire_headers(NSURLRequest *req) {
    if (!req || !req.URL) return req;
    NSString *host = req.URL.host ?: @"";
    NSString *urlStr = req.URL.absoluteString ?: @"";
    BOOL isGsa = fuxi_host_is_gsa(host, urlStr);
    BOOL isSetup = (fuxi_proc_wants_icloud_align() && fuxi_url_is_icloud_for_proc(req.URL)) ||
                   [urlStr containsString:@"/setup/signin/v2/login"] ||
                   [urlStr containsString:@"/setup/prefpane/"] ||
                   [urlStr containsString:@"/setup/iosbuddy/"] ||
                   [urlStr containsString:@"/setup/login_or_create_account"] ||
                   [urlStr containsString:@"/setup/authenticate"] ||
                   [urlStr containsString:@"absinthe"];
    if (!isGsa && !isSetup) return req;
    if ([urlStr containsString:@"/GsService2/lookup"] ||
        [urlStr containsString:@"midStartProvisioning"] ||
        [urlStr containsString:@"midFinishProvisioning"]) {
        return req;
    }

    NSMutableURLRequest *mreq = [req isKindOfClass:NSMutableURLRequest.class]
        ? (NSMutableURLRequest *)req : [req mutableCopy];
    int cpdPatched = 0;
    NSString *cpdKeysStr = @"";
    NSDictionary *ani = (gRoles & kRoleAnisette) ? fuxi_fetch_anisette() : nil;
    if (ani) {
        NSString *md = ani[@"X-Apple-I-MD"];
        NSString *mdm = ani[@"X-Apple-I-MD-M"];
        NSString *rinfo = ani[@"X-Apple-I-MD-RINFO"];
        NSString *devId = fuxi_ani_gsa_device_id(ani);
        NSString *mdLu = ani[@"X-Apple-I-MD-LU"] ?: kFuxiMdLuFallback;
        NSString *clientInfo = fuxi_ani_gsa_client_info(ani);
        NSString *srlNo = [ani[@"X-Apple-I-SRL-NO"] isKindOfClass:NSString.class]
            ? (NSString *)ani[@"X-Apple-I-SRL-NO"] : nil;

        NSMutableDictionary *hdrs = mreq.allHTTPHeaderFields
            ? [mreq.allHTTPHeaderFields mutableCopy] : [NSMutableDictionary dictionary];
        fuxi_patch_gsa_header_dict(hdrs, ani, isGsa, isSetup);
        if (isGsa) {
            fuxi_set_ci_dict_value(hdrs, @"X-Apple-I-Client-Time", fuxi_iso_utc_now());
        }
        mreq.allHTTPHeaderFields = hdrs;

        if (isGsa && mreq.HTTPBody.length > 0 && mreq.HTTPBody.length < 65536) {
            NSPropertyListFormat fmt = NSPropertyListXMLFormat_v1_0;
            id plist = [NSPropertyListSerialization propertyListWithData:mreq.HTTPBody
                                                                 options:NSPropertyListMutableContainersAndLeaves
                                                                  format:&fmt
                                                                   error:nil];
            if ([plist isKindOfClass:NSMutableDictionary.class]) {
                NSMutableDictionary *root = (NSMutableDictionary *)plist;
                id reqDict = root[@"Request"];
                if ([reqDict isKindOfClass:NSMutableDictionary.class]) {
                    id cpdObj = reqDict[@"cpd"];
                    if ([cpdObj isKindOfClass:NSMutableDictionary.class]) {
                        NSMutableDictionary *cpd = (NSMutableDictionary *)cpdObj;
                        fuxi_strip_baa_keys(cpd);
                        if (md) fuxi_set_ci_dict_value(cpd, @"X-Apple-I-MD", md);
                        if (mdm) fuxi_set_ci_dict_value(cpd, @"X-Apple-I-MD-M", mdm);
                        if (rinfo) {
                            id prevRinfo = fuxi_get_ci_dict_value(cpd, @"X-Apple-I-MD-RINFO");
                            id rinfoVal = [prevRinfo isKindOfClass:NSNumber.class]
                                ? @((unsigned long long)strtoull(rinfo.UTF8String, NULL, 10))
                                : (id)rinfo;
                            fuxi_set_ci_dict_value(cpd, @"X-Apple-I-MD-RINFO", rinfoVal);
                        }
                        if (devId) {
                            fuxi_set_ci_dict_value(cpd, @"X-Mme-Device-Id", devId);
                            if (fuxi_get_ci_dict_value(cpd, @"X-Apple-I-Provisioning-Device-Id") != nil) {
                                fuxi_set_ci_dict_value(cpd, @"X-Apple-I-Provisioning-Device-Id", devId);
                            }
                        }
                        fuxi_set_ci_dict_value(cpd, @"X-Apple-I-MD-LU", mdLu);
                        if (srlNo.length > 0) fuxi_set_ci_dict_value(cpd, @"X-Apple-I-SRL-NO", srlNo);
                        fuxi_set_ci_dict_value(cpd, @"X-Apple-I-Client-Time", fuxi_iso_utc_now());
                        if (fuxi_get_ci_dict_value(cpd, @"X-MMe-Client-Info") != nil) {
                            fuxi_set_ci_dict_value(cpd, @"X-MMe-Client-Info", clientInfo);
                        }
                        NSArray *cks = [cpd.allKeys sortedArrayUsingSelector:@selector(compare:)];
                        cpdKeysStr = [cks componentsJoinedByString:@","];
                        cpdPatched = 1;
                    }
                }
                if (cpdPatched) {
                    NSData *newBody = [NSPropertyListSerialization dataWithPropertyList:root
                                                                                 format:fmt
                                                                                options:0
                                                                                  error:nil];
                    if (newBody.length > 0) {
                        mreq.HTTPBody = newBody;
                        for (NSString *k in (mreq.allHTTPHeaderFields ?: @{}).allKeys) {
                            if ([k.lowercaseString isEqualToString:@"content-length"]) {
                                [mreq setValue:[NSString stringWithFormat:@"%lu", (unsigned long)newBody.length]
                                    forHTTPHeaderField:k];
                                break;
                            }
                        }
                    }
                }
            }
        } else if (isSetup && fuxi_url_is_setup_login_delegates(urlStr) &&
                   mreq.HTTPBody.length > 0 && mreq.HTTPBody.length < 65536) {
            NSPropertyListFormat fmt = NSPropertyListXMLFormat_v1_0;
            id plist = [NSPropertyListSerialization propertyListWithData:mreq.HTTPBody
                                                                 options:NSPropertyListMutableContainersAndLeaves
                                                                  format:&fmt
                                                                   error:nil];
            if ([plist isKindOfClass:NSMutableDictionary.class]) {
                NSMutableDictionary *root = (NSMutableDictionary *)plist;
                BOOL bodyChanged = NO;
                if (devId.length > 0) {
                    id cid = fuxi_get_ci_dict_value(root, @"client-id");
                    if ([cid isKindOfClass:NSString.class] && ![(NSString *)cid isEqualToString:devId]) {
                        fuxi_set_ci_dict_value(root, @"client-id", devId);
                        bodyChanged = YES;
                    }
                    id udid = fuxi_get_ci_dict_value(root, @"udid");
                    if ([udid isKindOfClass:NSString.class] && ![(NSString *)udid isEqualToString:devId]) {
                        fuxi_set_ci_dict_value(root, @"udid", devId);
                        bodyChanged = YES;
                    }
                }
                NSArray *rks = [root.allKeys sortedArrayUsingSelector:@selector(compare:)];
                cpdKeysStr = [rks componentsJoinedByString:@","];
                if (bodyChanged) {
                    NSData *newBody = [NSPropertyListSerialization dataWithPropertyList:root
                                                                                 format:fmt
                                                                                options:0
                                                                                  error:nil];
                    if (newBody.length > 0) {
                        mreq.HTTPBody = newBody;
                        cpdPatched = 1;
                        for (NSString *k in (mreq.allHTTPHeaderFields ?: @{}).allKeys) {
                            if ([k.lowercaseString isEqualToString:@"content-length"]) {
                                [mreq setValue:[NSString stringWithFormat:@"%lu", (unsigned long)newBody.length]
                                    forHTTPHeaderField:k];
                                break;
                            }
                        }
                    }
                }
            }
            if ((gRoles & kRoleAbsinthe) &&
                fuxi_get_ci_dict_value(mreq.allHTTPHeaderFields ?: @{}, @"X-MMe-Nas-Qualify") == nil &&
                fuxi_absinthe_relay_reachable()) {
                NSData *nasSig = fuxi_relay_absinthe_sign(mreq.HTTPBody);
                if (nasSig.length > 0) {
                    NSString *nasB64 = [nasSig base64EncodedStringWithOptions:0];
                    if (nasB64.length > 0) {
                        [mreq setValue:nasB64 forHTTPHeaderField:@"X-MMe-Nas-Qualify"];
                    }
                }
            }
        }
    }

    NSDictionary *hdrs = mreq.allHTTPHeaderFields ?: @{};
    NSString *sig = hdrs[@"X-Apple-ActionSignature"];
    NSString *nasQ = fuxi_get_ci_dict_value(hdrs, @"X-MMe-Nas-Qualify");
    os_log_error(gLog, "FuxiAppleID: WireReq(%s) method=%{public}@ bodyLen=%lu cpd=%d mdLen=%lu mdmLen=%lu rinfo=%{public}@ dev=%{public}@ sigLen=%lu nasLen=%lu ci=%{public}@ url=%{public}@ cpdKeys=%{public}@",
           isGsa ? "gsa" : "setup",
           mreq.HTTPMethod ?: @"GET",
           (unsigned long)mreq.HTTPBody.length,
           cpdPatched,
           (unsigned long)[hdrs[@"X-Apple-I-MD"] length],
           (unsigned long)[hdrs[@"X-Apple-I-MD-M"] length],
           hdrs[@"X-Apple-I-MD-RINFO"] ?: @"",
           hdrs[@"X-Mme-Device-Id"] ?: @"",
           (unsigned long)sig.length,
           (unsigned long)([nasQ isKindOfClass:NSString.class] ? nasQ.length : 0u),
           hdrs[@"X-MMe-Client-Info"] ?: @"",
           urlStr,
           cpdKeysStr);
    return mreq;
}

static NSURLSessionDataTask *fuxi_ns_data_task(id self, SEL _cmd, NSURLRequest *req) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionDataTask *(*)(id, SEL, NSURLRequest *))gOrigNsDataTask)(self, _cmd, patched);
}

static NSURLSessionDataTask *fuxi_ns_data_task_comp(id self, SEL _cmd, NSURLRequest *req,
                                                    void (^completion)(NSData *, NSURLResponse *, NSError *)) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionDataTask *(*)(id, SEL, NSURLRequest *, void (^)(NSData *, NSURLResponse *, NSError *)))gOrigNsDataTaskComp)(self, _cmd, patched, completion);
}

static NSURLSessionDataTask *fuxi_ns_local_data_task(id self, SEL _cmd, NSURLRequest *req) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionDataTask *(*)(id, SEL, NSURLRequest *))gOrigNsLocalDataTask)(self, _cmd, patched);
}

static NSURLSessionDataTask *fuxi_ns_local_data_task_comp(id self, SEL _cmd, NSURLRequest *req,
                                                          void (^completion)(NSData *, NSURLResponse *, NSError *)) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionDataTask *(*)(id, SEL, NSURLRequest *, void (^)(NSData *, NSURLResponse *, NSError *)))gOrigNsLocalDataTaskComp)(self, _cmd, patched, completion);
}

static NSURLSessionUploadTask *fuxi_ns_upload_data(id self, SEL _cmd, NSURLRequest *req, NSData *body) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *, NSData *))gOrigNsUploadData)(self, _cmd, patched, body);
}

static NSURLSessionUploadTask *fuxi_ns_upload_data_comp(id self, SEL _cmd, NSURLRequest *req, NSData *body,
                                                        void (^completion)(NSData *, NSURLResponse *, NSError *)) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *, NSData *, void (^)(NSData *, NSURLResponse *, NSError *)))gOrigNsUploadDataComp)(self, _cmd, patched, body, completion);
}

static NSURLSessionUploadTask *fuxi_ns_upload_stream(id self, SEL _cmd, NSURLRequest *req) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *))gOrigNsUploadStream)(self, _cmd, patched);
}

static NSURLSessionUploadTask *fuxi_ns_upload_file(id self, SEL _cmd, NSURLRequest *req, NSURL *fileURL) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *, NSURL *))gOrigNsUploadFile)(self, _cmd, patched, fileURL);
}

static NSURLSessionUploadTask *fuxi_ns_upload_file_comp(id self, SEL _cmd, NSURLRequest *req, NSURL *fileURL,
                                                        void (^completion)(NSData *, NSURLResponse *, NSError *)) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *, NSURL *, void (^)(NSData *, NSURLResponse *, NSError *)))gOrigNsUploadFileComp)(self, _cmd, patched, fileURL, completion);
}

static NSURLSessionUploadTask *fuxi_ns_local_upload_data(id self, SEL _cmd, NSURLRequest *req, NSData *body) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *, NSData *))gOrigNsLocalUploadData)(self, _cmd, patched, body);
}

static NSURLSessionUploadTask *fuxi_ns_local_upload_data_comp(id self, SEL _cmd, NSURLRequest *req, NSData *body,
                                                              void (^completion)(NSData *, NSURLResponse *, NSError *)) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *, NSData *, void (^)(NSData *, NSURLResponse *, NSError *)))gOrigNsLocalUploadDataComp)(self, _cmd, patched, body, completion);
}

static NSURLSessionUploadTask *fuxi_ns_local_upload_stream(id self, SEL _cmd, NSURLRequest *req) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *))gOrigNsLocalUploadStream)(self, _cmd, patched);
}

static NSURLSessionUploadTask *fuxi_ns_local_upload_file(id self, SEL _cmd, NSURLRequest *req, NSURL *fileURL) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *, NSURL *))gOrigNsLocalUploadFile)(self, _cmd, patched, fileURL);
}

static NSURLSessionUploadTask *fuxi_ns_local_upload_file_comp(id self, SEL _cmd, NSURLRequest *req, NSURL *fileURL,
                                                              void (^completion)(NSData *, NSURLResponse *, NSError *)) {
    NSURLRequest *patched = fuxi_apply_wire_headers(req);
    return ((NSURLSessionUploadTask *(*)(id, SEL, NSURLRequest *, NSURL *, void (^)(NSData *, NSURLResponse *, NSError *)))gOrigNsLocalUploadFileComp)(self, _cmd, patched, fileURL, completion);
}

static void fuxi_aa_dev_prov_add(id self, SEL _cmd, NSMutableURLRequest *req, BOOL sendEmpty) {
    (void)self;
    (void)_cmd;
    (void)sendEmpty;
    NSDictionary *ani = fuxi_fetch_anisette();
    if (ani && req) {
        if (ani[@"X-Apple-I-MD"]) [req setValue:ani[@"X-Apple-I-MD"] forHTTPHeaderField:@"X-Apple-I-MD"];
        if (ani[@"X-Apple-I-MD-M"]) [req setValue:ani[@"X-Apple-I-MD-M"] forHTTPHeaderField:@"X-Apple-I-MD-M"];
        if (ani[@"X-Apple-I-MD-RINFO"]) [req setValue:ani[@"X-Apple-I-MD-RINFO"] forHTTPHeaderField:@"X-Apple-I-MD-RINFO"];
        NSString *devId = fuxi_ani_gsa_device_id(ani);
        if (devId) [req setValue:devId forHTTPHeaderField:@"X-Mme-Device-Id"];
        [req setValue:(ani[@"X-Apple-I-MD-LU"] ?: kFuxiMdLuFallback)
            forHTTPHeaderField:@"X-Apple-I-MD-LU"];
        os_log(gLog, "FuxiAppleID: AADeviceProvisioningSession injected Redwood ADI");
        return;
    }
    ((void (*)(id, SEL, NSMutableURLRequest *, BOOL))gOrigAaDevProvAdd)(self, _cmd, req, sendEmpty);
}

/* 22G100 -[AADeviceProvisioningSession deviceProvisioningInfo] (no args, NSDictionary *). */
static NSDictionary *fuxi_aa_dev_prov_info(id self, SEL _cmd) {
    Class cls = object_getClass(self);
    Ivar dsidIvar = cls ? class_getInstanceVariable(cls, "_dsid") : NULL;
    if (dsidIvar && ivar_getOffset(dsidIvar) > 0) {
        const char *type = ivar_getTypeEncoding(dsidIvar);
        if (type && type[0] == '@' && object_getIvar(self, dsidIvar) == nil) {
            return nil;
        }
    }
    NSDictionary *ani = fuxi_fetch_anisette();
    id mdm = ani[@"X-Apple-I-MD-M"];
    id md = ani[@"X-Apple-I-MD"];
    if ([mdm isKindOfClass:NSString.class] && [(NSString *)mdm length] > 0 &&
        [md isKindOfClass:NSString.class] && [(NSString *)md length] > 0) {
        static uint32_t sLogCnt = 0;
        if (__atomic_fetch_add(&sLogCnt, 1u, __ATOMIC_RELAXED) == 0u) {
            os_log_error(gLog, "FuxiAppleID: AADeviceProvisioningSession.deviceProvisioningInfo relay OK (mid_len=%lu otp_len=%lu)",
                         (unsigned long)[(NSString *)mdm length], (unsigned long)[(NSString *)md length]);
        }
        return @{ @"mid_data": mdm, @"otp_data": md };
    }
    return gOrigAaDevProvInfo ? ((NSDictionary *(*)(id, SEL))gOrigAaDevProvInfo)(self, _cmd) : nil;
}

static id fuxi_make_ak_anisette_data_from(NSDictionary *ani) {
    if (!ani) return nil;
    Class cls = objc_getClass("AKAnisetteData");
    if (!cls) return nil;
    id obj = [[cls alloc] init];
    if (!obj) return nil;
    NSString *mid = ani[@"X-Apple-I-MD-M"];
    NSString *otp = ani[@"X-Apple-I-MD"];
    id rinfoObj = ani[@"X-Apple-I-MD-RINFO"];
    unsigned long long rinfo = 17106176ULL;
    if ([rinfoObj isKindOfClass:NSString.class]) {
        rinfo = strtoull([(NSString *)rinfoObj UTF8String], NULL, 10);
    } else if ([rinfoObj isKindOfClass:NSNumber.class]) {
        rinfo = [(NSNumber *)rinfoObj unsignedLongLongValue];
    }
    if (rinfo == 0ULL) rinfo = 17106176ULL;
    if (mid) ((void (*)(id, SEL, id))objc_msgSend)(obj, sel_registerName("setMachineID:"), mid);
    if (otp) ((void (*)(id, SEL, id))objc_msgSend)(obj, sel_registerName("setOneTimePassword:"), otp);
    ((void (*)(id, SEL, unsigned long long))objc_msgSend)(obj, sel_registerName("setRoutingInfo:"), rinfo);
    return obj;
}

static id fuxi_make_ak_anisette_data(NSDictionary **outDict) {
    NSDictionary *ani = fuxi_fetch_anisette();
    if (outDict) *outDict = ani;
    return fuxi_make_ak_anisette_data_from(ani);
}

static id fuxi_make_ak_baa_attestation_data(NSDictionary *ani) {
    if (!ani) ani = fuxi_fetch_anisette();
    if (!ani) return nil;
    Class cls = objc_getClass("AKBAAAttestationData");
    if (!cls) return nil;
    id baa = [[cls alloc] init];
    if (!baa) return nil;
    NSString *mid = ani[@"X-Apple-I-MD-M"];
    NSString *otp = ani[@"X-Apple-I-MD"];
    id rinfoObj = ani[@"X-Apple-I-MD-RINFO"];
    unsigned long long rinfo = 17106176ULL;
    if ([rinfoObj isKindOfClass:NSString.class]) {
        rinfo = strtoull([(NSString *)rinfoObj UTF8String], NULL, 10);
    } else if ([rinfoObj isKindOfClass:NSNumber.class]) {
        rinfo = [(NSNumber *)rinfoObj unsignedLongLongValue];
    }
    if (rinfo == 0ULL) rinfo = 17106176ULL;
    if (mid && [baa respondsToSelector:sel_registerName("setMachineID:")]) {
        ((void (*)(id, SEL, id))objc_msgSend)(baa, sel_registerName("setMachineID:"), mid);
    }
    if (otp && [baa respondsToSelector:sel_registerName("setOneTimePassword:")]) {
        ((void (*)(id, SEL, id))objc_msgSend)(baa, sel_registerName("setOneTimePassword:"), otp);
    }
    if ([baa respondsToSelector:sel_registerName("setRoutingInfo:")]) {
        ((void (*)(id, SEL, unsigned long long))objc_msgSend)(baa, sel_registerName("setRoutingInfo:"), rinfo);
    }
    if ([baa respondsToSelector:sel_registerName("setClientOrHostExcludesBAA:")]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(baa, sel_registerName("setClientOrHostExcludesBAA:"), YES);
    }
    return baa;
}

typedef id (*FuxiAttAllocFn)(id, SEL) __attribute__((ns_returns_retained));
typedef id (*FuxiAttInitDictFn)(__attribute__((ns_consumed)) id, SEL, id) __attribute__((ns_returns_retained));

static id fuxi_make_ak_attestation_data(NSDictionary *ani) {
    if (!ani) ani = fuxi_fetch_anisette();
    if (!ani) return nil;
    Class cls = objc_getClass("AKAttestationData");
    if (!cls) return nil;
    NSMutableDictionary *attDict = [NSMutableDictionary dictionaryWithCapacity:4];
    static NSString *const kAttKeys[] = {
        @"X-Apple-I-MD", @"X-Apple-I-MD-M", @"X-Apple-I-MD-RINFO", @"X-Apple-I-MD-LU"
    };
    for (size_t i = 0; i < sizeof(kAttKeys) / sizeof(kAttKeys[0]); ++i) {
        id v = ani[kAttKeys[i]];
        if ([v isKindOfClass:NSString.class] && [(NSString *)v length] > 0) {
            attDict[kAttKeys[i]] = v;
        }
    }
    if (attDict[@"X-Apple-I-MD"] == nil || attDict[@"X-Apple-I-MD-M"] == nil) return nil;
    SEL initSel = sel_registerName("initWithDictionary:");
    if (![(id)cls instancesRespondToSelector:initSel]) return nil;
    id allocObj = ((FuxiAttAllocFn)objc_msgSend)((id)cls, sel_registerName("alloc"));
    if (!allocObj) return nil;
    return ((FuxiAttInitDictFn)objc_msgSend)(allocObj, initSel, attDict);
}

static id fuxi_ak_native_rinfo(id self, SEL _cmd, NSError **err) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        if (err) *err = nil;
        os_log_error(gLog, "FuxiAppleID: AKNativeAnisetteService(rinfo) -> Redwood OK");
        return d;
    }
    return ((id (*)(id, SEL, NSError **))gOrigAkNativeRinfo)(self, _cmd, err);
}

static id fuxi_ak_native_dsid(id self, SEL _cmd, uint64_t dsid, NSError **err) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        if (err) *err = nil;
        os_log_error(gLog, "FuxiAppleID: AKNativeAnisetteService(dsid=%llu) -> Redwood OK", (unsigned long long)dsid);
        return d;
    }
    return ((id (*)(id, SEL, uint64_t, NSError **))gOrigAkNativeDsid)(self, _cmd, dsid, err);
}

static void fuxi_ak_native_should_baa(id self, SEL _cmd, void (^completion)(BOOL)) {
    (void)self;
    (void)_cmd;
    os_log_error(gLog, "FuxiAppleID: AKNativeAnisetteService(_shouldAddBAAV1Headers) -> NO");
    if (completion) completion(NO);
}

static BOOL fuxi_ak_native_vm_baa_exempt(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return YES;
}

static BOOL fuxi_ak_device_strong_id(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return NO;
}

static void fuxi_ak_should_exclude_baa(id self, SEL _cmd, id procName, id hostName, void (^completion)(BOOL, NSError *)) {
    (void)self; (void)_cmd; (void)procName; (void)hostName;
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ cb(YES, nil); });
    }
}

static void fuxi_ak_nat_fetch(id self, SEL _cmd, BOOL prov, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            id d = fuxi_make_ak_anisette_data(NULL);
            if (d) { cb(d, nil); return; }
            if (gOrigAkNatFetch) ((void (*)(id, SEL, BOOL, void (^)(id, NSError *)))gOrigAkNatFetch)(self, _cmd, prov, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkNatFetch) ((void (*)(id, SEL, BOOL, void (^)(id, NSError *)))gOrigAkNatFetch)(self, _cmd, prov, completion);
}

static void fuxi_ak_nat_prov(id self, SEL _cmd, void (^completion)(BOOL, NSError *)) {
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_fetch_anisette() != nil) { cb(YES, nil); return; }
            if (gOrigAkNatProv) ((void (*)(id, SEL, void (^)(BOOL, NSError *)))gOrigAkNatProv)(self, _cmd, cb);
            else cb(NO, nil);
        });
        return;
    }
    if (gOrigAkNatProv) ((void (*)(id, SEL, void (^)(BOOL, NSError *)))gOrigAkNatProv)(self, _cmd, completion);
}

static void fuxi_ak_nat_sync(id self, SEL _cmd, id simData, void (^completion)(BOOL, NSError *)) {
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_fetch_anisette() != nil) {
                os_log_error(gLog, "FuxiAppleID: AKNativeAnisetteService(sync) -> OK (preserve MID)");
                cb(YES, nil);
                return;
            }
            if (gOrigAkNatSync) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigAkNatSync)(self, _cmd, simData, cb);
            else cb(NO, nil);
        });
        return;
    }
    if (gOrigAkNatSync) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigAkNatSync)(self, _cmd, simData, completion);
}

static void fuxi_ak_nat_erase(id self, SEL _cmd, void (^completion)(BOOL, NSError *)) {
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_trigger_anisette_reprovision("nat_erase")) { cb(YES, nil); return; }
            if (gOrigAkNatErase) ((void (*)(id, SEL, void (^)(BOOL, NSError *)))gOrigAkNatErase)(self, _cmd, cb);
            else cb(NO, nil);
        });
        return;
    }
    if (gOrigAkNatErase) ((void (*)(id, SEL, void (^)(BOOL, NSError *)))gOrigAkNatErase)(self, _cmd, completion);
}

static void fuxi_ak_nat_legacy(id self, SEL _cmd, id dsid, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            id d = fuxi_make_ak_anisette_data(NULL);
            if (d) { cb(d, nil); return; }
            if (gOrigAkNatLegacy) ((void (*)(id, SEL, id, void (^)(id, NSError *)))gOrigAkNatLegacy)(self, _cmd, dsid, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkNatLegacy) ((void (*)(id, SEL, id, void (^)(id, NSError *)))gOrigAkNatLegacy)(self, _cmd, dsid, completion);
}

static void fuxi_ak_nat_att_req(id self, SEL _cmd, id reqData, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            id baa = fuxi_make_ak_baa_attestation_data(nil);
            if (baa) { cb(baa, nil); return; }
            if (gOrigAkNatAttReq) ((void (*)(id, SEL, id, void (^)(id, NSError *)))gOrigAkNatAttReq)(self, _cmd, reqData, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkNatAttReq) ((void (*)(id, SEL, id, void (^)(id, NSError *)))gOrigAkNatAttReq)(self, _cmd, reqData, completion);
}

/* ---- 22G100 AKAnisetteProvisioningService XPC daemon protocol hooks (akd) ---- */
static void fuxi_ak_svc_fetch(id self, SEL _cmd, id ctx, BOOL prov, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSDictionary *ani = fuxi_fetch_anisette();
            id d = ani ? fuxi_make_ak_anisette_data_from(ani) : nil;
            if (d) { cb(d, nil); return; }
            if (gOrigAkSvcFetch) ((void (*)(id, SEL, id, BOOL, void (^)(id, NSError *)))gOrigAkSvcFetch)(self, _cmd, ctx, prov, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkSvcFetch) ((void (*)(id, SEL, id, BOOL, void (^)(id, NSError *)))gOrigAkSvcFetch)(self, _cmd, ctx, prov, completion);
}

static void fuxi_ak_svc_prov(id self, SEL _cmd, id ctx, void (^completion)(BOOL, NSError *)) {
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_fetch_anisette() != nil) { cb(YES, nil); return; }
            if (gOrigAkSvcProv) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigAkSvcProv)(self, _cmd, ctx, cb);
            else cb(NO, nil);
        });
        return;
    }
    if (gOrigAkSvcProv) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigAkSvcProv)(self, _cmd, ctx, completion);
}

static void fuxi_ak_svc_sync(id self, SEL _cmd, id ctx, id simData, void (^completion)(BOOL, NSError *)) {
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_fetch_anisette() != nil) { cb(YES, nil); return; }
            if (gOrigAkSvcSync) ((void (*)(id, SEL, id, id, void (^)(BOOL, NSError *)))gOrigAkSvcSync)(self, _cmd, ctx, simData, cb);
            else cb(NO, nil);
        });
        return;
    }
    if (gOrigAkSvcSync) ((void (*)(id, SEL, id, id, void (^)(BOOL, NSError *)))gOrigAkSvcSync)(self, _cmd, ctx, simData, completion);
}

static void fuxi_ak_svc_fetch_dev(id self, SEL _cmd, BOOL prov, id device, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSDictionary *ani = fuxi_fetch_anisette();
            id d = ani ? fuxi_make_ak_anisette_data_from(ani) : nil;
            if (d) { cb(d, nil); return; }
            if (gOrigAkSvcFetchDev) ((void (*)(id, SEL, BOOL, id, void (^)(id, NSError *)))gOrigAkSvcFetchDev)(self, _cmd, prov, device, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkSvcFetchDev) ((void (*)(id, SEL, BOOL, id, void (^)(id, NSError *)))gOrigAkSvcFetchDev)(self, _cmd, prov, device, completion);
}

static void fuxi_ak_svc_prov_dev(id self, SEL _cmd, id device, void (^completion)(BOOL, NSError *)) {
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_fetch_anisette() != nil) { cb(YES, nil); return; }
            if (gOrigAkSvcProvDev) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigAkSvcProvDev)(self, _cmd, device, cb);
            else cb(NO, nil);
        });
        return;
    }
    if (gOrigAkSvcProvDev) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigAkSvcProvDev)(self, _cmd, device, completion);
}

static void fuxi_ak_svc_sync_dev(id self, SEL _cmd, id simData, id device, void (^completion)(BOOL, NSError *)) {
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_fetch_anisette() != nil) { cb(YES, nil); return; }
            if (gOrigAkSvcSyncDev) ((void (*)(id, SEL, id, id, void (^)(BOOL, NSError *)))gOrigAkSvcSyncDev)(self, _cmd, simData, device, cb);
            else cb(NO, nil);
        });
        return;
    }
    if (gOrigAkSvcSyncDev) ((void (*)(id, SEL, id, id, void (^)(BOOL, NSError *)))gOrigAkSvcSyncDev)(self, _cmd, simData, device, completion);
}

static void fuxi_ak_svc_erase_dev(id self, SEL _cmd, id device, void (^completion)(BOOL, NSError *)) {
    if (completion) {
        void (^cb)(BOOL, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_trigger_anisette_reprovision("svc_erase_dev")) { cb(YES, nil); return; }
            if (gOrigAkSvcEraseDev) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigAkSvcEraseDev)(self, _cmd, device, cb);
            else cb(NO, nil);
        });
        return;
    }
    if (gOrigAkSvcEraseDev) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigAkSvcEraseDev)(self, _cmd, device, completion);
}

static void fuxi_ak_svc_reset_id(id self, SEL _cmd, void (^completion)(NSError *)) {
    if (completion) {
        void (^cb)(NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_trigger_anisette_reprovision("svc_reset_id")) { cb(nil); return; }
            if (gOrigAkSvcResetId) ((void (*)(id, SEL, void (^)(NSError *)))gOrigAkSvcResetId)(self, _cmd, cb);
            else cb(nil);
        });
        return;
    }
    if (gOrigAkSvcResetId) ((void (*)(id, SEL, void (^)(NSError *)))gOrigAkSvcResetId)(self, _cmd, completion);
}

static void fuxi_ak_svc_set_time_adj(id self, SEL _cmd, id serverTime, void (^completion)(uint64_t, NSError *)) {
    if (completion) {
        void (^cb)(uint64_t, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_fetch_anisette() != nil) { cb(1ULL, nil); return; }
            if (gOrigAkSvcSetTimeAdj) ((void (*)(id, SEL, id, void (^)(uint64_t, NSError *)))gOrigAkSvcSetTimeAdj)(self, _cmd, serverTime, cb);
            else cb(1ULL, nil);
        });
        return;
    }
    if (gOrigAkSvcSetTimeAdj) ((void (*)(id, SEL, id, void (^)(uint64_t, NSError *)))gOrigAkSvcSetTimeAdj)(self, _cmd, serverTime, completion);
}

static void fuxi_ak_svc_legacy_dev(id self, SEL _cmd, id dsid, id device, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSDictionary *ani = fuxi_fetch_anisette();
            id d = ani ? fuxi_make_ak_anisette_data_from(ani) : nil;
            if (d) { cb(d, nil); return; }
            if (gOrigAkSvcLegacyDev) ((void (*)(id, SEL, id, id, void (^)(id, NSError *)))gOrigAkSvcLegacyDev)(self, _cmd, dsid, device, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkSvcLegacyDev) ((void (*)(id, SEL, id, id, void (^)(id, NSError *)))gOrigAkSvcLegacyDev)(self, _cmd, dsid, device, completion);
}

static void fuxi_ak_svc_legacy_ctx(id self, SEL _cmd, id ctx, id dsid, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSDictionary *ani = fuxi_fetch_anisette();
            id d = ani ? fuxi_make_ak_anisette_data_from(ani) : nil;
            if (d) { cb(d, nil); return; }
            if (gOrigAkSvcLegacyCtx) ((void (*)(id, SEL, id, id, void (^)(id, NSError *)))gOrigAkSvcLegacyCtx)(self, _cmd, ctx, dsid, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkSvcLegacyCtx) ((void (*)(id, SEL, id, id, void (^)(id, NSError *)))gOrigAkSvcLegacyCtx)(self, _cmd, ctx, dsid, completion);
}

static void fuxi_ak_svc_att_req(id self, SEL _cmd, id reqData, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSDictionary *ani = fuxi_fetch_anisette();
            id baa = fuxi_make_ak_baa_attestation_data(ani);
            if (baa) { cb(baa, nil); return; }
            if (gOrigAkSvcAttReq) ((void (*)(id, SEL, id, void (^)(id, NSError *)))gOrigAkSvcAttReq)(self, _cmd, reqData, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkSvcAttReq) ((void (*)(id, SEL, id, void (^)(id, NSError *)))gOrigAkSvcAttReq)(self, _cmd, reqData, completion);
}

static void fuxi_ak_svc_att_dev(id self, SEL _cmd, id device, id req, void (^completion)(id, NSError *)) {
    if (completion) {
        void (^cb)(id, NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSDictionary *ani = fuxi_fetch_anisette();
            id att = fuxi_make_ak_attestation_data(ani);
            if (!att) att = fuxi_make_ak_baa_attestation_data(ani);
            if (att) { cb(att, nil); return; }
            if (gOrigAkSvcAttDev) ((void (*)(id, SEL, id, id, void (^)(id, NSError *)))gOrigAkSvcAttDev)(self, _cmd, device, req, cb);
            else cb(nil, nil);
        });
        return;
    }
    if (gOrigAkSvcAttDev) ((void (*)(id, SEL, id, id, void (^)(id, NSError *)))gOrigAkSvcAttDev)(self, _cmd, device, req, completion);
}

static void fuxi_ak_svc_refresh_baa(id self, SEL _cmd, void (^completion)(NSError *)) {
    if (completion) {
        void (^cb)(NSError *) = [completion copy];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            if (fuxi_fetch_anisette() != nil) { cb(nil); return; }
            if (gOrigAkSvcRefreshBaa) ((void (*)(id, SEL, void (^)(NSError *)))gOrigAkSvcRefreshBaa)(self, _cmd, cb);
            else cb(nil);
        });
        return;
    }
    if (gOrigAkSvcRefreshBaa) ((void (*)(id, SEL, void (^)(NSError *)))gOrigAkSvcRefreshBaa)(self, _cmd, completion);
}

static __thread int tFuxiBaaFillDepth = 0;

static void fuxi_ak_baa_fill_from_anisette(id self) {
    if (!self || tFuxiBaaFillDepth > 0) return;
    SEL midSel = sel_registerName("machineID");
    SEL otpSel = sel_registerName("oneTimePassword");
    id mid = [self respondsToSelector:midSel] ? ((id (*)(id, SEL))objc_msgSend)(self, midSel) : nil;
    id otp = [self respondsToSelector:otpSel] ? ((id (*)(id, SEL))objc_msgSend)(self, otpSel) : nil;
    BOOL hasMid = [mid isKindOfClass:NSString.class] && [(NSString *)mid length] > 0;
    BOOL hasOtp = [otp isKindOfClass:NSString.class] && [(NSString *)otp length] > 0;
    if (hasMid && hasOtp) return;
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return;
    id mdm = ani[@"X-Apple-I-MD-M"];
    id md = ani[@"X-Apple-I-MD"];
    if (![mdm isKindOfClass:NSString.class] || [(NSString *)mdm length] == 0 ||
        ![md isKindOfClass:NSString.class] || [(NSString *)md length] == 0) return;
    tFuxiBaaFillDepth++;
    BOOL applied = NO;
    if ([self respondsToSelector:sel_registerName("setMachineID:")]) {
        ((void (*)(id, SEL, id))objc_msgSend)(self, sel_registerName("setMachineID:"), mdm);
        applied = YES;
    }
    if ([self respondsToSelector:sel_registerName("setOneTimePassword:")]) {
        ((void (*)(id, SEL, id))objc_msgSend)(self, sel_registerName("setOneTimePassword:"), md);
        applied = YES;
    }
    if ([self respondsToSelector:sel_registerName("setRoutingInfo:")]) {
        id rinfoObj = ani[@"X-Apple-I-MD-RINFO"];
        unsigned long long rinfo = 17106176ULL;
        if ([rinfoObj isKindOfClass:NSString.class]) {
            rinfo = strtoull([(NSString *)rinfoObj UTF8String], NULL, 10);
        } else if ([rinfoObj isKindOfClass:NSNumber.class]) {
            rinfo = [(NSNumber *)rinfoObj unsignedLongLongValue];
        }
        if (rinfo == 0ULL) rinfo = 17106176ULL;
        ((void (*)(id, SEL, unsigned long long))objc_msgSend)(self, sel_registerName("setRoutingInfo:"), rinfo);
        applied = YES;
    }
    if ([self respondsToSelector:sel_registerName("setClientOrHostExcludesBAA:")]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(self, sel_registerName("setClientOrHostExcludesBAA:"), YES);
        applied = YES;
    }
    if (applied) {
        os_log_error(gLog, "FuxiAppleID: %{public}@ filled from Anisette snapshot (mid=%lu otp=%lu)",
                     NSStringFromClass(object_getClass(self)),
                     (unsigned long)[(NSString *)mdm length], (unsigned long)[(NSString *)md length]);
    }
    tFuxiBaaFillDepth--;
}

static void fuxi_ak_baa_update_common(IMP origImp, id self, SEL _cmd, id anisetteData) {
    id useData = anisetteData;
    if (!useData) useData = fuxi_make_ak_anisette_data(NULL);
    if (origImp) ((void (*)(id, SEL, id))origImp)(self, _cmd, useData);
    if ([self respondsToSelector:sel_registerName("setClientOrHostExcludesBAA:")]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(self, sel_registerName("setClientOrHostExcludesBAA:"), YES);
    }
    fuxi_ak_baa_fill_from_anisette(self);
}

static void fuxi_ak_baa_update(id self, SEL _cmd, id anisetteData) {
    fuxi_ak_baa_update_common(gOrigAkBaaUpdate, self, _cmd, anisetteData);
}

static void fuxi_ak_att_update(id self, SEL _cmd, id anisetteData) {
    fuxi_ak_baa_update_common(gOrigAkAttUpdate, self, _cmd, anisetteData);
}

static void fuxi_ak_baa_encode_common(IMP origImp, id self, SEL _cmd, id coder) {
    fuxi_ak_baa_fill_from_anisette(self);
    if (origImp) ((void (*)(id, SEL, id))origImp)(self, _cmd, coder);
}

static void fuxi_ak_baa_encode(id self, SEL _cmd, id coder) {
    fuxi_ak_baa_encode_common(gOrigAkBaaEncode, self, _cmd, coder);
}

static void fuxi_ak_att_encode(id self, SEL _cmd, id coder) {
    fuxi_ak_baa_encode_common(gOrigAkAttEncode, self, _cmd, coder);
}

static NSDictionary *fuxi_ak_baa_all_hdrs_common(IMP origImp, id self, SEL _cmd) {
    fuxi_ak_baa_fill_from_anisette(self);
    NSDictionary *orig = origImp ? ((NSDictionary *(*)(id, SEL))origImp)(self, _cmd) : nil;
    if ([orig isKindOfClass:NSDictionary.class] && orig[@"X-Apple-I-MD"] && orig[@"X-Apple-I-MD-M"]) {
        NSMutableDictionary *m = [orig mutableCopy];
        fuxi_strip_baa_keys(m);
        return m;
    }
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return orig;
    NSMutableDictionary *m = [orig isKindOfClass:NSDictionary.class] ? [orig mutableCopy] : [NSMutableDictionary dictionary];
    fuxi_strip_baa_keys(m);
    if (ani[@"X-Apple-I-MD"]) m[@"X-Apple-I-MD"] = ani[@"X-Apple-I-MD"];
    if (ani[@"X-Apple-I-MD-M"]) m[@"X-Apple-I-MD-M"] = ani[@"X-Apple-I-MD-M"];
    if (ani[@"X-Apple-I-MD-RINFO"]) m[@"X-Apple-I-MD-RINFO"] = ani[@"X-Apple-I-MD-RINFO"];
    if (ani[@"X-Apple-I-MD-LU"]) m[@"X-Apple-I-MD-LU"] = ani[@"X-Apple-I-MD-LU"];
    return m;
}

static NSDictionary *fuxi_ak_baa_all_hdrs(id self, SEL _cmd) {
    return fuxi_ak_baa_all_hdrs_common(gOrigAkBaaAllHdrs, self, _cmd);
}

static NSDictionary *fuxi_ak_att_all_hdrs(id self, SEL _cmd) {
    return fuxi_ak_baa_all_hdrs_common(gOrigAkAttAllHdrs, self, _cmd);
}

static id fuxi_aias_request_common(IMP origImp, id self, SEL _cmd, id url, id data, id clientInfo,
                                   id proxiedClientInfo, id companionClientInfo,
                                   id teamId, id clientId, id additionalHeaders) {
    auto orig = (id (*)(id, SEL, id, id, id, id, id, id, id, id))origImp;
    id effData = data;
    id effClientInfo = clientInfo;
    id effAddHdrs = additionalHeaders;
    if ([url isKindOfClass:NSURL.class]) {
        NSString *urlStr = [(NSURL *)url absoluteString] ?: @"";
        NSString *host = [(NSURL *)url host] ?: @"";
        if (fuxi_host_is_gsa(host, urlStr)) {
            NSDictionary *ani = fuxi_fetch_anisette();
            NSString *gsaCi = fuxi_ani_gsa_client_info(ani);
            NSString *gsaDevId = fuxi_ani_gsa_device_id(ani);
            if (ani && gsaCi.length > 0 && gsaDevId.length > 0) {
                effClientInfo = gsaCi;
                NSMutableDictionary *mHdrs = [additionalHeaders isKindOfClass:NSDictionary.class]
                    ? [(NSDictionary *)additionalHeaders mutableCopy] : [NSMutableDictionary dictionary];
                fuxi_patch_gsa_header_dict(mHdrs, ani, YES, NO);
                effAddHdrs = [mHdrs copy];
                if ([data isKindOfClass:NSDictionary.class]) {
                    NSDictionary *dd = (NSDictionary *)data;
                    id cpdObj = dd[@"cpd"];
                    if ([cpdObj isKindOfClass:NSDictionary.class]) {
                        NSMutableDictionary *mData = [dd mutableCopy];
                        NSMutableDictionary *mCpd = [(NSDictionary *)cpdObj mutableCopy];
                        fuxi_strip_baa_keys(mCpd);
                        if (ani[@"X-Apple-I-MD"]) fuxi_set_ci_dict_value(mCpd, @"X-Apple-I-MD", ani[@"X-Apple-I-MD"]);
                        if (ani[@"X-Apple-I-MD-M"]) fuxi_set_ci_dict_value(mCpd, @"X-Apple-I-MD-M", ani[@"X-Apple-I-MD-M"]);
                        NSString *rinfo = ani[@"X-Apple-I-MD-RINFO"];
                        if (rinfo) {
                            id prev = fuxi_get_ci_dict_value(mCpd, @"X-Apple-I-MD-RINFO");
                            id rv = [prev isKindOfClass:NSNumber.class]
                                ? @((unsigned long long)strtoull(rinfo.UTF8String, NULL, 10)) : (id)rinfo;
                            fuxi_set_ci_dict_value(mCpd, @"X-Apple-I-MD-RINFO", rv);
                        }
                        fuxi_set_ci_dict_value(mCpd, @"X-Mme-Device-Id", gsaDevId);
                        if (fuxi_get_ci_dict_value(mCpd, @"X-Apple-I-Provisioning-Device-Id") != nil) {
                            fuxi_set_ci_dict_value(mCpd, @"X-Apple-I-Provisioning-Device-Id", gsaDevId);
                        }
                        if (fuxi_get_ci_dict_value(mCpd, @"X-MMe-Client-Info") != nil) {
                            fuxi_set_ci_dict_value(mCpd, @"X-MMe-Client-Info", gsaCi);
                        }
                        fuxi_set_ci_dict_value(mCpd, @"X-Apple-I-MD-LU", ani[@"X-Apple-I-MD-LU"] ?: kFuxiMdLuFallback);
                        fuxi_set_ci_dict_value(mCpd, @"X-Apple-I-SRL-NO", ani[@"X-Apple-I-SRL-NO"] ?: @"0");
                        mData[@"cpd"] = [mCpd copy];
                        effData = [mData copy];
                    }
                }
                os_log_error(gLog, "FuxiAppleID: AIASSession aligned GSA identity dev=%{public}@ url=%{public}@", gsaDevId, urlStr);
            }
        }
    }
    return orig ? orig(self, _cmd, url, effData, effClientInfo, proxiedClientInfo,
                       companionClientInfo, teamId, clientId, effAddHdrs) : nil;
}

static id fuxi_aias_request_with_url(id self, SEL _cmd, id url, id data, id clientInfo,
                                     id proxiedClientInfo, id companionClientInfo,
                                     id teamId, id clientId, id additionalHeaders) {
    return fuxi_aias_request_common(gOrigAiasReqWithUrl, self, _cmd, url, data, clientInfo,
                                    proxiedClientInfo, companionClientInfo, teamId, clientId, additionalHeaders);
}

static id fuxi_aias_request_with_url_22(id self, SEL _cmd, id url, id data, id clientInfo,
                                        id proxiedClientInfo, id companionClientInfo,
                                        id teamId, id clientId, id additionalHeaders) {
    return fuxi_aias_request_common(gOrigAiasReqWithUrl22, self, _cmd, url, data, clientInfo,
                                    proxiedClientInfo, companionClientInfo, teamId, clientId, additionalHeaders);
}

static id fuxi_ak_ani_err(id self, SEL _cmd, NSError **err) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        if (err) *err = nil;
        os_log(gLog, "FuxiAppleID: AKAnisette(sync) -> Redwood OK");
        return d;
    }
    return ((id (*)(id, SEL, NSError **))gOrigAkAniErr)(self, _cmd, err);
}

static void fuxi_ak_ani_comp(id self, SEL _cmd, void (^completion)(id, NSError *)) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        os_log(gLog, "FuxiAppleID: AKAnisette(async) -> Redwood OK");
        if (completion) completion(d, nil);
        return;
    }
    ((void (*)(id, SEL, void (^)(id, NSError *)))gOrigAkAniComp)(self, _cmd, completion);
}

static id fuxi_ak_ani_req_err(id self, SEL _cmd, NSURLRequest *req, NSError **err) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        if (err) *err = nil;
        os_log(gLog, "FuxiAppleID: AKAnisette(req-sync) url=%{public}@ -> Redwood OK", req.URL.absoluteString ?: @"");
        return d;
    }
    return ((id (*)(id, SEL, NSURLRequest *, NSError **))gOrigAkAniReqErr)(self, _cmd, req, err);
}

static void fuxi_ak_ani_req_comp(id self, SEL _cmd, NSURLRequest *req, void (^completion)(id, NSError *)) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        os_log(gLog, "FuxiAppleID: AKAnisette(req-async) url=%{public}@ -> Redwood OK", req.URL.absoluteString ?: @"");
        if (completion) completion(d, nil);
        return;
    }
    ((void (*)(id, SEL, NSURLRequest *, void (^)(id, NSError *)))gOrigAkAniReqComp)(self, _cmd, req, completion);
}

static id fuxi_ak_fetch_err(id self, SEL _cmd, BOOL prov, NSError **err) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        if (err) *err = nil;
        os_log(gLog, "FuxiAppleID: AKAnisette(fetch-sync) -> Redwood OK");
        return d;
    }
    return ((id (*)(id, SEL, BOOL, NSError **))gOrigAkFetchErr)(self, _cmd, prov, err);
}

static void fuxi_ak_fetch_comp(id self, SEL _cmd, BOOL prov, void (^completion)(id, NSError *)) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        os_log(gLog, "FuxiAppleID: AKAnisette(fetch-async) -> Redwood OK");
        if (completion) completion(d, nil);
        return;
    }
    ((void (*)(id, SEL, BOOL, void (^)(id, NSError *)))gOrigAkFetchComp)(self, _cmd, prov, completion);
}

static id fuxi_ak_priv_fetch_err(id self, SEL _cmd, BOOL prov, NSError **err) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        if (err) *err = nil;
        os_log(gLog, "FuxiAppleID: AKAnisette(_fetch-sync) -> Redwood OK");
        return d;
    }
    return ((id (*)(id, SEL, BOOL, NSError **))gOrigAkPrivFetchErr)(self, _cmd, prov, err);
}

static void fuxi_ak_priv_fetch_comp(id self, SEL _cmd, BOOL prov, void (^completion)(id, NSError *)) {
    id d = fuxi_make_ak_anisette_data(NULL);
    if (d) {
        os_log(gLog, "FuxiAppleID: AKAnisette(_fetch-async) -> Redwood OK");
        if (completion) completion(d, nil);
        return;
    }
    ((void (*)(id, SEL, BOOL, void (^)(id, NSError *)))gOrigAkPrivFetchComp)(self, _cmd, prov, completion);
}

static void fuxi_patch_anisette_hdr_dict(NSMutableDictionary *m, NSDictionary *ani, NSURL *url);

static NSDictionary *fuxi_patch_ak_headers(NSDictionary *origHdrs, NSURL *url) {
    NSMutableDictionary *m = origHdrs ? [origHdrs mutableCopy] : [NSMutableDictionary dictionary];
    NSDictionary *ani = fuxi_fetch_anisette();
    int used = ani != nil ? 1 : 0;
    fuxi_patch_anisette_hdr_dict(m, ani, url);
    NSString *urlStr = url.absoluteString ?: @"";
    NSArray *ks = [m.allKeys sortedArrayUsingSelector:@selector(compare:)];
    NSString *md = m[@"X-Apple-I-MD"];
    NSString *mdm = m[@"X-Apple-I-MD-M"];
    os_log(gLog, "FuxiAppleID: AKSessionHeaders adi=%d mdLen=%lu mdmLen=%lu rinfo=%{public}@ url=%{public}@ keys=%{public}@",
           used, (unsigned long)md.length, (unsigned long)mdm.length,
           m[@"X-Apple-I-MD-RINFO"] ?: @"", urlStr, [ks componentsJoinedByString:@","]);
    return m;
}

static void fuxi_ak_sess_gen_task(id self, SEL _cmd, NSURLSessionTask *task, void (^completion)(NSDictionary *, NSError *)) {
    NSURL *url = task.currentRequest.URL ?: task.originalRequest.URL;
    void (^wrapped)(NSDictionary *, NSError *) = ^(NSDictionary *hdrs, NSError *err) {
        NSDictionary *patched = fuxi_patch_ak_headers(hdrs, url);
        if (completion) completion(patched, err);
    };
    ((void (*)(id, SEL, NSURLSessionTask *, void (^)(NSDictionary *, NSError *)))gOrigAkSessGenTask)(self, _cmd, task, wrapped);
}

static NSDictionary *fuxi_ak_sess_gen_req(id self, SEL _cmd, NSURLRequest *req, NSError **err) {
    NSDictionary *hdrs = ((NSDictionary *(*)(id, SEL, NSURLRequest *, NSError **))gOrigAkSessGenReq)(self, _cmd, req, err);
    return fuxi_patch_ak_headers(hdrs, req.URL);
}

static IMP gOrigAkUrlSessHdrs, gOrigAkUrlSessReqOrHdrs;
static BOOL gHookedAkUrlSessHdrs, gHookedAkUrlSessReqOrHdrs;

static void fuxi_patch_anisette_hdr_dict(NSMutableDictionary *m, NSDictionary *ani, NSURL *url) {
    NSString *host = url.host ?: @"";
    NSString *urlStr = url.absoluteString ?: @"";
    BOOL isGsa = fuxi_host_is_gsa(host, urlStr);
    BOOL isSetup = fuxi_host_is_icloud(host) ||
                   [urlStr containsString:@"/setup/signin/v2/login"] ||
                   [urlStr containsString:@"/setup/prefpane/"] ||
                   [urlStr containsString:@"/setup/iosbuddy/"] ||
                   [urlStr containsString:@"/setup/authenticate"];
    fuxi_patch_gsa_header_dict(m, ani, isGsa, isSetup);
}

static NSURLRequest *fuxi_patch_anisette_urlreq(NSURLRequest *req, NSDictionary *ani) {
    if (!req) return req;
    NSMutableURLRequest *mreq = [req isKindOfClass:NSMutableURLRequest.class]
        ? (NSMutableURLRequest *)req : [req mutableCopy];
    NSMutableDictionary *m = mreq.allHTTPHeaderFields ? [mreq.allHTTPHeaderFields mutableCopy] : [NSMutableDictionary dictionary];
    fuxi_patch_anisette_hdr_dict(m, ani, mreq.URL);
    mreq.allHTTPHeaderFields = m;
    return mreq;
}

static void fuxi_ak_urlsess_hdrs(id self, SEL _cmd, NSURLSession *sess, NSURLSessionTask *task,
                                 NSURLResponse *resp, void (^completion)(BOOL, NSDictionary *)) {
    NSURL *url = task.currentRequest.URL ?: task.originalRequest.URL;
    void (^wrapped)(BOOL, NSDictionary *) = ^(BOOL ok, NSDictionary *hdrs) {
        NSMutableDictionary *m = hdrs ? [hdrs mutableCopy] : [NSMutableDictionary dictionary];
        NSString *baaErr = m[@"x-apple-baa-error"] ?: m[@"X-Apple-BAA-Error"] ?: @"";
        NSDictionary *ani = fuxi_fetch_anisette();
        fuxi_patch_anisette_hdr_dict(m, ani, url);
        NSArray *ks = [m.allKeys sortedArrayUsingSelector:@selector(compare:)];
        NSString *md = m[@"X-Apple-I-MD"];
        NSString *mdm = m[@"X-Apple-I-MD-M"];
        os_log_error(gLog, "FuxiAppleID: AKURLSessHdrs(clean) ok=%d strippedBaaErr=%{public}@ mdLen=%lu mdmLen=%lu rinfo=%{public}@ dev=%{public}@ url=%{public}@ keys=%{public}@",
               ok ? 1 : 0, baaErr, (unsigned long)md.length, (unsigned long)mdm.length,
               m[@"X-Apple-I-MD-RINFO"] ?: @"", m[@"X-Mme-Device-Id"] ?: @"",
               url.absoluteString ?: @"", [ks componentsJoinedByString:@","]);
        if (completion) completion(ok, m);
    };
    ((void (*)(id, SEL, NSURLSession *, NSURLSessionTask *, NSURLResponse *, void (^)(BOOL, NSDictionary *)))gOrigAkUrlSessHdrs)(
        self, _cmd, sess, task, resp, wrapped);
}

static void fuxi_ak_urlsess_req_or_hdrs(id self, SEL _cmd, NSURLSession *sess, NSURLSessionTask *task,
                                        NSURLResponse *resp, void (^completion)(BOOL, id, id)) {
    NSURL *url = task.currentRequest.URL ?: task.originalRequest.URL;
    void (^wrapped)(BOOL, id, id) = ^(BOOL ok, id arg1, id arg2) {
        id out1 = arg1;
        id out2 = arg2;
        if (ok) {
            NSDictionary *ani = fuxi_fetch_anisette();
            if ([arg1 isKindOfClass:NSDictionary.class]) {
                NSMutableDictionary *m = [(NSDictionary *)arg1 mutableCopy];
                fuxi_patch_anisette_hdr_dict(m, ani, url);
                out1 = m;
            } else if ([arg1 isKindOfClass:NSURLRequest.class]) {
                out1 = fuxi_patch_anisette_urlreq((NSURLRequest *)arg1, ani);
            }
            if ([arg2 isKindOfClass:NSDictionary.class]) {
                NSMutableDictionary *m = [(NSDictionary *)arg2 mutableCopy];
                fuxi_patch_anisette_hdr_dict(m, ani, url);
                out2 = m;
            } else if ([arg2 isKindOfClass:NSURLRequest.class]) {
                out2 = fuxi_patch_anisette_urlreq((NSURLRequest *)arg2, ani);
            }
            NSDictionary *logDict = [out1 isKindOfClass:NSDictionary.class] ? (NSDictionary *)out1
                : ([out2 isKindOfClass:NSDictionary.class] ? (NSDictionary *)out2 : nil);
            os_log_error(gLog, "FuxiAppleID: AKURLSessReqOrHdrs(clean) ok=%d mdLen=%lu mdmLen=%lu rinfo=%{public}@ dev=%{public}@ url=%{public}@",
                   ok ? 1 : 0,
                   (unsigned long)[logDict[@"X-Apple-I-MD"] length],
                   (unsigned long)[logDict[@"X-Apple-I-MD-M"] length],
                   logDict[@"X-Apple-I-MD-RINFO"] ?: @"",
                   logDict[@"X-Mme-Device-Id"] ?: @"",
                   url.absoluteString ?: @"");
        }
        if (completion) completion(ok, out1, out2);
    };
    ((void (*)(id, SEL, NSURLSession *, NSURLSessionTask *, NSURLResponse *, void (^)(BOOL, id, id)))gOrigAkUrlSessReqOrHdrs)(
        self, _cmd, sess, task, resp, wrapped);
}

// ============================================================================
// App Store Mescal / FairPlay SAP signing via on-device Unicorn x86_64 sapd (127.0.0.1:8099)
// ============================================================================
static IMP gOrigMescalPromise, gOrigMescalSync, gOrigMescalSessSign, gOrigMescalSessSignBag, gOrigMescalFpInit, gOrigMescalFpComplete, gOrigMescalFpSign;
static BOOL gHookedMescalPromise, gHookedMescalSync, gHookedMescalSessSign, gHookedMescalSessSignBag, gHookedMescalFpInit, gHookedMescalFpComplete, gHookedMescalFpSign;
static IMP gOrigPatFetch;
static BOOL gHookedPatFetch;
static IMP gOrigAmsPromiseFinishErr;
static BOOL gHookedAmsPromiseFinishErr;
static IMP gOrigAmsRespDecode;
static BOOL gHookedAmsRespDecode;
static IMP gOrigAmsUrlResultObj;
static BOOL gHookedAmsUrlResultObj;
static IMP gOrigAmsSessDataTask;
static BOOL gHookedAmsSessDataTask;
static IMP gOrigAmsAnisetteHdrs;
static BOOL gHookedAmsAnisetteHdrs;
static IMP gOrigAmsAniHandleAction, gOrigAmsAniSyncCls, gOrigAmsAniEraseCls, gOrigAmsAniEraseInfoCls;
static BOOL gHookedAmsAniHandleAction, gHookedAmsAniSyncCls, gHookedAmsAniEraseCls, gHookedAmsAniEraseInfoCls;
static IMP gOrigAmsProvStart, gOrigAmsProvFinish;
static BOOL gHookedAmsProvStart, gHookedAmsProvFinish;
static IMP gOrigNsSessDataTaskAuth;
static BOOL gHookedNsSessDataTaskAuth;
static IMP gOrigKbSyncAcct, gOrigKbSyncLegacy, gOrigKbSyncSwift;
static BOOL gHookedKbSyncAcct, gHookedKbSyncLegacy, gHookedKbSyncSwift;
static pthread_mutex_t gAmsReprovMu = PTHREAD_MUTEX_INITIALIZER;
static int64_t gAmsLastReprovSec[4] = {0, 0, 0, 0};
static uint32_t gAmsActLogCnt = 0;
static void fuxi_sapd_log(NSString *msg);
static int64_t fuxi_monotonic_ms(void);

static id fuxi_ns_sess_data_task_auth(id self, SEL _cmd, NSURLRequest *req) {
    @try {
        NSURL *u = req.URL;
        if (u && [u.host isEqualToString:@"auth.itunes.apple.com"] && [u.path isEqualToString:@"/auth/v1/native"]) {
            NSURLComponents *comps = [NSURLComponents componentsWithURL:u resolvingAgainstBaseURL:NO];
            if (comps) {
                comps.path = @"/auth/v1/native/fast";
                NSMutableURLRequest *mreq = [req mutableCopy];
                mreq.URL = comps.URL;
                fuxi_sapd_log([NSString stringWithFormat:@"REWRITE[%s] /auth/v1/native -> /auth/v1/native/fast", getprogname() ?: "?"]);
                req = mreq;
            }
        }
    } @catch (NSException *ex) {}
    return ((id (*)(id, SEL, NSURLRequest *))gOrigNsSessDataTaskAuth)(self, _cmd, req);
}

static void fuxi_sapd_log(NSString *msg) {
    if (!msg.length || !gLog) return;
    NSString *clipped = (msg.length > 900) ? [msg substringToIndex:900] : msg;
    os_log_error(gLog, "FuxiAppleID: %{public}@", clipped);
}

static NSDictionary *fuxi_anisetted_post_json(NSString *path, const char *contentType, NSData *body, int *statusOut) {
    if (statusOut) *statusOut = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return nil;
    struct timeval tv = {18, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    struct sockaddr_in addr = {};
    addr.sin_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(6969);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc;
    do {
        rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    } while (rc < 0 && errno == EINTR);
    if (rc != 0) {
        close(fd);
        return nil;
    }
    char req[512];
    int rl = snprintf(req, sizeof(req),
                      "POST %s HTTP/1.1\r\nHost: 127.0.0.1:6969\r\nContent-Type: %s\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
                      path.UTF8String, contentType ?: "application/octet-stream", (unsigned long)body.length);
    if (rl > 0) {
        size_t off = 0;
        while (off < (size_t)rl) {
            ssize_t nw = send(fd, req + off, (size_t)rl - off, 0);
            if (nw < 0 && errno == EINTR) continue;
            if (nw <= 0) { close(fd); return nil; }
            off += (size_t)nw;
        }
    }
    if (body.length > 0) {
        const uint8_t *p = (const uint8_t *)body.bytes;
        size_t off = 0;
        while (off < (size_t)body.length) {
            ssize_t nw = send(fd, p + off, (size_t)body.length - off, 0);
            if (nw < 0 && errno == EINTR) continue;
            if (nw <= 0) { close(fd); return nil; }
            off += (size_t)nw;
        }
    }
    NSMutableData *resp = [NSMutableData data];
    char buf[2048];
    ssize_t n;
    for (;;) {
        n = recv(fd, buf, sizeof(buf), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        [resp appendBytes:buf length:(size_t)n];
    }
    close(fd);
    NSData *sep = [@"\r\n\r\n" dataUsingEncoding:NSASCIIStringEncoding];
    NSRange r = [resp rangeOfData:sep options:0 range:NSMakeRange(0, resp.length)];
    if (r.location == NSNotFound) return nil;
    NSString *hdrStr = [[NSString alloc] initWithBytes:resp.bytes length:r.location encoding:NSASCIIStringEncoding] ?: @"";
    int code = 0;
    const char *sp = strchr(hdrStr.UTF8String, ' ');
    if (sp) code = atoi(sp + 1);
    if (statusOut) *statusOut = code;
    NSData *respBody = [resp subdataWithRange:NSMakeRange(NSMaxRange(r), resp.length - NSMaxRange(r))];
    if (!respBody.length) return nil;
    id parsed = [NSJSONSerialization JSONObjectWithData:respBody options:0 error:nil];
    return [parsed isKindOfClass:NSDictionary.class] ? (NSDictionary *)parsed : nil;
}

static NSDictionary *fuxi_anisetted_get_json(NSString *path) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return nil;
    struct timeval tv = {15, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(6969);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return nil;
    }
    char req[256];
    int rl = snprintf(req, sizeof(req), "GET %s HTTP/1.1\r\nHost: 127.0.0.1:6969\r\nConnection: close\r\n\r\n", path.UTF8String);
    (void)send(fd, req, (size_t)rl, 0);
    NSMutableData *resp = [NSMutableData data];
    char buf[2048];
    ssize_t n;
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0) [resp appendBytes:buf length:(size_t)n];
    close(fd);
    NSData *sep = [@"\r\n\r\n" dataUsingEncoding:NSASCIIStringEncoding];
    NSRange r = [resp rangeOfData:sep options:0 range:NSMakeRange(0, resp.length)];
    if (r.location == NSNotFound) return nil;
    NSData *body = [resp subdataWithRange:NSMakeRange(NSMaxRange(r), resp.length - NSMaxRange(r))];
    id parsed = [NSJSONSerialization JSONObjectWithData:body options:0 error:nil];
    return [parsed isKindOfClass:NSDictionary.class] ? (NSDictionary *)parsed : nil;
}

static uint64_t fuxi_extract_dsid(id obj) {
    if (!obj) return 0;
    if ([obj isKindOfClass:NSNumber.class]) return [(NSNumber *)obj unsignedLongLongValue];
    if ([obj isKindOfClass:NSString.class]) return strtoull([(NSString *)obj UTF8String], NULL, 10);
    if ([obj respondsToSelector:sel_registerName("ams_DSID")]) {
        id v = ((id (*)(id, SEL))objc_msgSend)(obj, sel_registerName("ams_DSID"));
        return fuxi_extract_dsid(v);
    }
    return 0;
}

static NSDictionary *fuxi_fetch_anisetted_amd(void) {
    NSDictionary *d = fuxi_anisetted_get_json(@"/store");
    if (!d) return nil;
    NSString *otp = d[@"X-Apple-AMD"];
    NSString *mid = d[@"X-Apple-AMD-M"];
    NSString *rinfo = d[@"X-Apple-AMD-RINFO"] ?: @"17106176";
    if (![otp isKindOfClass:NSString.class] || otp.length == 0 ||
        ![mid isKindOfClass:NSString.class] || mid.length == 0) {
        return nil;
    }
    return @{
        @"X-Apple-AMD": otp,
        @"X-Apple-AMD-M": mid,
        @"X-Apple-AMD-RINFO": rinfo,
    };
}

static id fuxi_ams_anisette_ihdrs(id self, SEL _cmd, id req, id account, long type) {
    if (type == 2L) {
        NSDictionary *amd = fuxi_fetch_anisetted_amd();
        if (amd) {
            fuxi_sapd_log([NSString stringWithFormat:@"AMD[%s] type=2 -> anisetted X-Apple-AMD(%lu) X-Apple-AMD-M(%lu) rinfo=%@",
                           getprogname() ?: "?",
                           (unsigned long)[amd[@"X-Apple-AMD"] length],
                           (unsigned long)[amd[@"X-Apple-AMD-M"] length],
                           amd[@"X-Apple-AMD-RINFO"]]);
            return amd;
        }
        fuxi_sapd_log([NSString stringWithFormat:@"AMD[%s] type=2 -> anisetted NIL, fallback", getprogname() ?: "?"]);
    } else if (type == 1L) {
        uint64_t dsid = fuxi_extract_dsid(account);
        if (dsid != 0ULL && dsid != UINT64_MAX && dsid != UINT64_MAX - 1ULL) {
            NSDictionary *d = fuxi_anisetted_get_json([NSString stringWithFormat:@"/md?dsid=%llu", (unsigned long long)dsid]);
            NSString *otp = d[@"X-Apple-MD"];
            NSString *mid = d[@"X-Apple-MD-M"];
            if ([otp isKindOfClass:NSString.class] && otp.length > 0 && [mid isKindOfClass:NSString.class] && mid.length > 0) {
                fuxi_sapd_log([NSString stringWithFormat:@"MD[%s] type=1 dsid=%llu -> X-Apple-MD(%lu)", getprogname() ?: "?", (unsigned long long)dsid, (unsigned long)otp.length]);
                return @{ @"X-Apple-MD": otp, @"X-Apple-MD-M": mid };
            }
            return @{};
        }
    }
    return ((id (*)(id, SEL, id, id, long))gOrigAmsAnisetteHdrs)(self, _cmd, req, account, type);
}

/* AMSAnisette + AMSAnisetteProvisionTask CoreADI leaf hooks (ported from nx789j):
 * - +[AMSAnisette _eraseProvisioningForType:account:] and _syncMachineWithActionData:type:account:bag:
 *   MUST return AMSURLAction * ([AMSURLAction retryAction] or nil), NEVER AMSBinaryPromise!
 *   Returning AMSBinaryPromise caused unrecognized-selector SIGABRT in AppStore/appstored.
 * - Hook ONLY AMSAnisetteProvisionTask's two CoreADI leaves (_startProvisioningWithOutputSessionID:error:
 *   and _processFinishProvisioningResult:sessionID:error:) so stock AMS executes md/amd-finish-provisioning
 *   with genuine account cookies, tokens, guid, kbsync, and keybag import. */
static id fuxi_ams_ani_handle_action(id self, SEL _cmd, id actionName, id actionData, id account, long type, id bag) {
    if (__atomic_fetch_add(&gAmsActLogCnt, 1, __ATOMIC_RELAXED) < 16) {
        const char *an = [actionName isKindOfClass:NSString.class] ? [(NSString *)actionName UTF8String] : "(nil)";
        unsigned long dlen = [actionData isKindOfClass:NSData.class] ? (unsigned long)[(NSData *)actionData length] : 0UL;
        uint64_t dsid = fuxi_extract_dsid(account);
        os_log_error(gLog, "FuxiAppleID: AMSAnisette _handleActionName=%{public}s type=%ld data=%luB dsid=%llu",
                     an ?: "(nil)", type, dlen, (unsigned long long)dsid);
    }
    return gOrigAmsAniHandleAction
        ? ((id (*)(id, SEL, id, id, id, long, id))gOrigAmsAniHandleAction)(self, _cmd, actionName, actionData, account, type, bag)
        : nil;
}

static BOOL fuxi_ams_trigger_local_erase(long type, id account, BOOL *rateLimitedOut) {
    if (rateLimitedOut) *rateLimitedOut = NO;
    if (type != 1L && type != 2L) return NO;
    uint64_t dsid = (type == 1L) ? fuxi_extract_dsid(account) : 0ULL;
    if (type == 1L && (dsid == 0ULL || dsid == UINT64_MAX || dsid == UINT64_MAX - 1ULL)) return NO;
    int64_t nowSec = (int64_t)time(NULL);
    pthread_mutex_lock(&gAmsReprovMu);
    if (gAmsLastReprovSec[type] > 0 && nowSec >= gAmsLastReprovSec[type] && (nowSec - gAmsLastReprovSec[type]) < 15LL) {
        pthread_mutex_unlock(&gAmsReprovMu);
        if (rateLimitedOut) *rateLimitedOut = YES;
        return NO;
    }
    gAmsLastReprovSec[type] = nowSec;
    pthread_mutex_unlock(&gAmsReprovMu);

    NSString *suffix = (type == 2L)
        ? @"/store/erase"
        : [NSString stringWithFormat:@"/md/erase?dsid=%llu", (unsigned long long)dsid];
    int st = 0;
    (void)fuxi_anisetted_post_json(suffix, "application/json", nil, &st);
    if (st == 200) {
        os_log_error(gLog, "FuxiAppleID: AMSAnisette local erase OK (type=%ld dsid=%llu)", type, (unsigned long long)dsid);
        return YES;
    }
    return NO;
}

static id fuxi_ams_url_retry_action(void) {
    Class actCls = objc_getClass("AMSURLAction");
    if (actCls && [(id)actCls respondsToSelector:sel_registerName("retryAction")]) {
        return ((id (*)(id, SEL))objc_msgSend)((id)actCls, sel_registerName("retryAction"));
    }
    return nil;
}

static id fuxi_ams_anisette_erase_common(IMP orig, id self, SEL _cmd, long type, id account) {
    if (type == 1L || type == 2L) {
        BOOL limited = NO;
        if (fuxi_ams_trigger_local_erase(type, account, &limited)) {
            id retry = fuxi_ams_url_retry_action();
            if (retry) return retry;
        }
        if (limited) {
            os_log_error(gLog, "FuxiAppleID: AMSAnisette RP rate-limited (type=%ld) -> stop retry loop", type);
            return nil;
        }
    }
    return orig ? ((id (*)(id, SEL, long, id))orig)(self, _cmd, type, account) : nil;
}

static id fuxi_ams_anisette_erase_cls(id self, SEL _cmd, long type, id account) {
    return fuxi_ams_anisette_erase_common(gOrigAmsAniEraseCls, self, _cmd, type, account);
}

static id fuxi_ams_anisette_erase_info_cls(id self, SEL _cmd, long type, id account) {
    return fuxi_ams_anisette_erase_common(gOrigAmsAniEraseInfoCls, self, _cmd, type, account);
}

static id fuxi_ams_anisette_sync_cls(id self, SEL _cmd, id actionData, long type, id account, id bag) {
    if (type == 1L || type == 2L) {
        BOOL limited = NO;
        if (fuxi_ams_trigger_local_erase(type, account, &limited)) {
            id retry = fuxi_ams_url_retry_action();
            if (retry) return retry;
        }
        if (limited) {
            os_log_error(gLog, "FuxiAppleID: AMSAnisette SM rate-limited (type=%ld) -> stop retry loop", type);
            return nil;
        }
    }
    return gOrigAmsAniSyncCls
        ? ((id (*)(id, SEL, id, long, id, id))gOrigAmsAniSyncCls)(self, _cmd, actionData, type, account, bag)
        : nil;
}

static NSData *fuxi_ams_prov_start(id self, SEL _cmd, uint32_t *outSessionID, NSError *__autoreleasing *error) {
    long type = [self respondsToSelector:sel_registerName("type")]
        ? ((long (*)(id, SEL))objc_msgSend)(self, sel_registerName("type")) : 0L;
    id account = [self respondsToSelector:sel_registerName("account")]
        ? ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("account")) : nil;
    id dataObj = [self respondsToSelector:sel_registerName("data")]
        ? ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("data")) : nil;
    NSData *spim = [dataObj isKindOfClass:NSData.class] ? (NSData *)dataObj : nil;
    uint64_t dsid = (type == 1L) ? fuxi_extract_dsid(account) : 0ULL;
    BOOL validTarget = (spim.length > 0) &&
                       (type == 2L || (type == 1L && dsid > 0ULL && dsid != UINT64_MAX && dsid != UINT64_MAX - 1ULL));
    if (!validTarget) {
        return gOrigAmsProvStart
            ? ((NSData *(*)(id, SEL, uint32_t *, NSError *__autoreleasing *))gOrigAmsProvStart)(self, _cmd, outSessionID, error)
            : nil;
    }
    NSString *suffix = (type == 2L)
        ? @"/store/start"
        : [NSString stringWithFormat:@"/md/start?dsid=%llu", (unsigned long long)dsid];
    int st = 0;
    NSDictionary *parsed = fuxi_anisetted_post_json(suffix, "application/octet-stream", spim, &st);
    if (st == 200 && parsed) {
        id sidObj = parsed[@"session_id"];
        id cpimB64 = parsed[@"cpim"];
        uint32_t sid = [sidObj isKindOfClass:NSNumber.class] ? [(NSNumber *)sidObj unsignedIntValue] : 0u;
        NSData *cpim = [cpimB64 isKindOfClass:NSString.class]
            ? [[NSData alloc] initWithBase64EncodedString:(NSString *)cpimB64 options:NSDataBase64DecodingIgnoreUnknownCharacters] : nil;
        if (sid > 0u && cpim.length > 0) {
            if (outSessionID) *outSessionID = sid;
            if (error) *error = nil;
            os_log_error(gLog, "FuxiAppleID: AMSAnisetteProvisionTask start OK (type=%ld dsid=%llu sid=%u spim=%lu->cpim=%lu)",
                         type, (unsigned long long)dsid, sid, (unsigned long)spim.length, (unsigned long)cpim.length);
            return cpim;
        }
    }
    os_log_error(gLog, "FuxiAppleID: AMSAnisetteProvisionTask start FAIL (type=%ld dsid=%llu http=%d)",
                 type, (unsigned long long)dsid, st);
    if (error) {
        *error = [NSError errorWithDomain:@"AMSErrorDomain"
                                     code:307
                                 userInfo:@{ NSLocalizedDescriptionKey: @"fuxi-anisetted start provisioning failed" }];
    }
    return nil;
}

static BOOL fuxi_ams_prov_finish(id self, SEL _cmd, id result, uint32_t sessionID, NSError *__autoreleasing *error) {
    long type = [self respondsToSelector:sel_registerName("type")]
        ? ((long (*)(id, SEL))objc_msgSend)(self, sel_registerName("type")) : 0L;
    id account = [self respondsToSelector:sel_registerName("account")]
        ? ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("account")) : nil;
    uint64_t dsid = (type == 1L) ? fuxi_extract_dsid(account) : 0ULL;
    BOOL validTarget = (sessionID > 0u) &&
                       (type == 2L || (type == 1L && dsid > 0ULL && dsid != UINT64_MAX && dsid != UINT64_MAX - 1ULL));
    if (!validTarget) {
        return gOrigAmsProvFinish
            ? ((BOOL (*)(id, SEL, id, uint32_t, NSError *__autoreleasing *))gOrigAmsProvFinish)(self, _cmd, result, sessionID, error)
            : NO;
    }
    id obj = (result && [result respondsToSelector:sel_registerName("object")])
        ? ((id (*)(id, SEL))objc_msgSend)(result, sel_registerName("object")) : nil;
    NSDictionary *dict = [obj isKindOfClass:NSDictionary.class] ? (NSDictionary *)obj : nil;
    id si = dict[@"settingInfo"];
    id tk = dict[@"transportKey"];
    id kb = dict[@"keybag"];

    NSData *kbData = [kb isKindOfClass:NSData.class] ? (NSData *)kb
        : ([kb isKindOfClass:NSString.class] ? [[NSData alloc] initWithBase64EncodedString:(NSString *)kb options:NSDataBase64DecodingIgnoreUnknownCharacters] : nil);
    if (kbData.length > 0) {
        Class kbCls = objc_getClass("AMSKeybag");
        if (kbCls && [(id)kbCls respondsToSelector:sel_registerName("sharedInstance")]) {
            id kbInst = ((id (*)(id, SEL))objc_msgSend)((id)kbCls, sel_registerName("sharedInstance"));
            if (kbInst && [kbInst respondsToSelector:sel_registerName("importKeybagWithData:error:")]) {
                NSError *kbErr = nil;
                BOOL kbOk = ((BOOL (*)(id, SEL, id, NSError *__autoreleasing *))objc_msgSend)(
                    kbInst, sel_registerName("importKeybagWithData:error:"), kbData, &kbErr);
                if (!kbOk) {
                    os_log_error(gLog, "FuxiAppleID: AMSAnisetteProvisionTask importKeybag failed");
                    if (error) *error = kbErr;
                    return NO;
                }
            }
        }
    }

    NSString *siStr = [si isKindOfClass:NSString.class] ? (NSString *)si
        : ([si isKindOfClass:NSData.class] ? [(NSData *)si base64EncodedStringWithOptions:0] : nil);
    NSString *tkStr = [tk isKindOfClass:NSString.class] ? (NSString *)tk
        : ([tk isKindOfClass:NSData.class] ? [(NSData *)tk base64EncodedStringWithOptions:0] : nil);
    if (!siStr.length || !tkStr.length) {
        os_log_error(gLog, "FuxiAppleID: AMSAnisetteProvisionTask finish missing settingInfo/transportKey (type=%ld dsid=%llu)",
                     type, (unsigned long long)dsid);
        if (error) {
            *error = [NSError errorWithDomain:@"AMSErrorDomain"
                                         code:307
                                     userInfo:@{ NSLocalizedDescriptionKey: @"finish provisioning missing settingInfo/transportKey" }];
        }
        return NO;
    }
    NSData *jsonBody = [NSJSONSerialization dataWithJSONObject:@{ @"settingInfo": siStr, @"transportKey": tkStr } options:0 error:nil];
    NSString *suffix = (type == 2L)
        ? [NSString stringWithFormat:@"/store/finish?session_id=%u", sessionID]
        : [NSString stringWithFormat:@"/md/finish?dsid=%llu&session_id=%u", (unsigned long long)dsid, sessionID];
    int st = 0;
    (void)fuxi_anisetted_post_json(suffix, "application/json", jsonBody, &st);
    if (st == 200) {
        if (error) *error = nil;
        os_log_error(gLog, "FuxiAppleID: AMSAnisetteProvisionTask finish OK (type=%ld dsid=%llu sid=%u)",
                     type, (unsigned long long)dsid, sessionID);
        return YES;
    }
    os_log_error(gLog, "FuxiAppleID: AMSAnisetteProvisionTask finish FAIL (type=%ld dsid=%llu sid=%u http=%d)",
                 type, (unsigned long long)dsid, sessionID, st);
    if (error) {
        *error = [NSError errorWithDomain:@"AMSErrorDomain"
                                     code:307
                                 userInfo:@{ NSLocalizedDescriptionKey: @"fuxi-anisetted finish provisioning failed" }];
    }
    return NO;
}

static BOOL fuxi_method_returns_object(Class cls, const char *selName) {
    if (!cls || !selName) return NO;
    Method m = class_getInstanceMethod(cls, sel_registerName(selName));
    if (!m) return NO;
    char rt[8] = {0};
    method_getReturnType(m, rt, sizeof(rt));
    return rt[0] == '@';
}

static id fuxi_kb_sync_common(IMP orig, id self, SEL _cmd, id accountID, unsigned int txType, NSError **error) {
    uint64_t dsid = fuxi_extract_dsid(accountID);
    if (dsid != 0ULL) {
        NSDictionary *d = fuxi_anisetted_get_json([NSString stringWithFormat:@"/kbsync?dsid=%llu", (unsigned long long)dsid]);
        NSString *b64 = d[@"kbsync"];
        if ([b64 isKindOfClass:NSString.class] && b64.length > 0) {
            NSData *pkt = [[NSData alloc] initWithBase64EncodedString:b64 options:0];
            if (pkt.length > 0) {
                fuxi_sapd_log([NSString stringWithFormat:@"KBSYNC[%s] dsid=%llu tx=%u -> %luB", getprogname() ?: "?", (unsigned long long)dsid, txType, (unsigned long)pkt.length]);
                if (error) *error = nil;
                return pkt;
            }
        }
    }
    return orig ? ((id (*)(id, SEL, id, unsigned int, NSError **))orig)(self, _cmd, accountID, txType, error) : nil;
}

static id fuxi_kb_sync_acct(id self, SEL _cmd, id accountID, unsigned int txType, NSError **error) {
    return fuxi_kb_sync_common(gOrigKbSyncAcct, self, _cmd, accountID, txType, error);
}
static id fuxi_kb_sync_legacy(id self, SEL _cmd, id accountID, unsigned int txType, NSError **error) {
    return fuxi_kb_sync_common(gOrigKbSyncLegacy, self, _cmd, accountID, txType, error);
}
static id fuxi_kb_sync_swift(id self, SEL _cmd, id accountID, unsigned int txType, NSError **error) {
    return fuxi_kb_sync_common(gOrigKbSyncSwift, self, _cmd, accountID, txType, error);
}

static BOOL fuxi_is_interesting_url(NSString *url) {
    if (!url.length) return NO;
    return [url containsString:@"auth.itunes"] || [url containsString:@"buy.itunes"] ||
           [url containsString:@"-buy.itunes"] || [url containsString:@"authenticate"] ||
           [url containsString:@"buyProduct"];
}

static id fuxi_ams_sess_data_task(id self, SEL _cmd, NSURLRequest *req) {
    @try {
        NSString *url = req.URL.absoluteString ?: @"";
        if (fuxi_is_interesting_url(url)) {
            NSDictionary *hdrs = req.allHTTPHeaderFields ?: @{};
            NSMutableArray *hk = [NSMutableArray array];
            for (NSString *k in hdrs) {
                NSString *v = hdrs[k];
                if ([k.lowercaseString containsString:@"cookie"] || [k.lowercaseString containsString:@"token"]) {
                    [hk addObject:[NSString stringWithFormat:@"%@=<%luB>", k, (unsigned long)v.length]];
                } else {
                    [hk addObject:[NSString stringWithFormat:@"%@=%@", k, v.length > 60 ? [[v substringToIndex:60] stringByAppendingString:@"..."] : v]];
                }
            }
            fuxi_sapd_log([NSString stringWithFormat:@"REQ[%s] %@ %@ body=%luB hdrs={%@}",
                           getprogname() ?: "?", req.HTTPMethod ?: @"?", url,
                           (unsigned long)req.HTTPBody.length, [hk componentsJoinedByString:@"; "]]);
        }
    } @catch (NSException *ex) {}
    return ((id (*)(id, SEL, NSURLRequest *))gOrigAmsSessDataTask)(self, _cmd, req);
}

static void fuxi_dump_url_result(const char *tag, id respObj, NSData *data, id decodedObj, NSError *err) {
    @try {
        NSString *url = [respObj respondsToSelector:@selector(URL)] ? [[respObj URL] absoluteString] : @"";
        if (!fuxi_is_interesting_url(url)) return;
        NSInteger code = [respObj respondsToSelector:@selector(statusCode)] ? [(NSHTTPURLResponse *)respObj statusCode] : 0;
        NSDictionary *rh = [respObj respondsToSelector:@selector(allHeaderFields)] ? [(NSHTTPURLResponse *)respObj allHeaderFields] : @{};
        NSMutableArray *rhl = [NSMutableArray array];
        for (NSString *k in rh) {
            NSString *lk = k.lowercaseString;
            if ([lk hasPrefix:@"x-apple"] || [lk isEqualToString:@"content-type"] || [lk isEqualToString:@"set-cookie"]) {
                NSString *v = [NSString stringWithFormat:@"%@", rh[k]];
                if ([lk isEqualToString:@"set-cookie"]) v = [NSString stringWithFormat:@"<%luB>", (unsigned long)v.length];
                [rhl addObject:[NSString stringWithFormat:@"%@=%@", k, v]];
            }
        }
        NSString *body = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : @"";
        if (!body && data.length > 0) body = [NSString stringWithFormat:@"<bin %luB hex=%@>", (unsigned long)data.length, [[data subdataWithRange:NSMakeRange(0, MIN((NSUInteger)32, data.length))] description]];
        if (body.length > 1500) body = [body substringToIndex:1500];
        fuxi_sapd_log([NSString stringWithFormat:@"RESP[%s/%s] HTTP %ld %@ len=%lu obj=%@ err=%@ rh={%@} body=%@",
                       getprogname() ?: "?", tag, (long)code, url, (unsigned long)data.length,
                       decodedObj ? NSStringFromClass([decodedObj class]) : @"(null)",
                       err ? [NSString stringWithFormat:@"%@(%ld)", err.domain, (long)err.code] : @"nil",
                       [rhl componentsJoinedByString:@"; "], body ?: @""]);
    } @catch (NSException *ex) {}
}

static id fuxi_ams_url_result_obj(id self, SEL _cmd) {
    id obj = ((id (*)(id, SEL))gOrigAmsUrlResultObj)(self, _cmd);
    @try {
        id resp = [self respondsToSelector:@selector(response)] ? [self valueForKey:@"response"] : nil;
        NSData *data = [self respondsToSelector:@selector(data)] ? [self valueForKey:@"data"] : nil;
        fuxi_dump_url_result("URLResult", resp, data, obj, nil);
    } @catch (NSException *ex) {}
    return obj;
}

static id fuxi_ams_resp_decode(id self, SEL _cmd, id result, NSError **err) {
    id out = ((id (*)(id, SEL, id, NSError **))gOrigAmsRespDecode)(self, _cmd, result, err);
    @try {
        id resp = [result respondsToSelector:@selector(response)] ? [result valueForKey:@"response"] : nil;
        NSData *data = [result respondsToSelector:@selector(data)] ? [result valueForKey:@"data"] : nil;
        id obj = [out respondsToSelector:@selector(object)] ? [out valueForKey:@"object"] : out;
        fuxi_dump_url_result("Decoder", resp, data, obj, err ? *err : nil);
    } @catch (NSException *ex) {}
    return out;
}

static void fuxi_con_log(const char *fmt, ...) {
    static int con_fd = -2;
    if (con_fd == -2) {
        con_fd = open("/dev/console", O_WRONLY | O_NOCTTY);
    }
    if (con_fd < 0) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n > 0) {
        if (n >= (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 2;
        buf[n++] = '\n';
        (void)write(con_fd, buf, (size_t)n);
    }
}

static BOOL fuxi_ams_promise_finish_err(id self, SEL _cmd, NSError *err) {
    if (err) {
        NSString *dom = err.domain ?: @"?";
        if ([dom containsString:@"AMS"] || [dom containsString:@"AK"] || [dom containsString:@"AppleAccount"] ||
            [dom containsString:@"URL"] || [dom containsString:@"ASD"] || [dom containsString:@"Store"]) {
            if (!([dom isEqualToString:@"AMSErrorDomain"] && (err.code == 7 || err.code == 107))) {
                fuxi_sapd_log([NSString stringWithFormat:@"ERR[%s] %@(%ld) %@ info=%@",
                               getprogname() ?: "?", dom, (long)err.code,
                               err.localizedDescription ?: @"", err.userInfo ?: @{}]);
            }
        }
    }
    return ((BOOL (*)(id, SEL, NSError *))gOrigAmsPromiseFinishErr)(self, _cmd, err);
}

static int64_t gSapdDeadUntilMs = 0;
static int64_t gMescalRelayDeadUntilMs = 0;
static uint32_t gMescalLogCnt = 0;

static NSData *fuxi_sapd_sign(NSData *payload) {
    if (!payload || payload.length == 0) return nil;
    int64_t nowMs = fuxi_monotonic_ms();
    int st1 = 0, err1 = 0, st2 = 0, err2 = 0, st3 = 0, err3 = 0;

    /* 1. Try local on-device fuxi-sapd (127.0.0.1:8099/sign). */
    if (nowMs >= __atomic_load_n(&gSapdDeadUntilMs, __ATOMIC_RELAXED)) {
        NSData *sig = fuxi_http_request_raw("127.0.0.1", 8099, "POST", "/sign", payload, 500, 35, &st1, &err1);
        if (st1 == 200 && sig.length > 0) {
            __atomic_store_n(&gSapdDeadUntilMs, 0LL, __ATOMIC_RELAXED);
            if (__atomic_fetch_add(&gMescalLogCnt, 1u, __ATOMIC_RELAXED) < 20u) {
                os_log_error(gLog, "FuxiMescal[%s]: signed %lu B -> %lu B (src=sapd)",
                             getprogname() ?: "?", (unsigned long)payload.length, (unsigned long)sig.length);
            }
            return sig;
        }
        __atomic_store_n(&gSapdDeadUntilMs, fuxi_monotonic_ms() + 5000LL, __ATOMIC_RELAXED);
    }

    /* 2. Forward via unsandboxed on-device fuxi-anisetted (127.0.0.1:6969/mescal-sign -> sapd/relay). */
    if (fuxi_monotonic_ms() < __atomic_load_n(&gMescalRelayDeadUntilMs, __ATOMIC_RELAXED)) {
        return nil;
    }
    NSData *sig = fuxi_http_request_raw("127.0.0.1", 6969, "POST", "/mescal-sign", payload, 2000, 35, &st2, &err2);
    if (st2 == 200 && sig.length > 0) {
        __atomic_store_n(&gMescalRelayDeadUntilMs, 0LL, __ATOMIC_RELAXED);
        if (__atomic_fetch_add(&gMescalLogCnt, 1u, __ATOMIC_RELAXED) < 20u) {
            os_log_error(gLog, "FuxiMescal[%s]: signed %lu B -> %lu B (src=anisetted)",
                         getprogname() ?: "?", (unsigned long)payload.length, (unsigned long)sig.length);
        }
        return sig;
    }
    if (st2 == 0 || st2 == 404) {
        char host[64] = {0};
        uint16_t port = 16969;
        if (fuxi_load_absinthe_relay(host, sizeof(host), &port) && host[0] != '\0') {
            sig = fuxi_http_request_raw(host, port, "POST", "/mescal-sign", payload, 2500, 15, &st3, &err3);
            if (st3 == 200 && sig.length > 0) {
                __atomic_store_n(&gMescalRelayDeadUntilMs, 0LL, __ATOMIC_RELAXED);
                if (__atomic_fetch_add(&gMescalLogCnt, 1u, __ATOMIC_RELAXED) < 20u) {
                    os_log_error(gLog, "FuxiMescal[%s]: signed %lu B -> %lu B (src=direct-relay)",
                                 getprogname() ?: "?", (unsigned long)payload.length, (unsigned long)sig.length);
                }
                return sig;
            }
        }
    }
    __atomic_store_n(&gMescalRelayDeadUntilMs, fuxi_monotonic_ms() + 5000LL, __ATOMIC_RELAXED);
    if (__atomic_fetch_add(&gMescalLogCnt, 1u, __ATOMIC_RELAXED) < 20u) {
        os_log_error(gLog, "FuxiMescal[%s]: sign failed (%lu B, sapd=%d/%d ani=%d/%d relay=%d/%d)",
                     getprogname() ?: "?", (unsigned long)payload.length,
                     st1, err1, st2, err2, st3, err3);
    }
    return nil;
}

static id fuxi_mescal_promise(id self, SEL _cmd, id data, NSInteger type, id bag) {
    NSData *sig = [data isKindOfClass:NSData.class] ? fuxi_sapd_sign((NSData *)data) : nil;
    Class promiseCls = objc_getClass("AMSPromise");
    if (sig.length > 0 && promiseCls) {
        id promise = ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), sig);
        os_log(gLog, "FuxiAppleID: AMSMescal signaturePromiseFromData(%lu, type=%ld) -> sapd %lu bytes",
               (unsigned long)[(NSData *)data length], (long)type, (unsigned long)sig.length);
        if (promise) return promise;
    }
    os_log(gLog, "FuxiAppleID: AMSMescal signaturePromiseFromData fallback (sapd nil)");
    return ((id (*)(id, SEL, id, NSInteger, id))gOrigMescalPromise)(self, _cmd, data, type, bag);
}

static id fuxi_mescal_sync(id self, SEL _cmd, id data, NSInteger type, id bag, NSError **err) {
    NSData *sig = [data isKindOfClass:NSData.class] ? fuxi_sapd_sign((NSData *)data) : nil;
    if (sig.length > 0) {
        if (err) *err = nil;
        return sig;
    }
    return gOrigMescalSync ? ((id (*)(id, SEL, id, NSInteger, id, NSError **))gOrigMescalSync)(self, _cmd, data, type, bag, err) : nil;
}

static id fuxi_mescal_sess_sign(id self, SEL _cmd, id data, id bag, NSError **err) {
    NSData *sig = [data isKindOfClass:NSData.class] ? fuxi_sapd_sign((NSData *)data) : nil;
    if (sig.length > 0) {
        if (err) *err = nil;
        os_log(gLog, "FuxiAppleID: AMSMescalSession signData(%lu) -> sapd %lu bytes",
               (unsigned long)[(NSData *)data length], (unsigned long)sig.length);
        return sig;
    }
    return ((id (*)(id, SEL, id, id, NSError **))gOrigMescalSessSign)(self, _cmd, data, bag, err);
}

static IMP gOrigMescalFpExchange, gOrigMescalFpVerifySig, gOrigMescalFpVerifyPrime;
static BOOL gHookedMescalFpExchange, gHookedMescalFpVerifySig, gHookedMescalFpVerifyPrime;
static const void *kFuxiFpStubKey = &kFuxiFpStubKey;

typedef id (*FuxiFpInitFn)(__attribute__((ns_consumed)) id, SEL, NSInteger, id, NSError *__autoreleasing *) __attribute__((ns_returns_retained));
typedef id (*FuxiObjcAllocFn)(id, SEL) __attribute__((ns_returns_retained));

__attribute__((ns_returns_retained))
static id fuxi_mescal_fp_init(__attribute__((ns_consumed)) id self, SEL _cmd, NSInteger type, id logKey, NSError *__autoreleasing *err) {
    if (gOrigMescalFpInit) {
        NSError *e = nil;
        id res = ((FuxiFpInitFn)gOrigMescalFpInit)(self, _cmd, type, logKey, &e);
        if (res) {
            if (err) *err = e;
            return res;
        }
    }
    if (err) *err = nil;
    os_log(gLog, "FuxiAppleID: AMSMescalFairPlay init failed -> bare stub signer");
    Class cls = objc_getClass("AMSMescalFairPlay");
    if (!cls) return nil;
    id stub = ((FuxiObjcAllocFn)objc_msgSend)((id)cls, sel_registerName("alloc"));
    if (stub) {
        objc_setAssociatedObject(stub, kFuxiFpStubKey, @YES, OBJC_ASSOCIATION_RETAIN);
    }
    return stub;
}

static id fuxi_mescal_fp_exchange(id self, SEL _cmd, id data, NSError *__autoreleasing *err) {
    if (objc_getAssociatedObject(self, kFuxiFpStubKey) != nil) {
        if (err) {
            *err = [NSError errorWithDomain:@"AMSErrorDomain" code:204
                                   userInfo:@{ NSLocalizedDescriptionKey: @"sapd loopback unavailable" }];
        }
        return nil;
    }
    return gOrigMescalFpExchange ? ((id (*)(id, SEL, id, NSError *__autoreleasing *))gOrigMescalFpExchange)(self, _cmd, data, err) : nil;
}

static BOOL fuxi_mescal_fp_complete(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return YES;
}

static BOOL fuxi_mescal_fp_verify_sig(id self, SEL _cmd, id sig, id data, NSError *__autoreleasing *err) {
    if (objc_getAssociatedObject(self, kFuxiFpStubKey) != nil) {
        if (err) *err = nil;
        return YES;
    }
    return gOrigMescalFpVerifySig ? ((BOOL (*)(id, SEL, id, id, NSError *__autoreleasing *))gOrigMescalFpVerifySig)(self, _cmd, sig, data, err) : NO;
}

static BOOL fuxi_mescal_fp_verify_prime(id self, SEL _cmd, id sig, NSError *__autoreleasing *err) {
    if (objc_getAssociatedObject(self, kFuxiFpStubKey) != nil) {
        if (err) *err = nil;
        return YES;
    }
    return gOrigMescalFpVerifyPrime ? ((BOOL (*)(id, SEL, id, NSError *__autoreleasing *))gOrigMescalFpVerifyPrime)(self, _cmd, sig, err) : NO;
}

static id fuxi_mescal_fp_sign(id self, SEL _cmd, id data, NSError *__autoreleasing *err) {
    NSData *sig = [data isKindOfClass:NSData.class] ? fuxi_sapd_sign((NSData *)data) : nil;
    if (sig.length > 0) {
        if (err) *err = nil;
        os_log(gLog, "FuxiAppleID: AMSMescalFairPlay signData(%lu) -> sapd %lu bytes",
               (unsigned long)[(NSData *)data length], (unsigned long)sig.length);
        return sig;
    }
    if (objc_getAssociatedObject(self, kFuxiFpStubKey) != nil) {
        if (err) {
            *err = [NSError errorWithDomain:@"AMSErrorDomain" code:204
                                   userInfo:@{ NSLocalizedDescriptionKey: @"sapd loopback unavailable" }];
        }
        return nil;
    }
    return gOrigMescalFpSign ? ((id (*)(id, SEL, id, NSError *__autoreleasing *))gOrigMescalFpSign)(self, _cmd, data, err) : nil;
}

static id fuxi_mescal_sess_sign_bag(id self, SEL _cmd, id data, id bag) {
    NSData *sig = [data isKindOfClass:NSData.class] ? fuxi_sapd_sign((NSData *)data) : nil;
    Class promiseCls = objc_getClass("AMSPromise");
    if (sig.length > 0 && promiseCls) {
        id promise = ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), sig);
        os_log(gLog, "FuxiAppleID: AMSMescalSession signData:bag:(%lu) -> sapd %lu bytes",
               (unsigned long)[(NSData *)data length], (unsigned long)sig.length);
        if (promise) return promise;
    }
    return ((id (*)(id, SEL, id, id))gOrigMescalSessSignBag)(self, _cmd, data, bag);
}

static void fuxi_pat_fetch(id self, SEL _cmd, dispatch_queue_t queue, id handler) {
    if (!handler) {
        ((void (*)(id, SEL, dispatch_queue_t, id))gOrigPatFetch)(self, _cmd, queue, handler);
        return;
    }
    struct {
        void *isa;
        int flags, reserved;
        void *invoke;
        struct {
            unsigned long reserved, size;
            void *rest[3];
        } *descriptor;
    } *b = (__bridge decltype(b))handler;
    const char *sig = (b && (b->flags & (1 << 30))) ? (const char *)b->descriptor->rest[(b->flags & (1 << 25)) ? 2 : 0] : NULL;
    if (!sig || strcmp(sig, "v24@?0@\"NSData\"8@\"NSError\"16") != 0) {
        ((void (*)(id, SEL, dispatch_queue_t, id))gOrigPatFetch)(self, _cmd, queue, handler);
        return;
    }
    void (^done)(NSData *, NSError *) = handler;
    NSError *err = [NSError errorWithDomain:@"NSPErrorDomain" code:1 userInfo:@{
        NSLocalizedDescriptionKey: @"Private Access Tokens are not available on this device"
    }];
    dispatch_async(queue ?: dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
        done(nil, err);
    });
}

// ============================================================================
// 5. App Store Catalog / Storefront / Deadlock Guards (Redwood-aligned)
// ============================================================================
static NSString *fuxi_storefront(void) {
    static NSString *sStorefront = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *paths[] = {
            "/private/var/ngpu/storefront.txt",
            "/private/var/hakios_sapd/storefront.txt",
        };
        for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
            NSString *raw = [NSString stringWithContentsOfFile:@(paths[i]) encoding:NSUTF8StringEncoding error:nil];
            if (raw.length > 0) {
                NSString *trimmed = [raw stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
                if (trimmed.length >= 6 && trimmed.length <= 32) {
                    sStorefront = trimmed;
                    break;
                }
            }
        }
        if (!sStorefront) {
            sStorefront = @"143465-19,29"; /* CN zh-Hans default */
        }
    });
    return sStorefront;
}

static bool fuxi_is_appstore_proc(void) {
    const char *p = getprogname();
    return p && !strcmp(p, "AppStore");
}

static bool fuxi_is_accountsd_proc(void) {
    const char *p = getprogname();
    return p && !strcmp(p, "accountsd");
}

static pthread_mutex_t gApiTokenMu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gApiTokenCv = PTHREAD_COND_INITIALIZER;
static char gApiToken[1536] = "";

static int64_t fuxi_monotonic_ms(void) {
    struct timespec ts = {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void fuxi_capture_api_token(NSData *data) {
    if (!data || data.length < 48 || data.length > 512u * 1024u) return;
    NSString *str = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    const char *body = str.UTF8String;
    if (!body) return;
    char best[1536] = "";
    size_t bestLen = 0;
    for (const char *p = body; *p != '\0'; ++p) {
        if (*p == '"') {
            const char *end = strchr(p + 1, '"');
            if (!end) break;
            size_t len = (size_t)(end - p - 1);
            if (len > bestLen && len < sizeof(best)) {
                bestLen = len;
                memcpy(best, p + 1, len);
                best[len] = '\0';
            }
            p = end;
        }
    }
    if (bestLen > 40) {
        pthread_mutex_lock(&gApiTokenMu);
        bool changed = (strcmp(gApiToken, best) != 0);
        if (changed) {
            strlcpy(gApiToken, best, sizeof(gApiToken));
            pthread_cond_broadcast(&gApiTokenCv);
        }
        pthread_mutex_unlock(&gApiTokenMu);
        if (changed) {
            os_log(gLog, "FuxiAppleID: captured storefront apiToken (%zu chars)", bestLen);
        }
    }
}

static id fuxi_make_media_token(void) {
    Class tokCls = objc_getClass("AMSMediaToken");
    if (!tokCls) return nil;
    char buf[1536] = "";
    pthread_mutex_lock(&gApiTokenMu);
    strlcpy(buf, gApiToken, sizeof(buf));
    pthread_mutex_unlock(&gApiTokenMu);
    NSString *tokStr = buf[0] ? [NSString stringWithUTF8String:buf] : @"fuxi-media-token";
    NSDate *exp = [NSDate dateWithTimeIntervalSinceNow:36000.0];
    typedef id (*FuxiMediaTokInitFn)(__attribute__((ns_consumed)) id, SEL, id, id, double, BOOL) __attribute__((ns_returns_retained));
    id alloc = ((FuxiObjcAllocFn)objc_msgSend)((id)tokCls, sel_registerName("alloc"));
    if (!alloc) return nil;
    return ((FuxiMediaTokInitFn)objc_msgSend)(alloc, sel_registerName("initWithString:expirationDate:lifetime:valid:"),
                                              tokStr, exp, 36000.0, YES);
}

static IMP gOrigStorefront, gOrigStorefrontMedia, gOrigCachedStorefront;
static IMP gOrigBagSfFixed, gOrigBagSfActive, gOrigSharedFpDevType;
static IMP gOrigAcctForMedia, gOrigUpdateSf, gOrigAddCookies4;
static IMP gOrigMReqInitURL, gOrigMReqSetURL, gOrigSessCreate;
static IMP gOrigFetchMediaToken, gOrigResultData, gOrigShimBagValPriv;
static IMP gOrigReversePushEnabled, gOrigShouldEnableRP;
static BOOL gHookedStorefront, gHookedStorefrontMedia, gHookedCachedStorefront;
static BOOL gHookedBagSfFixed, gHookedBagSfActive, gHookedSharedFpDevType;
static BOOL gHookedAcctForMedia, gHookedUpdateSf, gHookedAddCookies4;
static BOOL gHookedMReqInitURL, gHookedMReqSetURL, gHookedSessCreate;
static BOOL gHookedFetchMediaToken, gHookedResultData, gHookedShimBagValPriv;
static BOOL gHookedRemoteSignDef, gHookedRemoteSignEnc;
static BOOL gHookedReversePushEnabled, gHookedShouldEnableRP;

static id fuxi_store_ams_storefront(id self, SEL _cmd) {
    id was = gOrigStorefront ? ((id (*)(id, SEL))gOrigStorefront)(self, _cmd) : nil;
    return was ?: fuxi_storefront();
}
static id fuxi_store_ams_storefront_media(id self, SEL _cmd, id mediaType) {
    id was = gOrigStorefrontMedia ? ((id (*)(id, SEL, id))gOrigStorefrontMedia)(self, _cmd, mediaType) : nil;
    return was ?: fuxi_storefront();
}
static id fuxi_store_cached_storefront(id self, SEL _cmd) {
    id was = gOrigCachedStorefront ? ((id (*)(id, SEL))gOrigCachedStorefront)(self, _cmd) : nil;
    return was ?: fuxi_storefront();
}
static id fuxi_store_bag_sf_fixed(id self, SEL _cmd, id mediaType) {
    id was = gOrigBagSfFixed ? ((id (*)(id, SEL, id))gOrigBagSfFixed)(self, _cmd, mediaType) : nil;
    return was ?: fuxi_storefront();
}
static id fuxi_store_bag_sf_active(id self, SEL _cmd, id mediaType) {
    id was = gOrigBagSfActive ? ((id (*)(id, SEL, id))gOrigBagSfActive)(self, _cmd, mediaType) : nil;
    return was ?: fuxi_storefront();
}
static id fuxi_store_shared_fp_devtype(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return fuxi_is_accountsd_proc() ? nil : @"FUXI-STORE-CLIENT";
}
static BOOL fuxi_store_no_remote_signing(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return NO;
}
static NSInteger fuxi_store_reverse_push_enabled(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return 0;
}
static id fuxi_store_should_enable_rp(id self, SEL _cmd, id task) {
    Class promiseCls = objc_getClass("AMSPromise");
    Class boolCls = objc_getClass("AMSBoolean");
    if (promiseCls && boolCls) {
        id noObj = ((id (*)(id, SEL, BOOL))objc_msgSend)((id)boolCls, sel_registerName("booleanWithBool:"), NO);
        id p = noObj ? ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), noObj) : nil;
        if (p) return p;
    }
    return gOrigShouldEnableRP ? ((id (*)(id, SEL, id))gOrigShouldEnableRP)(self, _cmd, task) : nil;
}

static id fuxi_acct_continue_block(id self, SEL _cmd, id block) {
    (void)_cmd;
    if (block) {
        void (^cb)(id, id) = (void (^)(id, id))block;
        cb(self, nil);
    }
    Class promiseCls = objc_getClass("AMSPromise");
    return promiseCls ? ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), nil) : nil;
}

static void fuxi_teach_account_promise(void) {
    static int done = 0;
    if (__atomic_load_n(&done, __ATOMIC_ACQUIRE)) return;
    Class acctCls = objc_getClass("ACAccount");
    if (!acctCls) return;
    if (__atomic_exchange_n(&done, 1, __ATOMIC_ACQ_REL) != 0) return;
    if (!class_getInstanceMethod(acctCls, sel_registerName("continueWithBlock:"))) {
        class_addMethod(acctCls, sel_registerName("continueWithBlock:"), (IMP)fuxi_acct_continue_block, "@@:@?");
    }
    if (!class_getInstanceMethod(acctCls, sel_registerName("thenWithBlock:"))) {
        class_addMethod(acctCls, sel_registerName("thenWithBlock:"), (IMP)fuxi_acct_continue_block, "@@:@?");
    }
}

static id fuxi_store_acct_for_media(id self, SEL _cmd, id mediaType, BOOL updateSf) {
    // amsaccountsd re-enters this swizzle from ams_localiTunesAccount and the original IMP.
    // Unguarded recursion walks off the stack (SIGBUS). The thread-local depth returns to
    // the original IMP on re-entry and only the outermost call runs the local-account fast path.
    static __thread int fuxi_acct_media_depth = 0;
    if (fuxi_acct_media_depth) {
        return gOrigAcctForMedia ? ((id (*)(id, SEL, id, BOOL))gOrigAcctForMedia)(self, _cmd, mediaType, updateSf) : nil;
    }
    fuxi_acct_media_depth = 1;
    fuxi_teach_account_promise();
    SEL localSel = sel_registerName("ams_localiTunesAccount");
    id local = [self respondsToSelector:localSel] ? ((id (*)(id, SEL))objc_msgSend)(self, localSel) : nil;
    Class promiseCls = objc_getClass("AMSPromise");
    id result = nil;
    if (local && promiseCls) {
        result = ((id (*)(id, SEL, id))objc_msgSend)((id)promiseCls, sel_registerName("promiseWithResult:"), local);
    } else {
        result = gOrigAcctForMedia ? ((id (*)(id, SEL, id, BOOL))gOrigAcctForMedia)(self, _cmd, mediaType, updateSf) : nil;
    }
    fuxi_acct_media_depth = 0;
    return result;
}

static id fuxi_store_update_sf(id self, SEL _cmd, id account) {
    Class bpCls = objc_getClass("AMSBinaryPromise");
    if (bpCls) {
        return ((id (*)(id, SEL))objc_msgSend)((id)bpCls, sel_registerName("promiseWithSuccess"));
    }
    return gOrigUpdateSf ? ((id (*)(id, SEL, id))gOrigUpdateSf)(self, _cmd, account) : nil;
}

static void fuxi_store_add_cookies4(id self, SEL _cmd, id account, id client, id bag, BOOL cleanup) {
    if (!account) return;
    SEL localSel = sel_registerName("ams_isLocalAccount");
    if ([account respondsToSelector:localSel] && ((BOOL (*)(id, SEL))objc_msgSend)(account, localSel)) {
        return;
    }
    if (gOrigAddCookies4) {
        ((void (*)(id, SEL, id, id, id, BOOL))gOrigAddCookies4)(self, _cmd, account, client, bag, cleanup);
    }
}

static void fuxi_apply_store_req_flags(id req, NSURL *url) {
    if (!req) return;
    SEL ssoSel = sel_registerName("set_preventsAppSSO:");
    if ([req respondsToSelector:ssoSel]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(req, ssoSel, YES);
    }
    NSString *host = url.host;
    if (host && ([host containsString:@"amp-api"] || [host containsString:@"mzstatic.com"])) {
        SEL h3Sel = sel_registerName("setAssumesHTTP3Capable:");
        if ([req respondsToSelector:h3Sel]) {
            ((void (*)(id, SEL, BOOL))objc_msgSend)(req, h3Sel, NO);
        }
    }
}

typedef id (*FuxiMReqInitFn)(__attribute__((ns_consumed)) id, SEL, NSURL *, NSURLRequestCachePolicy, NSTimeInterval) __attribute__((ns_returns_retained));

__attribute__((ns_returns_retained))
static id fuxi_store_mreq_init_url(__attribute__((ns_consumed)) id self, SEL _cmd, NSURL *url,
                                   NSURLRequestCachePolicy policy, NSTimeInterval timeout) {
    id r = gOrigMReqInitURL ? ((FuxiMReqInitFn)gOrigMReqInitURL)(self, _cmd, url, policy, timeout) : nil;
    fuxi_apply_store_req_flags(r, url);
    return r;
}

static void fuxi_store_mreq_set_url(id self, SEL _cmd, NSURL *url) {
    if (gOrigMReqSetURL) {
        ((void (*)(id, SEL, NSURL *))gOrigMReqSetURL)(self, _cmd, url);
    }
    fuxi_apply_store_req_flags(self, url);
}

static void fuxi_store_sess_create(id self, SEL _cmd, id req, unsigned long long sp, id activity, id h1, id h2) {
    NSURL *u = [req respondsToSelector:@selector(URL)] ? ((NSURL *(*)(id, SEL))objc_msgSend)(req, @selector(URL)) : nil;
    NSString *us = u.absoluteString;
    bool wantApiTok = (us && [us containsString:@"apiToken"]);
    if (wantApiTok && h2) {
        void (^origDone)(id, id) = [(void (^)(id, id))h2 copy];
        void (^wrapped)(id, id) = ^(id result, id error) {
            if (result && [result respondsToSelector:sel_registerName("data")]) {
                NSData *d = ((NSData *(*)(id, SEL))objc_msgSend)(result, sel_registerName("data"));
                fuxi_capture_api_token(d);
            }
            origDone(result, error);
        };
        if (gOrigSessCreate) {
            ((void (*)(id, SEL, id, unsigned long long, id, id, id))gOrigSessCreate)(self, _cmd, req, sp, activity, h1, wrapped);
        }
        return;
    }
    if (gOrigSessCreate) {
        ((void (*)(id, SEL, id, unsigned long long, id, id, id))gOrigSessCreate)(self, _cmd, req, sp, activity, h1, h2);
    }
}

static id fuxi_store_fetch_media_token(id self, SEL _cmd) {
    if (!gOrigFetchMediaToken) return nil;
    if (!fuxi_is_appstore_proc()) {
        return ((id (*)(id, SEL))gOrigFetchMediaToken)(self, _cmd);
    }
    Class mutCls = objc_getClass("AMSMutablePromise");
    id ours = mutCls ? [[mutCls alloc] init] : nil;
    id real = ((id (*)(id, SEL))gOrigFetchMediaToken)(self, _cmd);
    if (!ours || !real || ![real respondsToSelector:sel_registerName("addFinishBlock:")]) {
        return real;
    }
    void (^finishBlock)(id, id) = ^(id result, id error) {
        SEL finSel = sel_registerName("isFinished");
        if ([ours respondsToSelector:finSel] && ((BOOL (*)(id, SEL))objc_msgSend)(ours, finSel)) return;
        if (result) {
            ((void (*)(id, SEL, id))objc_msgSend)(ours, sel_registerName("finishWithResult:"), result);
        } else {
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
                int64_t endMs = fuxi_monotonic_ms() + 12000LL;
                pthread_mutex_lock(&gApiTokenMu);
                while (gApiToken[0] == '\0') {
                    int64_t remMs = endMs - fuxi_monotonic_ms();
                    if (remMs <= 0LL) break;
                    struct timespec rel = { (time_t)(remMs / 1000LL), (long)((remMs % 1000LL) * 1000000LL) };
                    if (pthread_cond_timedwait_relative_np(&gApiTokenCv, &gApiTokenMu, &rel) != 0) break;
                }
                pthread_mutex_unlock(&gApiTokenMu);
                if (!([ours respondsToSelector:finSel] && ((BOOL (*)(id, SEL))objc_msgSend)(ours, finSel))) {
                    id made = fuxi_make_media_token();
                    if (made) {
                        ((void (*)(id, SEL, id))objc_msgSend)(ours, sel_registerName("finishWithResult:"), made);
                    } else if ([ours respondsToSelector:sel_registerName("finishWithError:")]) {
                        NSError *ferr = [error isKindOfClass:NSError.class]
                            ? (NSError *)error
                            : [NSError errorWithDomain:@"AMSErrorDomain" code:301
                                              userInfo:@{ NSLocalizedDescriptionKey: @"media token unavailable" }];
                        ((void (*)(id, SEL, id))objc_msgSend)(ours, sel_registerName("finishWithError:"), ferr);
                    }
                }
            });
        }
    };
    ((void (*)(id, SEL, id))objc_msgSend)(real, sel_registerName("addFinishBlock:"), finishBlock);
    return ours;
}

static int fuxi_fix_icons_walk(id obj, int depth) {
    if (!obj || depth >= 32) return 0;
    int changed = 0;
    if ([obj isKindOfClass:NSDictionary.class]) {
        static NSString *const iconKeys[4] = {
            @"iconArtwork", @"customIconArtwork", @"circularIconArtwork", @"ovalIconArtwork"
        };
        static NSString *const artKeys[4] = {
            @"artwork", @"customArtwork", @"circularArtwork", @"ovalArtwork"
        };
        NSDictionary *dict = (NSDictionary *)obj;
        for (int i = 0; i < 4; ++i) {
            id ia = dict[iconKeys[i]];
            id aw = dict[artKeys[i]];
            if ([ia isKindOfClass:NSMutableDictionary.class] && [aw isKindOfClass:NSDictionary.class]) {
                id iau = ((NSDictionary *)ia)[@"url"];
                id awu = ((NSDictionary *)aw)[@"url"];
                if ([iau isKindOfClass:NSString.class] && [awu isKindOfClass:NSString.class] &&
                    [(NSString *)iau containsString:@"Placeholder.mill"] &&
                    ![(NSString *)awu containsString:@"Placeholder.mill"]) {
                    ((NSMutableDictionary *)ia)[@"url"] = awu;
                    changed++;
                }
            }
        }
        for (id val in dict.allValues) {
            changed += fuxi_fix_icons_walk(val, depth + 1);
        }
    } else if ([obj isKindOfClass:NSArray.class]) {
        for (id item in (NSArray *)obj) {
            changed += fuxi_fix_icons_walk(item, depth + 1);
        }
    }
    return changed;
}

static id fuxi_store_result_data(id self, SEL _cmd) {
    if (!gOrigResultData) return nil;
    id raw = ((id (*)(id, SEL))gOrigResultData)(self, _cmd);
    if (!fuxi_is_appstore_proc() || ![raw isKindOfClass:NSData.class]) return raw;
    NSData *data = (NSData *)raw;
    static char kIconCacheKey;
    id cached = objc_getAssociatedObject(self, &kIconCacheKey);
    if (cached) return (cached == NSNull.null) ? data : cached;
    id resp = [self respondsToSelector:@selector(response)] ? ((id (*)(id, SEL))objc_msgSend)(self, @selector(response)) : nil;
    NSURL *u = [resp respondsToSelector:@selector(URL)] ? ((NSURL *(*)(id, SEL))objc_msgSend)(resp, @selector(URL)) : nil;
    NSString *us = u.absoluteString;
    NSData *patched = nil;
    if (us && [us containsString:@"amp-api"] &&
        data.length >= 16u && data.length <= 4u * 1024u * 1024u &&
        memmem(data.bytes, data.length, "Placeholder.mill", 16u) != NULL) {
        NSError *err = nil;
        id root = [NSJSONSerialization JSONObjectWithData:data options:NSJSONReadingMutableContainers error:&err];
        if (root && fuxi_fix_icons_walk(root, 0) > 0) {
            patched = [NSJSONSerialization dataWithJSONObject:root options:0 error:&err];
        }
    }
    objc_setAssociatedObject(self, &kIconCacheKey, patched ? (id)patched : NSNull.null, OBJC_ASSOCIATION_RETAIN);
    return patched ?: data;
}

static id fuxi_bag_value_for_key_priv(id self, SEL _cmd, id key, NSUInteger valueType) {
    id r = gOrigShimBagValPriv ? ((id (*)(id, SEL, id, NSUInteger))gOrigShimBagValPriv)(self, _cmd, key, valueType) : nil;
    if (valueType == 0 && [key isKindOfClass:NSString.class] && [key isEqualToString:@"absinthe-requests"] && fuxi_bag_missing(r)) {
        id frozen = fuxi_frozen_bag_value(key, valueType);
        if (frozen) return frozen;
    }
    return r;
}

// ============================================================================
// 4B. iCloud Extended Alignment: LakituRequest, AALoginDelegates/AccountRequest,
//     AKAppleIDSession sync, cdpd non-SEP guard, cloudd Persona + C2 HTTP/3,
//     and Settings Clean Sign-Out + IDSSignInController 5s anti-hang
// ============================================================================
static IMP gOrigAaLoginDelUrlReq, gOrigAaLoginAcctUrlReq, gOrigLakituUrlReq, gOrigAkSyncHdrsForReq;
static BOOL gHookedAaLoginDelUrlReq, gHookedAaLoginAcctUrlReq, gHookedLakituUrlReq, gHookedAkSyncHdrsForReq;

static NSURLRequest *fuxi_align_subclass_url_req(IMP orig, id self, SEL _cmd, const char *tag) {
    NSURLRequest *req = orig ? ((NSURLRequest *(*)(id, SEL))orig)(self, _cmd) : nil;
    if (!req || !req.URL || ![req isKindOfClass:NSURLRequest.class]) return req;
    if (fuxi_proc_wants_icloud_align() && fuxi_url_is_icloud_for_proc(req.URL)) {
        NSMutableURLRequest *mreq = [req isKindOfClass:NSMutableURLRequest.class]
            ? (NSMutableURLRequest *)req : [req mutableCopy];
        fuxi_align_icloud_mreq(mreq);
        os_log(gLog, "FuxiAppleID: %{public}s aligned %{public}@", tag, mreq.URL.host ?: @"");
        return mreq;
    }
    return req;
}

static NSURLRequest *fuxi_aa_login_delegates_url_req(id self, SEL _cmd) {
    return fuxi_align_subclass_url_req(gOrigAaLoginDelUrlReq, self, _cmd, "AALoginDelegatesRequest");
}

static NSURLRequest *fuxi_aa_login_acct_url_req(id self, SEL _cmd) {
    return fuxi_align_subclass_url_req(gOrigAaLoginAcctUrlReq, self, _cmd, "AALoginAccountRequest");
}

static NSURLRequest *fuxi_lakitu_url_req(id self, SEL _cmd) {
    return fuxi_align_subclass_url_req(gOrigLakituUrlReq, self, _cmd, "LakituRequest");
}

static NSDictionary *fuxi_ak_sync_hdrs_for_req(id self, SEL _cmd, NSURLRequest *req) {
    NSDictionary *origHdrs = gOrigAkSyncHdrsForReq
        ? ((NSDictionary *(*)(id, SEL, NSURLRequest *))gOrigAkSyncHdrsForReq)(self, _cmd, req) : nil;
    NSURL *reqUrl = [req isKindOfClass:NSURLRequest.class] ? req.URL : nil;
    if (!fuxi_proc_wants_icloud_align() || !fuxi_url_is_icloud_for_proc(reqUrl)) {
        return origHdrs;
    }
    NSDictionary *ani = fuxi_fetch_anisette();
    if (!ani) return origHdrs;
    NSMutableDictionary *m = [origHdrs isKindOfClass:NSDictionary.class]
        ? [origHdrs mutableCopy] : [NSMutableDictionary dictionary];
    fuxi_patch_gsa_header_dict(m, ani, NO, YES);
    return [m copy];
}

/* ---- cdpd non-SEP interactive CDP/Octagon guard (cdpd only) ---- */
static BOOL fuxi_cdpd_guard_enabled(void) {
    int fd = open("/private/var/db/fuxi-redwood-adi/cdpd_guard.txt", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return YES;
    char buf[16] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n > 0 && buf[0] == '0') return NO;
    return YES;
}

static IMP gOrigCdpdHandleState, gOrigCdpdRepairCdp, gOrigCdpdRepairPdp;
static IMP gOrigCdpdShouldRepair, gOrigCdpdShouldAuthRepair, gOrigCdpdShouldSilentEscrow;
static IMP gOrigCdpdPostFollowUp, gOrigCdpdFuPostItem, gOrigCdpdAllowEnroll;
static BOOL gHookedCdpdHandleState, gHookedCdpdRepairCdp, gHookedCdpdRepairPdp;
static BOOL gHookedCdpdShouldRepair, gHookedCdpdShouldAuthRepair, gHookedCdpdShouldSilentEscrow;
static BOOL gHookedCdpdPostFollowUp, gHookedCdpdFuPostItem, gHookedCdpdAllowEnroll;
static IMP gOrigAaFuPostComp, gOrigAaFuPostErr, gOrigAaFuPostAcctComp, gOrigAcdRenewCreds;
static BOOL gHookedAaFuPostComp, gHookedAaFuPostErr, gHookedAaFuPostAcctComp, gHookedAcdRenewCreds;

static void fuxi_cdpd_handle_state(id self, SEL _cmd, id ctx, id uiProvider, void (^completion)(BOOL, BOOL, NSError *)) {
    if (uiProvider != nil && fuxi_cdpd_guard_enabled()) {
        os_log_error(gLog, "FuxiAppleID[cdpd]: short-circuit interactive handleCloudDataProtectionState");
        if (completion) {
            void (^cb)(BOOL, BOOL, NSError *) = [completion copy];
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ cb(YES, NO, nil); });
        }
        return;
    }
    if (gOrigCdpdHandleState) ((void (*)(id, SEL, id, id, void (^)(BOOL, BOOL, NSError *)))gOrigCdpdHandleState)(self, _cmd, ctx, uiProvider, completion);
}

static void fuxi_cdpd_repair_cdp(id self, SEL _cmd, id ctx, id uiProvider, void (^completion)(BOOL, NSError *)) {
    if (uiProvider != nil && fuxi_cdpd_guard_enabled()) {
        os_log_error(gLog, "FuxiAppleID[cdpd]: short-circuit interactive repairCloudDataProtectionState");
        if (completion) {
            void (^cb)(BOOL, NSError *) = [completion copy];
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ cb(YES, nil); });
        }
        return;
    }
    if (gOrigCdpdRepairCdp) ((void (*)(id, SEL, id, id, void (^)(BOOL, NSError *)))gOrigCdpdRepairCdp)(self, _cmd, ctx, uiProvider, completion);
}

static void fuxi_cdpd_repair_pdp(id self, SEL _cmd, id ctx, id uiProvider, void (^completion)(BOOL, NSError *)) {
    if (uiProvider != nil && fuxi_cdpd_guard_enabled()) {
        os_log_error(gLog, "FuxiAppleID[cdpd]: short-circuit interactive repairPDPState");
        if (completion) {
            void (^cb)(BOOL, NSError *) = [completion copy];
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ cb(YES, nil); });
        }
        return;
    }
    if (gOrigCdpdRepairPdp) ((void (*)(id, SEL, id, id, void (^)(BOOL, NSError *)))gOrigCdpdRepairPdp)(self, _cmd, ctx, uiProvider, completion);
}

static void fuxi_cdpd_should_repair(id self, SEL _cmd, id ctx, BOOL forceFetch, void (^completion)(BOOL, NSError *)) {
    if (fuxi_cdpd_guard_enabled()) {
        if (completion) {
            void (^cb)(BOOL, NSError *) = [completion copy];
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ cb(NO, nil); });
        }
        return;
    }
    if (gOrigCdpdShouldRepair) ((void (*)(id, SEL, id, BOOL, void (^)(BOOL, NSError *)))gOrigCdpdShouldRepair)(self, _cmd, ctx, forceFetch, completion);
}

static void fuxi_cdpd_should_auth_repair(id self, SEL _cmd, id ctx, BOOL forceFetch, void (^completion)(BOOL, NSError *)) {
    if (fuxi_cdpd_guard_enabled()) {
        if (completion) {
            void (^cb)(BOOL, NSError *) = [completion copy];
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ cb(NO, nil); });
        }
        return;
    }
    if (gOrigCdpdShouldAuthRepair) ((void (*)(id, SEL, id, BOOL, void (^)(BOOL, NSError *)))gOrigCdpdShouldAuthRepair)(self, _cmd, ctx, forceFetch, completion);
}

static void fuxi_cdpd_should_silent_escrow(id self, SEL _cmd, id ctx, BOOL usingCache, void (^completion)(BOOL, NSError *)) {
    if (fuxi_cdpd_guard_enabled()) {
        if (completion) {
            void (^cb)(BOOL, NSError *) = [completion copy];
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ cb(NO, nil); });
        }
        return;
    }
    if (gOrigCdpdShouldSilentEscrow) ((void (*)(id, SEL, id, BOOL, void (^)(BOOL, NSError *)))gOrigCdpdShouldSilentEscrow)(self, _cmd, ctx, usingCache, completion);
}

static void fuxi_cdpd_post_followup(id self, SEL _cmd, id fctx, void (^completion)(BOOL, NSError *)) {
    if (fuxi_cdpd_guard_enabled()) {
        if (completion) {
            void (^cb)(BOOL, NSError *) = [completion copy];
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ cb(YES, nil); });
        }
        return;
    }
    if (gOrigCdpdPostFollowUp) ((void (*)(id, SEL, id, void (^)(BOOL, NSError *)))gOrigCdpdPostFollowUp)(self, _cmd, fctx, completion);
}

static BOOL fuxi_cdpd_fu_post_item(id self, SEL _cmd, id fctx, NSError **error) {
    if (fuxi_cdpd_guard_enabled()) {
        static uint32_t sLogCnt = 0;
        if (__atomic_fetch_add(&sLogCnt, 1u, __ATOMIC_RELAXED) < 8u) {
            os_log_error(gLog, "FuxiAppleID[cdpd]: CDPDFollowUpController postFollowUpItemForContext suppressed (clearFollowUp untouched)");
        }
        if (error != NULL) *error = nil;
        return YES;
    }
    return gOrigCdpdFuPostItem ? ((BOOL (*)(id, SEL, id, NSError **))gOrigCdpdFuPostItem)(self, _cmd, fctx, error) : NO;
}

static BOOL fuxi_cdpd_allow_enroll(id self, SEL _cmd) {
    if (fuxi_cdpd_guard_enabled()) return NO;
    return gOrigCdpdAllowEnroll ? ((BOOL (*)(id, SEL))gOrigCdpdAllowEnroll)(self, _cmd) : NO;
}

static void fuxi_sanitize_diag_token(const char *raw, char *out, size_t cap) {
    if (out == NULL || cap == 0u) return;
    out[0] = '\0';
    if (raw == NULL) return;
    size_t j = 0u;
    for (size_t i = 0u; raw[i] != '\0' && j + 1u < cap; i++) {
        unsigned char c = (unsigned char)raw[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || c == ':') {
            out[j++] = (char)c;
        }
    }
    out[j] = '\0';
}

static void fuxi_log_followup_diag(const char *tag, id ident) {
    static uint32_t sFuLogCnt = 0;
    if (__atomic_fetch_add(&sFuLogCnt, 1u, __ATOMIC_RELAXED) >= 64u) return;
    char sid[96];
    sid[0] = '\0';
    if ([ident isKindOfClass:NSString.class]) {
        fuxi_sanitize_diag_token([(NSString *)ident UTF8String], sid, sizeof(sid));
    }
    os_log_error(gLog, "FuxiAppleID[%{public}s]: %{public}s id=%{public}s",
                 getprogname() ?: "?", tag ?: "AAFollowUp", sid[0] ? sid : "none");
}

static void fuxi_aa_fu_post_comp(id self, SEL _cmd, id ident, id userInfo, id completion) {
    fuxi_log_followup_diag("AAFollowUpPost", ident);
    if (gOrigAaFuPostComp) ((void (*)(id, SEL, id, id, id))gOrigAaFuPostComp)(self, _cmd, ident, userInfo, completion);
}

static BOOL fuxi_aa_fu_post_err(id self, SEL _cmd, id ident, id userInfo, NSError **error) {
    fuxi_log_followup_diag("AAFollowUpPostSync", ident);
    return gOrigAaFuPostErr ? ((BOOL (*)(id, SEL, id, id, NSError **))gOrigAaFuPostErr)(self, _cmd, ident, userInfo, error) : NO;
}

static void fuxi_aa_fu_post_acct_comp(id self, SEL _cmd, id ident, id account, id userInfo, id completion) {
    fuxi_log_followup_diag("AAFollowUpPostAcct", ident);
    if (gOrigAaFuPostAcctComp) ((void (*)(id, SEL, id, id, id, id))gOrigAaFuPostAcctComp)(self, _cmd, ident, account, userInfo, completion);
}

static void fuxi_acd_renew_creds(id self, SEL _cmd, id account, id options, id completion) {
    static uint32_t sRenewLogCnt = 0;
    if (__atomic_fetch_add(&sRenewLogCnt, 1u, __ATOMIC_RELAXED) < 64u) {
        char stype[64] = "";
        char sclient[64] = "";
        if (account != nil && [account respondsToSelector:@selector(accountType)]) {
            id at = ((id (*)(id, SEL))objc_msgSend)(account, @selector(accountType));
            if (at != nil && [at respondsToSelector:@selector(identifier)]) {
                id tid = ((id (*)(id, SEL))objc_msgSend)(at, @selector(identifier));
                if ([tid isKindOfClass:NSString.class]) {
                    fuxi_sanitize_diag_token([(NSString *)tid UTF8String], stype, sizeof(stype));
                }
            }
        }
        if ([self respondsToSelector:@selector(client)]) {
            id cli = ((id (*)(id, SEL))objc_msgSend)(self, @selector(client));
            if (cli != nil && [cli respondsToSelector:@selector(bundleID)]) {
                id bid = ((id (*)(id, SEL))objc_msgSend)(cli, @selector(bundleID));
                if ([bid isKindOfClass:NSString.class]) {
                    fuxi_sanitize_diag_token([(NSString *)bid UTF8String], sclient, sizeof(sclient));
                }
            }
        }
        int force = 0;
        if ([options isKindOfClass:NSDictionary.class]) {
            id fv = [(NSDictionary *)options objectForKey:@"ACRenewCredentialsShouldForceKey"];
            if ([fv respondsToSelector:@selector(boolValue)]) force = [(id)fv boolValue] ? 1 : 0;
        }
        os_log_error(gLog, "FuxiAppleID[accountsd]: ACRenewCreds client=%{public}s type=%{public}s force=%d",
                     sclient[0] ? sclient : "unknown", stype[0] ? stype : "unknown", force);
    }
    if (gOrigAcdRenewCreds) ((void (*)(id, SEL, id, id, id))gOrigAcdRenewCreds)(self, _cmd, account, options, completion);
}

/* ---- cloudd Dual-Persona normalization & C2RequestOptions alignment/HTTP3 opt-out ---- */
static pthread_mutex_t gClouddMu = PTHREAD_MUTEX_INITIALIZER;
static char gClouddRealPersona[64] = "";
static NSUInteger gClouddRealPersonaType = 1u;
static BOOL gClouddPersonaResolved = NO;
static __thread int tInClouddPersonaResolve = 0;

static BOOL fuxi_is_legacy_synth_persona(const char *s) {
    return s != NULL && strcasecmp(s, "11111111-1111-4111-8111-000000000501") == 0;
}

static BOOL fuxi_host_disable_http3(NSString *host) {
    if (![host isKindOfClass:NSString.class] || !host.length) return NO;
    NSString *lh = host.lowercaseString;
    return [lh isEqualToString:@"icloud-content.com"] || [lh hasSuffix:@".icloud-content.com"] ||
           [lh isEqualToString:@"icloud-content.com.cn"] || [lh hasSuffix:@".icloud-content.com.cn"];
}

static NSString *fuxi_cloudd_normalize_persona(id maybeStr, NSUInteger *typeOut) {
    if (![maybeStr isKindOfClass:NSString.class]) return maybeStr;
    NSString *s = (NSString *)maybeStr;
    if (!fuxi_is_legacy_synth_persona(s.UTF8String)) return s;
    char cached[64] = "";
    NSUInteger cachedType = 1u;
    BOOL ready = NO;
    pthread_mutex_lock(&gClouddMu);
    if (gClouddPersonaResolved && gClouddRealPersona[0]) {
        strlcpy(cached, gClouddRealPersona, sizeof(cached));
        cachedType = gClouddRealPersonaType;
        ready = YES;
    }
    pthread_mutex_unlock(&gClouddMu);
    if (!ready && tInClouddPersonaResolve == 0) {
        tInClouddPersonaResolve++;
        NSString *found = nil;
        NSUInteger ftype = 1u;
        Class ckpCls = objc_getClass("CKPersona");
        if (ckpCls) {
            SEL sels[2] = { sel_registerName("launchPersona"), sel_registerName("currentPersona") };
            for (int i = 0; i < 2 && !found; ++i) {
                if (![(id)ckpCls respondsToSelector:sels[i]]) continue;
                id p = ((id (*)(id, SEL))objc_msgSend)((id)ckpCls, sels[i]);
                if (!p || ![p respondsToSelector:sel_registerName("identifier")]) continue;
                if ([p respondsToSelector:sel_registerName("isDataSeparated")] &&
                    ((NSInteger (*)(id, SEL))objc_msgSend)(p, sel_registerName("isDataSeparated")) == 1) continue;
                id pid = ((id (*)(id, SEL))objc_msgSend)(p, sel_registerName("identifier"));
                if ([pid isKindOfClass:NSString.class] && [(NSString *)pid length] > 0 &&
                    !fuxi_is_legacy_synth_persona([(NSString *)pid UTF8String])) {
                    found = (NSString *)pid;
                    if ([p respondsToSelector:sel_registerName("type")]) {
                        ftype = ((NSUInteger (*)(id, SEL))objc_msgSend)(p, sel_registerName("type"));
                    }
                }
            }
        }
        if (!found) {
            Class umCls = objc_getClass("UMUserPersonaAttributes");
            SEL attrSel = sel_registerName("personaAttributesForPersonaType:");
            if (umCls && [(id)umCls respondsToSelector:attrSel]) {
                id attrs = ((id (*)(id, SEL, NSUInteger))objc_msgSend)((id)umCls, attrSel, 0u);
                if (attrs && [attrs respondsToSelector:sel_registerName("userPersonaUniqueString")]) {
                    id pid = ((id (*)(id, SEL))objc_msgSend)(attrs, sel_registerName("userPersonaUniqueString"));
                    if ([pid isKindOfClass:NSString.class] && [(NSString *)pid length] > 0 &&
                        !fuxi_is_legacy_synth_persona([(NSString *)pid UTF8String])) {
                        found = (NSString *)pid;
                    }
                }
            }
        }
        tInClouddPersonaResolve--;
        const char *finalStr = (found.length > 0) ? found.UTF8String : "FEEDEEEE-DDDD-CCCC-BBBB-0000000001F5";
        pthread_mutex_lock(&gClouddMu);
        if (!gClouddPersonaResolved) {
            strlcpy(gClouddRealPersona, finalStr, sizeof(gClouddRealPersona));
            gClouddRealPersonaType = ftype ?: 1u;
            gClouddPersonaResolved = YES;
        }
        strlcpy(cached, gClouddRealPersona, sizeof(cached));
        cachedType = gClouddRealPersonaType;
        pthread_mutex_unlock(&gClouddMu);
    } else if (!ready) {
        strlcpy(cached, "FEEDEEEE-DDDD-CCCC-BBBB-0000000001F5", sizeof(cached));
    }
    if (typeOut) *typeOut = cachedType;
    return [NSString stringWithUTF8String:cached] ?: s;
}

typedef id (*FuxiCkpInitIdTypeFn)(__attribute__((ns_consumed)) id, SEL, NSString *, NSUInteger) __attribute__((ns_returns_retained));
typedef id (*FuxiC2CopyDecorateFn)(id, SEL, id) __attribute__((ns_returns_retained));
static IMP gOrigCkpWithIdErr, gOrigUmAttrStr, gOrigUmAttrStrErr, gOrigCkdAcctPrimaryPersona;
static FuxiCkpInitIdTypeFn gOrigCkpInitIdType;
static IMP gOrigC2SessCfgName, gOrigC2DecorateTask;
static FuxiC2CopyDecorateFn gOrigC2CopyDecorateReq;
static BOOL gHookedCkpWithIdErr, gHookedCkpInitIdType, gHookedUmAttrStr, gHookedUmAttrStrErr, gHookedCkdAcctPrimaryPersona;
static BOOL gHookedC2SessCfgName, gHookedC2CopyDecorateReq, gHookedC2DecorateTask;

static id fuxi_ckp_with_id_err(id self, SEL _cmd, NSString *identifier, NSError *__autoreleasing *error) {
    NSString *eff = fuxi_cloudd_normalize_persona(identifier, NULL);
    return gOrigCkpWithIdErr ? ((id (*)(id, SEL, NSString *, NSError *__autoreleasing *))gOrigCkpWithIdErr)(self, _cmd, eff, error) : nil;
}

__attribute__((ns_returns_retained))
static id fuxi_ckp_init_id_type(__attribute__((ns_consumed)) id self, SEL _cmd, NSString *identifier, NSUInteger type) {
    NSUInteger resolvedType = 0u;
    NSString *eff = fuxi_cloudd_normalize_persona(identifier, &resolvedType);
    NSUInteger effType = (eff != identifier && type == 0u && resolvedType != 0u) ? resolvedType : type;
    return gOrigCkpInitIdType ? gOrigCkpInitIdType(self, _cmd, eff, effType) : nil;
}

static id fuxi_um_attr_str(id self, SEL _cmd, NSString *uniqueStr) {
    NSString *eff = fuxi_cloudd_normalize_persona(uniqueStr, NULL);
    return gOrigUmAttrStr ? ((id (*)(id, SEL, NSString *))gOrigUmAttrStr)(self, _cmd, eff) : nil;
}

static id fuxi_um_attr_str_err(id self, SEL _cmd, NSString *uniqueStr, NSError *__autoreleasing *error) {
    NSString *eff = fuxi_cloudd_normalize_persona(uniqueStr, NULL);
    return gOrigUmAttrStrErr ? ((id (*)(id, SEL, NSString *, NSError *__autoreleasing *))gOrigUmAttrStrErr)(self, _cmd, eff, error) : nil;
}

static id fuxi_ckd_acct_primary_persona(id self, SEL _cmd, NSString *personaID) {
    NSString *eff = fuxi_cloudd_normalize_persona(personaID, NULL);
    return gOrigCkdAcctPrimaryPersona ? ((id (*)(id, SEL, NSString *))gOrigCkdAcctPrimaryPersona)(self, _cmd, eff) : nil;
}

static BOOL fuxi_c2_opts_disable_http3(id c2Opts, NSString *cfgName) {
    if ([cfgName isKindOfClass:NSString.class] && [cfgName.lowercaseString containsString:@"icloud-content.com"]) {
        return YES;
    }
    if (!c2Opts) return NO;
    if ([c2Opts respondsToSelector:sel_registerName("originalHost")]) {
        id h = ((id (*)(id, SEL))objc_msgSend)(c2Opts, sel_registerName("originalHost"));
        if (fuxi_host_disable_http3(h)) return YES;
    }
    if ([c2Opts respondsToSelector:sel_registerName("invokedURL")]) {
        id u = ((id (*)(id, SEL))objc_msgSend)(c2Opts, sel_registerName("invokedURL"));
        if ([u isKindOfClass:NSURL.class] && fuxi_host_disable_http3(((NSURL *)u).host)) return YES;
    }
    return NO;
}

static id fuxi_c2_sess_cfg_name(id self, SEL _cmd, NSString *name) {
    id cfg = gOrigC2SessCfgName ? ((id (*)(id, SEL, NSString *))gOrigC2SessCfgName)(self, _cmd, name) : nil;
    if (cfg && fuxi_c2_opts_disable_http3(self, name)) {
        SEL setH3 = sel_registerName("set_allowsHTTP3:");
        if ([cfg respondsToSelector:setH3]) ((void (*)(id, SEL, BOOL))objc_msgSend)(cfg, setH3, NO);
    }
    return cfg;
}

__attribute__((ns_returns_retained))
static id fuxi_c2_copy_decorate_req(id self, SEL _cmd, id req) {
    id decorated = gOrigC2CopyDecorateReq ? gOrigC2CopyDecorateReq(self, _cmd, req) : nil;
    if (!decorated) return nil;
    if ([decorated isKindOfClass:NSMutableURLRequest.class]) {
        NSMutableURLRequest *mreq = (NSMutableURLRequest *)decorated;
        NSString *host = mreq.URL.host ?: @"";
        if (fuxi_url_is_icloud_for_proc(mreq.URL)) {
            fuxi_align_icloud_mreq(mreq);
            NSDictionary *ani = fuxi_fetch_anisette();
            if (ani) {
                NSString *devId = fuxi_ani_gsa_device_id(ani);
                if (devId.length > 0 && [mreq valueForHTTPHeaderField:@"X-CloudKit-DeviceID"] != nil) {
                    [mreq setValue:devId forHTTPHeaderField:@"X-CloudKit-DeviceID"];
                }
            }
        }
        if (fuxi_c2_opts_disable_http3(self, nil) || fuxi_host_disable_http3(host)) {
            SEL setH3 = sel_registerName("setAssumesHTTP3Capable:");
            if ([mreq respondsToSelector:setH3]) ((void (*)(id, SEL, BOOL))objc_msgSend)(mreq, setH3, NO);
        }
    }
    return decorated;
}

static id fuxi_c2_decorate_task(id self, SEL _cmd, id task) {
    id ret = gOrigC2DecorateTask ? ((id (*)(id, SEL, id))gOrigC2DecorateTask)(self, _cmd, task) : nil;
    id probe = task ?: ret;
    BOOL match = fuxi_c2_opts_disable_http3(self, nil);
    if (!match && [probe isKindOfClass:NSURLSessionTask.class]) {
        NSURLSessionTask *st = (NSURLSessionTask *)probe;
        match = fuxi_host_disable_http3(st.originalRequest.URL.host) || fuxi_host_disable_http3(st.currentRequest.URL.host);
    }
    if (match) {
        for (id t in (ret && ret != task ? @[task ?: [NSNull null], ret] : @[probe ?: [NSNull null]])) {
            if (!t || t == [NSNull null]) continue;
            SEL setH3 = sel_registerName("set_assumesHTTP3Capable:");
            if ([t respondsToSelector:setH3]) ((void (*)(id, SEL, BOOL))objc_msgSend)(t, setH3, NO);
            SEL setQ = sel_registerName("set_allowsQUIC:");
            if ([t respondsToSelector:setQ]) ((void (*)(id, SEL, BOOL))objc_msgSend)(t, setQ, NO);
        }
    }
    return ret;
}

/* ---- Settings Clean Sign-Out + 5s IDSSignInController Anti-Hang ---- */
static IMP gOrigAaSoStart, gOrigAauiCompletedRestore, gOrigAauiConvCompletedRestore;
static IMP gOrigAauiDlsKnown, gOrigAauiDlsEnabled, gOrigAaBetterSignOut, gOrigAauiSignOutRedesign, gOrigAauiSoOpts;
static IMP gOrigAcdCanRemove, gOrigIdsSignInTimeout, gOrigIdsSignInCred, gOrigIdsSignInUser;
static BOOL gHookedAaSoStart, gHookedAauiCompletedRestore, gHookedAauiConvCompletedRestore;
static BOOL gHookedAauiDlsKnown, gHookedAauiDlsEnabled, gHookedAaBetterSignOut, gHookedAauiSignOutRedesign, gHookedAauiSoOpts;
static BOOL gHookedAcdCanRemove, gHookedIdsSignInTimeout, gHookedIdsSignInCred, gHookedIdsSignInUser;
static IMP gOrigAauiAccConvCompletedRestore, gOrigIdsSignInTimeout22, gOrigIdsSignInCred22, gOrigIdsSignInUser22;
static BOOL gHookedAauiAccConvCompletedRestore, gHookedIdsSignInTimeout22, gHookedIdsSignInCred22, gHookedIdsSignInUser22;

static void fuxi_aa_so_start(id self, SEL _cmd, id acct, id comp) {
    os_log_error(gLog, "FuxiAppleID: SignOut signOutAppleAccount:start");
    void (^origCb)(BOOL, NSError *) = comp;
    void (^wrap)(BOOL, NSError *) = ^(BOOL ok, NSError *err) {
        os_log_error(gLog, "FuxiAppleID: SignOut signOutAppleAccount:done ok=%d err=%{public}@",
                     ok ? 1 : 0, err.description ?: @"(nil)");
        if (origCb) origCb(ok, err);
    };
    if (gOrigAaSoStart) ((void (*)(id, SEL, id, id))gOrigAaSoStart)(self, _cmd, acct, wrap);
}

static void fuxi_aaui_completed_restore(id self, SEL _cmd, id comp) {
    (void)self;
    (void)_cmd;
    void (^cb)(BOOL) = comp;
    if (cb) cb(YES);
}

static BOOL fuxi_aaui_dls_state_known(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return YES;
}

static BOOL fuxi_aaui_dls_enabled(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return NO;
}

static BOOL fuxi_signout_flag_no(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return NO;
}

static id fuxi_aaui_so_dataclass_opts(id self, SEL _cmd) {
    (void)self;
    (void)_cmd;
    return @{};
}

static BOOL fuxi_acd_can_remove(id self, SEL _cmd, id account, id store, NSError *__autoreleasing *error) {
    NSError *localErr = nil;
    BOOL ok = gOrigAcdCanRemove
        ? ((BOOL (*)(id, SEL, id, id, NSError *__autoreleasing *))gOrigAcdCanRemove)(self, _cmd, account, store, &localErr)
        : YES;
    if (!ok && localErr) {
        NSString *acctType = nil;
        if ([account respondsToSelector:sel_registerName("accountType")]) {
            id at = ((id (*)(id, SEL))objc_msgSend)(account, sel_registerName("accountType"));
            if ([at respondsToSelector:sel_registerName("identifier")]) {
                id ident = ((id (*)(id, SEL))objc_msgSend)(at, sel_registerName("identifier"));
                if ([ident isKindOfClass:NSString.class]) acctType = (NSString *)ident;
            }
        }
        if ([acctType isEqualToString:@"com.apple.account.AppleAccount"] &&
            [localErr.domain isEqualToString:@"com.apple.accounts"] && localErr.code == 17) {
            os_log_error(gLog, "FuxiAppleID[accountsd]: ACDAccountNotifier.canRemoveAccount override AppleAccount error 17 -> YES");
            if (error) *error = nil;
            return YES;
        }
    }
    if (error) *error = localErr;
    return ok;
}

static double fuxi_ids_signin_timeout(id self, SEL _cmd) {
    double orig = gOrigIdsSignInTimeout ? ((double (*)(id, SEL))gOrigIdsSignInTimeout)(self, _cmd) : 5.0;
    return (orig > 5.0 || orig <= 0.0) ? 5.0 : orig;
}

static void fuxi_ids_signin_cred(id self, SEL _cmd, id user, id cred, unsigned long long svc, BOOL waitReg, id comp) {
    (void)waitReg;
    if (gOrigIdsSignInCred) ((void (*)(id, SEL, id, id, unsigned long long, BOOL, id))gOrigIdsSignInCred)(self, _cmd, user, cred, svc, NO, comp);
}

static void fuxi_ids_signin_user(id self, SEL _cmd, id user, unsigned long long svc, BOOL waitReg, id comp) {
    (void)waitReg;
    if (gOrigIdsSignInUser) ((void (*)(id, SEL, id, unsigned long long, BOOL, id))gOrigIdsSignInUser)(self, _cmd, user, svc, NO, comp);
}

static double fuxi_ids_signin_timeout_22(id self, SEL _cmd) {
    double orig = gOrigIdsSignInTimeout22 ? ((double (*)(id, SEL))gOrigIdsSignInTimeout22)(self, _cmd) : 5.0;
    return (orig > 5.0 || orig <= 0.0) ? 5.0 : orig;
}

static void fuxi_ids_signin_cred_22(id self, SEL _cmd, id user, id cred, unsigned long long svc, BOOL waitReg, id comp) {
    (void)waitReg;
    if (gOrigIdsSignInCred22) ((void (*)(id, SEL, id, id, unsigned long long, BOOL, id))gOrigIdsSignInCred22)(self, _cmd, user, cred, svc, NO, comp);
}

static void fuxi_ids_signin_user_22(id self, SEL _cmd, id user, unsigned long long svc, BOOL waitReg, id comp) {
    (void)waitReg;
    if (gOrigIdsSignInUser22) ((void (*)(id, SEL, id, unsigned long long, BOOL, id))gOrigIdsSignInUser22)(self, _cmd, user, svc, NO, comp);
}

static void fuxi_install_hooks(void);
static IMP gOrigNsBundleLoad, gOrigNsBundleLoadErr, gOrigNsBundlePrincipalClass;
static BOOL gHookedNsBundleLoad, gHookedNsBundleLoadErr, gHookedNsBundlePrincipalClass;
static __thread int tInFuxiBundleRehook = 0;

static void fuxi_bundle_rehook(void) {
    if (tInFuxiBundleRehook) return;
    tInFuxiBundleRehook++;
    fuxi_install_hooks();
    tInFuxiBundleRehook--;
}

static BOOL fuxi_nsbundle_load(id self, SEL _cmd) {
    BOOL ok = gOrigNsBundleLoad ? ((BOOL (*)(id, SEL))gOrigNsBundleLoad)(self, _cmd) : NO;
    fuxi_bundle_rehook();
    return ok;
}

static BOOL fuxi_nsbundle_load_err(id self, SEL _cmd, NSError **err) {
    BOOL ok = gOrigNsBundleLoadErr ? ((BOOL (*)(id, SEL, NSError **))gOrigNsBundleLoadErr)(self, _cmd, err) : NO;
    fuxi_bundle_rehook();
    return ok;
}

static Class fuxi_nsbundle_principal_class(id self, SEL _cmd) {
    Class cls = gOrigNsBundlePrincipalClass ? ((Class (*)(id, SEL))gOrigNsBundlePrincipalClass)(self, _cmd) : Nil;
    fuxi_bundle_rehook();
    return cls;
}

// ============================================================================
// Helper + Hook installer
// ============================================================================
static void fuxi_swizzle_any(Class cls, const char *selName, IMP replacement, IMP *origOut, BOOL *flag, const char *label) {
    if (!cls || *flag) return;
    SEL sel = sel_registerName(selName);
    Method m = class_getInstanceMethod(cls, sel);
    if (!m) return;
    IMP cur = method_getImplementation(m);
    if (cur == replacement) {
        *flag = YES;
        return;
    }
    if (origOut) *origOut = cur;
    Class sup = class_getSuperclass(cls);
    if (sup && m == class_getInstanceMethod(sup, sel)) {
        if (!class_addMethod(cls, sel, replacement, method_getTypeEncoding(m))) return;
    } else {
        method_setImplementation(m, replacement);
    }
    *flag = YES;
    os_log(gLog, "FuxiAppleID: hooked %{public}s", label);
}

static void fuxi_swizzle_class(Class cls, const char *selName, IMP replacement, IMP *origOut, BOOL *flag, const char *label) {
    if (!cls || *flag) return;
    SEL sel = sel_registerName(selName);
    Method m = class_getClassMethod(cls, sel);
    if (!m) return;
    Class meta = object_getClass((id)cls);
    if (!meta) return;
    IMP cur = method_getImplementation(m);
    if (cur == replacement) {
        *flag = YES;
        return;
    }
    if (origOut) *origOut = cur;
    Class supMeta = class_getSuperclass(meta);
    if (supMeta && m == class_getInstanceMethod(supMeta, sel)) {
        if (!class_addMethod(meta, sel, replacement, method_getTypeEncoding(m))) return;
    } else {
        method_setImplementation(m, replacement);
    }
    *flag = YES;
    os_log(gLog, "FuxiAppleID: hooked %{public}s", label);
}

static void fuxi_swizzle(Class cls, const char *selName, IMP replacement, IMP *origOut, BOOL *flag, const char *label) {
    if (!cls || *flag) return;
    SEL sel = sel_registerName(selName);
    Method m = class_getInstanceMethod(cls, sel);
    if (!m) return;
    Class sup = class_getSuperclass(cls);
    if (sup && m == class_getInstanceMethod(sup, sel)) return;
    if (origOut) *origOut = method_getImplementation(m);
    class_replaceMethod(cls, sel, replacement, method_getTypeEncoding(m));
    *flag = YES;
    os_log(gLog, "FuxiAppleID: hooked %{public}s", label);
}

static BOOL gHookedHactivate;

/* kRolePush (apsd) hooks are defined in section 5 below; declare them before
 * fuxi_install_hooks() so the kRolePush branch can reference them (same
 * pattern as the fuxi_install_akd_aps_hook forward declaration below). */
static IMP gOrigApsUtilBaaEnabled, gOrigApsUtilUseMulti, gOrigApsUtilDevIdSupported, gOrigApsUtilAlbertSupported;
static IMP gOrigApsKcCopyIdentity, gOrigApsKcHasUnderlyingChanged;
static BOOL gHookedApsUtilBaaEnabled, gHookedApsUtilUseMulti, gHookedApsUtilDevIdSupported, gHookedApsUtilAlbertSupported;
static BOOL gHookedApsKcCopyIdentity, gHookedApsKcHasUnderlyingChanged;
static BOOL fuxi_aps_util_baa_enabled(id self, SEL _cmd);
static BOOL fuxi_aps_util_use_multi(id self, SEL _cmd);
static BOOL fuxi_aps_util_dev_id_supported(id self, SEL _cmd);
static BOOL fuxi_aps_util_albert_supported(id self, SEL _cmd);
static void fuxi_aps_kc_copy_identity(id self, SEL _cmd, SecIdentityRef *outIdentity);
static BOOL fuxi_aps_kc_has_underlying_changed(id self, SEL _cmd);

static void fuxi_install_hooks(void) {
    os_unfair_lock_lock(&gLock);

    if (gRoles & kRoleActivation) {
        Class devType = objc_getClass("DeviceType");
        fuxi_swizzle(devType, "should_hactivate", (IMP)fuxi_should_hactivate, NULL, &gHookedHactivate, "-[DeviceType should_hactivate]");
    }

    if (gRoles & kRoleKeychain) {
        Class acd = objc_getClass("ACDKeychain");
        if (acd) {
            Class meta = object_getClass(acd);
            fuxi_swizzle(meta, "addItemWithServiceName:username:accessGroup:passwordData:options:error:", (IMP)fuxi_acd_add, &gOrigAcdAdd, &gHookedAcdAdd, "+[ACDKeychain addItem]");
            fuxi_swizzle(meta, "updateItemForServiceName:username:accessGroup:newValues:options:error:", (IMP)fuxi_acd_update, &gOrigAcdUpdate, &gHookedAcdUpdate, "+[ACDKeychain updateItem]");
        }
        Class mgr = objc_getClass("ACDKeychainManager");
        if (mgr) {
            Class meta = object_getClass(mgr);
            fuxi_swizzle(meta, "_keychainLock_addItem:forServiceName:username:accessGroup:accessibility:syncable:requiresTouchID:error:", (IMP)fuxi_acd_mgr_add, &gOrigAcdMgrAdd, &gHookedAcdMgrAdd, "+[ACDKeychainManager addItem]");
            fuxi_swizzle(meta, "_keychainLock_setItem:forServiceName:username:accessGroup:accessibility:syncable:requiresTouchID:options:error:", (IMP)fuxi_acd_mgr_set, &gOrigAcdMgrSet, &gHookedAcdMgrSet, "+[ACDKeychainManager setItem]");
        }
    }

    if (gRoles & kRoleBagShim) {
        Class shim = objc_getClass("ISAMSBagShim");
        Class bv = objc_getClass("AMSBagValue");
        Class fbv = objc_getClass("AMSBagFailingDataSource");
        if (bv && !gBagValueClass) {
            Method fm = class_getClassMethod(bv, sel_registerName("frozenBagValueWithKey:value:valueType:"));
            if (fm) {
                gBagValueClass = bv;
                gFrozenBagImp = method_getImplementation(fm);
            }
        }
        if (fbv) gFailingBagValueClass = fbv;
        if (shim) {
            fuxi_swizzle(shim, "arrayForKey:", (IMP)fuxi_bag_array_for_key, &gOrigBagArray, &gHookedBagArray, "-[ISAMSBagShim arrayForKey:]");
            fuxi_swizzle(shim, "bagValueForKey:valueType:", (IMP)fuxi_bag_value_for_key, &gOrigBagValue, &gHookedBagValue, "-[ISAMSBagShim bagValueForKey:valueType:]");
            fuxi_swizzle_any(shim, "_bagValueForKey:valueType:", (IMP)fuxi_bag_value_for_key_priv, &gOrigShimBagValPriv, &gHookedShimBagValPriv, "-[ISAMSBagShim _bagValueForKey:valueType:]");
        }
    }

    if (gRoles & kRoleFairPlayUA) {
        Class ua = objc_getClass("AMSUserAgent");
        fuxi_swizzle(ua, "_iOSComponentFairPlayDeviceType", (IMP)fuxi_fp_device_type, NULL, &gHookedFpUA, "-[AMSUserAgent _iOSComponentFairPlayDeviceType]");
        fuxi_swizzle_any(ua, "_sharedComponentFairPlayDeviceType", (IMP)fuxi_store_shared_fp_devtype, &gOrigSharedFpDevType, &gHookedSharedFpDevType, "-[AMSUserAgent _sharedComponentFairPlayDeviceType]");
    }

    if (gRoles & kRoleAbsinthe) {
        Class signer = objc_getClass("AAAbsintheSigner");
        fuxi_swizzle(signer, "signatureForData:completion:", (IMP)fuxi_aa_signer_sig_for_data, &gOrigAaSigner, &gHookedAaSigner, "-[AAAbsintheSigner signatureForData:completion:]");
        Class devInfo = objc_getClass("AADeviceInfo");
        fuxi_swizzle(devInfo, "serialNumber", (IMP)fuxi_aa_serial_number, &gOrigAaSerial, &gHookedAaSerial, "-[AADeviceInfo serialNumber]");
        Class aaResp = objc_getClass("AAResponse");
        fuxi_swizzle(aaResp, "initWithHTTPResponse:data:bodyIsPlist:", (IMP)fuxi_aa_response_init, &gOrigAaResponseInit, &gHookedAaResponse, "-[AAResponse initWithHTTPResponse:data:bodyIsPlist:]");
        fuxi_swizzle(aaResp, "initWithHTTPResponse:data:mediaType:", (IMP)fuxi_aa_response_init_media, &gOrigAaResponseInitMedia, &gHookedAaResponseInitMedia, "-[AAResponse initWithHTTPResponse:data:mediaType:]");
        fuxi_swizzle(objc_getClass("AALoginDelegatesResponse"), "dsid", (IMP)fuxi_aa_login_del_resp_dsid, &gOrigAaLoginDelRespDsid, &gHookedAaLoginDelRespDsid, "-[AALoginDelegatesResponse dsid]");
        Class aaReq = objc_getClass("AARequest");
        fuxi_swizzle(aaReq, "urlRequest", (IMP)fuxi_aa_url_request, &gOrigAaUrlRequest, &gHookedAaUrlRequest, "-[AARequest urlRequest]");
        fuxi_swizzle(objc_getClass("AALoginDelegatesRequest"), "urlRequest", (IMP)fuxi_aa_login_delegates_url_req, &gOrigAaLoginDelUrlReq, &gHookedAaLoginDelUrlReq, "-[AALoginDelegatesRequest urlRequest]");
        fuxi_swizzle(objc_getClass("AALoginAccountRequest"), "urlRequest", (IMP)fuxi_aa_login_acct_url_req, &gOrigAaLoginAcctUrlReq, &gHookedAaLoginAcctUrlReq, "-[AALoginAccountRequest urlRequest]");
        Class aaCtx = objc_getClass("AAURLSessionContext");
        fuxi_swizzle(aaCtx, "URLSession:task:getAppleIDHeadersForResponse:completionHandler:", (IMP)fuxi_aa_ctx_appleid_hdrs, &gOrigAaCtxAppleIdHdrs, &gHookedAaCtxAppleIdHdrs, "-[AAURLSessionContext URLSession:task:getAppleIDHeadersForResponse:completionHandler:]");
        fuxi_swizzle(aaCtx, "_additionalAbsintheHeadersForData:withFlowID:completion:", (IMP)fuxi_aa_ctx_absinthe_hdrs, &gOrigAaCtxAbsintheHdrs, &gHookedAaCtxAbsintheHdrs, "-[AAURLSessionContext _additionalAbsintheHeadersForData:withFlowID:completion:]");
        fuxi_swizzle(aaCtx, "_additionalAbsintheHeadersForData:completion:", (IMP)fuxi_aa_ctx_absinthe_hdrs_ios18, &gOrigAaCtxAbsintheHdrs2, &gHookedAaCtxAbsintheHdrs2, "-[AAURLSessionContext _additionalAbsintheHeadersForData:completion:]");
        Class mutReq = objc_getClass("NSMutableURLRequest");
        fuxi_swizzle(mutReq, "aa_addDeviceIDHeader", (IMP)fuxi_aa_add_devid_hdr, &gOrigAaAddDevId, &gHookedAaAddDevId, "-[NSMutableURLRequest aa_addDeviceIDHeader]");
    }

    if (gRoles & (kRoleAbsinthe | kRoleAnisette)) {
        Class nsSess = objc_getClass("NSURLSession");
        fuxi_swizzle(nsSess, "dataTaskWithRequest:", (IMP)fuxi_ns_data_task, &gOrigNsDataTask, &gHookedNsDataTask, "-[NSURLSession dataTaskWithRequest:]");
        fuxi_swizzle(nsSess, "dataTaskWithRequest:completionHandler:", (IMP)fuxi_ns_data_task_comp, &gOrigNsDataTaskComp, &gHookedNsDataTaskComp, "-[NSURLSession dataTaskWithRequest:completionHandler:]");
        fuxi_swizzle(nsSess, "uploadTaskWithRequest:fromData:", (IMP)fuxi_ns_upload_data, &gOrigNsUploadData, &gHookedNsUploadData, "-[NSURLSession uploadTaskWithRequest:fromData:]");
        fuxi_swizzle(nsSess, "uploadTaskWithRequest:fromData:completionHandler:", (IMP)fuxi_ns_upload_data_comp, &gOrigNsUploadDataComp, &gHookedNsUploadDataComp, "-[NSURLSession uploadTaskWithRequest:fromData:completionHandler:]");
        fuxi_swizzle(nsSess, "uploadTaskWithStreamedRequest:", (IMP)fuxi_ns_upload_stream, &gOrigNsUploadStream, &gHookedNsUploadStream, "-[NSURLSession uploadTaskWithStreamedRequest:]");
        fuxi_swizzle(nsSess, "uploadTaskWithRequest:fromFile:", (IMP)fuxi_ns_upload_file, &gOrigNsUploadFile, &gHookedNsUploadFile, "-[NSURLSession uploadTaskWithRequest:fromFile:]");
        fuxi_swizzle(nsSess, "uploadTaskWithRequest:fromFile:completionHandler:", (IMP)fuxi_ns_upload_file_comp, &gOrigNsUploadFileComp, &gHookedNsUploadFileComp, "-[NSURLSession uploadTaskWithRequest:fromFile:completionHandler:]");
        Class nsLocal = objc_getClass("__NSURLSessionLocal");
        fuxi_swizzle(nsLocal, "dataTaskWithRequest:", (IMP)fuxi_ns_local_data_task, &gOrigNsLocalDataTask, &gHookedNsLocalDataTask, "-[__NSURLSessionLocal dataTaskWithRequest:]");
        fuxi_swizzle(nsLocal, "dataTaskWithRequest:completionHandler:", (IMP)fuxi_ns_local_data_task_comp, &gOrigNsLocalDataTaskComp, &gHookedNsLocalDataTaskComp, "-[__NSURLSessionLocal dataTaskWithRequest:completionHandler:]");
        fuxi_swizzle(nsLocal, "uploadTaskWithRequest:fromData:", (IMP)fuxi_ns_local_upload_data, &gOrigNsLocalUploadData, &gHookedNsLocalUploadData, "-[__NSURLSessionLocal uploadTaskWithRequest:fromData:]");
        fuxi_swizzle(nsLocal, "uploadTaskWithRequest:fromData:completionHandler:", (IMP)fuxi_ns_local_upload_data_comp, &gOrigNsLocalUploadDataComp, &gHookedNsLocalUploadDataComp, "-[__NSURLSessionLocal uploadTaskWithRequest:fromData:completionHandler:]");
        fuxi_swizzle(nsLocal, "uploadTaskWithStreamedRequest:", (IMP)fuxi_ns_local_upload_stream, &gOrigNsLocalUploadStream, &gHookedNsLocalUploadStream, "-[__NSURLSessionLocal uploadTaskWithStreamedRequest:]");
        fuxi_swizzle(nsLocal, "uploadTaskWithRequest:fromFile:", (IMP)fuxi_ns_local_upload_file, &gOrigNsLocalUploadFile, &gHookedNsLocalUploadFile, "-[__NSURLSessionLocal uploadTaskWithRequest:fromFile:]");
        fuxi_swizzle(nsLocal, "uploadTaskWithRequest:fromFile:completionHandler:", (IMP)fuxi_ns_local_upload_file_comp, &gOrigNsLocalUploadFileComp, &gHookedNsLocalUploadFileComp, "-[__NSURLSessionLocal uploadTaskWithRequest:fromFile:completionHandler:]");
    }

    if (gRoles & kRoleAnisette) {
        Class akSess = objc_getClass("AKAppleIDSession");
        fuxi_swizzle(akSess, "appleIDHeadersForRequest:", (IMP)fuxi_ak_sync_hdrs_for_req, &gOrigAkSyncHdrsForReq, &gHookedAkSyncHdrsForReq, "-[AKAppleIDSession appleIDHeadersForRequest:]");
        fuxi_swizzle(akSess, "URLSession:task:getAppleIDHeadersForResponse:completionHandler:", (IMP)fuxi_ak_urlsess_hdrs, &gOrigAkUrlSessHdrs, &gHookedAkUrlSessHdrs, "-[AKAppleIDSession URLSession:task:getAppleIDHeadersForResponse:completionHandler:]");
        fuxi_swizzle(akSess, "URLSession:task:getAppleIDRequestOrHeadersForResponse:completionHandler:", (IMP)fuxi_ak_urlsess_req_or_hdrs, &gOrigAkUrlSessReqOrHdrs, &gHookedAkUrlSessReqOrHdrs, "-[AKAppleIDSession URLSession:task:getAppleIDRequestOrHeadersForResponse:completionHandler:]");
        const char *icProg = getprogname();
        if (icProg && !strcmp(icProg, "com.apple.sbd")) {
            fuxi_swizzle_any(objc_getClass("LakituRequest"), "urlRequest", (IMP)fuxi_lakitu_url_req, &gOrigLakituUrlReq, &gHookedLakituUrlReq, "-[LakituRequest urlRequest]");
        } else if (icProg && !strcmp(icProg, "cdpd")) {
            Class cdpH = objc_getClass("CDPDClientHandler");
            fuxi_swizzle(cdpH, "handleCloudDataProtectionStateWithContext:uiProvider:completion:", (IMP)fuxi_cdpd_handle_state, &gOrigCdpdHandleState, &gHookedCdpdHandleState, "-[CDPDClientHandler handleCloudDataProtectionState...]");
            fuxi_swizzle(cdpH, "repairCloudDataProtectionStateWithContext:uiProvider:completion:", (IMP)fuxi_cdpd_repair_cdp, &gOrigCdpdRepairCdp, &gHookedCdpdRepairCdp, "-[CDPDClientHandler repairCloudDataProtectionState...]");
            fuxi_swizzle(cdpH, "repairPDPStateWithContext:uiProvider:completion:", (IMP)fuxi_cdpd_repair_pdp, &gOrigCdpdRepairPdp, &gHookedCdpdRepairPdp, "-[CDPDClientHandler repairPDPState...]");
            fuxi_swizzle(cdpH, "shouldPerformRepairForContext:forceFetch:completion:", (IMP)fuxi_cdpd_should_repair, &gOrigCdpdShouldRepair, &gHookedCdpdShouldRepair, "-[CDPDClientHandler shouldPerformRepair...]");
            fuxi_swizzle(cdpH, "shouldPerformAuthenticatedRepairForContext:forceFetch:completion:", (IMP)fuxi_cdpd_should_auth_repair, &gOrigCdpdShouldAuthRepair, &gHookedCdpdShouldAuthRepair, "-[CDPDClientHandler shouldPerformAuthenticatedRepair...]");
            fuxi_swizzle(cdpH, "shouldPerformSilentEscrowRecordRepairWithContext:usingCache:completion:", (IMP)fuxi_cdpd_should_silent_escrow, &gOrigCdpdShouldSilentEscrow, &gHookedCdpdShouldSilentEscrow, "-[CDPDClientHandler shouldPerformSilentEscrow...]");
            fuxi_swizzle(cdpH, "postFollowUpWithContext:completion:", (IMP)fuxi_cdpd_post_followup, &gOrigCdpdPostFollowUp, &gHookedCdpdPostFollowUp, "-[CDPDClientHandler postFollowUpWithContext:completion:]");
            fuxi_swizzle(objc_getClass("CDPDFollowUpController"), "postFollowUpItemForContext:error:", (IMP)fuxi_cdpd_fu_post_item, &gOrigCdpdFuPostItem, &gHookedCdpdFuPostItem, "-[CDPDFollowUpController postFollowUpItemForContext:error:]");
            fuxi_swizzle(objc_getClass("CDPDStateMachine"), "shouldAllowCDPEnrollment", (IMP)fuxi_cdpd_allow_enroll, &gOrigCdpdAllowEnroll, &gHookedCdpdAllowEnroll, "-[CDPDStateMachine shouldAllowCDPEnrollment]");
        } else if (icProg && !strcmp(icProg, "cloudd")) {
            Class ckp = objc_getClass("CKPersona");
            fuxi_swizzle_class(ckp, "personaWithIdentifier:error:", (IMP)fuxi_ckp_with_id_err, &gOrigCkpWithIdErr, &gHookedCkpWithIdErr, "+[CKPersona personaWithIdentifier:error:]");
            fuxi_swizzle(ckp, "initWithIdentifier:type:", (IMP)fuxi_ckp_init_id_type, (IMP *)&gOrigCkpInitIdType, &gHookedCkpInitIdType, "-[CKPersona initWithIdentifier:type:]");
            Class umAttr = objc_getClass("UMUserPersonaAttributes");
            fuxi_swizzle_class(umAttr, "personaAttributesForPersonaUniqueString:", (IMP)fuxi_um_attr_str, &gOrigUmAttrStr, &gHookedUmAttrStr, "+[UMUserPersonaAttributes personaAttributesForPersonaUniqueString:]");
            fuxi_swizzle_class(umAttr, "personaAttributesForPersonaUniqueString:withError:", (IMP)fuxi_um_attr_str_err, &gOrigUmAttrStrErr, &gHookedUmAttrStrErr, "+[UMUserPersonaAttributes personaAttributesForPersonaUniqueString:withError:]");
            fuxi_swizzle(objc_getClass("CKDAccountStore"), "primaryAccountWithPersonaIdentifier:", (IMP)fuxi_ckd_acct_primary_persona, &gOrigCkdAcctPrimaryPersona, &gHookedCkdAcctPrimaryPersona, "-[CKDAccountStore primaryAccountWithPersonaIdentifier:]");
            Class c2 = objc_getClass("C2RequestOptions");
            fuxi_swizzle(c2, "sessionConfigurationWithName:", (IMP)fuxi_c2_sess_cfg_name, &gOrigC2SessCfgName, &gHookedC2SessCfgName, "-[C2RequestOptions sessionConfigurationWithName:]");
            fuxi_swizzle(c2, "copyAndDecorateRequest:", (IMP)fuxi_c2_copy_decorate_req, (IMP *)&gOrigC2CopyDecorateReq, &gHookedC2CopyDecorateReq, "-[C2RequestOptions copyAndDecorateRequest:]");
            fuxi_swizzle(c2, "decorateTask:", (IMP)fuxi_c2_decorate_task, &gOrigC2DecorateTask, &gHookedC2DecorateTask, "-[C2RequestOptions decorateTask:]");
        } else if (icProg && (!strcmp(icProg, "Preferences") || !strcmp(icProg, "appleaccountd"))) {
            fuxi_swizzle(objc_getClass("AASignOutFlowController"), "signOutAppleAccount:completion:", (IMP)fuxi_aa_so_start, &gOrigAaSoStart, &gHookedAaSoStart, "-[AASignOutFlowController signOutAppleAccount:completion:]");
            fuxi_swizzle_any(objc_getClass("AAUISignOutFlowControllerDelegate"), "_completedRestoreFromiCloud:", (IMP)fuxi_aaui_completed_restore, &gOrigAauiCompletedRestore, &gHookedAauiCompletedRestore, "-[AAUISignOutFlowControllerDelegate _completedRestoreFromiCloud:]");
            fuxi_swizzle_any(objc_getClass("AAUIConversionSignOutFlowControllerDelegate"), "_completedRestoreFromiCloud:", (IMP)fuxi_aaui_completed_restore, &gOrigAauiConvCompletedRestore, &gHookedAauiConvCompletedRestore, "-[AAUIConversionSignOutFlowControllerDelegate _completedRestoreFromiCloud:]");
            fuxi_swizzle_any(objc_getClass("AAUIAccountConversionSignOutFlowControllerDelegate"), "_completedRestoreFromiCloud:", (IMP)fuxi_aaui_completed_restore, &gOrigAauiAccConvCompletedRestore, &gHookedAauiAccConvCompletedRestore, "-[AAUIAccountConversionSignOutFlowControllerDelegate _completedRestoreFromiCloud:]");
            Class dls = objc_getClass("AAUIDeviceLocatorService");
            fuxi_swizzle(dls, "isStateKnown", (IMP)fuxi_aaui_dls_state_known, &gOrigAauiDlsKnown, &gHookedAauiDlsKnown, "-[AAUIDeviceLocatorService isStateKnown]");
            fuxi_swizzle(dls, "isEnabled", (IMP)fuxi_aaui_dls_enabled, &gOrigAauiDlsEnabled, &gHookedAauiDlsEnabled, "-[AAUIDeviceLocatorService isEnabled]");
            fuxi_swizzle_class(objc_getClass("AAFeatureFlags"), "isBetterSignOutEnabled", (IMP)fuxi_signout_flag_no, &gOrigAaBetterSignOut, &gHookedAaBetterSignOut, "+[AAFeatureFlags isBetterSignOutEnabled]");
            fuxi_swizzle_class(objc_getClass("AAUIFeatureFlags"), "isSignOutRedesignEnabled", (IMP)fuxi_signout_flag_no, &gOrigAauiSignOutRedesign, &gHookedAauiSignOutRedesign, "+[AAUIFeatureFlags isSignOutRedesignEnabled]");
            fuxi_swizzle_any(objc_getClass("AAUISignOutController"), "_dataclassOptions", (IMP)fuxi_aaui_so_dataclass_opts, &gOrigAauiSoOpts, &gHookedAauiSoOpts, "-[AAUISignOutController _dataclassOptions]");
            Class idsCtrl = objc_getClass("IDSSignInController");
            fuxi_swizzle(idsCtrl, "_serviceSignInTimeout", (IMP)fuxi_ids_signin_timeout, &gOrigIdsSignInTimeout, &gHookedIdsSignInTimeout, "-[IDSSignInController _serviceSignInTimeout]");
            fuxi_swizzle(idsCtrl, "signInWithUsername:credential:forService:waitUntilRegistered:completion:", (IMP)fuxi_ids_signin_cred, &gOrigIdsSignInCred, &gHookedIdsSignInCred, "-[IDSSignInController signInWithUsername:credential:...]");
            fuxi_swizzle(idsCtrl, "signInWithUsername:forService:waitUntilRegistered:completion:", (IMP)fuxi_ids_signin_user, &gOrigIdsSignInUser, &gHookedIdsSignInUser, "-[IDSSignInController signInWithUsername:forService:...]");
            fuxi_swizzle(idsCtrl, "signInTimeout", (IMP)fuxi_ids_signin_timeout_22, &gOrigIdsSignInTimeout22, &gHookedIdsSignInTimeout22, "-[IDSSignInController signInTimeout]");
            fuxi_swizzle(idsCtrl, "signInUsername:withProvidedCredential:onService:waitUntilRegistered:completion:", (IMP)fuxi_ids_signin_cred_22, &gOrigIdsSignInCred22, &gHookedIdsSignInCred22, "-[IDSSignInController signInUsername:withProvidedCredential:...]");
            fuxi_swizzle(idsCtrl, "signInUsername:onService:waitUntilRegistered:withCompletion:", (IMP)fuxi_ids_signin_user_22, &gOrigIdsSignInUser22, &gHookedIdsSignInUser22, "-[IDSSignInController signInUsername:onService:...]");
        } else if (icProg && !strcmp(icProg, "accountsd")) {
            fuxi_swizzle(objc_getClass("ACDAccountNotifier"), "canRemoveAccount:inStore:error:", (IMP)fuxi_acd_can_remove, &gOrigAcdCanRemove, &gHookedAcdCanRemove, "-[ACDAccountNotifier canRemoveAccount:inStore:error:]");
            fuxi_swizzle(objc_getClass("ACDAccountStore"), "renewCredentialsForAccount:options:completion:", (IMP)fuxi_acd_renew_creds, &gOrigAcdRenewCreds, &gHookedAcdRenewCreds, "-[ACDAccountStore renewCredentialsForAccount:options:completion:]");
        }
        if (icProg && (!strcmp(icProg, "Preferences") || !strcmp(icProg, "appleaccountd") || !strcmp(icProg, "accountsd"))) {
            Class aaFu = objc_getClass("AAFollowUpController");
            if (aaFu) {
                fuxi_swizzle_any(aaFu, "postFollowUpWithIdentifier:userInfo:completion:", (IMP)fuxi_aa_fu_post_comp, &gOrigAaFuPostComp, &gHookedAaFuPostComp, "-[AAFollowUpController postFollowUpWithIdentifier:userInfo:completion:]");
                fuxi_swizzle_any(aaFu, "postFollowUpWithIdentifier:userInfo:error:", (IMP)fuxi_aa_fu_post_err, &gOrigAaFuPostErr, &gHookedAaFuPostErr, "-[AAFollowUpController postFollowUpWithIdentifier:userInfo:error:]");
                fuxi_swizzle_any(aaFu, "postFollowUpWithIdentifier:forAccount:userInfo:completion:", (IMP)fuxi_aa_fu_post_acct_comp, &gOrigAaFuPostAcctComp, &gHookedAaFuPostAcctComp, "-[AAFollowUpController postFollowUpWithIdentifier:forAccount:userInfo:completion:]");
            }
        }

        /* Inside akd, every system-wide Anisette lookup converges on AKNativeAnisetteService.
         * Without SEP, ADIGetIDMSRouting fails with -45059 and triggers 60s provisioning timeouts.
         * Serve real ADI tickets directly from on-device fuxi-anisetted (127.0.0.1:6969). */
        Class nativeAni = objc_getClass("AKNativeAnisetteService");
        if (nativeAni) {
            fuxi_swizzle(nativeAni, "_tq_anisetteDataWithRoutingInfoForLastKnownDSIDWithError:", (IMP)fuxi_ak_native_rinfo, &gOrigAkNativeRinfo, &gHookedAkNativeRinfo, "-[AKNativeAnisetteService _tq_anisetteDataWithRoutingInfoForLastKnownDSIDWithError:]");
            fuxi_swizzle(nativeAni, "_tq_anisetteDataForDSID:withError:", (IMP)fuxi_ak_native_dsid, &gOrigAkNativeDsid, &gHookedAkNativeDsid, "-[AKNativeAnisetteService _tq_anisetteDataForDSID:withError:]");
            fuxi_swizzle(nativeAni, "_shouldAddBAAV1HeadersWithCompletion:", (IMP)fuxi_ak_native_should_baa, &gOrigAkNativeBaa, &gHookedAkNativeBaa, "-[AKNativeAnisetteService _shouldAddBAAV1HeadersWithCompletion:]");
            fuxi_swizzle(nativeAni, "_isProcessExemptedFromVMBAA", (IMP)fuxi_ak_native_vm_baa_exempt, &gOrigAkNativeVmExempt, &gHookedAkNativeVmExempt, "-[AKNativeAnisetteService _isProcessExemptedFromVMBAA]");
            fuxi_swizzle(nativeAni, "fetchAnisetteDataAndProvisionIfNecessary:withCompletion:", (IMP)fuxi_ak_nat_fetch, &gOrigAkNatFetch, &gHookedAkNatFetch, "-[AKNativeAnisetteService fetchAnisetteDataAndProvisionIfNecessary:withCompletion:]");
            fuxi_swizzle(nativeAni, "provisionAnisetteWithCompletion:", (IMP)fuxi_ak_nat_prov, &gOrigAkNatProv, &gHookedAkNatProv, "-[AKNativeAnisetteService provisionAnisetteWithCompletion:]");
            fuxi_swizzle(nativeAni, "syncAnisetteWithSIMData:completion:", (IMP)fuxi_ak_nat_sync, &gOrigAkNatSync, &gHookedAkNatSync, "-[AKNativeAnisetteService syncAnisetteWithSIMData:completion:]");
            fuxi_swizzle(nativeAni, "eraseAnisetteWithCompletion:", (IMP)fuxi_ak_nat_erase, &gOrigAkNatErase, &gHookedAkNatErase, "-[AKNativeAnisetteService eraseAnisetteWithCompletion:]");
            fuxi_swizzle(nativeAni, "legacyAnisetteDataForDSID:withCompletion:", (IMP)fuxi_ak_nat_legacy, &gOrigAkNatLegacy, &gHookedAkNatLegacy, "-[AKNativeAnisetteService legacyAnisetteDataForDSID:withCompletion:]");
            fuxi_swizzle(nativeAni, "fetchAttestationDataForRequestData:completion:", (IMP)fuxi_ak_nat_att_req, &gOrigAkNatAttReq, &gHookedAkNatAttReq, "-[AKNativeAnisetteService fetchAttestationDataForRequestData:completion:]");
        }

        /* 22G100 AKAnisetteProvisioningService XPC daemon protocol hooks (live in akd). */
        Class akSvc = objc_getClass("AKAnisetteProvisioningService");
        if (akSvc) {
            fuxi_swizzle_any(akSvc, "fetchAnisetteDataForContext:provisionIfNecessary:withCompletion:", (IMP)fuxi_ak_svc_fetch, &gOrigAkSvcFetch, &gHookedAkSvcFetch, "-[AKAnisetteProvisioningService fetchAnisetteDataForContext:provisionIfNecessary:withCompletion:]");
            fuxi_swizzle_any(akSvc, "provisionAnisetteForContext:withCompletion:", (IMP)fuxi_ak_svc_prov, &gOrigAkSvcProv, &gHookedAkSvcProv, "-[AKAnisetteProvisioningService provisionAnisetteForContext:withCompletion:]");
            fuxi_swizzle_any(akSvc, "syncAnisetteForContext:withSIMData:completion:", (IMP)fuxi_ak_svc_sync, &gOrigAkSvcSync, &gHookedAkSvcSync, "-[AKAnisetteProvisioningService syncAnisetteForContext:withSIMData:completion:]");
            fuxi_swizzle_any(akSvc, "fetchAnisetteDataAndProvisionIfNecessary:device:completion:", (IMP)fuxi_ak_svc_fetch_dev, &gOrigAkSvcFetchDev, &gHookedAkSvcFetchDev, "-[AKAnisetteProvisioningService fetchAnisetteDataAndProvisionIfNecessary:device:completion:]");
            fuxi_swizzle_any(akSvc, "provisionAnisetteForDevice:completion:", (IMP)fuxi_ak_svc_prov_dev, &gOrigAkSvcProvDev, &gHookedAkSvcProvDev, "-[AKAnisetteProvisioningService provisionAnisetteForDevice:completion:]");
            fuxi_swizzle_any(akSvc, "syncAnisetteWithSIMData:device:completion:", (IMP)fuxi_ak_svc_sync_dev, &gOrigAkSvcSyncDev, &gHookedAkSvcSyncDev, "-[AKAnisetteProvisioningService syncAnisetteWithSIMData:device:completion:]");
            fuxi_swizzle_any(akSvc, "eraseAnisetteForDevice:completion:", (IMP)fuxi_ak_svc_erase_dev, &gOrigAkSvcEraseDev, &gHookedAkSvcEraseDev, "-[AKAnisetteProvisioningService eraseAnisetteForDevice:completion:]");
            fuxi_swizzle_any(akSvc, "resetDeviceIdentityWithCompletion:", (IMP)fuxi_ak_svc_reset_id, &gOrigAkSvcResetId, &gHookedAkSvcResetId, "-[AKAnisetteProvisioningService resetDeviceIdentityWithCompletion:]");
            fuxi_swizzle_any(akSvc, "setTimeAdjustmentWithServerTime:completion:", (IMP)fuxi_ak_svc_set_time_adj, &gOrigAkSvcSetTimeAdj, &gHookedAkSvcSetTimeAdj, "-[AKAnisetteProvisioningService setTimeAdjustmentWithServerTime:completion:]");
            fuxi_swizzle_any(akSvc, "legacyAnisetteDataForDSID:device:completion:", (IMP)fuxi_ak_svc_legacy_dev, &gOrigAkSvcLegacyDev, &gHookedAkSvcLegacyDev, "-[AKAnisetteProvisioningService legacyAnisetteDataForDSID:device:completion:]");
            fuxi_swizzle_any(akSvc, "legacyAnisetteDataForContext:DSID:withCompletion:", (IMP)fuxi_ak_svc_legacy_ctx, &gOrigAkSvcLegacyCtx, &gHookedAkSvcLegacyCtx, "-[AKAnisetteProvisioningService legacyAnisetteDataForContext:DSID:withCompletion:]");
            fuxi_swizzle_any(akSvc, "attestationDataForRequestData:completion:", (IMP)fuxi_ak_svc_att_req, &gOrigAkSvcAttReq, &gHookedAkSvcAttReq, "-[AKAnisetteProvisioningService attestationDataForRequestData:completion:]");
            fuxi_swizzle_any(akSvc, "attestationDataForDevice:withRequest:completion:", (IMP)fuxi_ak_svc_att_dev, &gOrigAkSvcAttDev, &gHookedAkSvcAttDev, "-[AKAnisetteProvisioningService attestationDataForDevice:withRequest:completion:]");
            fuxi_swizzle_any(akSvc, "refreshBAADeviceTokenWithCompletion:", (IMP)fuxi_ak_svc_refresh_baa, &gOrigAkSvcRefreshBaa, &gHookedAkSvcRefreshBaa, "-[AKAnisetteProvisioningService refreshBAADeviceTokenWithCompletion:]");
        }

        Class akDev = objc_getClass("AKDevice");
        if (akDev) {
            fuxi_swizzle(akDev, "isStrongDeviceIdentitySupported", (IMP)fuxi_ak_device_strong_id, &gOrigAkDevStrongId, &gHookedAkDevStrongId, "-[AKDevice isStrongDeviceIdentitySupported]");
        }
        Class akStrong = objc_getClass("AKStrongDeviceIdentitySigner");
        if (akStrong) {
            fuxi_swizzle(akStrong, "_shouldExcludeBAAForProcess:host:completion:", (IMP)fuxi_ak_should_exclude_baa, &gOrigAkShouldExclBaa, &gHookedAkShouldExclBaa, "-[AKStrongDeviceIdentitySigner _shouldExcludeBAAForProcess:host:completion:]");
            fuxi_swizzle(akStrong, "_shouldExcludeBAAForProcessName:requestHostName:completion:", (IMP)fuxi_ak_should_exclude_baa, &gOrigAkShouldExclBaa22, &gHookedAkShouldExclBaa22, "-[AKStrongDeviceIdentitySigner _shouldExcludeBAAForProcessName:requestHostName:completion:]");
        }
        Class akBaa = objc_getClass("AKBAAAttestationData");
        if (akBaa) {
            fuxi_swizzle(akBaa, "updateFromAnisetteData:", (IMP)fuxi_ak_baa_update, &gOrigAkBaaUpdate, &gHookedAkBaaUpdate, "-[AKBAAAttestationData updateFromAnisetteData:]");
            fuxi_swizzle(akBaa, "encodeWithCoder:", (IMP)fuxi_ak_baa_encode, &gOrigAkBaaEncode, &gHookedAkBaaEncode, "-[AKBAAAttestationData encodeWithCoder:]");
            fuxi_swizzle(akBaa, "allHeaders", (IMP)fuxi_ak_baa_all_hdrs, &gOrigAkBaaAllHdrs, &gHookedAkBaaAllHdrs, "-[AKBAAAttestationData allHeaders]");
        }
        Class akAtt = objc_getClass("AKAttestationData");
        if (akAtt) {
            fuxi_swizzle_any(akAtt, "updateFromAnisetteData:", (IMP)fuxi_ak_att_update, &gOrigAkAttUpdate, &gHookedAkAttUpdate, "-[AKAttestationData updateFromAnisetteData:]");
            fuxi_swizzle_any(akAtt, "encodeWithCoder:", (IMP)fuxi_ak_att_encode, &gOrigAkAttEncode, &gHookedAkAttEncode, "-[AKAttestationData encodeWithCoder:]");
            fuxi_swizzle_any(akAtt, "allHeaders", (IMP)fuxi_ak_att_all_hdrs, &gOrigAkAttAllHdrs, &gHookedAkAttAllHdrs, "-[AKAttestationData allHeaders]");
        }
        const char *aniProg = getprogname();
        if (aniProg && !strcmp(aniProg, "akd")) {
            Class aias = objc_getClass("AIASSession");
            if (aias) {
                fuxi_swizzle(aias, "requestWithURL:data:clientInfo:proxiedClientInfo:companionClientInfo:teamId:clientId:additionalHeaders:", (IMP)fuxi_aias_request_with_url, &gOrigAiasReqWithUrl, &gHookedAiasReqWithUrl, "-[AIASSession requestWithURL:data:clientInfo:...]");
                fuxi_swizzle(aias, "requestWithURL:data:clientInfo:proxiedClientInfo:companionClientInfo:appleITeamId:appleIClientId:additionalHeaders:", (IMP)fuxi_aias_request_with_url_22, &gOrigAiasReqWithUrl22, &gHookedAiasReqWithUrl22, "-[AIASSession requestWithURL:data:clientInfo:...:appleITeamId:appleIClientId:...]");
            }
        }

        /* Also hook client-side AKAnisetteProvisioningController selectors (V57AP iOS 27 DSC verified)
         * so Preferences/appleaccountd/accountsd/amsaccountsd never stall on com.apple.ak.anisette.xpc. */
        Class ani = objc_getClass("AKAnisetteProvisioningController");
        if (ani) {
            struct { const char *sel; IMP imp; IMP *orig; BOOL *flag; } kAni[] = {
                { "anisetteDataWithError:", (IMP)fuxi_ak_ani_err, &gOrigAkAniErr, &gHookedAkAniErr },
                { "anisetteDataWithCompletion:", (IMP)fuxi_ak_ani_comp, &gOrigAkAniComp, &gHookedAkAniComp },
                { "anisetteDataForURLRequest:error:", (IMP)fuxi_ak_ani_req_err, &gOrigAkAniReqErr, &gHookedAkAniReqErr },
                { "anisetteDataForURLRequest:completion:", (IMP)fuxi_ak_ani_req_comp, &gOrigAkAniReqComp, &gHookedAkAniReqComp },
                { "fetchAnisetteDataAndProvisionIfNecessary:error:", (IMP)fuxi_ak_fetch_err, &gOrigAkFetchErr, &gHookedAkFetchErr },
                { "fetchAnisetteDataAndProvisionIfNecessary:withCompletion:", (IMP)fuxi_ak_fetch_comp, &gOrigAkFetchComp, &gHookedAkFetchComp },
                { "_fetchAnisetteDataAndProvisionIfNecessary:error:", (IMP)fuxi_ak_priv_fetch_err, &gOrigAkPrivFetchErr, &gHookedAkPrivFetchErr },
                { "_fetchAnisetteDataAndProvisionIfNecessary:withCompletion:", (IMP)fuxi_ak_priv_fetch_comp, &gOrigAkPrivFetchComp, &gHookedAkPrivFetchComp },
            };
            for (size_t i = 0; i < sizeof(kAni) / sizeof(kAni[0]); ++i) {
                fuxi_swizzle(ani, kAni[i].sel, kAni[i].imp, kAni[i].orig, kAni[i].flag, kAni[i].sel);
            }
        }

        Class devProv = objc_getClass("AADeviceProvisioningSession");
        if (devProv) {
            fuxi_swizzle(devProv, "addDeviceProvisioningData:sendEmpty:", (IMP)fuxi_aa_dev_prov_add, &gOrigAaDevProvAdd, &gHookedAaDevProvAdd, "-[AADeviceProvisioningSession addDeviceProvisioningData:sendEmpty:]");
            fuxi_swizzle(devProv, "deviceProvisioningInfo", (IMP)fuxi_aa_dev_prov_info, &gOrigAaDevProvInfo, &gHookedAaDevProvInfo, "-[AADeviceProvisioningSession deviceProvisioningInfo]");
        }

        /* AuthKit NSMutableURLRequest -ak_add* identity headers (22G100 DSC verified). */
        Class akMutReq = objc_getClass("NSMutableURLRequest");
        if (akMutReq) {
            fuxi_swizzle_any(akMutReq, "ak_addAnisetteHeaders", (IMP)fuxi_ak_add_anisette_headers, &gOrigAkAddAnisette, &gHookedAkAddAnisette, "-[NSMutableURLRequest ak_addAnisetteHeaders]");
            fuxi_swizzle_any(akMutReq, "ak_addAttestationDataHeaders", (IMP)fuxi_ak_add_attestation_data_headers, &gOrigAkAddAttest, &gHookedAkAddAttest, "-[NSMutableURLRequest ak_addAttestationDataHeaders]");
            fuxi_swizzle_any(akMutReq, "ak_addClientInfoHeader", (IMP)fuxi_ak_add_client_info_header, &gOrigAkAddClientInfo, &gHookedAkAddClientInfo, "-[NSMutableURLRequest ak_addClientInfoHeader]");
            fuxi_swizzle_any(akMutReq, "ak_addDeviceUDIDHeader", (IMP)fuxi_ak_add_device_udid_header, &gOrigAkAddDevUDID, &gHookedAkAddDevUDID, "-[NSMutableURLRequest ak_addDeviceUDIDHeader]");
            fuxi_swizzle_any(akMutReq, "ak_addProvisioningUDIDHeader", (IMP)fuxi_ak_add_provisioning_udid_header, &gOrigAkAddProvUDID, &gHookedAkAddProvUDID, "-[NSMutableURLRequest ak_addProvisioningUDIDHeader]");
        }

        /* Re-hook after lazy NSBundle loads (dyld4 fires add_image before libobjc registers classes). */
        Class nsBundle = objc_getClass("NSBundle");
        if (nsBundle) {
            fuxi_swizzle_any(nsBundle, "load", (IMP)fuxi_nsbundle_load, &gOrigNsBundleLoad, &gHookedNsBundleLoad, "-[NSBundle load]");
            fuxi_swizzle_any(nsBundle, "loadAndReturnError:", (IMP)fuxi_nsbundle_load_err, &gOrigNsBundleLoadErr, &gHookedNsBundleLoadErr, "-[NSBundle loadAndReturnError:]");
            fuxi_swizzle_any(nsBundle, "principalClass", (IMP)fuxi_nsbundle_principal_class, &gOrigNsBundlePrincipalClass, &gHookedNsBundlePrincipalClass, "-[NSBundle principalClass]");
        }
    }

    if (gRoles & kRoleMescal) {
        Class mescal = objc_getClass("AMSMescal");
        if (mescal) {
            Class meta = object_getClass(mescal);
            fuxi_swizzle(meta, "signaturePromiseFromData:type:bag:", (IMP)fuxi_mescal_promise, &gOrigMescalPromise, &gHookedMescalPromise, "+[AMSMescal signaturePromiseFromData:type:bag:]");
            fuxi_swizzle(meta, "signatureFromData:type:bag:error:", (IMP)fuxi_mescal_sync, &gOrigMescalSync, &gHookedMescalSync, "+[AMSMescal signatureFromData:type:bag:error:]");
        }
        Class msess = objc_getClass("AMSMescalSession");
        fuxi_swizzle(msess, "signData:bag:error:", (IMP)fuxi_mescal_sess_sign, &gOrigMescalSessSign, &gHookedMescalSessSign, "-[AMSMescalSession signData:bag:error:]");
        fuxi_swizzle(msess, "signData:bag:", (IMP)fuxi_mescal_sess_sign_bag, &gOrigMescalSessSignBag, &gHookedMescalSessSignBag, "-[AMSMescalSession signData:bag:]");
        Class mfp = objc_getClass("AMSMescalFairPlay");
        fuxi_swizzle(mfp, "initWithMescalType:logKey:error:", (IMP)fuxi_mescal_fp_init, &gOrigMescalFpInit, &gHookedMescalFpInit, "-[AMSMescalFairPlay initWithMescalType:logKey:error:]");
        fuxi_swizzle_any(mfp, "exchangeData:error:", (IMP)fuxi_mescal_fp_exchange, &gOrigMescalFpExchange, &gHookedMescalFpExchange, "-[AMSMescalFairPlay exchangeData:error:]");
        fuxi_swizzle(mfp, "isComplete", (IMP)fuxi_mescal_fp_complete, &gOrigMescalFpComplete, &gHookedMescalFpComplete, "-[AMSMescalFairPlay isComplete]");
        fuxi_swizzle(mfp, "signData:error:", (IMP)fuxi_mescal_fp_sign, &gOrigMescalFpSign, &gHookedMescalFpSign, "-[AMSMescalFairPlay signData:error:]");
        fuxi_swizzle_any(mfp, "verifySignature:forData:error:", (IMP)fuxi_mescal_fp_verify_sig, &gOrigMescalFpVerifySig, &gHookedMescalFpVerifySig, "-[AMSMescalFairPlay verifySignature:forData:error:]");
        fuxi_swizzle_any(mfp, "verifyPrimeSignature:error:", (IMP)fuxi_mescal_fp_verify_prime, &gOrigMescalFpVerifyPrime, &gHookedMescalFpVerifyPrime, "-[AMSMescalFairPlay verifyPrimeSignature:error:]");
        Class pat = objc_getClass("NSPPrivateAccessTokenFetcher");
        fuxi_swizzle(pat, "fetchTokenWithQueue:completionHandler:", (IMP)fuxi_pat_fetch, &gOrigPatFetch, &gHookedPatFetch, "-[NSPPrivateAccessTokenFetcher fetchTokenWithQueue:completionHandler:]");
        Class mp = objc_getClass("AMSMutablePromise");
        fuxi_swizzle(mp, "finishWithError:", (IMP)fuxi_ams_promise_finish_err, &gOrigAmsPromiseFinishErr, &gHookedAmsPromiseFinishErr, "-[AMSMutablePromise finishWithError:]");
        Class dec = objc_getClass("AMSURLResponseDecoder");
        fuxi_swizzle(dec, "resultFromResult:error:", (IMP)fuxi_ams_resp_decode, &gOrigAmsRespDecode, &gHookedAmsRespDecode, "-[AMSURLResponseDecoder resultFromResult:error:]");
        Class ures = objc_getClass("AMSURLResult");
        fuxi_swizzle(ures, "object", (IMP)fuxi_ams_url_result_obj, &gOrigAmsUrlResultObj, &gHookedAmsUrlResultObj, "-[AMSURLResult object]");
        Class usess = objc_getClass("AMSURLSession");
        fuxi_swizzle(usess, "dataTaskPromiseWithRequest:", (IMP)fuxi_ams_sess_data_task, &gOrigAmsSessDataTask, &gHookedAmsSessDataTask, "-[AMSURLSession dataTaskPromiseWithRequest:]");
        Class amsAni = objc_getClass("AMSAnisette");
        if (amsAni) {
            Class meta = object_getClass(amsAni);
            fuxi_swizzle(meta, "_headersForRequest:account:type:", (IMP)fuxi_ams_anisette_ihdrs, &gOrigAmsAnisetteHdrs, &gHookedAmsAnisetteHdrs, "+[AMSAnisette _headersForRequest:account:type:]");
            fuxi_swizzle(meta, "_handleActionName:actionData:account:type:bag:", (IMP)fuxi_ams_ani_handle_action, &gOrigAmsAniHandleAction, &gHookedAmsAniHandleAction, "+[AMSAnisette _handleActionName:actionData:account:type:bag:]");
            if (fuxi_method_returns_object(meta, "_syncMachineWithActionData:type:account:bag:")) {
                fuxi_swizzle(meta, "_syncMachineWithActionData:type:account:bag:", (IMP)fuxi_ams_anisette_sync_cls, &gOrigAmsAniSyncCls, &gHookedAmsAniSyncCls, "+[AMSAnisette _syncMachineWithActionData:type:account:bag:]");
            }
            if (fuxi_method_returns_object(meta, "_eraseProvisioningForType:account:")) {
                fuxi_swizzle(meta, "_eraseProvisioningForType:account:", (IMP)fuxi_ams_anisette_erase_cls, &gOrigAmsAniEraseCls, &gHookedAmsAniEraseCls, "+[AMSAnisette _eraseProvisioningForType:account:]");
            }
            if (fuxi_method_returns_object(meta, "_eraseProvisioningInformationForType:account:")) {
                fuxi_swizzle(meta, "_eraseProvisioningInformationForType:account:", (IMP)fuxi_ams_anisette_erase_info_cls, &gOrigAmsAniEraseInfoCls, &gHookedAmsAniEraseInfoCls, "+[AMSAnisette _eraseProvisioningInformationForType:account:]");
            }
        }
        Class amsProvTask = objc_getClass("AMSAnisetteProvisionTask");
        if (amsProvTask) {
            fuxi_swizzle(amsProvTask, "_startProvisioningWithOutputSessionID:error:", (IMP)fuxi_ams_prov_start, &gOrigAmsProvStart, &gHookedAmsProvStart, "-[AMSAnisetteProvisionTask _startProvisioningWithOutputSessionID:error:]");
            fuxi_swizzle(amsProvTask, "_processFinishProvisioningResult:sessionID:error:", (IMP)fuxi_ams_prov_finish, &gOrigAmsProvFinish, &gHookedAmsProvFinish, "-[AMSAnisetteProvisionTask _processFinishProvisioningResult:sessionID:error:]");
        }
        Class amsKb = objc_getClass("AMSKeybag");
        if (amsKb) {
            fuxi_swizzle(amsKb, "keybagSyncDataWithAccountID:transactionType:error:", (IMP)fuxi_kb_sync_acct, &gOrigKbSyncAcct, &gHookedKbSyncAcct, "-[AMSKeybag keybagSyncDataWithAccountID:transactionType:error:]");
            fuxi_swizzle(amsKb, "keybagSyncData:transactionType:outError:", (IMP)fuxi_kb_sync_legacy, &gOrigKbSyncLegacy, &gHookedKbSyncLegacy, "-[AMSKeybag keybagSyncData:transactionType:outError:]");
            fuxi_swizzle(amsKb, "keybagSyncDataWithAccountID:transactionType:errorForSwift:", (IMP)fuxi_kb_sync_swift, &gOrigKbSyncSwift, &gHookedKbSyncSwift, "-[AMSKeybag keybagSyncDataWithAccountID:transactionType:errorForSwift:]");
        }
        const char *prog = getprogname();
        if (prog && !strcmp(prog, "accountsd")) {
            Class nsSess = objc_getClass("NSURLSession");
            fuxi_swizzle(nsSess, "dataTaskWithRequest:", (IMP)fuxi_ns_sess_data_task_auth, &gOrigNsSessDataTaskAuth, &gHookedNsSessDataTaskAuth, "-[NSURLSession dataTaskWithRequest:] (auth_native->fast)");
        }
    }

    if (gRoles & kRoleStoreCatalog) {
        Class amsDef = objc_getClass("AMSDefaults");
        fuxi_swizzle_class(amsDef, "enableRemoteSecuritySigning", (IMP)fuxi_store_no_remote_signing, NULL, &gHookedRemoteSignDef, "+[AMSDefaults enableRemoteSecuritySigning]");
        fuxi_swizzle_class(amsDef, "reversePushEnabled", (IMP)fuxi_store_reverse_push_enabled, &gOrigReversePushEnabled, &gHookedReversePushEnabled, "+[AMSDefaults reversePushEnabled]");
        Class reqEnc = objc_getClass("AMSURLRequestEncoder");
        fuxi_swizzle_any(reqEnc, "enableRemoteSecuritySigning", (IMP)fuxi_store_no_remote_signing, NULL, &gHookedRemoteSignEnc, "-[AMSURLRequestEncoder enableRemoteSecuritySigning]");
        Class protoH = objc_getClass("AMSURLProtocolHandler");
        fuxi_swizzle_any(protoH, "shouldEnableReversePushForTask:", (IMP)fuxi_store_should_enable_rp, &gOrigShouldEnableRP, &gHookedShouldEnableRP, "-[AMSURLProtocolHandler shouldEnableReversePushForTask:]");

        if (!fuxi_is_accountsd_proc()) {
            Class mutReq = objc_getClass("NSMutableURLRequest");
            fuxi_swizzle_any(mutReq, "initWithURL:cachePolicy:timeoutInterval:", (IMP)fuxi_store_mreq_init_url, &gOrigMReqInitURL, &gHookedMReqInitURL, "-[NSMutableURLRequest initWithURL:cachePolicy:timeoutInterval:]");
            fuxi_swizzle_any(mutReq, "setURL:", (IMP)fuxi_store_mreq_set_url, &gOrigMReqSetURL, &gHookedMReqSetURL, "-[NSMutableURLRequest setURL:]");
            fuxi_swizzle_any(mutReq, "ams_addCookiesForAccount:clientInfo:bag:cleanupGlobalCookies:", (IMP)fuxi_store_add_cookies4, &gOrigAddCookies4, &gHookedAddCookies4, "-[NSMutableURLRequest ams_addCookiesForAccount:...]");

            Class acctCls = objc_getClass("ACAccount");
            fuxi_swizzle_any(acctCls, "ams_storefront", (IMP)fuxi_store_ams_storefront, &gOrigStorefront, &gHookedStorefront, "-[ACAccount ams_storefront]");
            fuxi_swizzle_any(acctCls, "ams_storefrontForMediaType:", (IMP)fuxi_store_ams_storefront_media, &gOrigStorefrontMedia, &gHookedStorefrontMedia, "-[ACAccount ams_storefrontForMediaType:]");

            Class bagDs = objc_getClass("AMSBagNetworkDataSource");
            fuxi_swizzle_any(bagDs, "cachedStorefront", (IMP)fuxi_store_cached_storefront, &gOrigCachedStorefront, &gHookedCachedStorefront, "-[AMSBagNetworkDataSource cachedStorefront]");
            Class bagFix = objc_getClass("AMSBagFixedAccountProvider");
            fuxi_swizzle_any(bagFix, "bagStorefrontForAccountMediaType:", (IMP)fuxi_store_bag_sf_fixed, &gOrigBagSfFixed, &gHookedBagSfFixed, "-[AMSBagFixedAccountProvider bagStorefrontForAccountMediaType:]");
            Class bagAct = objc_getClass("AMSBagActiveAccountProvider");
            fuxi_swizzle_any(bagAct, "bagStorefrontForAccountMediaType:", (IMP)fuxi_store_bag_sf_active, &gOrigBagSfActive, &gHookedBagSfActive, "-[AMSBagActiveAccountProvider bagStorefrontForAccountMediaType:]");

            Class acctStore = objc_getClass("ACAccountStore");
            fuxi_swizzle_any(acctStore, "_ams_localiTunesAccountForAccountMediaType:updateStorefront:", (IMP)fuxi_store_acct_for_media, &gOrigAcctForMedia, &gHookedAcctForMedia, "-[ACAccountStore _ams_localiTunesAccountForAccountMediaType:updateStorefront:]");
            fuxi_swizzle_any(acctStore, "_updateStorefrontInLocalAccount:", (IMP)fuxi_store_update_sf, &gOrigUpdateSf, &gHookedUpdateSf, "-[ACAccountStore _updateStorefrontInLocalAccount:]");

            Class amsSess = objc_getClass("AMSURLSession");
            fuxi_swizzle_any(amsSess, "createDataTaskWithRequest:signpostID:activity:dataTaskCreationCompletionHandler:requestCompletionHandler:", (IMP)fuxi_store_sess_create, &gOrigSessCreate, &gHookedSessCreate, "-[AMSURLSession createDataTaskWithRequest:...] (apiToken)");
            Class tokSvc = objc_getClass("AMSMediaTokenService");
            fuxi_swizzle_any(tokSvc, "fetchMediaToken", (IMP)fuxi_store_fetch_media_token, &gOrigFetchMediaToken, &gHookedFetchMediaToken, "-[AMSMediaTokenService fetchMediaToken]");
            Class urlRes = objc_getClass("AMSURLResult");
            fuxi_swizzle_any(urlRes, "data", (IMP)fuxi_store_result_data, &gOrigResultData, &gHookedResultData, "-[AMSURLResult data] (iconArtwork)");
        }
    }

    if (gRoles & kRolePush) {
        /* 22G100 apsd: the four APSIdentityUtilities probes are instance methods
         * (the metaclass only exposes +sharedInstance), matching donor is_class_method=false. */
        Class apsUtil = objc_getClass("APSIdentityUtilities");
        if (apsUtil) {
            fuxi_swizzle(apsUtil, "baaPushIdentityEnabled", (IMP)fuxi_aps_util_baa_enabled, &gOrigApsUtilBaaEnabled, &gHookedApsUtilBaaEnabled, "-[APSIdentityUtilities baaPushIdentityEnabled]");
            fuxi_swizzle(apsUtil, "useMultiIdentityProvider", (IMP)fuxi_aps_util_use_multi, &gOrigApsUtilUseMulti, &gHookedApsUtilUseMulti, "-[APSIdentityUtilities useMultiIdentityProvider]");
            fuxi_swizzle(apsUtil, "deviceIdentitySupported", (IMP)fuxi_aps_util_dev_id_supported, &gOrigApsUtilDevIdSupported, &gHookedApsUtilDevIdSupported, "-[APSIdentityUtilities deviceIdentitySupported]");
            fuxi_swizzle(apsUtil, "albertIdentitySupported", (IMP)fuxi_aps_util_albert_supported, &gOrigApsUtilAlbertSupported, &gHookedApsUtilAlbertSupported, "-[APSIdentityUtilities albertIdentitySupported]");
        }
        Class apsKc = objc_getClass("APSKeychainClientIdentityProvider");
        if (apsKc) {
            fuxi_swizzle(apsKc, "_copyClientIdentityFromKeychain:", (IMP)fuxi_aps_kc_copy_identity, &gOrigApsKcCopyIdentity, &gHookedApsKcCopyIdentity, "-[APSKeychainClientIdentityProvider _copyClientIdentityFromKeychain:]");
            fuxi_swizzle(apsKc, "hasUnderlyingIdentityChanged", (IMP)fuxi_aps_kc_has_underlying_changed, &gOrigApsKcHasUnderlyingChanged, &gHookedApsKcHasUnderlyingChanged, "-[APSKeychainClientIdentityProvider hasUnderlyingIdentityChanged]");
        }
    }

    os_unfair_lock_unlock(&gLock);
}

static void fuxi_install_akd_aps_hook(void);

static int gLateRetryArmed = 0;

static void fuxi_schedule_late_rehook(void) {
    if (__atomic_exchange_n(&gLateRetryArmed, 1, __ATOMIC_ACQ_REL) != 0) return;
    dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 30LL * NSEC_PER_MSEC), q, ^{
        fuxi_install_hooks();
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 150LL * NSEC_PER_MSEC), q, ^{
        fuxi_install_hooks();
        __atomic_store_n(&gLateRetryArmed, 0, __ATOMIC_RELEASE);
    });
}

static void fuxi_image_added(const struct mach_header *mh, intptr_t slide) {
    (void)mh;
    (void)slide;
    fuxi_install_hooks();
    fuxi_schedule_late_rehook();
    const char *p = getprogname();
    if (p && !strcmp(p, "akd")) fuxi_install_akd_aps_hook();
}

/* Redwood akd APNs fast-nil guard + cmd=100 suppression:
 * NEVER fabricate a fake APNs token — a fake token tricks akd into entering the
 * 600s APNs-push Piggybacking circle flow (PiggyCircleRequest waiting forever for
 * an APNs reply that can never arrive). Instead, probe [_apsConnection publicToken]
 * on _pushServiceQueue: if nil, return nil immediately (zero 30s APSTokenPopulate
 * stall AND lets akd use direct HTTPS 2FA/SMS); if a real token exists, pass through. */
static NSData *(*orig_ak_public_aps_token)(id, SEL) = nullptr;
static NSString *(*orig_ak_public_aps_token_string)(id, SEL) = nullptr;
static BOOL (*orig_ak_should_process_push)(id, SEL, id, id) = nullptr;
static __thread int t_in_ak_aps_probe = 0;
static uint32_t g_ak_aps_skip_log_cnt = 0;

static NSData *fuxi_ak_public_aps_token(id self, SEL _cmd) {
    if (t_in_ak_aps_probe > 0 || !self) {
        return orig_ak_public_aps_token ? orig_ak_public_aps_token(self, _cmd) : nil;
    }
    Class cls = object_getClass(self);
    Ivar q_ivar = cls ? class_getInstanceVariable(cls, "_pushServiceQueue") : NULL;
    Ivar conn_ivar = cls ? class_getInstanceVariable(cls, "_apsConnection") : NULL;
    if (!q_ivar || !conn_ivar || ivar_getOffset(q_ivar) <= 0 || ivar_getOffset(conn_ivar) <= 0) {
        return orig_ak_public_aps_token ? orig_ak_public_aps_token(self, _cmd) : nil;
    }
    id q_obj = object_getIvar(self, q_ivar);
    if (!q_obj) {
        return orig_ak_public_aps_token ? orig_ak_public_aps_token(self, _cmd) : nil;
    }
    dispatch_queue_t q = (dispatch_queue_t)q_obj;
    __block BOOL hasConn = NO;
    __block BOOL hasTok = NO;
    SEL pubSel = sel_registerName("publicToken");

    t_in_ak_aps_probe++;
    const char *curLbl = dispatch_queue_get_label(DISPATCH_CURRENT_QUEUE_LABEL);
    const char *qLbl = dispatch_queue_get_label(q);
    if (curLbl && qLbl && qLbl[0] && !strcmp(curLbl, qLbl)) {
        id conn = object_getIvar(self, conn_ivar);
        hasConn = (conn != nil);
        if (conn && [conn respondsToSelector:pubSel]) {
            NSData *tok = ((NSData *(*)(id, SEL))objc_msgSend)(conn, pubSel);
            hasTok = (tok != nil);
        }
    } else {
        dispatch_sync(q, ^{
            id conn = object_getIvar(self, conn_ivar);
            hasConn = (conn != nil);
            if (conn && [conn respondsToSelector:pubSel]) {
                NSData *tok = ((NSData *(*)(id, SEL))objc_msgSend)(conn, pubSel);
                hasTok = (tok != nil);
            }
        });
    }
    t_in_ak_aps_probe--;

    if (hasConn && hasTok) {
        return orig_ak_public_aps_token ? orig_ak_public_aps_token(self, _cmd) : nil;
    }
    if (__atomic_fetch_add(&g_ak_aps_skip_log_cnt, 1, __ATOMIC_RELAXED) < 8) {
        os_log_error(gLog, "FuxiAppleID: akd _publicAPSToken fast-nil (conn=%d, bypass 30s stall & 600s APNs piggybacking)", hasConn ? 1 : 0);
    }
    return nil;
}

static NSString *fuxi_ak_public_aps_token_string(id self, SEL _cmd) {
    if (!self || !orig_ak_public_aps_token) {
        return orig_ak_public_aps_token_string ? orig_ak_public_aps_token_string(self, _cmd) : nil;
    }
    NSData *tok = fuxi_ak_public_aps_token(self, sel_registerName("_publicAPSToken"));
    if (!tok) return nil;
    return orig_ak_public_aps_token_string ? orig_ak_public_aps_token_string(self, _cmd) : nil;
}

#define FUXI_SELF_2FA_DISABLE_PATH "/private/var/db/fuxi-redwood-adi/disable_self_2fa.txt"

static BOOL fuxi_self_2fa_enabled(void) {
    return access(FUXI_SELF_2FA_DISABLE_PATH, F_OK) != 0;
}

static BOOL fuxi_fetch_login_code(uint32_t *out_code) {
    if (out_code != NULL) *out_code = 0u;
    if (out_code == NULL) return NO;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NO;
    struct timeval tv = { 8, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(FUXI_ANI_DEFAULT_PORT);
    int rc;
    do {
        rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    } while (rc < 0 && errno == EINTR);
    if (rc != 0) {
        close(fd);
        return NO;
    }
    const char *req = "GET /login_code HTTP/1.1\r\nHost: 127.0.0.1:6969\r\nAccept: application/json\r\nConnection: close\r\n\r\n";
    size_t rlen = strlen(req);
    size_t sent = 0u;
    while (sent < rlen) {
        ssize_t nw = send(fd, req + sent, rlen - sent, 0);
        if (nw < 0 && errno == EINTR) continue;
        if (nw <= 0) { close(fd); return NO; }
        sent += (size_t)nw;
    }
    char raw[4096];
    size_t got = 0u;
    while (got + 1u < sizeof(raw)) {
        ssize_t nr = recv(fd, raw + got, sizeof(raw) - 1u - got, 0);
        if (nr < 0 && errno == EINTR) continue;
        if (nr <= 0) break;
        got += (size_t)nr;
    }
    close(fd);
    raw[got] = '\0';
    size_t hdrEnd = 0u;
    long httpCode = 0L;
    if (!fuxi_ani_find_hdr_end(raw, got, &hdrEnd) ||
        !fuxi_ani_parse_http_status_line(raw, hdrEnd, &httpCode) ||
        httpCode != 200L || hdrEnd >= got) {
        memset(raw, 0, sizeof(raw));
        return NO;
    }
    NSData *body = [NSData dataWithBytes:raw + hdrEnd length:got - hdrEnd];
    memset(raw, 0, sizeof(raw));
    id parsed = [NSJSONSerialization JSONObjectWithData:body options:0 error:nil];
    if (![parsed isKindOfClass:NSDictionary.class]) return NO;
    id codeObj = ((NSDictionary *)parsed)[@"code"];
    if (![codeObj isKindOfClass:NSNumber.class]) return NO;
    return fuxi_ak_login_code_validate([(NSNumber *)codeObj longLongValue], out_code) ? YES : NO;
}

static id (*orig_ak_generate_login_code)(id, SEL, NSError **) = nullptr;
static uint32_t g_ak_codegen_log_cnt = 0;

static id fuxi_ak_generate_login_code(id self, SEL _cmd, NSError **errorOut) {
    if (fuxi_self_2fa_enabled()) {
        uint32_t code = 0u;
        if (fuxi_fetch_login_code(&code)) {
            if (errorOut != NULL) *errorOut = nil;
            if (__atomic_fetch_add(&g_ak_codegen_log_cnt, 1u, __ATOMIC_RELAXED) < 16u) {
                os_log_error(gLog, "FuxiAppleID[akd]: AKAppleIDCodeGenerator generateLoginCode -> local ADI OK");
            }
            return [NSNumber numberWithUnsignedInt:code];
        }
        if (__atomic_fetch_add(&g_ak_codegen_log_cnt, 1u, __ATOMIC_RELAXED) < 16u) {
            os_log_error(gLog, "FuxiAppleID[akd]: AKAppleIDCodeGenerator local /login_code unavailable, delegating to orig");
        }
    }
    return orig_ak_generate_login_code ? orig_ak_generate_login_code(self, _cmd, errorOut) : nil;
}

static BOOL fuxi_ak_should_process_push(id self, SEL _cmd, id message, id account) {
    if (message) {
        SEL cmdSel = sel_registerName("command");
        if ([message respondsToSelector:cmdSel]) {
            NSUInteger cmd = ((NSUInteger (*)(id, SEL))objc_msgSend)(message, cmdSel);
            BOOL self2fa = fuxi_self_2fa_enabled();
            if (fuxi_ak_push_should_suppress_cmd(self2fa ? true : false, (uint64_t)cmd)) {
                os_log_error(gLog, "FuxiAppleID: akd suppress 2FA login-code push cmd=100 (self-2FA disabled)");
                return NO;
            }
            if (self2fa && cmd == FUXI_AK_PUSH_CMD_LOGIN_CODE) {
                static uint32_t sAllowLog = 0;
                if (__atomic_fetch_add(&sAllowLog, 1u, __ATOMIC_RELAXED) < 16u) {
                    os_log_error(gLog, "FuxiAppleID: akd allow 2FA login-code push cmd=100 (self-2FA active)");
                }
            }
        }
    }
    return orig_ak_should_process_push ? orig_ak_should_process_push(self, _cmd, message, account) : NO;
}

static void fuxi_install_akd_aps_hook(void) {
    static bool done_aps = false;
    static bool done_codegen = false;
    if (!done_codegen) {
        Class cgCls = objc_getClass("AKAppleIDCodeGenerator");
        if (cgCls) {
            Method cm = class_getClassMethod(cgCls, sel_registerName("generateLoginCode:"));
            if (cm) {
                orig_ak_generate_login_code = (id (*)(id, SEL, NSError **))method_getImplementation(cm);
                method_setImplementation(cm, (IMP)fuxi_ak_generate_login_code);
                done_codegen = true;
                os_log_error(gLog, "FuxiAppleID: hooked +[AKAppleIDCodeGenerator generateLoginCode:] in akd (self-2FA)");
            }
        }
    }
    if (done_aps) return;
    Class cls = objc_getClass("AKAppleIDPushHelperService");
    if (!cls) return;
    int cnt = 0;
    Method m = class_getInstanceMethod(cls, sel_registerName("_publicAPSToken"));
    if (m) {
        orig_ak_public_aps_token = (NSData *(*)(id, SEL))method_getImplementation(m);
        method_setImplementation(m, (IMP)fuxi_ak_public_aps_token);
        cnt++;
        Method ms = class_getInstanceMethod(cls, sel_registerName("publicAPSTokenString"));
        if (ms) {
            orig_ak_public_aps_token_string = (NSString *(*)(id, SEL))method_getImplementation(ms);
            method_setImplementation(ms, (IMP)fuxi_ak_public_aps_token_string);
            cnt++;
        }
    }
    Method mp = class_getInstanceMethod(cls, sel_registerName("_shouldProcessPushMessage:withAccount:"));
    if (mp) {
        orig_ak_should_process_push = (BOOL (*)(id, SEL, id, id))method_getImplementation(mp);
        method_setImplementation(mp, (IMP)fuxi_ak_should_process_push);
        cnt++;
    }
    done_aps = true;
    os_log_error(gLog, "FuxiAppleID: hooked AKAppleIDPushHelperService in akd (count=%d, fast-nil + self-2FA cmd100)", cnt);
}

// ============================================================================
// 5. apsd Standalone P12 Client Identity (kRolePush, apsd only)
// ============================================================================
/* Loads the standalone APNs identity minted by redwood_nacd:
 *   /private/var/db/fuxi-redwood-adi/apns_identity.p12 (primary)
 *   /private/var/mobile/Library/ApplePushService/apns_identity.p12 (fallback)
 * via SecPKCS12Import with an empty passphrase and serves the cached
 * SecIdentityRef from APSKeychainClientIdentityProvider. While a P12 identity
 * is loaded, APSIdentityUtilities reports BAA/MultiIdentityProvider off and
 * albertIdentitySupported on; when the file is absent every hook falls back to
 * the original implementation (native apsd behavior, no crash in sandbox). */
static pthread_mutex_t gApsdIdMu = PTHREAD_MUTEX_INITIALIZER;
static SecIdentityRef gApsdIdentity = NULL;
static int64_t gApsdLastAttemptMs = 0;
static BOOL gApsdLoggedMiss = NO;

/* gOrigAps* / gHookedAps* are declared before fuxi_install_hooks() above. */

#define FUXI_APSD_P12_MIN_BYTES 128
#define FUXI_APSD_P12_MAX_BYTES 65536
#define FUXI_APSD_RETRY_TTL_MS 5000LL

static BOOL fuxi_apsd_cache_fresh(int64_t cachedAtMs, int64_t nowMs, int64_t ttlMs) {
    if (cachedAtMs <= 0 || ttlMs <= 0 || nowMs < cachedAtMs) return NO;
    return (nowMs - cachedAtMs) < ttlMs;
}

static BOOL fuxi_apsd_read_p12_file(const char *path, uint8_t *buf, size_t cap, size_t *outLen, int *outErrno) {
    if (outLen) *outLen = 0;
    if (outErrno) *outErrno = 0;
    if (!path || !buf || cap == 0) return NO;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (outErrno) *outErrno = errno;
        return NO;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        if (outErrno) *outErrno = errno;
        close(fd);
        return NO;
    }
    int64_t fsize = (int64_t)st.st_size;
    if ((st.st_mode & S_IFMT) != S_IFREG ||
        (st.st_mode & (S_IWGRP | S_IROTH | S_IWOTH)) != 0 ||
        fsize < FUXI_APSD_P12_MIN_BYTES || fsize > (int64_t)cap) {
        if (outErrno) *outErrno = EACCES;
        close(fd);
        return NO;
    }
    size_t target = (size_t)fsize;
    size_t off = 0;
    while (off < target) {
        ssize_t r = read(fd, buf + off, target - off);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            if (outErrno) *outErrno = (r < 0) ? errno : EIO;
            close(fd);
            return NO;
        }
        off += (size_t)r;
    }
    close(fd);
    if (outLen) *outLen = off;
    return YES;
}

static void fuxi_apsd_load_p12_locked(void) {
    static const char *const kPaths[2] = {
        "/private/var/db/fuxi-redwood-adi/apns_identity.p12",
        "/private/var/mobile/Library/ApplePushService/apns_identity.p12",
    };
    uint8_t *buf = (uint8_t *)malloc(FUXI_APSD_P12_MAX_BYTES);
    if (!buf) return;
    size_t len = 0;
    int chosen = -1;
    int lastErr = ENOENT;
    for (int i = 0; i < 2; ++i) {
        int err = 0;
        if (fuxi_apsd_read_p12_file(kPaths[i], buf, FUXI_APSD_P12_MAX_BYTES, &len, &err)) {
            chosen = i;
            break;
        }
        if (err != 0) lastErr = err;
    }
    if (chosen < 0) {
        memset(buf, 0, FUXI_APSD_P12_MAX_BYTES);
        free(buf);
        if (!gApsdLoggedMiss && lastErr != ENOENT) {
            gApsdLoggedMiss = YES;
            os_log_error(gLog, "FuxiAppleID: apsd P12 unreadable errno=%d (native identity path)", lastErr);
        }
        return;
    }
    @autoreleasepool {
        NSData *p12 = [NSData dataWithBytes:buf length:len];
        NSDictionary *opts = @{ (__bridge id)kSecImportExportPassphrase : @"" };
        CFArrayRef items = NULL;
        OSStatus st = SecPKCS12Import((__bridge CFDataRef)p12, (__bridge CFDictionaryRef)opts, &items);
        if (st == errSecSuccess && items != NULL) {
            CFIndex cnt = CFArrayGetCount(items);
            for (CFIndex idx = 0; idx < cnt; ++idx) {
                CFTypeRef elem = CFArrayGetValueAtIndex(items, idx);
                if (!elem || CFGetTypeID(elem) != CFDictionaryGetTypeID()) continue;
                CFTypeRef val = CFDictionaryGetValue((CFDictionaryRef)elem, kSecImportItemIdentity);
                if (!val || CFGetTypeID(val) != SecIdentityGetTypeID()) continue;
                SecIdentityRef ident = (SecIdentityRef)val;
                SecCertificateRef cert = NULL;
                SecKeyRef pkey = NULL;
                OSStatus certSt = SecIdentityCopyCertificate(ident, &cert);
                OSStatus keySt = SecIdentityCopyPrivateKey(ident, &pkey);
                if (certSt == errSecSuccess && cert != NULL && keySt == errSecSuccess && pkey != NULL) {
                    gApsdIdentity = (SecIdentityRef)CFRetain(ident);
                    os_log(gLog, "FuxiAppleID: apsd loaded standalone P12 identity path=%{public}s bytes=%lu",
                           kPaths[chosen], (unsigned long)len);
                } else {
                    os_log_error(gLog, "FuxiAppleID: apsd P12 identity invalid cert_st=%d key_st=%d",
                                 (int)certSt, (int)keySt);
                }
                if (cert != NULL) CFRelease(cert);
                if (pkey != NULL) CFRelease(pkey);
                if (gApsdIdentity != NULL) break;
            }
            CFRelease(items);
        } else {
            os_log_error(gLog, "FuxiAppleID: apsd SecPKCS12Import failed path=%{public}s status=%d bytes=%lu",
                         kPaths[chosen], (int)st, (unsigned long)len);
        }
    }
    memset(buf, 0, FUXI_APSD_P12_MAX_BYTES);
    free(buf);
}

static SecIdentityRef fuxi_apsd_copy_cached_identity(void) {
    if (!(gRoles & kRolePush)) return NULL;
    pthread_mutex_lock(&gApsdIdMu);
    if (gApsdIdentity != NULL) {
        SecIdentityRef out = (SecIdentityRef)CFRetain(gApsdIdentity);
        pthread_mutex_unlock(&gApsdIdMu);
        return out;
    }
    int64_t nowMs = fuxi_monotonic_ms();
    if (gApsdLastAttemptMs == 0 || !fuxi_apsd_cache_fresh(gApsdLastAttemptMs, nowMs, FUXI_APSD_RETRY_TTL_MS)) {
        gApsdLastAttemptMs = nowMs;
        fuxi_apsd_load_p12_locked();
    }
    SecIdentityRef out = (gApsdIdentity != NULL) ? (SecIdentityRef)CFRetain(gApsdIdentity) : NULL;
    pthread_mutex_unlock(&gApsdIdMu);
    return out;
}

static BOOL fuxi_apsd_has_identity(void) {
    SecIdentityRef ident = fuxi_apsd_copy_cached_identity();
    if (ident != NULL) {
        CFRelease(ident);
        return YES;
    }
    return NO;
}

static BOOL fuxi_aps_util_baa_enabled(id self, SEL _cmd) {
    if (fuxi_apsd_has_identity()) return NO;
    auto orig = (BOOL (*)(id, SEL))gOrigApsUtilBaaEnabled;
    return orig ? orig(self, _cmd) : NO;
}

static BOOL fuxi_aps_util_use_multi(id self, SEL _cmd) {
    if (fuxi_apsd_has_identity()) return NO;
    auto orig = (BOOL (*)(id, SEL))gOrigApsUtilUseMulti;
    return orig ? orig(self, _cmd) : NO;
}

static BOOL fuxi_aps_util_dev_id_supported(id self, SEL _cmd) {
    if (fuxi_apsd_has_identity()) return NO;
    auto orig = (BOOL (*)(id, SEL))gOrigApsUtilDevIdSupported;
    return orig ? orig(self, _cmd) : NO;
}

static BOOL fuxi_aps_util_albert_supported(id self, SEL _cmd) {
    if (fuxi_apsd_has_identity()) return YES;
    auto orig = (BOOL (*)(id, SEL))gOrigApsUtilAlbertSupported;
    return orig ? orig(self, _cmd) : NO;
}

static void fuxi_aps_kc_copy_identity(id self, SEL _cmd, SecIdentityRef *outIdentity) {
    SecIdentityRef ident = fuxi_apsd_copy_cached_identity();
    if (ident != NULL) {
        if (outIdentity != NULL) {
            *outIdentity = ident;
        } else {
            CFRelease(ident);
        }
        return;
    }
    auto orig = (void (*)(id, SEL, SecIdentityRef *))gOrigApsKcCopyIdentity;
    if (orig) orig(self, _cmd, outIdentity);
}

static BOOL fuxi_aps_kc_has_underlying_changed(id self, SEL _cmd) {
    if (fuxi_apsd_has_identity()) return NO;
    auto orig = (BOOL (*)(id, SEL))gOrigApsKcHasUnderlyingChanged;
    return orig ? orig(self, _cmd) : NO;
}

#define FUXI_VCP_HEVC_CFG_PATH "/System/Library/MediaCapture/vcp_hevc.cfg"

static bool fuxi_vcp_access_probe(const char *path) {
    return access(path, R_OK) == 0;
}

/* Never latches absence: if the bindfs camera mount/file appears after first access(),
 * later registration probes retry instead of staying on slow VCPHEVC defaults forever. */
static bool fuxi_vcp_cfg_ready(void) {
    static int sReady = 0;
    return nuwa_vcp_cfg_ready_poll(&sReady, fuxi_vcp_access_probe, FUXI_VCP_HEVC_CFG_PATH);
}

static bool fuxi_is_vcp_domain(CFStringRef ident) {
    return ident != NULL &&
           CFGetTypeID(ident) == CFStringGetTypeID() &&
           CFEqual(ident, CFSTR("com.apple.VideoProcessing"));
}

static bool fuxi_is_vcp_config_key(CFStringRef key) {
    return key != NULL &&
           CFGetTypeID(key) == CFStringGetTypeID() &&
           CFEqual(key, CFSTR("config"));
}

static CFDictionaryRef fuxi_vcp_prefs_dict(void) {
    static CFDictionaryRef sDict = NULL;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const void *k = CFSTR("config");
        const void *v = CFSTR(FUXI_VCP_HEVC_CFG_PATH);
        sDict = CFDictionaryCreate(kCFAllocatorDefault, &k, &v, 1,
                                   &kCFTypeDictionaryKeyCallBacks,
                                   &kCFTypeDictionaryValueCallBacks);
    });
    return sDict;
}

static CFArrayRef fuxi_vcp_prefs_keys(void) {
    static CFArrayRef sKeys = NULL;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const void *k = CFSTR("config");
        sKeys = CFArrayCreate(kCFAllocatorDefault, &k, 1, &kCFTypeArrayCallBacks);
    });
    return sKeys;
}

static void fuxi_log_vcp_cfg_hit(const char *via) {
    static int sLogged = 0;
    if (__atomic_exchange_n(&sLogged, 1, __ATOMIC_RELAXED) == 0) {
        os_log(gLog, "FuxiAppleID: VCPHEVC config served via %{public}s -> %{public}s", via, FUXI_VCP_HEVC_CFG_PATH);
    }
}

static bool fuxi_prefs_source_is_vcp(id src) {
    if (!src) return false;
    SEL domSel = sel_registerName("domainIdentifier");
    if (![src respondsToSelector:domSel]) return false;
    CFStringRef domain = ((CFStringRef (*)(id, SEL))objc_msgSend)(src, domSel);
    return fuxi_is_vcp_domain(domain);
}

static void fuxi_install_vcphevc_config_hooks(void);
static void fuxi_register_vcphevc_encoder(void);
static int gFuxiVcpEncoderRegistered = 0;
static int gFuxiVcpRegisterBusy = 0;
static int gFuxiVcpRetryScheduled = 0;
static int gFuxiVcpHooksInstalled = 0;
static int gFuxiVcpInstallLogged = 0;
static os_unfair_lock gFuxiVcpInstallLock = OS_UNFAIR_LOCK_INIT;

/* Locked CFPrefs callbacks and dyld image-added callbacks must never swizzle,
 * dlopen or VTRegister inline. Mark work pending and hand it to a serial
 * dispatch queue so all swizzles/registration run outside CFPrefs/dyld locks. */
static dispatch_queue_t fuxi_vcp_retry_queue(void) {
    static dispatch_once_t once;
    static dispatch_queue_t q;
    dispatch_once(&once, ^{
        q = dispatch_queue_create("org.unixnu.fuxi.vcp-retry", DISPATCH_QUEUE_SERIAL);
    });
    return q;
}

static void fuxi_vcp_schedule_retry(void) {
    if (__atomic_load_n(&gFuxiVcpHooksInstalled, __ATOMIC_ACQUIRE) > 0 &&
        __atomic_load_n(&gFuxiVcpEncoderRegistered, __ATOMIC_ACQUIRE) > 0) {
        return;
    }
    if (__atomic_exchange_n(&gFuxiVcpRetryScheduled, 1, __ATOMIC_ACQ_REL) != 0) return;
    dispatch_async(fuxi_vcp_retry_queue(), ^{
        fuxi_install_vcphevc_config_hooks();
        fuxi_register_vcphevc_encoder();
        __atomic_store_n(&gFuxiVcpRetryScheduled, 0, __ATOMIC_RELEASE);
    });
}

static void fuxi_install_vcphevc_config_hooks(void) {
    if (__atomic_load_n(&gFuxiVcpHooksInstalled, __ATOMIC_ACQUIRE) > 0) return;
    os_unfair_lock_lock(&gFuxiVcpInstallLock);
    if (__atomic_load_n(&gFuxiVcpHooksInstalled, __ATOMIC_ACQUIRE) > 0) {
        os_unfair_lock_unlock(&gFuxiVcpInstallLock);
        return;
    }
    static int sSrcHooked[2][3];
    static int sXprefsHooked[2];
    static int sPartialLogged = 0;
    const char *srcClasses[] = { "CFPrefsPlistSource", "CFPrefsSearchListSource" };
    SEL copyDictSel = sel_registerName("alreadylocked_copyDictionary");
    SEL copyKeysSel = sel_registerName("alreadylocked_copyKeyList");
    SEL copyValSel = sel_registerName("alreadylocked_copyValueForKey:");
    for (size_t i = 0; i < sizeof(srcClasses) / sizeof(srcClasses[0]); ++i) {
        Class cls = objc_getClass(srcClasses[i]);
        if (!cls) continue;
        Class superCls = class_getSuperclass(cls);

        Method md = class_getInstanceMethod(cls, copyDictSel);
        if (!sSrcHooked[i][0] && md && md != class_getInstanceMethod(superCls, copyDictSel)) {
            typedef CFDictionaryRef (*FuxiCopyDictFn)(id, SEL);
            FuxiCopyDictFn orig = (FuxiCopyDictFn)method_getImplementation(md);
            const char *cname = srcClasses[i];
            IMP repl = imp_implementationWithBlock(^CFDictionaryRef(id obj) {
                if (fuxi_prefs_source_is_vcp(obj) && fuxi_vcp_cfg_ready()) {
                    fuxi_vcp_schedule_retry();
                    CFDictionaryRef d = fuxi_vcp_prefs_dict();
                    if (d) {
                        fuxi_log_vcp_cfg_hit(cname);
                        return (CFDictionaryRef)CFRetain(d);
                    }
                }
                return orig(obj, copyDictSel);
            });
            method_setImplementation(md, repl);
            sSrcHooked[i][0] = 1;
        }

        Method mk = class_getInstanceMethod(cls, copyKeysSel);
        if (!sSrcHooked[i][1] && mk && mk != class_getInstanceMethod(superCls, copyKeysSel)) {
            typedef CFArrayRef (*FuxiCopyKeysFn)(id, SEL);
            FuxiCopyKeysFn orig = (FuxiCopyKeysFn)method_getImplementation(mk);
            const char *cname = srcClasses[i];
            IMP repl = imp_implementationWithBlock(^CFArrayRef(id obj) {
                if (fuxi_prefs_source_is_vcp(obj) && fuxi_vcp_cfg_ready()) {
                    fuxi_vcp_schedule_retry();
                    CFArrayRef ks = fuxi_vcp_prefs_keys();
                    if (ks) {
                        fuxi_log_vcp_cfg_hit(cname);
                        return (CFArrayRef)CFRetain(ks);
                    }
                }
                return orig(obj, copyKeysSel);
            });
            method_setImplementation(mk, repl);
            sSrcHooked[i][1] = 1;
        }

        Method mv = class_getInstanceMethod(cls, copyValSel);
        if (!sSrcHooked[i][2] && mv && mv != class_getInstanceMethod(superCls, copyValSel)) {
            typedef CFTypeRef (*FuxiCopyValFn)(id, SEL, CFStringRef);
            FuxiCopyValFn orig = (FuxiCopyValFn)method_getImplementation(mv);
            const char *cname = srcClasses[i];
            IMP repl = imp_implementationWithBlock(^CFTypeRef(id obj, CFStringRef key) {
                if (fuxi_prefs_source_is_vcp(obj) && fuxi_is_vcp_config_key(key) && fuxi_vcp_cfg_ready()) {
                    fuxi_vcp_schedule_retry();
                    fuxi_log_vcp_cfg_hit(cname);
                    return CFRetain(CFSTR(FUXI_VCP_HEVC_CFG_PATH));
                }
                return orig(obj, copyValSel, key);
            });
            method_setImplementation(mv, repl);
            sSrcHooked[i][2] = 1;
        }
    }

    Class xprefs = objc_getClass("_CFXPreferences");
    if (xprefs) {
        SEL appValSel = sel_registerName("copyAppValueForKey:identifier:container:configurationURL:");
        Method ma = class_getInstanceMethod(xprefs, appValSel);
        if (!sXprefsHooked[0] && ma) {
            typedef CFTypeRef (*FuxiCopyAppValFn)(id, SEL, CFStringRef, CFStringRef, CFStringRef, CFURLRef);
            FuxiCopyAppValFn orig = (FuxiCopyAppValFn)method_getImplementation(ma);
            IMP repl = imp_implementationWithBlock(^CFTypeRef(id obj, CFStringRef key, CFStringRef ident,
                                                              CFStringRef container, CFURLRef cfgURL) {
                if (fuxi_is_vcp_domain(ident) && fuxi_is_vcp_config_key(key) && fuxi_vcp_cfg_ready()) {
                    fuxi_vcp_schedule_retry();
                    fuxi_log_vcp_cfg_hit("_CFXPreferences.copyAppValue");
                    return CFRetain(CFSTR(FUXI_VCP_HEVC_CFG_PATH));
                }
                return orig(obj, appValSel, key, ident, container, cfgURL);
            });
            method_setImplementation(ma, repl);
            sXprefsHooked[0] = 1;
        }

        SEL valSel = sel_registerName("copyValueForKey:identifier:user:host:container:");
        Method mv = class_getInstanceMethod(xprefs, valSel);
        if (!sXprefsHooked[1] && mv) {
            typedef CFTypeRef (*FuxiCopyValFullFn)(id, SEL, CFStringRef, CFStringRef, CFStringRef, CFStringRef, CFStringRef);
            FuxiCopyValFullFn orig = (FuxiCopyValFullFn)method_getImplementation(mv);
            IMP repl = imp_implementationWithBlock(^CFTypeRef(id obj, CFStringRef key, CFStringRef ident,
                                                              CFStringRef user, CFStringRef host, CFStringRef container) {
                if (fuxi_is_vcp_domain(ident) && fuxi_is_vcp_config_key(key) && fuxi_vcp_cfg_ready()) {
                    fuxi_vcp_schedule_retry();
                    fuxi_log_vcp_cfg_hit("_CFXPreferences.copyValue");
                    return CFRetain(CFSTR(FUXI_VCP_HEVC_CFG_PATH));
                }
                return orig(obj, valSel, key, ident, user, host, container);
            });
            method_setImplementation(mv, repl);
            sXprefsHooked[1] = 1;
        }
    }

    const unsigned hooked = (unsigned)(sSrcHooked[0][0] + sSrcHooked[0][1] + sSrcHooked[0][2] +
                                       sSrcHooked[1][0] + sSrcHooked[1][1] + sSrcHooked[1][2] +
                                       sXprefsHooked[0] + sXprefsHooked[1]);
    enum { kFuxiVcpExpectedHooks = 8u }; /* 2 CFPrefsSource classes * 3 + _CFXPreferences * 2 */
    if (!nuwa_vcp_hooks_latch_if_complete(&gFuxiVcpHooksInstalled, hooked, kFuxiVcpExpectedHooks)) {
        if (__atomic_exchange_n(&sPartialLogged, 1, __ATOMIC_RELAXED) == 0) {
            os_log_error(gLog, "FuxiAppleID: VCPHEVC preference hooks partial (%u/%u; will retry in safe context)",
                         hooked, (unsigned)kFuxiVcpExpectedHooks);
        }
        os_unfair_lock_unlock(&gFuxiVcpInstallLock);
        return;
    }
    if (__atomic_exchange_n(&gFuxiVcpInstallLogged, 1, __ATOMIC_RELAXED) == 0) {
        if (fuxi_vcp_cfg_ready()) {
            os_log(gLog, "FuxiAppleID: VCPHEVC preference hooks installed (%u methods, cfg=%{public}s)", hooked, FUXI_VCP_HEVC_CFG_PATH);
        } else {
            os_log_error(gLog, "FuxiAppleID: VCPHEVC preference hooks installed early (%u methods); %{public}s absent (will serve once present)",
                         hooked, FUXI_VCP_HEVC_CFG_PATH);
        }
    }
    os_unfair_lock_unlock(&gFuxiVcpInstallLock);
}

static void fuxi_register_vcphevc_encoder(void) {
    if (__atomic_load_n(&gFuxiVcpEncoderRegistered, __ATOMIC_ACQUIRE) > 0) return;
    if (__atomic_exchange_n(&gFuxiVcpRegisterBusy, 1, __ATOMIC_ACQ_REL) != 0) return;
    fuxi_install_vcphevc_config_hooks();
    if (__atomic_load_n(&gFuxiVcpEncoderRegistered, __ATOMIC_ACQUIRE) > 0) {
        __atomic_store_n(&gFuxiVcpRegisterBusy, 0, __ATOMIC_RELEASE);
        return;
    }
    void *codec = dlopen("/System/Library/VideoCodecs/VCPHEVC.videocodec", RTLD_NOW | RTLD_LOCAL);
    void *vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW | RTLD_GLOBAL);
    void *create = codec ? dlsym(codec, "HEVCVideoEncoder_CreateInstance") : NULL;
    typedef int (*FuxiVtRegFn)(uint32_t, CFDictionaryRef, void *);
    FuxiVtRegFn regFn = vt ? (FuxiVtRegFn)dlsym(vt, "VTRegisterVideoEncoderWithInfo") : NULL;
    CFStringRef *idKey = vt ? (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_EncoderID") : NULL;
    CFStringRef *nameKey = vt ? (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_EncoderName") : NULL;
    CFStringRef *hwKey = vt ? (CFStringRef *)dlsym(vt, "kVTVideoEncoderList_IsHardwareAccelerated") : NULL;
    if (!create || !regFn || !idKey || !nameKey || !hwKey || !*idKey || !*nameKey || !*hwKey) {
        static int sUnavailableLogged = 0;
        if (__atomic_exchange_n(&sUnavailableLogged, 1, __ATOMIC_RELAXED) == 0) {
            os_log_error(gLog, "FuxiAppleID: VCPHEVC software HEVC encoder unavailable (codec=%p vt=%p)", codec, vt);
        }
        __atomic_store_n(&gFuxiVcpRegisterBusy, 0, __ATOMIC_RELEASE);
        return;
    }
    const void *keys[] = { *idKey, *nameKey, *hwKey };
    const void *vals[] = { CFSTR("com.apple.videotoolbox.videoencoder.hevc.vcp"),
                           CFSTR("HEVC (VCPHEVC, software)"), kCFBooleanFalse };
    CFDictionaryRef info = CFDictionaryCreate(NULL, keys, vals, 3,
                                              &kCFTypeDictionaryKeyCallBacks,
                                              &kCFTypeDictionaryValueCallBacks);
    if (info) {
        int st = regFn(0x68766331u /* 'hvc1' */, info, create);
        CFRelease(info);
        if (st == 0) __atomic_store_n(&gFuxiVcpEncoderRegistered, 1, __ATOMIC_RELEASE);
        os_log(gLog, "FuxiAppleID: registered VCPHEVC software HEVC encoder ('hvc1' status=%d)", st);
    }
    __atomic_store_n(&gFuxiVcpRegisterBusy, 0, __ATOMIC_RELEASE);
}

/* Later safe-context retry point for videocodecd when vcp_hevc.cfg appears
 * after the constructor one-shot registration: dyld image loads and CFPrefs
 * VideoProcessing hooks only mark retry pending; swizzle/dlopen/VTRegister run
 * on the serial queue in fuxi_vcp_schedule_retry(), never inside CFPrefs/dyld
 * callbacks. */
static void fuxi_vcp_image_added(const struct mach_header *mh, intptr_t slide) {
    (void)mh;
    (void)slide;
    fuxi_vcp_schedule_retry();
}

__attribute__((constructor)) static void fuxi_appleid_init(void) {
    const char *prog = getprogname();
    gLog = os_log_create("org.unixnu.fuxi.appleid", "compat");
    if (!prog) return;
    if (!strcmp(prog, "videocodecd")) {
        (void)fuxi_vcp_retry_queue();
        fuxi_vcp_cfg_ready();
        fuxi_register_vcphevc_encoder();
        _dyld_register_func_for_add_image(fuxi_vcp_image_added);
        fuxi_vcp_schedule_retry();
        return;
    }
    if (!strcmp(prog, "mobileactivationd")) {
        gRoles = kRoleActivation;
    } else if (!strcmp(prog, "akd")) {
        gRoles = kRoleKeychain | kRoleAnisette;
        fuxi_install_akd_aps_hook();
    } else if (!strcmp(prog, "apsd")) {
        gRoles = kRoleKeychain | kRolePush;
    } else if (!strcmp(prog, "accountsd")) {
        gRoles = kRoleKeychain | kRoleAbsinthe | kRoleBagShim | kRoleFairPlayUA | kRoleAnisette | kRoleMescal | kRoleStoreCatalog;
    } else if (!strcmp(prog, "appstored") || !strcmp(prog, "itunesstored") ||
               !strcmp(prog, "amsaccountsd") || !strcmp(prog, "AppStore") ||
               !strcmp(prog, "jetpackassetd") || !strcmp(prog, "MobileStore") ||
               !strcmp(prog, "Podcasts") || !strcmp(prog, "Music") ||
               !strcmp(prog, "amsengagementd") || !strcmp(prog, "storekitd") ||
               !strcmp(prog, "itunescloudd")) {
        gRoles = kRoleKeychain | kRoleBagShim | kRoleFairPlayUA | kRoleAnisette | kRoleMescal | kRoleStoreCatalog;
    } else if (!strcmp(prog, "appleaccountd")) {
        gRoles = kRoleKeychain | kRoleAbsinthe | kRoleAnisette;
    } else if (!strcmp(prog, "Preferences")) {
        gRoles = kRoleKeychain | kRoleAbsinthe | kRoleFairPlayUA | kRoleAnisette | kRoleMescal;
    } else if (!strcmp(prog, "ind") || !strcmp(prog, "familycircled") || !strcmp(prog, "cloudd") ||
               !strcmp(prog, "cdpd") || !strcmp(prog, "dataaccessd") || !strcmp(prog, "bird") ||
               !strcmp(prog, "cloudphotod") || !strcmp(prog, "findmylocated") ||
               !strcmp(prog, "com.apple.sbd") || !strcmp(prog, "EscrowSecurityAlert") ||
               !strcmp(prog, "ProtectedCloudKeySyncing") || !strcmp(prog, "escrowsecurityalert") ||
               !strcmp(prog, "photolibraryd") || !strcmp(prog, "calaccessd") ||
               !strcmp(prog, "syncdefaultsd") || !strcmp(prog, "gamed") ||
               !strcmp(prog, "icloudmailagent") || !strcmp(prog, "mstreamd")) {
        gRoles = kRoleKeychain | kRoleAbsinthe | kRoleAnisette;
    }
    if (gRoles != kRoleNone) {
        os_log(gLog, "FuxiAppleID: loaded in %{public}s roles=0x%x", prog, gRoles);
        fuxi_install_hooks();
        _dyld_register_func_for_add_image(fuxi_image_added);
    }
}
