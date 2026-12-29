// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// Store-only FairPlay task & Variant-B DownloadDispatch hooks for iOS 18.6.2 / 22G100.
// Ported from https://github.com/GIT-LINCC/nx789j-hakios-ios26 (PART 4C + w58l + zero-VM enroll).
#import <Foundation/Foundation.h>
#import <mach-o/dyld.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <os/log.h>

#include "NuwaFairPlayHooksCore.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define NUWA_DD_CONFIGURATOR_UA \
    "Configurator/2.21 (Macintosh; OS X 15.6; 24G90) AppleWebKit/605.1.15"
#define NUWA_DD_MAC_CLIENT_INFO \
    "<MacBookPro18,2> <macOS;15.6;24G90> <com.apple.AuthKit/1 (com.apple.dt.Xcode/3594.4.19)>"
#define NUWA_DD_AUTHORIZE_PATH "/commerce/machine/authorize"
#define NUWA_DD_FALLBACK_IOS_UA \
    "appstored/1.0 iOS/18.6.2 model/iPhone14,3 hwp/t8110 build/22G100 (6; dt:320)"
#define NUWA_DD_DOWNLOAD_DISPATCH_URL \
    "https://downloaddispatch.itunes.apple.com/WebObjects/DownloadDispatch.woa/wa/ent/download"
#define NUWA_DD_VOLUME_STORE_PATH \
    "/WebObjects/MZFinance.woa/wa/volumeStoreDownloadProduct"
#define NUWA_DD_REDOWNLOAD_URL \
    "https://downloaddispatch.itunes.apple.com/r/redownload"
#define NUWA_DD_UPDATE_PRODUCT_URL \
    "https://downloaddispatch.itunes.apple.com/up/updateProduct"
#define NUWA_DD_FINANCE_BUY_PRODUCT_PATH \
    "/WebObjects/MZFinance.woa/wa/buyProduct"
#define NUWA_DD_BUY_PRODUCT_PATH \
    "/WebObjects/MZBuy.woa/wa/buyProduct"
#define NUWA_DD_DEFAULT_BUY_HOST "p25-buy.itunes.apple.com"
#define NUWA_DD_DEFAULT_STOREFRONT "143441-1,29"

typedef id (*NuwaObjcAllocFn)(id, SEL) __attribute__((ns_returns_retained));
typedef id (*NuwaObjcInit1Fn)(__attribute__((ns_consumed)) id, SEL, id) __attribute__((ns_returns_retained));

@interface NuwaDDNoRedirectDelegate : NSObject <NSURLSessionTaskDelegate>
@end

@implementation NuwaDDNoRedirectDelegate
- (void)URLSession:(NSURLSession *)session
              task:(NSURLSessionTask *)task
willPerformHTTPRedirection:(NSHTTPURLResponse *)response
        newRequest:(NSURLRequest *)request
 completionHandler:(void (^)(NSURLRequest * _Nullable))completionHandler {
    (void)session;
    (void)task;
    (void)response;
    (void)request;
    if (completionHandler != nil) completionHandler(nil);
}
@end

static os_log_t g_nuwa_fp_log = NULL;
static BOOL g_is_appstored = NO;

static pthread_mutex_t g_nuwa_fp_sinf_lock = PTHREAD_MUTEX_INITIALIZER;
static nuwa_fp_sinf_lru g_nuwa_fp_sinf_cache;
static NSMutableDictionary<NSNumber *, NSData *> *g_nuwa_fp_sinf_data = nil;
static int g_nuwa_fp_sinf_ready = 0;

static pthread_mutex_t g_dd_mu = PTHREAD_MUTEX_INITIALIZER;
static NSMutableDictionary<NSString *, NSString *> *g_dd_cookies = nil;
static NSMutableDictionary<NSString *, NSString *> *g_dd_buy_cookies = nil;
static NSMutableDictionary<NSString *, NSString *> *g_dd_win_buy_hdrs = nil;
static NSMutableDictionary<NSString *, NSString *> *g_dd_win_buy_all_hdrs = nil;
static NSDictionary *g_dd_win_buy_body = nil;
static id g_dd_win_buy_bag = nil;
static NSString *g_dd_xtoken = nil;
static NSString *g_dd_buy_xtoken = nil;
static NSString *g_dd_adsid = nil;
static NSString *g_dd_storefront = nil;
static uint64_t g_dd_dsid = 0ULL;
static NSString *g_dd_buy_host = nil;
static NSString *g_dd_win_buy_cookie_raw = nil;
static NSString *g_dd_win_buy_ua = nil;
static NSString *g_dd_win_buy_url = nil;
static NSString *g_dd_win_buy_guid = nil;
static NSString *g_dd_win_buy_guid_raw = nil;
static __thread int t_in_dd_fetch = 0;
static __thread int t_in_dl_hook = 0;

static pthread_mutex_t g_enroll_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_enroll_done_dsid = 0ULL;
static uint64_t g_enroll_last_dsid = 0ULL;
static int64_t g_enroll_last_ms = 0LL;
static int64_t g_enroll_miss_log_ms = 0LL;
static int g_enroll_twostep_inflight = 0;
static void nuwa_fp_try_enroll_from_account(uint64_t dsidHint, NSString *buyHostHint, NSString *sfHint, const char *reason);
static void nuwa_fp_maybe_trigger_twostep_enroll(uint64_t dsid, NSString *buyHost, NSString *storefront, const char *reason);

static pthread_mutex_t g_hook_mu = PTHREAD_MUTEX_INITIALIZER;
static void (*g_nuwa_fp_download_main)(id, SEL) = NULL;
static void (*g_nuwa_fp_download_main_comp)(id, SEL, id) = NULL;
static void (*g_nuwa_fp_install_main)(id, SEL) = NULL;
static id (*g_orig_ams_encode_purchase)(id, SEL) = NULL;
static id (*g_orig_ams_url_encode_req)(id, SEL, id, id) = NULL;
static void (*g_orig_task_resume)(id, SEL) = NULL;
static void (*g_orig_ams_did_complete)(id, SEL, id, id, id) = NULL;

static int64_t nuwa_fp_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0LL;
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static BOOL nuwa_fp_store_process(void) {
    const char *name = getprogname();
    return name != NULL && (strcmp(name, "appstored") == 0 || strcmp(name, "AppStore") == 0);
}

static uint64_t nuwa_fp_number(id value) {
    if ([value isKindOfClass:[NSNumber class]]) {
        long long sv = [(NSNumber *)value longLongValue];
        return sv > 0 ? (uint64_t)sv : 0ULL;
    }
    if ([value isKindOfClass:[NSString class]]) {
        const char *s = [(NSString *)value UTF8String];
        if (s != NULL && s[0] != '\0') {
            char *end = NULL;
            unsigned long long v = strtoull(s, &end, 10);
            if (end != NULL && *end == '\0') return (uint64_t)v;
        }
    }
    return 0ULL;
}

static id nuwa_fp_ivar_object(id object, const char *name) {
    if (object == nil || name == NULL) return nil;
    Class cls = object_getClass(object);
    Ivar ivar = cls != Nil ? class_getInstanceVariable(cls, name) : NULL;
    return (ivar != NULL && ivar_getOffset(ivar) > 0) ? object_getIvar(object, ivar) : nil;
}

static NSMutableDictionary *nuwa_fp_mutable_properties(id object) {
    id existing = nuwa_fp_ivar_object(object, "_propertyValues");
    if ([existing isKindOfClass:[NSMutableDictionary class]]) return (NSMutableDictionary *)existing;
    if (![existing isKindOfClass:[NSDictionary class]]) return nil;
    Class cls = object_getClass(object);
    Ivar ivar = cls != Nil ? class_getInstanceVariable(cls, "_propertyValues") : NULL;
    if (ivar == NULL) return nil;
    NSMutableDictionary *copy = [(NSDictionary *)existing mutableCopy];
    object_setIvar(object, ivar, copy);
    return copy;
}

static uint64_t nuwa_fp_item_id(id install) {
    id props = nuwa_fp_ivar_object(install, "_propertyValues");
    if (![props isKindOfClass:[NSDictionary class]]) return 0ULL;
    uint64_t item = nuwa_fp_number(((NSDictionary *)props)[@"item_id"]);
    if (item == 0ULL) item = nuwa_fp_number(((NSDictionary *)props)[@"adam_id"]);
    return item;
}

static BOOL nuwa_fp_armed_exists(void) {
    struct stat st;
    if (lstat(NUWA_FP_APPS_ARMED_PATH, &st) == 0 && S_ISREG(st.st_mode)) return YES;
    return lstat(NUWA_FP_ARMED_PATH, &st) == 0 && S_ISREG(st.st_mode);
}

static const char *nuwa_fp_sinf_dir_path(void) {
    NSString *tmp = NSTemporaryDirectory();
    const char *fs = (tmp.length > 0u) ? tmp.fileSystemRepresentation : NULL;
    return (fs != NULL && fs[0] == '/') ? fs : NUWA_FP_SINF_DIR;
}

static void nuwa_fp_cache_sinf(uint64_t item, NSData *sinf) {
    char path[640];
    int fd;
    size_t offset = 0u;
    if (item == 0ULL || ![sinf isKindOfClass:[NSData class]] ||
        !nuwa_fp_sinf_size_valid((size_t)sinf.length) ||
        !nuwa_fp_format_sinf_path_in_dir(nuwa_fp_sinf_dir_path(), item, path, sizeof(path))) return;
    NSData *copyData = [sinf copy];
    if (copyData == nil) return;
    pthread_mutex_lock(&g_nuwa_fp_sinf_lock);
    if (!g_nuwa_fp_sinf_ready) {
        nuwa_fp_sinf_lru_init(&g_nuwa_fp_sinf_cache);
        g_nuwa_fp_sinf_data = [[NSMutableDictionary alloc] initWithCapacity:NUWA_FP_SINF_LRU_CAPACITY];
        g_nuwa_fp_sinf_ready = 1;
    }
    {
        uint64_t victim = 0ULL;
        uint64_t oldest = UINT64_MAX;
        for (size_t i = 0u; i < NUWA_FP_SINF_LRU_CAPACITY; ++i) {
            const nuwa_fp_sinf_entry *entry = &g_nuwa_fp_sinf_cache.entries[i];
            if (entry->item_id == item) { victim = 0ULL; break; }
            if (entry->item_id != 0ULL && entry->stamp < oldest) { oldest = entry->stamp; victim = entry->item_id; }
        }
        [g_nuwa_fp_sinf_data setObject:copyData forKey:@(item)];
        (void)nuwa_fp_sinf_lru_put(&g_nuwa_fp_sinf_cache, item, (const uint8_t *)copyData.bytes, (size_t)copyData.length);
        if (victim != 0ULL) {
            BOOL stillPresent = NO;
            for (size_t i = 0u; i < NUWA_FP_SINF_LRU_CAPACITY; ++i) {
                if (g_nuwa_fp_sinf_cache.entries[i].item_id == victim) { stillPresent = YES; break; }
            }
            if (!stillPresent) [g_nuwa_fp_sinf_data removeObjectForKey:@(victim)];
        }
    }
    pthread_mutex_unlock(&g_nuwa_fp_sinf_lock);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    while (offset < (size_t)copyData.length) {
        ssize_t n = write(fd, (const uint8_t *)copyData.bytes + offset, (size_t)copyData.length - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { (void)ftruncate(fd, 0); break; }
        offset += (size_t)n;
    }
    (void)fchmod(fd, 0600);
    (void)close(fd);
}

static NSData *nuwa_fp_read_sinf_file(uint64_t item) {
    char path[640];
    struct stat st;
    int fd;
    uint8_t *bytes;
    size_t offset = 0u;
    NSData *result = nil;
    if (!nuwa_fp_format_sinf_path_in_dir(nuwa_fp_sinf_dir_path(), item, path, sizeof(path))) return nil;
    fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return nil;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        !nuwa_fp_sinf_size_valid((size_t)st.st_size)) { close(fd); return nil; }
    bytes = (uint8_t *)malloc((size_t)st.st_size);
    if (bytes == NULL) { close(fd); return nil; }
    while (offset < (size_t)st.st_size) {
        ssize_t n = read(fd, bytes + offset, (size_t)st.st_size - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        offset += (size_t)n;
    }
    close(fd);
    if (offset == (size_t)st.st_size) result = [NSData dataWithBytes:bytes length:offset];
    free(bytes);
    return result;
}

static NSData *nuwa_fp_cached_sinf(uint64_t item) {
    NSData *result = nil;
    pthread_mutex_lock(&g_nuwa_fp_sinf_lock);
    if (g_nuwa_fp_sinf_ready) {
        const nuwa_fp_sinf_entry *entry = nuwa_fp_sinf_lru_get(&g_nuwa_fp_sinf_cache, item);
        if (entry != NULL) result = [NSData dataWithBytes:entry->bytes length:entry->length];
    }
    pthread_mutex_unlock(&g_nuwa_fp_sinf_lock);
    return result != nil ? result : nuwa_fp_read_sinf_file(item);
}

static NSDictionary *nuwa_fp_loopback_get_json(uint16_t port, NSString *path, uint32_t timeoutMs, int *statusOut) {
    uint8_t *buf = (uint8_t *)malloc(65536u);
    if (buf == NULL) return nil;
    size_t rlen = 0u;
    int st = 0;
    int ok = nuwa_fp_http_request_loopback(port, "GET", path.UTF8String, NULL, NULL, 0u,
                                           buf, 65536u, &rlen, timeoutMs, &st);
    if (statusOut != NULL) *statusOut = st;
    NSDictionary *dict = nil;
    if (ok && st == 200 && rlen > 0u) {
        id parsed = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:buf length:rlen] options:0 error:nil];
        if ([parsed isKindOfClass:[NSDictionary class]]) dict = (NSDictionary *)parsed;
    }
    free(buf);
    return dict;
}

static NSData *nuwa_fp_sapd_sign_sha1(NSData *xmlBody) {
    if (xmlBody.length == 0u) return nil;
    uint8_t sha20[20];
    nuwa_dd_sha1((const uint8_t *)xmlBody.bytes, (size_t)xmlBody.length, sha20);
    uint8_t resp[4096];
    size_t rlen = 0u;
    int st = 0;
    if (nuwa_fp_http_request_loopback(NUWA_FP_SAPD_PORT, "POST", "/sign", "application/octet-stream",
                                      sha20, sizeof(sha20), resp, sizeof(resp), &rlen, 15000u, &st) &&
        st == 200 && rlen > 0u) {
        return [NSData dataWithBytes:resp length:rlen];
    }
    rlen = 0u;
    st = 0;
    if (nuwa_fp_http_request_loopback(NUWA_FP_ANI_PORT, "POST", "/mescal-sign", "application/octet-stream",
                                      sha20, sizeof(sha20), resp, sizeof(resp), &rlen, 15000u, &st) &&
        st == 200 && rlen > 0u) {
        return [NSData dataWithBytes:resp length:rlen];
    }
    return nil;
}

static void nuwa_fp_maybe_trigger_online_enroll(uint64_t dsid, NSString *xToken, NSString *buyHost, NSString *storefront) {
    int armed = nuwa_fp_armed_exists() ? 1 : 0;
    int hasTok = (xToken != nil && xToken.length > 0u && xToken.length <= 4096u) ? 1 : 0;
    int64_t nowMs = nuwa_fp_monotonic_ms();
    pthread_mutex_lock(&g_enroll_mu);
    int go = nuwa_fp_should_auto_enroll_online(g_is_appstored ? 1 : 0, armed, dsid, hasTok,
                                               g_enroll_done_dsid, g_enroll_last_dsid, nowMs, g_enroll_last_ms);
    if (go) {
        g_enroll_last_dsid = dsid;
        g_enroll_last_ms = nowMs;
    }
    pthread_mutex_unlock(&g_enroll_mu);
    if (!go) return;

    NSString *tokCopy = [xToken copy];
    NSString *sfCopy = (storefront != nil && storefront.length > 0u) ? [storefront copy] : nil;
    char podBuf[16] = "";
    if (buyHost != nil && buyHost.UTF8String != NULL) {
        nuwa_dd_extract_pod_tag(buyHost.UTF8String, podBuf, sizeof(podBuf));
    }
    NSString *podCopy = (podBuf[0] != '\0' && strcmp(podBuf, "none") != 0 && strcmp(podBuf, "buy") != 0)
        ? [NSString stringWithUTF8String:podBuf] : nil;

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        @autoreleasepool {
            NSMutableDictionary *payload = [@{ @"dsid": @(dsid), @"x_token": tokCopy } mutableCopy];
            if (podCopy.length > 0u) payload[@"pod"] = podCopy;
            if (sfCopy.length > 0u) payload[@"storefront"] = sfCopy;
            NSData *body = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
            if (body.length == 0u) return;
            uint8_t resp[8192];
            size_t rlen = 0u;
            int st = 0;
            (void)nuwa_fp_http_request_loopback(NUWA_FP_HTTP_PORT, "POST", "/v1/fairplay/auto_enroll",
                                                "application/json", (const uint8_t *)body.bytes, (size_t)body.length,
                                                resp, sizeof(resp), &rlen, 30000u, &st);
            if (st == 200 || st == 409) {
                pthread_mutex_lock(&g_enroll_mu);
                g_enroll_done_dsid = dsid;
                pthread_mutex_unlock(&g_enroll_mu);
            }
            if (g_nuwa_fp_log != NULL) {
                os_log_error(g_nuwa_fp_log, "NuwaFairPlayStore: online auto_enroll dsid=%llu pod=%{public}s http=%d bytes=%zu",
                             (unsigned long long)dsid, podCopy != nil ? podCopy.UTF8String : "default", st, rlen);
            }
        }
    });
}

static void nuwa_dd_set_header_ci(NSMutableDictionary<NSString *, NSString *> *dict, NSString *key, NSString *val) {
    if (dict == nil || key == nil) return;
    NSMutableArray<NSString *> *dups = nil;
    for (NSString *ek in dict) {
        if ([ek caseInsensitiveCompare:key] == NSOrderedSame && ![ek isEqualToString:key]) {
            if (dups == nil) dups = [NSMutableArray arrayWithCapacity:2];
            [dups addObject:ek];
        }
    }
    for (NSString *dk in dups) [dict removeObjectForKey:dk];
    if (val != nil && val.length > 0u) dict[key] = val;
    else [dict removeObjectForKey:key];
}

static void nuwa_dd_set_header_ci_if_missing(NSMutableDictionary<NSString *, NSString *> *dict, NSString *key, NSString *val) {
    if (dict == nil || key == nil || val.length == 0u) return;
    for (NSString *ek in dict) {
        if ([ek caseInsensitiveCompare:key] == NSOrderedSame && dict[ek].length > 0u) return;
    }
    dict[key] = val;
}

static void nuwa_dd_merge_cookie_header(NSMutableDictionary<NSString *, NSString *> *dst, NSString *hdr) {
    if (dst == nil || ![hdr isKindOfClass:[NSString class]] || hdr.length == 0u || hdr.length > 65536u) return;
    NSCharacterSet *ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    for (NSString *part in [hdr componentsSeparatedByString:@";"]) {
        NSString *trimmed = [part stringByTrimmingCharactersInSet:ws];
        NSRange eq = [trimmed rangeOfString:@"="];
        if (eq.location == NSNotFound || eq.location == 0u) continue;
        NSString *k = [[trimmed substringToIndex:eq.location] stringByTrimmingCharactersInSet:ws];
        NSString *v = [[trimmed substringFromIndex:eq.location + 1u] stringByTrimmingCharactersInSet:ws];
        if (k.length > 0u && dst.count < 128u && nuwa_dd_header_value_safe(k.UTF8String, 256u) &&
            nuwa_dd_header_value_safe(v.UTF8String, 8192u)) {
            dst[k] = v;
        }
    }
}

static void nuwa_dd_capture_bag(id bag) {
    if (!g_is_appstored || t_in_dd_fetch > 0 || bag == nil) return;
    pthread_mutex_lock(&g_dd_mu);
    g_dd_win_buy_bag = bag;
    pthread_mutex_unlock(&g_dd_mu);
}

static void nuwa_dd_capture_request(id req) {
    if (!g_is_appstored || t_in_dd_fetch > 0 || ![req isKindOfClass:[NSURLRequest class]]) return;
    NSURLRequest *urlReq = (NSURLRequest *)req;
    NSURL *reqURL = urlReq.URL;
    NSString *host = reqURL.host;
    if (host == nil || !nuwa_dd_cookie_host_allowed(host.UTF8String)) return;
    BOOL isBuyHost = nuwa_dd_is_buy_host(host.UTF8String) != 0;
    BOOL isDdHost = nuwa_dd_str_eq_ci(host.UTF8String, "downloaddispatch.itunes.apple.com") != 0;
    NSString *path = reqURL.path;
    BOOL isBuyProduct = isBuyHost && path != nil && nuwa_dd_is_buy_product_path(path.UTF8String) != 0;
    BOOL isBuyOrDl = (isBuyHost || isDdHost) && path != nil && nuwa_dd_is_download_capture_path(path.UTF8String) != 0;
    NSDictionary<NSString *, NSString *> *hdrs = urlReq.allHTTPHeaderFields;

    NSString *parsedURL = nil;
    NSString *parsedGuid = nil;
    NSString *parsedGuidRaw = nil;
    NSDictionary *parsedBody = nil;
    if (isBuyOrDl) {
        if (isBuyProduct) {
            parsedURL = [NSString stringWithFormat:@"https://%@%@", host.lowercaseString, path];
        }
        NSURLComponents *comps = [NSURLComponents componentsWithURL:reqURL resolvingAgainstBaseURL:NO];
        for (NSURLQueryItem *qi in comps.queryItems) {
            if ([qi.name isKindOfClass:[NSString class]] && [qi.name caseInsensitiveCompare:@"guid"] == NSOrderedSame &&
                [qi.value isKindOfClass:[NSString class]]) {
                if (nuwa_dd_header_value_safe(qi.value.UTF8String, 64u)) parsedGuidRaw = [qi.value copy];
                char cleanG[41] = "";
                if (nuwa_dd_parse_hw_tail4_hex(qi.value.UTF8String, NULL, cleanG, NULL)) {
                    parsedGuid = [NSString stringWithUTF8String:cleanG];
                }
                break;
            }
        }
        NSData *body = urlReq.HTTPBody;
        if (body.length > 0u && body.length <= 262144u) {
            id pl = [NSPropertyListSerialization propertyListWithData:body options:NSPropertyListImmutable format:NULL error:nil];
            if ([pl isKindOfClass:[NSDictionary class]]) {
                NSDictionary *bd = (NSDictionary *)pl;
                if (bd.count <= 64u) parsedBody = [bd copy];
                if ([bd[@"guid"] isKindOfClass:[NSString class]]) {
                    NSString *bg = (NSString *)bd[@"guid"];
                    if (parsedGuidRaw == nil && nuwa_dd_header_value_safe(bg.UTF8String, 64u)) parsedGuidRaw = [bg copy];
                    if (parsedGuid == nil) {
                        char cleanG[41] = "";
                        if (nuwa_dd_parse_hw_tail4_hex(bg.UTF8String, NULL, cleanG, NULL)) {
                            parsedGuid = [NSString stringWithUTF8String:cleanG];
                        }
                    }
                }
            }
        }
    }

    pthread_mutex_lock(&g_dd_mu);
    if (g_dd_cookies == nil) g_dd_cookies = [NSMutableDictionary dictionaryWithCapacity:24];
    if (g_dd_buy_cookies == nil) g_dd_buy_cookies = [NSMutableDictionary dictionaryWithCapacity:24];
    if (g_dd_win_buy_hdrs == nil) g_dd_win_buy_hdrs = [NSMutableDictionary dictionaryWithCapacity:16];
    if (g_dd_win_buy_all_hdrs == nil) g_dd_win_buy_all_hdrs = [NSMutableDictionary dictionaryWithCapacity:24];
    if (isBuyHost) g_dd_buy_host = host.lowercaseString;
    if (isBuyOrDl) {
        if (parsedURL.length > 0u) g_dd_win_buy_url = parsedURL;
        if (parsedGuid.length > 0u) g_dd_win_buy_guid = parsedGuid;
        if (parsedGuidRaw.length > 0u) g_dd_win_buy_guid_raw = parsedGuidRaw;
        if (parsedBody.count > 0u && (isBuyProduct || parsedBody[@"salableAdamId"] != nil)) g_dd_win_buy_body = parsedBody;
    }
    for (NSString *k in hdrs) {
        id vo = hdrs[k];
        if (![k isKindOfClass:[NSString class]] || ![vo isKindOfClass:[NSString class]]) continue;
        NSString *v = (NSString *)vo;
        if ([k caseInsensitiveCompare:@"Cookie"] == NSOrderedSame) {
            nuwa_dd_merge_cookie_header(g_dd_cookies, v);
            if (isBuyHost || isDdHost) {
                nuwa_dd_merge_cookie_header(g_dd_buy_cookies, v);
                if (isBuyOrDl && nuwa_dd_header_value_safe(v.UTF8String, 65536u) &&
                    nuwa_dd_should_overwrite_buy_cookie(isBuyHost ? 1 : 0, g_dd_win_buy_cookie_raw.length > 0u ? 1 : 0)) {
                    g_dd_win_buy_cookie_raw = [v copy];
                }
            }
        } else if ([k caseInsensitiveCompare:@"User-Agent"] == NSOrderedSame) {
            if (isBuyOrDl && nuwa_dd_header_value_safe(v.UTF8String, 512u)) g_dd_win_buy_ua = [v copy];
        } else if ([k caseInsensitiveCompare:@"X-Token"] == NSOrderedSame) {
            if (nuwa_dd_header_value_safe(v.UTF8String, 4096u)) {
                g_dd_xtoken = [v copy];
                if (isBuyHost || isDdHost) g_dd_buy_xtoken = [v copy];
            }
        } else if ([k caseInsensitiveCompare:@"X-Apple-ADSID"] == NSOrderedSame) {
            if (nuwa_dd_header_value_safe(v.UTF8String, 128u)) g_dd_adsid = [v copy];
        } else if ([k caseInsensitiveCompare:@"X-Apple-Store-Front"] == NSOrderedSame) {
            if (nuwa_dd_header_value_safe(v.UTF8String, 64u)) g_dd_storefront = [v copy];
        } else if ([k caseInsensitiveCompare:@"X-Dsid"] == NSOrderedSame ||
                   [k caseInsensitiveCompare:@"iCloud-DSID"] == NSOrderedSame) {
            uint64_t parsed = nuwa_fp_number(v);
            if (parsed > 0ULL) {
                if (g_dd_dsid != 0ULL && parsed != g_dd_dsid) {
                    [g_dd_cookies removeAllObjects];
                    [g_dd_buy_cookies removeAllObjects];
                    [g_dd_win_buy_hdrs removeAllObjects];
                    [g_dd_win_buy_all_hdrs removeAllObjects];
                    g_dd_win_buy_body = nil;
                    g_dd_xtoken = nil;
                    g_dd_buy_xtoken = nil;
                    g_dd_win_buy_cookie_raw = nil;
                }
                g_dd_dsid = parsed;
            }
        }
        if (isBuyOrDl && nuwa_dd_is_cloneable_auth_header(k.UTF8String) && nuwa_dd_header_value_safe(v.UTF8String, 4096u)) {
            nuwa_dd_set_header_ci(g_dd_win_buy_hdrs, k, [v copy]);
        }
        if (isBuyOrDl && nuwa_dd_is_cloneable_buy_header(k.UTF8String) && nuwa_dd_header_value_safe(v.UTF8String, 4096u)) {
            nuwa_dd_set_header_ci(g_dd_win_buy_all_hdrs, k, [v copy]);
        }
    }
    uint64_t snapDsid = g_dd_dsid;
    NSString *snapTok = (g_dd_buy_xtoken.length > 0u) ? g_dd_buy_xtoken : g_dd_xtoken;
    NSString *snapHost = g_dd_buy_host;
    NSString *snapSf = g_dd_storefront;
    pthread_mutex_unlock(&g_dd_mu);
    if (isBuyHost && snapDsid > 0ULL && snapTok.length > 0u) {
        nuwa_fp_maybe_trigger_online_enroll(snapDsid, snapTok, snapHost, snapSf);
    } else if ((isBuyHost || isBuyOrDl) && !nuwa_fp_armed_exists()) {
        nuwa_fp_try_enroll_from_account(snapDsid, snapHost, snapSf, "capture_req");
    }
}

static void nuwa_dd_capture_response(NSURLResponse *resp) {
    if (!g_is_appstored || t_in_dd_fetch > 0 || ![resp isKindOfClass:[NSHTTPURLResponse class]]) return;
    NSHTTPURLResponse *hr = (NSHTTPURLResponse *)resp;
    NSURL *u = hr.URL;
    if (u == nil || u.host == nil || !nuwa_dd_cookie_host_allowed(u.host.UTF8String)) return;
    BOOL isBuyHost = nuwa_dd_is_buy_host(u.host.UTF8String) != 0;
    NSDictionary *fields = hr.allHeaderFields;
    if (![fields isKindOfClass:[NSDictionary class]] || fields.count == 0u) return;
    NSArray<NSHTTPCookie *> *cookies = [NSHTTPCookie cookiesWithResponseHeaderFields:fields forURL:u];
    NSString *podHost = nil;
    NSString *respSf = nil;
    for (id rk in fields) {
        if (![rk isKindOfClass:[NSString class]]) continue;
        NSString *ks = (NSString *)rk;
        id rv = fields[rk];
        if (![rv isKindOfClass:[NSString class]]) continue;
        if ([ks caseInsensitiveCompare:@"pod"] == NSOrderedSame) {
            char pbuf[64] = "";
            if (nuwa_dd_build_pod_buy_host([(NSString *)rv UTF8String], pbuf, sizeof(pbuf))) {
                podHost = [NSString stringWithUTF8String:pbuf];
            }
        } else if ([ks caseInsensitiveCompare:@"X-Set-Apple-Store-Front"] == NSOrderedSame &&
                   nuwa_dd_header_value_safe([(NSString *)rv UTF8String], 64u)) {
            respSf = [(NSString *)rv copy];
        }
    }
    pthread_mutex_lock(&g_dd_mu);
    if (g_dd_cookies == nil) g_dd_cookies = [NSMutableDictionary dictionaryWithCapacity:24];
    if (g_dd_buy_cookies == nil) g_dd_buy_cookies = [NSMutableDictionary dictionaryWithCapacity:24];
    for (NSHTTPCookie *c in cookies) {
        if (c.name.length > 0u && c.value != nil) {
            g_dd_cookies[c.name] = c.value;
            if (isBuyHost) g_dd_buy_cookies[c.name] = c.value;
        }
    }
    if (podHost != nil) g_dd_buy_host = podHost;
    else if (isBuyHost) g_dd_buy_host = u.host.lowercaseString;
    if (respSf != nil) g_dd_storefront = respSf;
    pthread_mutex_unlock(&g_dd_mu);
}

static NSURLSession *nuwa_dd_session(void) {
    static NSURLSession *sess = nil;
    static NuwaDDNoRedirectDelegate *del = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = 10.0;
        cfg.timeoutIntervalForResource = 12.0;
        cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        cfg.HTTPShouldSetCookies = NO;
        cfg.HTTPCookieStorage = nil;
        cfg.URLCredentialStorage = nil;
        cfg.URLCache = nil;
        del = [[NuwaDDNoRedirectDelegate alloc] init];
        sess = [NSURLSession sessionWithConfiguration:cfg delegate:del delegateQueue:nil];
    });
    return sess;
}

static NSData *nuwa_dd_sync_http(NSURLRequest *req, long *statusOut) {
    if (statusOut != NULL) *statusOut = 0;
    if (req == nil) return nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    __block NSData *outData = nil;
    __block long outStatus = 0;
    t_in_dd_fetch++;
    NSURLSessionDataTask *task = [nuwa_dd_session() dataTaskWithRequest:req
                                                      completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        (void)error;
        if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
            outStatus = (long)[(NSHTTPURLResponse *)response statusCode];
        }
        if (data.length > 0u && data.length <= 2u * 1024u * 1024u) {
            outData = [data copy];
        }
        dispatch_semaphore_signal(sem);
    }];
    [task resume];
    t_in_dd_fetch--;
    long waited = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 13LL * NSEC_PER_SEC));
    if (waited != 0) {
        [task cancel];
        return nil;
    }
    if (statusOut != NULL) *statusOut = outStatus;
    return outData;
}

static BOOL nuwa_dd_parse_asset_plist(NSData *respData, const char *sourceTag,
                                      NSString *__autoreleasing *outURL, uint64_t *outFileSize,
                                      uint64_t *outUncompressedSize,
                                      NSArray<NSString *> *__autoreleasing *outChunkHashes,
                                      uint32_t *outChunkSize, NSData *__autoreleasing *outSinf,
                                      const char **outSourceTag) {
    if (respData.length == 0u || outURL == NULL) return NO;
    id pl = [NSPropertyListSerialization propertyListWithData:respData options:NSPropertyListImmutable format:NULL error:nil];
    if (![pl isKindOfClass:[NSDictionary class]]) return NO;
    NSDictionary *root = (NSDictionary *)pl;
    id ft = root[@"failureType"];
    if (([ft isKindOfClass:[NSString class]] && [(NSString *)ft length] > 0u) ||
        ([ft isKindOfClass:[NSNumber class]] && [(NSNumber *)ft longLongValue] != 0)) {
        return NO;
    }
    id stObj = root[@"status"];
    if ([stObj isKindOfClass:[NSNumber class]] && [(NSNumber *)stObj integerValue] != 0) return NO;
    id songsObj = root[@"songList"];
    if (![songsObj isKindOfClass:[NSArray class]] || [(NSArray *)songsObj count] == 0u) return NO;
    id firstObj = [(NSArray *)songsObj objectAtIndex:0u];
    if (![firstObj isKindOfClass:[NSDictionary class]]) return NO;
    NSDictionary *item = (NSDictionary *)firstObj;
    id urlObj = item[@"URL"];
    if (![urlObj isKindOfClass:[NSString class]]) return NO;
    NSString *urlStr = (NSString *)urlObj;

    id dpObj = item[@"dpInfo"] ?: item[@"dp-info"];
    size_t topDpLen = [dpObj isKindOfClass:[NSData class]] ? (size_t)[(NSData *)dpObj length]
        : ([dpObj isKindOfClass:[NSString class]] ? (size_t)[(NSString *)dpObj length] : 0u);
    NSData *sinfData = nil;
    size_t sinfDpLen = 0u;
    id sinfsObj = item[@"sinfs"];
    if ([sinfsObj isKindOfClass:[NSArray class]]) {
        for (id sEntry in (NSArray *)sinfsObj) {
            if (![sEntry isKindOfClass:[NSDictionary class]]) continue;
            NSDictionary *se = (NSDictionary *)sEntry;
            if (sinfData == nil && [se[@"sinf"] isKindOfClass:[NSData class]] && [(NSData *)se[@"sinf"] length] > 0u) {
                sinfData = (NSData *)se[@"sinf"];
            }
            if (sinfDpLen == 0u) {
                id sdp = se[@"dpInfo"] ?: se[@"dp-info"];
                if ([sdp isKindOfClass:[NSData class]]) sinfDpLen = (size_t)[(NSData *)sdp length];
                else if ([sdp isKindOfClass:[NSString class]]) sinfDpLen = (size_t)[(NSString *)sdp length];
            }
        }
    }
    size_t dpLen = nuwa_dd_combined_dp_len(topDpLen, sinfDpLen);
    uint64_t fileSize = 0ULL;
    uint64_t uncomp = 0ULL;
    id assetInfo = item[@"asset-info"];
    if ([assetInfo isKindOfClass:[NSDictionary class]]) {
        NSDictionary *ai = (NSDictionary *)assetInfo;
        fileSize = nuwa_fp_number(ai[@"file-size"]);
        uncomp = nuwa_fp_number(ai[@"uncompressedSize"]);
        if (uncomp == 0ULL) uncomp = nuwa_fp_number(ai[@"uncompressed-size"]);
    }
    if (uncomp == 0ULL) uncomp = nuwa_fp_number(item[@"uncompressedSize"]);
    if (uncomp == 0ULL) uncomp = nuwa_fp_number(item[@"uncompressed-size"]);
    if (!nuwa_dd_validate_asset(urlStr.UTF8String, dpLen, fileSize)) return NO;

    NSArray<NSString *> *chunkHashes = nil;
    uint32_t chunkSize = 0u;
    id chunksObj = item[@"chunks"];
    if ([chunksObj isKindOfClass:[NSDictionary class]]) {
        NSDictionary *cd = (NSDictionary *)chunksObj;
        uint64_t csz = nuwa_fp_number(cd[@"chunkSize"]);
        id hObj = cd[@"hashes"];
        if (csz > 0ULL && csz <= (uint64_t)UINT32_MAX && [hObj isKindOfClass:[NSArray class]] && [(NSArray *)hObj count] > 0u) {
            BOOL allStr = YES;
            for (id h in (NSArray *)hObj) {
                if (![h isKindOfClass:[NSString class]] || [(NSString *)h length] < 32u) { allStr = NO; break; }
            }
            if (allStr) {
                chunkHashes = (NSArray<NSString *> *)hObj;
                chunkSize = (uint32_t)csz;
            }
        }
    }
    *outURL = urlStr;
    if (outFileSize != NULL) *outFileSize = fileSize;
    if (outUncompressedSize != NULL) *outUncompressedSize = uncomp;
    if (outChunkHashes != NULL) *outChunkHashes = chunkHashes;
    if (outChunkSize != NULL) *outChunkSize = chunkSize;
    if (outSinf != NULL) *outSinf = sinfData;
    if (outSourceTag != NULL) *outSourceTag = sourceTag;
    return YES;
}

static id nuwa_dd_find_itunes_account(uint64_t dsid) {
    Class storeCls = objc_getClass("ACAccountStore");
    SEL sharedSel = sel_registerName("ams_sharedAccountStore");
    if (storeCls == Nil || ![(id)storeCls respondsToSelector:sharedSel]) return nil;
    id store = ((id (*)(id, SEL))objc_msgSend)((id)storeCls, sharedSel);
    if (store == nil) return nil;
    if (dsid > 0ULL && [store respondsToSelector:sel_registerName("ams_iTunesAccountWithDSID:")]) {
        id acct = ((id (*)(id, SEL, id))objc_msgSend)(store, sel_registerName("ams_iTunesAccountWithDSID:"), @(dsid));
        if (acct != nil) return acct;
    }
    if ([store respondsToSelector:sel_registerName("ams_activeiTunesAccount")]) {
        return ((id (*)(id, SEL))objc_msgSend)(store, sel_registerName("ams_activeiTunesAccount"));
    }
    return nil;
}

static NSString *nuwa_dd_resolve_secure_token(id acct, NSString *buyXtok, NSString *anyXtok) {
    if (buyXtok.length > 0u && nuwa_dd_header_value_safe(buyXtok.UTF8String, 4096u)) return buyXtok;
    if (acct != nil && [acct respondsToSelector:sel_registerName("ams_secureToken")]) {
        id tok = ((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_secureToken"));
        if ([tok isKindOfClass:[NSString class]] && [(NSString *)tok length] > 0u &&
            nuwa_dd_header_value_safe([(NSString *)tok UTF8String], 4096u)) {
            return (NSString *)tok;
        }
    }
    if (acct != nil) {
        Class storeCls = objc_getClass("ACAccountStore");
        SEL sharedSel = sel_registerName("ams_sharedAccountStore");
        SEL storeSecSel = sel_registerName("ams_secureTokenForAccount:");
        if (storeCls != Nil && [(id)storeCls respondsToSelector:sharedSel]) {
            id store = ((id (*)(id, SEL))objc_msgSend)((id)storeCls, sharedSel);
            if (store != nil && [store respondsToSelector:storeSecSel]) {
                id tok = ((id (*)(id, SEL, id))objc_msgSend)(store, storeSecSel, acct);
                if ([tok isKindOfClass:[NSString class]] && [(NSString *)tok length] > 0u &&
                    nuwa_dd_header_value_safe([(NSString *)tok UTF8String], 4096u)) {
                    return (NSString *)tok;
                }
            }
        }
    }
    if (anyXtok.length > 0u && nuwa_dd_header_value_safe(anyXtok.UTF8String, 4096u)) return anyXtok;
    return nil;
}

static void nuwa_fp_try_enroll_from_account(uint64_t dsidHint, NSString *buyHostHint, NSString *sfHint, const char *reason) {
    if (!nuwa_fp_store_process() || nuwa_fp_armed_exists()) return;
    pthread_mutex_lock(&g_dd_mu);
    uint64_t cachedDsid = g_dd_dsid;
    NSString *cachedBuyXtok = [g_dd_buy_xtoken copy];
    NSString *cachedAnyXtok = [g_dd_xtoken copy];
    NSString *cachedBuyHost = [g_dd_buy_host copy];
    NSString *cachedSf = [g_dd_storefront copy];
    pthread_mutex_unlock(&g_dd_mu);

    uint64_t dsid = (dsidHint > 0ULL) ? dsidHint : cachedDsid;
    id acct = nuwa_dd_find_itunes_account(dsid);
    if (dsid == 0ULL && acct != nil && [acct respondsToSelector:sel_registerName("ams_DSID")]) {
        dsid = nuwa_fp_number(((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_DSID")));
    }
    NSString *tok = nuwa_dd_resolve_secure_token(acct, cachedBuyXtok, cachedAnyXtok);
    NSString *buyHost = (buyHostHint.length > 0u) ? buyHostHint : cachedBuyHost;
    NSString *sf = (sfHint.length > 0u) ? sfHint : nil;
    if (sf == nil && acct != nil && [acct respondsToSelector:sel_registerName("ams_storefront")]) {
        id asf = ((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_storefront"));
        if ([asf isKindOfClass:[NSString class]] && [(NSString *)asf length] > 0u) sf = (NSString *)asf;
    }
    if (sf == nil) sf = cachedSf;

    if (g_is_appstored && dsid > 0ULL && tok.length > 0u) {
        nuwa_fp_maybe_trigger_online_enroll(dsid, tok, buyHost, sf);
        return;
    }
    if (dsid > 0ULL) {
        nuwa_fp_maybe_trigger_twostep_enroll(dsid, buyHost, sf, reason);
        return;
    }
    int64_t nowMs = nuwa_fp_monotonic_ms();
    BOOL shouldLog = NO;
    pthread_mutex_lock(&g_enroll_mu);
    if (g_enroll_miss_log_ms == 0LL || (nowMs > g_enroll_miss_log_ms && (nowMs - g_enroll_miss_log_ms) >= 30000LL)) {
        g_enroll_miss_log_ms = nowMs;
        shouldLog = YES;
    }
    pthread_mutex_unlock(&g_enroll_mu);
    if (shouldLog && g_nuwa_fp_log != NULL) {
        os_log_error(g_nuwa_fp_log,
                     "NuwaFairPlayStore: auto_enroll skipped src=%{public}s acct=%d dsid=%llu hasTok=%d",
                     reason ?: "unknown", acct != nil ? 1 : 0,
                     (unsigned long long)dsid, tok.length > 0u ? 1 : 0);
    }
}

static id nuwa_dd_resolve_live_bag(id cachedBag) {
    if (cachedBag != nil) return cachedBag;
    Class bsCls = objc_getClass("BagService");
    if (bsCls != Nil && [(id)bsCls respondsToSelector:sel_registerName("appstoredService")]) {
        id svc = ((id (*)(id, SEL))objc_msgSend)((id)bsCls, sel_registerName("appstoredService"));
        if (svc != nil && [svc respondsToSelector:sel_registerName("lastBagNoAsyncBlocking")]) {
            id recent = ((id (*)(id, SEL))objc_msgSend)(svc, sel_registerName("lastBagNoAsyncBlocking"));
            if (recent != nil && [recent respondsToSelector:sel_registerName("amsBag")]) {
                id bag = ((id (*)(id, SEL))objc_msgSend)(recent, sel_registerName("amsBag"));
                if (bag != nil) return bag;
            }
        }
    }
    Class amsBagCls = objc_getClass("AMSBag");
    if (amsBagCls != Nil && [(id)amsBagCls respondsToSelector:sel_registerName("bagForProfile:profileVersion:")]) {
        return ((id (*)(id, SEL, id, id))objc_msgSend)((id)amsBagCls, sel_registerName("bagForProfile:profileVersion:"), @"AppStore", @"1");
    }
    return nil;
}

static NSString *nuwa_dd_resolve_ios_ua(NSString *cachedUA) {
    if (cachedUA.length > 0u && nuwa_dd_header_value_safe(cachedUA.UTF8String, 512u)) return cachedUA;
    Class procCls = objc_getClass("AMSProcessInfo");
    Class uaCls = objc_getClass("AMSUserAgent");
    if (procCls != Nil && uaCls != Nil &&
        [(id)procCls respondsToSelector:sel_registerName("currentProcess")] &&
        [(id)uaCls respondsToSelector:sel_registerName("userAgentForProcessInfo:")]) {
        id pi = ((id (*)(id, SEL))objc_msgSend)((id)procCls, sel_registerName("currentProcess"));
        if (pi != nil) {
            id ua = ((id (*)(id, SEL, id))objc_msgSend)((id)uaCls, sel_registerName("userAgentForProcessInfo:"), pi);
            if ([ua isKindOfClass:[NSString class]] && nuwa_dd_header_value_safe([(NSString *)ua UTF8String], 512u)) {
                return (NSString *)ua;
            }
        }
    }
    return @NUWA_DD_FALLBACK_IOS_UA;
}

static NSString *nuwa_dd_resolve_device_guid(NSString *cachedRaw) {
    if (cachedRaw.length > 0u && nuwa_dd_header_value_safe(cachedRaw.UTF8String, 64u)) return cachedRaw;
    Class devCls = objc_getClass("AMSDevice");
    if (devCls != Nil && [(id)devCls respondsToSelector:sel_registerName("deviceGUID")]) {
        id g = ((id (*)(id, SEL))objc_msgSend)((id)devCls, sel_registerName("deviceGUID"));
        if ([g isKindOfClass:[NSString class]] && nuwa_dd_header_value_safe([(NSString *)g UTF8String], 64u)) {
            return (NSString *)g;
        }
    }
    return nil;
}

static NSString *nuwa_dd_build_cookie_header(id acct, NSDictionary<NSString *, NSString *> *genCookies,
                                             NSDictionary<NSString *, NSString *> *buyCookies, NSString *targetHost) {
    NSMutableDictionary<NSString *, NSString *> *m = [NSMutableDictionary dictionaryWithCapacity:24];
    NSURL *buyRoot = [NSURL URLWithString:@"https://buy.itunes.apple.com/"];
    NSURL *tgtURL = [NSURL URLWithString:[NSString stringWithFormat:@"https://%@/", targetHost ?: @"buy.itunes.apple.com"]];
    NSHTTPCookieStorage *cs = [NSHTTPCookieStorage sharedHTTPCookieStorage];
    for (NSURL *u in (tgtURL != nil ? @[buyRoot, tgtURL] : @[buyRoot])) {
        for (NSHTTPCookie *c in [cs cookiesForURL:u]) {
            if (c.name.length > 0u && c.value != nil) m[c.name] = c.value;
        }
        if (acct != nil && [acct respondsToSelector:sel_registerName("ams_cookiesForURL:")]) {
            id ac = ((id (*)(id, SEL, id))objc_msgSend)(acct, sel_registerName("ams_cookiesForURL:"), u);
            if ([ac isKindOfClass:[NSArray class]]) {
                for (id elem in (NSArray *)ac) {
                    if ([elem isKindOfClass:[NSHTTPCookie class]]) {
                        NSHTTPCookie *c = (NSHTTPCookie *)elem;
                        if (c.name.length > 0u && c.value != nil) m[c.name] = c.value;
                    }
                }
            }
        }
    }
    for (NSString *k in genCookies) m[k] = genCookies[k];
    for (NSString *k in buyCookies) m[k] = buyCookies[k];
    NSMutableString *hdr = [NSMutableString stringWithCapacity:512];
    for (NSString *k in m) {
        if (hdr.length > 0u) [hdr appendString:@"; "];
        [hdr appendFormat:@"%@=%@", k, m[k]];
    }
    return hdr;
}

static NSData *nuwa_dd_post_via_ams_encoder(NSString *urlStr, id acct, id bag,
                                            NSDictionary<NSString *, NSString *> *fallbackHdrs,
                                            NSDictionary *bodyDict, long *statusOut) {
    if (statusOut != NULL) *statusOut = 0;
    if (urlStr.length == 0u || bodyDict == nil || bag == nil) return nil;
    Class encCls = objc_getClass("AMSURLRequestEncoder");
    SEL initBagSel = sel_registerName("initWithBag:");
    SEL encodeSel = sel_registerName("requestByEncodingRequest:parameters:");
    if (encCls == Nil || ![encCls instancesRespondToSelector:initBagSel] || ![encCls instancesRespondToSelector:encodeSel]) {
        return nil;
    }
    NSURL *u = [NSURL URLWithString:urlStr];
    NSData *xmlBody = [NSPropertyListSerialization dataWithPropertyList:bodyDict format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
    if (u == nil || xmlBody.length == 0u) return nil;
    id encAlloc = ((NuwaObjcAllocFn)objc_msgSend)((id)encCls, sel_registerName("alloc"));
    id enc = (encAlloc != nil) ? ((NuwaObjcInit1Fn)objc_msgSend)(encAlloc, initBagSel, bag) : nil;
    if (enc == nil) return nil;
    if (acct != nil && [enc respondsToSelector:sel_registerName("setAccount:")]) {
        ((void (*)(id, SEL, id))objc_msgSend)(enc, sel_registerName("setAccount:"), acct);
    }
    Class procCls = objc_getClass("AMSProcessInfo");
    if (procCls != Nil && [(id)procCls respondsToSelector:sel_registerName("currentProcess")] &&
        [enc respondsToSelector:sel_registerName("setClientInfo:")]) {
        id pi = ((id (*)(id, SEL))objc_msgSend)((id)procCls, sel_registerName("currentProcess"));
        if (pi != nil) ((void (*)(id, SEL, id))objc_msgSend)(enc, sel_registerName("setClientInfo:"), pi);
    }
    if ([enc respondsToSelector:sel_registerName("setUrlKnownToBeTrusted:")]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(enc, sel_registerName("setUrlKnownToBeTrusted:"), YES);
    }
    if ([enc respondsToSelector:sel_registerName("setIncludeClientVersions:")]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(enc, sel_registerName("setIncludeClientVersions:"), YES);
    }
    if ([enc respondsToSelector:sel_registerName("setMescalType:")]) {
        ((void (*)(id, SEL, NSInteger))objc_msgSend)(enc, sel_registerName("setMescalType:"), (NSInteger)1);
    }

    NSMutableURLRequest *baseReq = [NSMutableURLRequest requestWithURL:u];
    baseReq.HTTPMethod = @"POST";
    baseReq.HTTPBody = xmlBody;
    [baseReq setValue:@"application/x-apple-plist" forHTTPHeaderField:@"Content-Type"];

    t_in_dd_fetch++;
    id prom = ((id (*)(id, SEL, id, id))objc_msgSend)(enc, encodeSel, baseReq, nil);
    t_in_dd_fetch--;
    if (prom == nil || ![prom respondsToSelector:sel_registerName("addFinishBlock:")]) return nil;

    __block NSURLRequest *encReq = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    void (^fin)(id, id) = ^(id res, id err) {
        (void)err;
        if ([res isKindOfClass:[NSURLRequest class]]) encReq = [(NSURLRequest *)res copy];
        dispatch_semaphore_signal(sem);
    };
    ((void (*)(id, SEL, id))objc_msgSend)(prom, sel_registerName("addFinishBlock:"), fin);
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 4LL * NSEC_PER_SEC)) != 0 || encReq == nil) {
        return nil;
    }

    NSMutableURLRequest *finalReq = [encReq mutableCopy];
    finalReq.HTTPMethod = @"POST";
    if (finalReq.HTTPBody.length == 0u) finalReq.HTTPBody = xmlBody;
    for (NSString *k in [finalReq.allHTTPHeaderFields allKeys]) {
        if (nuwa_dd_is_thinning_header(k.UTF8String)) [finalReq setValue:nil forHTTPHeaderField:k];
    }
    [finalReq setValue:@"application/x-apple-plist" forHTTPHeaderField:@"Content-Type"];
    for (NSString *fk in fallbackHdrs) {
        NSString *fv = fallbackHdrs[fk];
        if (![fv isKindOfClass:[NSString class]] || fv.length == 0u ||
            nuwa_dd_is_thinning_header(fk.UTF8String) ||
            [fk caseInsensitiveCompare:@"X-Apple-ActionSignature"] == NSOrderedSame ||
            [fk caseInsensitiveCompare:@"Content-Type"] == NSOrderedSame) continue;
        if ([finalReq valueForHTTPHeaderField:fk].length == 0u) [finalReq setValue:fv forHTTPHeaderField:fk];
    }
    if ([finalReq valueForHTTPHeaderField:@"X-Apple-ActionSignature"].length == 0u) {
        NSData *sig = nuwa_fp_sapd_sign_sha1(finalReq.HTTPBody.length > 0u ? finalReq.HTTPBody : xmlBody);
        if (sig.length > 0u) {
            [finalReq setValue:[sig base64EncodedStringWithOptions:0] forHTTPHeaderField:@"X-Apple-ActionSignature"];
        }
    }
    return nuwa_dd_sync_http(finalReq, statusOut);
}

static NSData *nuwa_dd_post_plist(NSString *urlStr, NSDictionary<NSString *, NSString *> *headers,
                                  NSDictionary *bodyDict, BOOL signMescal, long *statusOut) {
    if (statusOut != NULL) *statusOut = 0;
    NSURL *u = [NSURL URLWithString:urlStr];
    NSData *xmlBody = [NSPropertyListSerialization dataWithPropertyList:bodyDict format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
    if (u == nil || xmlBody.length == 0u) return nil;
    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:u];
    req.HTTPMethod = @"POST";
    req.HTTPBody = xmlBody;
    for (NSString *k in headers) {
        NSString *v = headers[k];
        if ([v isKindOfClass:[NSString class]] && v.length > 0u) [req setValue:v forHTTPHeaderField:k];
    }
    if (signMescal) {
        NSData *sig = nuwa_fp_sapd_sign_sha1(xmlBody);
        if (sig.length > 0u) [req setValue:[sig base64EncodedStringWithOptions:0] forHTTPHeaderField:@"X-Apple-ActionSignature"];
    }
    return nuwa_dd_sync_http(req, statusOut);
}

static NSString *nuwa_fp_iso_utc_now(void) {
    time_t now = time(NULL);
    struct tm tm_utc;
    memset(&tm_utc, 0, sizeof(tm_utc));
    gmtime_r(&now, &tm_utc);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    return [NSString stringWithUTF8String:buf];
}

static NSString *nuwa_fp_header_ci(NSDictionary<NSString *, NSString *> *hdrs, NSString *name) {
    if (![hdrs isKindOfClass:[NSDictionary class]] || name == nil) return nil;
    for (NSString *k in hdrs) {
        if ([k isKindOfClass:[NSString class]] && [k caseInsensitiveCompare:name] == NSOrderedSame) {
            id v = hdrs[k];
            if ([v isKindOfClass:[NSString class]] && [(NSString *)v length] > 0u) return (NSString *)v;
        }
    }
    return nil;
}

static NSURLRequest *nuwa_fp_encode_ams_request(NSString *urlStr, id acct, id bag, NSData *xmlBody) {
    if (urlStr.length == 0u || xmlBody.length == 0u || bag == nil) return nil;
    Class encCls = objc_getClass("AMSURLRequestEncoder");
    SEL initBagSel = sel_registerName("initWithBag:");
    SEL encodeSel = sel_registerName("requestByEncodingRequest:parameters:");
    if (encCls == Nil || ![encCls instancesRespondToSelector:initBagSel] || ![encCls instancesRespondToSelector:encodeSel]) {
        return nil;
    }
    NSURL *u = [NSURL URLWithString:urlStr];
    if (u == nil) return nil;
    id encAlloc = ((NuwaObjcAllocFn)objc_msgSend)((id)encCls, sel_registerName("alloc"));
    id enc = (encAlloc != nil) ? ((NuwaObjcInit1Fn)objc_msgSend)(encAlloc, initBagSel, bag) : nil;
    if (enc == nil) return nil;
    if (acct != nil && [enc respondsToSelector:sel_registerName("setAccount:")]) {
        ((void (*)(id, SEL, id))objc_msgSend)(enc, sel_registerName("setAccount:"), acct);
    }
    Class procCls = objc_getClass("AMSProcessInfo");
    if (procCls != Nil && [(id)procCls respondsToSelector:sel_registerName("currentProcess")] &&
        [enc respondsToSelector:sel_registerName("setClientInfo:")]) {
        id pi = ((id (*)(id, SEL))objc_msgSend)((id)procCls, sel_registerName("currentProcess"));
        if (pi != nil) ((void (*)(id, SEL, id))objc_msgSend)(enc, sel_registerName("setClientInfo:"), pi);
    }
    if ([enc respondsToSelector:sel_registerName("setUrlKnownToBeTrusted:")]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(enc, sel_registerName("setUrlKnownToBeTrusted:"), YES);
    }
    if ([enc respondsToSelector:sel_registerName("setIncludeClientVersions:")]) {
        ((void (*)(id, SEL, BOOL))objc_msgSend)(enc, sel_registerName("setIncludeClientVersions:"), YES);
    }
    if ([enc respondsToSelector:sel_registerName("setMescalType:")]) {
        ((void (*)(id, SEL, NSInteger))objc_msgSend)(enc, sel_registerName("setMescalType:"), (NSInteger)1);
    }

    NSMutableURLRequest *baseReq = [NSMutableURLRequest requestWithURL:u];
    baseReq.HTTPMethod = @"POST";
    baseReq.HTTPBody = xmlBody;
    [baseReq setValue:@"application/x-apple-plist" forHTTPHeaderField:@"Content-Type"];

    t_in_dd_fetch++;
    id prom = ((id (*)(id, SEL, id, id))objc_msgSend)(enc, encodeSel, baseReq, nil);
    t_in_dd_fetch--;
    if (prom == nil || ![prom respondsToSelector:sel_registerName("addFinishBlock:")]) return nil;

    __block NSURLRequest *encReq = nil;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    void (^fin)(id, id) = ^(id res, id err) {
        (void)err;
        if ([res isKindOfClass:[NSURLRequest class]]) encReq = [(NSURLRequest *)res copy];
        dispatch_semaphore_signal(sem);
    };
    ((void (*)(id, SEL, id))objc_msgSend)(prom, sel_registerName("addFinishBlock:"), fin);
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 4LL * NSEC_PER_SEC)) != 0) return nil;
    return encReq;
}

static void nuwa_fp_parse_authorize_reply(NSData *respData, NSData *__autoreleasing *keybagOut,
                                          NSString *__autoreleasing *ftOut, NSString *__autoreleasing *msgOut) {
    if (keybagOut) *keybagOut = nil;
    if (ftOut) *ftOut = @"";
    if (msgOut) *msgOut = @"";
    if (respData.length == 0u) return;
    id respPl = [NSPropertyListSerialization propertyListWithData:respData options:NSPropertyListImmutable format:NULL error:nil];
    if (![respPl isKindOfClass:[NSDictionary class]]) return;
    NSDictionary *fields = (NSDictionary *)respPl;
    id ftObj = fields[@"failureType"];
    if (ftOut) {
        if ([ftObj isKindOfClass:[NSString class]]) *ftOut = (NSString *)ftObj;
        else if ([ftObj isKindOfClass:[NSNumber class]]) *ftOut = [(NSNumber *)ftObj stringValue];
    }
    NSMutableString *msg = [NSMutableString string];
    if ([fields[@"customerMessage"] isKindOfClass:[NSString class]]) [msg appendString:(NSString *)fields[@"customerMessage"]];
    id dlg = fields[@"dialog"];
    if ([dlg isKindOfClass:[NSDictionary class]]) {
        NSDictionary *dd = (NSDictionary *)dlg;
        if ([dd[@"message"] isKindOfClass:[NSString class]]) [msg appendFormat:@" %@", dd[@"message"]];
        if ([dd[@"explanation"] isKindOfClass:[NSString class]]) [msg appendFormat:@" %@", dd[@"explanation"]];
    }
    if (msgOut) *msgOut = msg;
    id kbObj = fields[@"keybag"];
    NSData *kbData = nil;
    if ([kbObj isKindOfClass:[NSData class]] && [(NSData *)kbObj length] > 0u) {
        kbData = (NSData *)kbObj;
    } else if ([kbObj isKindOfClass:[NSString class]] && [(NSString *)kbObj length] > 0u) {
        kbData = [[NSData alloc] initWithBase64EncodedString:(NSString *)kbObj
                                                     options:NSDataBase64DecodingIgnoreUnknownCharacters];
    }
    if (keybagOut && kbData.length > 0u) *keybagOut = kbData;
}

static BOOL nuwa_fp_is_limit_ft(NSString *ft, NSString *msg) {
    if ([ft isEqualToString:@"2015"] || [ft isEqualToString:@"3005"] || [ft isEqualToString:@"5002"]) return YES;
    NSString *lo = msg.lowercaseString;
    return [lo containsString:@"5 computers"] || [lo containsString:@"five computers"] ||
           [lo containsString:@"maximum number of computers"] || [lo containsString:@"already authorized 5"];
}

static void nuwa_fp_maybe_trigger_twostep_enroll(uint64_t dsid, NSString *buyHost, NSString *storefront, const char *reason) {
    int armed = nuwa_fp_armed_exists() ? 1 : 0;
    int64_t nowMs = nuwa_fp_monotonic_ms();
    pthread_mutex_lock(&g_enroll_mu);
    int go = (!g_enroll_twostep_inflight) &&
             nuwa_fp_should_auto_enroll_twostep(nuwa_fp_store_process() ? 1 : 0, armed, dsid,
                                                g_enroll_done_dsid, g_enroll_last_dsid, nowMs, g_enroll_last_ms);
    if (go) {
        g_enroll_twostep_inflight = 1;
        g_enroll_last_dsid = dsid;
        g_enroll_last_ms = nowMs;
    }
    pthread_mutex_unlock(&g_enroll_mu);
    if (!go) return;

    NSString *hostCopy = (buyHost.length > 0u && nuwa_dd_is_buy_host(buyHost.UTF8String)) ? [buyHost copy] : nil;
    NSString *sfCopy = (storefront.length > 0u) ? [storefront copy] : nil;
    NSString *reasonCopy = [NSString stringWithUTF8String:(reason ?: "twostep")];

    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        @autoreleasepool {
            NSDictionary *prepReqObj = @{ @"dsid": @(dsid) };
            NSData *prepBody = [NSJSONSerialization dataWithJSONObject:prepReqObj options:0 error:nil];
            uint8_t prepResp[8192];
            size_t prepLen = 0u;
            int prepSt = 0;
            BOOL prepOk = (prepBody.length > 0u) &&
                          nuwa_fp_http_request_loopback(NUWA_FP_HTTP_PORT, "POST", "/v1/fairplay/authorize_prepare",
                                                        "application/json", (const uint8_t *)prepBody.bytes,
                                                        (size_t)prepBody.length, prepResp, sizeof(prepResp),
                                                        &prepLen, 20000u, &prepSt);
            NSDictionary *prepJson = nil;
            if (prepOk && prepLen > 0u) {
                id obj = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytes:prepResp length:prepLen] options:0 error:nil];
                if ([obj isKindOfClass:[NSDictionary class]]) prepJson = (NSDictionary *)obj;
            }
            NSString *prepStatus = [prepJson[@"status"] isKindOfClass:[NSString class]] ? (NSString *)prepJson[@"status"] : @"";
            if ((prepSt == 200 && [prepStatus isEqualToString:@"already_enrolled"]) || prepSt == 409) {
                pthread_mutex_lock(&g_enroll_mu);
                g_enroll_done_dsid = dsid;
                g_enroll_twostep_inflight = 0;
                pthread_mutex_unlock(&g_enroll_mu);
                return;
            }
            NSString *sid = [prepJson[@"session_id"] isKindOfClass:[NSString class]] ? (NSString *)prepJson[@"session_id"] : nil;
            NSString *kbsyncB64 = [prepJson[@"kbsync"] isKindOfClass:[NSString class]] ? (NSString *)prepJson[@"kbsync"] : nil;
            NSString *guidStr = [prepJson[@"guid"] isKindOfClass:[NSString class]] ? (NSString *)prepJson[@"guid"] : nil;
            NSString *mname = [prepJson[@"machine_name"] isKindOfClass:[NSString class]] ? (NSString *)prepJson[@"machine_name"] : @"NuwaMac";
            if (!prepOk || prepSt != 200 || sid.length != 32u || kbsyncB64.length < 32u || guidStr.length != 12u) {
                if (g_nuwa_fp_log != NULL) {
                    os_log_error(g_nuwa_fp_log, "NuwaFairPlayStore: twostep prepare fail src=%{public}@ dsid=%llu http=%d st=%{public}@",
                                 reasonCopy, (unsigned long long)dsid, prepSt, prepStatus);
                }
                pthread_mutex_lock(&g_enroll_mu);
                g_enroll_twostep_inflight = 0;
                pthread_mutex_unlock(&g_enroll_mu);
                return;
            }

            pthread_mutex_lock(&g_dd_mu);
            NSDictionary<NSString *, NSString *> *snapGenCookies = [g_dd_cookies copy];
            NSDictionary<NSString *, NSString *> *snapBuyCookies = [g_dd_buy_cookies copy];
            NSDictionary<NSString *, NSString *> *winBuyHdrs = [g_dd_win_buy_hdrs copy];
            NSString *winBuyCookieRaw = [g_dd_win_buy_cookie_raw copy];
            NSString *cachedHost = [g_dd_buy_host copy];
            NSString *cachedSf = [g_dd_storefront copy];
            NSString *cachedAdsid = [g_dd_adsid copy];
            id winBuyBag = g_dd_win_buy_bag;
            pthread_mutex_unlock(&g_dd_mu);

            NSString *targetHost = hostCopy;
            if (targetHost.length == 0u && cachedHost.length > 0u && nuwa_dd_is_buy_host(cachedHost.UTF8String)) {
                targetHost = cachedHost;
            }
            if (targetHost.length == 0u) targetHost = @"buy.itunes.apple.com";
            NSString *authURL = [NSString stringWithFormat:@"https://%@%s", targetHost, NUWA_DD_AUTHORIZE_PATH];

            id acct = nuwa_dd_find_itunes_account(dsid);
            id bag = nuwa_dd_resolve_live_bag(winBuyBag);
            NSString *sf = sfCopy.length > 0u ? sfCopy : cachedSf;
            if (sf.length == 0u && acct != nil && [acct respondsToSelector:sel_registerName("ams_storefront")]) {
                id asf = ((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_storefront"));
                if ([asf isKindOfClass:[NSString class]] && [(NSString *)asf length] > 0u) sf = (NSString *)asf;
            }
            if (sf.length == 0u) sf = @NUWA_DD_DEFAULT_STOREFRONT;
            NSString *adsid = cachedAdsid;
            if (adsid.length == 0u && acct != nil && [acct respondsToSelector:sel_registerName("ams_altDSID")]) {
                id ad = ((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_altDSID"));
                if ([ad isKindOfClass:[NSString class]]) adsid = (NSString *)ad;
            }

            NSMutableDictionary *plistDict = [@{
                @"kbsync": kbsyncB64,
                @"guid": guidStr,
                @"machineName": mname,
                @"ownerDsid": @(dsid),
                @"needDiv": @"1",
                @"reason": @"refetchApps",
            } mutableCopy];
            NSData *probeBody = [NSPropertyListSerialization dataWithPropertyList:plistDict
                                                                           format:NSPropertyListXMLFormat_v1_0
                                                                          options:0
                                                                            error:nil];
            NSURLRequest *encReq = nuwa_fp_encode_ams_request(authURL, acct, bag, probeBody);
            NSDictionary<NSString *, NSString *> *encHdrs = encReq.allHTTPHeaderFields;
            NSString *encXtok = nuwa_fp_header_ci(encHdrs, @"X-Token");
            if (encXtok.length > 0u && nuwa_dd_header_value_safe(encXtok.UTF8String, 4096u)) {
                plistDict[@"xToken"] = encXtok;
            }
            NSString *encCookie = nuwa_fp_header_ci(encHdrs, @"Cookie");
            NSString *storeCookie = nuwa_dd_build_cookie_header(acct, snapGenCookies, snapBuyCookies, targetHost);
            NSString *effCookie = encCookie.length > 0u ? encCookie : (winBuyCookieRaw.length > 0u ? winBuyCookieRaw : storeCookie);

            NSDictionary *gsaAni = nuwa_fp_loopback_get_json(NUWA_FP_ANI_PORT, @"/", 12000u, NULL);
            NSDictionary *storeAni = nuwa_fp_loopback_get_json(NUWA_FP_ANI_PORT, @"/store", 12000u, NULL);
            NSDictionary *mdAni = nuwa_fp_loopback_get_json(NUWA_FP_ANI_PORT,
                                                            [NSString stringWithFormat:@"/md?dsid=%llu", (unsigned long long)dsid],
                                                            12000u, NULL);

            NSString *dsidStr = [NSString stringWithFormat:@"%llu", (unsigned long long)dsid];
            NSMutableDictionary<NSString *, NSString *> *macHdrs = [NSMutableDictionary dictionaryWithCapacity:28];
            for (NSString *k in winBuyHdrs) {
                if (nuwa_dd_is_cloneable_auth_header(k.UTF8String)) nuwa_dd_set_header_ci(macHdrs, k, winBuyHdrs[k]);
            }
            for (NSString *k in encHdrs) {
                if (nuwa_dd_is_cloneable_auth_header(k.UTF8String)) nuwa_dd_set_header_ci(macHdrs, k, encHdrs[k]);
            }
            nuwa_dd_set_header_ci(macHdrs, @"User-Agent", @NUWA_DD_CONFIGURATOR_UA);
            nuwa_dd_set_header_ci(macHdrs, @"Content-Type", @"application/x-apple-plist");
            nuwa_dd_set_header_ci(macHdrs, @"Accept-Language", @"en-US");
            nuwa_dd_set_header_ci(macHdrs, @"X-MMe-Client-Info", @NUWA_DD_MAC_CLIENT_INFO);
            nuwa_dd_set_header_ci(macHdrs, @"X-FM-Dsid", dsidStr);
            nuwa_dd_set_header_ci(macHdrs, @"X-Dsid", dsidStr);
            nuwa_dd_set_header_ci(macHdrs, @"ICloud-DSID", dsidStr);
            nuwa_dd_set_header_ci(macHdrs, @"X-Apple-I-Client-Time", nuwa_fp_iso_utc_now());
            nuwa_dd_set_header_ci(macHdrs, @"X-Apple-Locale", @"en_US");
            nuwa_dd_set_header_ci(macHdrs, @"X-Apple-I-TimeZone", @"UTC");
            if (sf.length > 0u) nuwa_dd_set_header_ci(macHdrs, @"X-Apple-Store-Front", sf);
            if (adsid.length > 0u) nuwa_dd_set_header_ci(macHdrs, @"X-Apple-ADSID", adsid);
            if (encXtok.length > 0u) nuwa_dd_set_header_ci(macHdrs, @"X-Token", encXtok);
            if (effCookie.length > 0u) nuwa_dd_set_header_ci(macHdrs, @"Cookie", effCookie);
            if ([gsaAni[@"X-Redwood-GSA-Device-Id"] isKindOfClass:[NSString class]] &&
                [(NSString *)gsaAni[@"X-Redwood-GSA-Device-Id"] length] > 0u) {
                nuwa_dd_set_header_ci(macHdrs, @"X-Mme-Device-Id", gsaAni[@"X-Redwood-GSA-Device-Id"]);
            }
            for (NSDictionary *src in @[gsaAni ?: @{}, storeAni ?: @{}, mdAni ?: @{}]) {
                for (NSString *k in src) {
                    id v = src[k];
                    if ([k hasPrefix:@"X-Apple-"] && [v isKindOfClass:[NSString class]] && [(NSString *)v length] > 0u) {
                        nuwa_dd_set_header_ci(macHdrs, k, (NSString *)v);
                    }
                }
            }

            long httpSt = 0;
            NSData *respData = nuwa_dd_post_plist(authURL, macHdrs, plistDict, YES, &httpSt);
            NSData *keybag = nil;
            NSString *ftStr = @"";
            NSString *errMsg = @"";
            nuwa_fp_parse_authorize_reply(respData, &keybag, &ftStr, &errMsg);

            int usedFallback = 0;
            if (keybag.length == 0u && !nuwa_fp_is_limit_ft(ftStr, errMsg) && encReq != nil) {
                usedFallback = 1;
                NSMutableDictionary<NSString *, NSString *> *iosHdrs = [NSMutableDictionary dictionaryWithCapacity:28];
                for (NSString *k in encHdrs) {
                    if (!nuwa_dd_is_thinning_header(k.UTF8String) &&
                        [k caseInsensitiveCompare:@"Content-Length"] != NSOrderedSame &&
                        [k caseInsensitiveCompare:@"X-Apple-ActionSignature"] != NSOrderedSame) {
                        nuwa_dd_set_header_ci(iosHdrs, k, encHdrs[k]);
                    }
                }
                nuwa_dd_set_header_ci(iosHdrs, @"Content-Type", @"application/x-apple-plist");
                nuwa_dd_set_header_ci_if_missing(iosHdrs, @"X-Dsid", dsidStr);
                nuwa_dd_set_header_ci_if_missing(iosHdrs, @"X-FM-Dsid", dsidStr);
                nuwa_dd_set_header_ci_if_missing(iosHdrs, @"ICloud-DSID", dsidStr);
                if (effCookie.length > 0u) nuwa_dd_set_header_ci_if_missing(iosHdrs, @"Cookie", effCookie);
                for (NSDictionary *src in @[gsaAni ?: @{}, storeAni ?: @{}, mdAni ?: @{}]) {
                    for (NSString *k in src) {
                        id v = src[k];
                        if ([k hasPrefix:@"X-Apple-"] && [v isKindOfClass:[NSString class]] && [(NSString *)v length] > 0u) {
                            nuwa_dd_set_header_ci_if_missing(iosHdrs, k, (NSString *)v);
                        }
                    }
                }
                long fbSt = 0;
                NSData *fbResp = nuwa_dd_post_plist(authURL, iosHdrs, plistDict, YES, &fbSt);
                NSData *fbKb = nil;
                NSString *fbFt = @"";
                NSString *fbMsg = @"";
                nuwa_fp_parse_authorize_reply(fbResp, &fbKb, &fbFt, &fbMsg);
                if (fbKb.length > 0u || httpSt == 0) {
                    httpSt = fbSt;
                    keybag = fbKb;
                    ftStr = fbFt;
                    errMsg = fbMsg;
                }
            }

            NSMutableDictionary *compReq = [@{
                @"session_id": sid,
                @"dsid": @(dsid),
                @"http_status": @(httpSt),
            } mutableCopy];
            if (keybag.length > 0u) compReq[@"keybag_b64"] = [keybag base64EncodedStringWithOptions:0];
            if (ftStr.length > 0u) compReq[@"failure_type"] = ftStr;
            if (errMsg.length > 0u) compReq[@"error"] = (errMsg.length > 256u) ? [errMsg substringToIndex:256u] : errMsg;

            NSData *compBody = [NSJSONSerialization dataWithJSONObject:compReq options:0 error:nil];
            uint8_t compResp[8192];
            size_t compLen = 0u;
            int compSt = 0;
            if (compBody.length > 0u) {
                (void)nuwa_fp_http_request_loopback(NUWA_FP_HTTP_PORT, "POST", "/v1/fairplay/authorize_complete",
                                                    "application/json", (const uint8_t *)compBody.bytes,
                                                    (size_t)compBody.length, compResp, sizeof(compResp),
                                                    &compLen, 60000u, &compSt);
            }
            pthread_mutex_lock(&g_enroll_mu);
            if (compSt == 200 || compSt == 409) g_enroll_done_dsid = dsid;
            g_enroll_twostep_inflight = 0;
            pthread_mutex_unlock(&g_enroll_mu);
            if (g_nuwa_fp_log != NULL) {
                os_log_error(g_nuwa_fp_log,
                             "NuwaFairPlayStore: twostep authorize src=%{public}@ host=%{public}@ dsid=%llu appleHttp=%ld ft=%{public}@ kb=%lu enc=%d xtok=%d ck=%lu fb=%d fpdHttp=%d",
                             reasonCopy, targetHost, (unsigned long long)dsid, httpSt,
                             ftStr.length > 0u ? ftStr : @"none", (unsigned long)keybag.length,
                             encReq != nil ? 1 : 0, encXtok.length > 0u ? 1 : 0,
                             (unsigned long)effCookie.length, usedFallback, compSt);
            }
        }
    });
}

static NSMutableDictionary *nuwa_dd_build_cloned_body(NSDictionary *winBuyBody, NSString *itemStr, NSString *evidStr,
                                                      NSString *effGuid, NSString *kbsyncB64, NSString *serialB64,
                                                      BOOL includeMacSerial, BOOL includeEvid,
                                                      NSString *pricingOverride, NSString *corrSuffix) {
    NSMutableDictionary *b = nil;
    if (winBuyBody.count > 0u) {
        b = [winBuyBody mutableCopy];
        if (b[@"salableAdamId"] == nil && itemStr.length > 0u) b[@"salableAdamId"] = itemStr;
        if (b[@"guid"] == nil && effGuid.length > 0u) b[@"guid"] = effGuid;
        if (b[@"kbsync"] == nil && kbsyncB64.length > 0u) b[@"kbsync"] = kbsyncB64;
        if (pricingOverride.length > 0u) b[@"pricingParameters"] = pricingOverride;
        b[@"needDiv"] = @"0";
        if (includeEvid && evidStr.length > 0u && b[@"appExtVrsId"] == nil && b[@"externalVersionId"] == nil) {
            b[@"appExtVrsId"] = evidStr;
        }
        if (b[@"mtEventTime"] != nil) {
            struct timeval tv;
            gettimeofday(&tv, NULL);
            unsigned long long nowMs = (unsigned long long)tv.tv_sec * 1000ULL + (unsigned long long)(tv.tv_usec / 1000);
            b[@"mtEventTime"] = [b[@"mtEventTime"] isKindOfClass:[NSNumber class]]
                ? (id)@(nowMs) : (id)[NSString stringWithFormat:@"%llu", nowMs];
        }
        if (corrSuffix.length > 0u && [b[@"clientCorrelationKey"] isKindOfClass:[NSString class]]) {
            NSString *origCk = (NSString *)b[@"clientCorrelationKey"];
            if (origCk.length > 0u && origCk.length + corrSuffix.length <= 128u) {
                b[@"clientCorrelationKey"] = [origCk stringByAppendingString:corrSuffix];
            }
        }
    } else {
        b = [NSMutableDictionary dictionaryWithDictionary:@{
            @"appAdamId": itemStr ?: @"",
            @"buyWithoutAuthorization": @"true",
            @"creditDisplay": @"",
            @"guid": effGuid ?: @"",
            @"hasAskedToFulfillPreorder": @"true",
            @"hasDoneAgeCheck": @"true",
            @"kbsync": kbsyncB64 ?: @"",
            @"needDiv": @"0",
            @"pg": @"default",
            @"price": @"0",
            @"pricingParameters": pricingOverride.length > 0u ? pricingOverride : @"STDRDL",
            @"productType": @"C",
            @"salableAdamId": itemStr ?: @"",
        }];
        if (includeMacSerial && serialB64.length > 0u) b[@"serialNumber"] = serialB64;
        if (includeEvid && evidStr.length > 0u) b[@"appExtVrsId"] = evidStr;
    }
    return b;
}

static BOOL nuwa_dd_fetch_plaintext_asset(uint64_t itemId, uint64_t evid, uint64_t dsidHint,
                                          NSString *storefrontHint,
                                          NSString *__autoreleasing *outURL, uint64_t *outFileSize,
                                          uint64_t *outUncompressedSize,
                                          NSArray<NSString *> *__autoreleasing *outChunkHashes,
                                          uint32_t *outChunkSize, NSData *__autoreleasing *outSinf,
                                          const char **outSourceTag) {
    if (itemId == 0ULL || outURL == NULL) return NO;
    int64_t t0Ms = nuwa_fp_monotonic_ms();
    id acct = nuwa_dd_find_itunes_account(dsidHint);
    uint64_t dsid = dsidHint;
    if (dsid == 0ULL && acct != nil && [acct respondsToSelector:sel_registerName("ams_DSID")]) {
        dsid = nuwa_fp_number(((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_DSID")));
    }

    pthread_mutex_lock(&g_dd_mu);
    if (dsid == 0ULL) dsid = g_dd_dsid;
    NSString *cachedSf = g_dd_storefront;
    NSString *cachedAnyXtok = g_dd_xtoken;
    NSString *cachedBuyXtok = g_dd_buy_xtoken;
    NSString *cachedAdsid = g_dd_adsid;
    NSString *cachedBuyHost = g_dd_buy_host;
    NSDictionary<NSString *, NSString *> *snapGenCookies = [g_dd_cookies copy];
    NSDictionary<NSString *, NSString *> *snapBuyCookies = [g_dd_buy_cookies copy];
    NSDictionary<NSString *, NSString *> *winBuyHdrs = [g_dd_win_buy_hdrs copy];
    NSDictionary<NSString *, NSString *> *winBuyAllHdrs = [g_dd_win_buy_all_hdrs copy];
    NSDictionary *winBuyBody = g_dd_win_buy_body;
    id winBuyBag = g_dd_win_buy_bag;
    NSString *winBuyCookieRaw = g_dd_win_buy_cookie_raw;
    NSString *winBuyUA = g_dd_win_buy_ua;
    NSString *winBuyURL = g_dd_win_buy_url;
    NSString *winBuyGuid = g_dd_win_buy_guid;
    NSString *winBuyGuidRaw = g_dd_win_buy_guid_raw;
    pthread_mutex_unlock(&g_dd_mu);

    if (dsid == 0ULL) return NO;

    NSString *kbsyncPath = (winBuyGuid.length > 0u)
        ? [NSString stringWithFormat:@"/kbsync?dsid=%llu&hw=%@", (unsigned long long)dsid, winBuyGuid]
        : [NSString stringWithFormat:@"/kbsync?dsid=%llu", (unsigned long long)dsid];
    int kbSt = 0;
    NSDictionary *kbJson = nuwa_fp_loopback_get_json(NUWA_FP_ANI_PORT, kbsyncPath, 10000u, &kbSt);
    if (kbJson == nil && winBuyGuid.length > 0u) {
        kbJson = nuwa_fp_loopback_get_json(NUWA_FP_ANI_PORT,
                                           [NSString stringWithFormat:@"/kbsync?dsid=%llu", (unsigned long long)dsid],
                                           10000u, &kbSt);
    }
    NSString *kbsyncB64 = [kbJson[@"kbsync"] isKindOfClass:[NSString class]] ? (NSString *)kbJson[@"kbsync"] : nil;
    NSString *rawGuid = [kbJson[@"guid"] isKindOfClass:[NSString class]] ? (NSString *)kbJson[@"guid"] : nil;
    uint8_t tail4[4] = {0, 0, 0, 0};
    char cleanGuid[41] = "";
    if (kbsyncB64.length < 32u || rawGuid == nil || !nuwa_dd_parse_hw_tail4_hex(rawGuid.UTF8String, tail4, cleanGuid, NULL)) {
        return NO;
    }
    uint8_t serial9[9];
    nuwa_dd_build_serial_bytes_tail4(tail4, serial9);
    NSString *serialB64 = [[NSData dataWithBytes:serial9 length:sizeof(serial9)] base64EncodedStringWithOptions:0];
    NSString *matchedGuid = [NSString stringWithUTF8String:cleanGuid];
    NSString *liveGuidRaw = nuwa_dd_resolve_device_guid(winBuyGuidRaw);
    NSString *effGuid = (liveGuidRaw.length > 0u) ? liveGuidRaw : matchedGuid;
    NSString *dsidStr = [NSString stringWithFormat:@"%llu", (unsigned long long)dsid];
    NSString *itemStr = [NSString stringWithFormat:@"%llu", (unsigned long long)itemId];
    NSString *evidStr = (evid > 0ULL) ? [NSString stringWithFormat:@"%llu", (unsigned long long)evid] : nil;

    NSString *storefront = (storefrontHint.length > 0u) ? storefrontHint : nil;
    if (storefront == nil && acct != nil && [acct respondsToSelector:sel_registerName("ams_storefront")]) {
        id asf = ((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_storefront"));
        if ([asf isKindOfClass:[NSString class]] && [(NSString *)asf length] > 0u) storefront = (NSString *)asf;
    }
    if (storefront == nil) storefront = (cachedSf.length > 0u) ? cachedSf : @NUWA_DD_DEFAULT_STOREFRONT;

    NSString *secToken = nuwa_dd_resolve_secure_token(acct, cachedBuyXtok, cachedAnyXtok);
    if (secToken.length > 0u) {
        nuwa_fp_maybe_trigger_online_enroll(dsid, secToken, cachedBuyHost, storefront);
    } else if (!nuwa_fp_armed_exists()) {
        nuwa_fp_maybe_trigger_twostep_enroll(dsid, cachedBuyHost, storefront, "dd_fetch");
    }

    NSString *adsid = cachedAdsid;
    if (adsid.length == 0u && acct != nil && [acct respondsToSelector:sel_registerName("ams_altDSID")]) {
        id ad = ((id (*)(id, SEL))objc_msgSend)(acct, sel_registerName("ams_altDSID"));
        if ([ad isKindOfClass:[NSString class]]) adsid = (NSString *)ad;
    }

    NSString *buyHost = (cachedBuyHost.length > 0u && nuwa_dd_is_buy_host(cachedBuyHost.UTF8String))
        ? cachedBuyHost : @NUWA_DD_DEFAULT_BUY_HOST;
    NSString *buyCookieHdr = nuwa_dd_build_cookie_header(acct, snapGenCookies, snapBuyCookies, buyHost);
    NSString *effCookie = (winBuyCookieRaw.length > 0u) ? winBuyCookieRaw : buyCookieHdr;

    NSDictionary *amdHdrs = nuwa_fp_loopback_get_json(NUWA_FP_ANI_PORT, @"/store", 10000u, NULL);
    NSDictionary *mdHdrs = nuwa_fp_loopback_get_json(NUWA_FP_ANI_PORT,
                                                     [NSString stringWithFormat:@"/md?dsid=%llu", (unsigned long long)dsid],
                                                     10000u, NULL);
    NSDictionary *imdHdrs = nuwa_fp_loopback_get_json(NUWA_FP_ANI_PORT, @"/", 10000u, NULL);
    id effBag = nuwa_dd_resolve_live_bag(winBuyBag);
    NSString *effIosUA = nuwa_dd_resolve_ios_ua(winBuyUA);

    NSMutableDictionary<NSString *, NSString *> *baseHdrs = [NSMutableDictionary dictionaryWithCapacity:24];
    for (NSString *k in winBuyHdrs) {
        if (nuwa_dd_is_cloneable_auth_header(k.UTF8String)) nuwa_dd_set_header_ci(baseHdrs, k, winBuyHdrs[k]);
    }
    nuwa_dd_set_header_ci(baseHdrs, @"User-Agent", @NUWA_DD_CONFIGURATOR_UA);
    nuwa_dd_set_header_ci(baseHdrs, @"Accept", @"*/*");
    nuwa_dd_set_header_ci_if_missing(baseHdrs, @"Accept-Language", @"en-US");
    nuwa_dd_set_header_ci(baseHdrs, @"X-Dsid", dsidStr);
    nuwa_dd_set_header_ci(baseHdrs, @"iCloud-DSID", dsidStr);
    nuwa_dd_set_header_ci_if_missing(baseHdrs, @"X-Apple-Store-Front", storefront);
    nuwa_dd_set_header_ci_if_missing(baseHdrs, @"X-Apple-Tz", @"0");
    nuwa_dd_set_header_ci(baseHdrs, @"X-Guid", matchedGuid);
    if (secToken.length > 0u) nuwa_dd_set_header_ci(baseHdrs, @"X-Token", secToken);
    if (adsid.length > 0u) nuwa_dd_set_header_ci(baseHdrs, @"X-Apple-ADSID", adsid);

    NSMutableDictionary<NSString *, NSString *> *cloneHdrs = [NSMutableDictionary dictionaryWithCapacity:28];
    for (NSString *k in winBuyAllHdrs) {
        if (nuwa_dd_is_cloneable_buy_header(k.UTF8String)) nuwa_dd_set_header_ci(cloneHdrs, k, winBuyAllHdrs[k]);
    }
    nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"Accept", @"*/*");
    nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"Accept-Language", @"en-US");
    nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"X-Dsid", dsidStr);
    nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"iCloud-DSID", dsidStr);
    nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"X-Apple-Store-Front", storefront);
    nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"X-Apple-Tz", @"0");
    if (secToken.length > 0u) nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"X-Token", secToken);
    if (adsid.length > 0u) nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"X-Apple-ADSID", adsid);
    nuwa_dd_set_header_ci(cloneHdrs, @"User-Agent", effIosUA);
    nuwa_dd_set_header_ci_if_missing(cloneHdrs, @"X-Apple-Client-Application", @"Software");
    nuwa_dd_set_header_ci(cloneHdrs, @"Content-Type", @"application/x-apple-plist");
    if (effCookie.length > 0u) nuwa_dd_set_header_ci(cloneHdrs, @"Cookie", effCookie);

    for (NSDictionary *src in @[imdHdrs ?: @{}, amdHdrs ?: @{}, mdHdrs ?: @{}]) {
        for (NSString *k in src) {
            id v = src[k];
            if ([k hasPrefix:@"X-Apple-"] && [v isKindOfClass:[NSString class]] && [(NSString *)v length] > 0u) {
                nuwa_dd_set_header_ci(baseHdrs, k, (NSString *)v);
                nuwa_dd_set_header_ci(cloneHdrs, k, (NSString *)v);
            }
        }
    }

    /* Stage 6 first (warm ClonedBuy OR cold/contentRestore AMSEncodedBuy via AMSURLRequestEncoder) */
    if (winBuyBody.count > 0u || effIosUA.length > 0u || effCookie.length > 0u || effBag != nil) {
        NSString *baseBuyURL = (winBuyURL.length > 0u)
            ? winBuyURL : [NSString stringWithFormat:@"https://%@%s", buyHost, NUWA_DD_BUY_PRODUCT_PATH];
        BOOL warmBody = (winBuyBody.count > 0u);
        for (int attempt = 0; attempt < 3 && (nuwa_fp_monotonic_ms() - t0Ms) < 24000LL; ++attempt) {
            if (attempt == 2 && (warmBody || evidStr.length == 0u)) continue;
            NSString *pp = (attempt == 0) ? @"STDRDL" : (attempt == 1 ? (warmBody ? nil : (evidStr.length > 0u ? @"STDRDL" : @"STDQ")) : @"STDQ");
            NSDictionary *seed = (attempt == 2) ? nil : winBuyBody;
            NSMutableDictionary *b = nuwa_dd_build_cloned_body(seed, itemStr, evidStr, effGuid, kbsyncB64, serialB64,
                                                               NO, (attempt > 0 || warmBody), pp,
                                                               [NSString stringWithFormat:@".r%d", attempt + 1]);
            long st = 0;
            NSData *resp = nil;
            if (!warmBody && effBag != nil) {
                resp = nuwa_dd_post_via_ams_encoder(baseBuyURL, acct, effBag, cloneHdrs, b, &st);
            }
            if (resp == nil && st == 0) {
                resp = nuwa_dd_post_plist(baseBuyURL, cloneHdrs, b, YES, &st);
            }
            if (st == 200 && nuwa_dd_parse_asset_plist(resp, warmBody ? "WarmBuy" : "AMSEncodedBuy",
                                                       outURL, outFileSize, outUncompressedSize,
                                                       outChunkHashes, outChunkSize, outSinf, outSourceTag)) {
                return YES;
            }
        }
        /* Stage 6c: MZFinance buyProduct with matched 12-hex guid */
        if ((nuwa_fp_monotonic_ms() - t0Ms) < 24000LL) {
            NSMutableDictionary *h6c = [cloneHdrs mutableCopy];
            nuwa_dd_set_header_ci(h6c, @"X-Guid", matchedGuid);
            NSMutableDictionary *b6c = nuwa_dd_build_cloned_body(winBuyBody, itemStr, evidStr, matchedGuid, kbsyncB64,
                                                                 serialB64, YES, YES, @"STDRDL", @".r3");
            NSString *u6c = [NSString stringWithFormat:@"https://%@%s?guid=%@", buyHost, NUWA_DD_FINANCE_BUY_PRODUCT_PATH, matchedGuid];
            long st = 0;
            NSData *r = nuwa_dd_post_plist(u6c, h6c, b6c, YES, &st);
            if (st == 200 && nuwa_dd_parse_asset_plist(r, "FinanceBuy", outURL, outFileSize, outUncompressedSize,
                                                       outChunkHashes, outChunkSize, outSinf, outSourceTag)) {
                return YES;
            }
        }
    }

    /* Stage 1: DownloadDispatch ent/download */
    if ((nuwa_fp_monotonic_ms() - t0Ms) < 24000LL) {
        NSMutableDictionary *h1 = [baseHdrs mutableCopy];
        h1[@"Content-Type"] = @"application/x-www-form-urlencoded; charset=utf-8";
        if (effCookie.length > 0u) h1[@"Cookie"] = effCookie;
        NSMutableDictionary *b1 = [@{
            @"creditDisplay": @"", @"guid": matchedGuid, @"salableAdamId": itemStr,
            @"serialNumber": serialB64, @"kbsync": kbsyncB64,
        } mutableCopy];
        if (evidStr != nil) b1[@"externalVersionId"] = evidStr;
        long st = 0;
        NSData *r = nuwa_dd_post_plist([NSString stringWithFormat:@"%s?guid=%@", NUWA_DD_DOWNLOAD_DISPATCH_URL, matchedGuid],
                                       h1, b1, NO, &st);
        if (st == 200 && nuwa_dd_parse_asset_plist(r, "DownloadDispatch", outURL, outFileSize, outUncompressedSize,
                                                   outChunkHashes, outChunkSize, outSinf, outSourceTag)) {
            return YES;
        }
    }

    /* Stage 2: volumeStoreDownloadProduct */
    if ((nuwa_fp_monotonic_ms() - t0Ms) < 24000LL) {
        NSMutableDictionary *h2 = [baseHdrs mutableCopy];
        h2[@"Content-Type"] = @"application/x-apple-plist";
        if (effCookie.length > 0u) h2[@"Cookie"] = effCookie;
        NSMutableDictionary *b2 = [@{
            @"creditDisplay": @"", @"guid": effGuid, @"salableAdamId": @(itemId), @"serialNumber": @"0",
        } mutableCopy];
        if (evidStr != nil) b2[@"externalVersionId"] = evidStr;
        long st = 0;
        NSData *r = nuwa_dd_post_plist([NSString stringWithFormat:@"https://%@%s?guid=%@", buyHost, NUWA_DD_VOLUME_STORE_PATH, effGuid],
                                       h2, b2, NO, &st);
        if (st == 200 && nuwa_dd_parse_asset_plist(r, "VolumeStore", outURL, outFileSize, outUncompressedSize,
                                                   outChunkHashes, outChunkSize, outSinf, outSourceTag)) {
            return YES;
        }
    }

    /* Stage 3: /r/redownload */
    if ((nuwa_fp_monotonic_ms() - t0Ms) < 24000LL) {
        NSMutableDictionary *h3 = [baseHdrs mutableCopy];
        h3[@"Content-Type"] = @"application/x-apple-plist";
        if (effCookie.length > 0u) h3[@"Cookie"] = effCookie;
        NSMutableDictionary *b3 = [@{
            @"creditDisplay": @"", @"guid": effGuid, @"salableAdamId": @(itemId), @"serialNumber": @"0",
        } mutableCopy];
        if (evidStr != nil) b3[@"appExtVrsId"] = evidStr;
        long st = 0;
        NSData *r = nuwa_dd_post_plist([NSString stringWithFormat:@"%s?guid=%@", NUWA_DD_REDOWNLOAD_URL, effGuid],
                                       h3, b3, NO, &st);
        if (st == 200 && nuwa_dd_parse_asset_plist(r, "Redownload", outURL, outFileSize, outUncompressedSize,
                                                   outChunkHashes, outChunkSize, outSinf, outSourceTag)) {
            return YES;
        }
    }

    /* Stage 4: /up/updateProduct */
    if (evidStr != nil && (nuwa_fp_monotonic_ms() - t0Ms) < 24000LL) {
        NSMutableDictionary *h4 = [baseHdrs mutableCopy];
        h4[@"Content-Type"] = @"application/x-apple-plist";
        if (effCookie.length > 0u) h4[@"Cookie"] = effCookie;
        NSDictionary *b4 = @{
            @"creditDisplay": @"", @"guid": effGuid, @"salableAdamId": @(itemId),
            @"serialNumber": @"0", @"appExtVrsId": evidStr,
        };
        long st = 0;
        NSData *r = nuwa_dd_post_plist([NSString stringWithFormat:@"%s?guid=%@", NUWA_DD_UPDATE_PRODUCT_URL, effGuid],
                                       h4, b4, NO, &st);
        if (st == 200 && nuwa_dd_parse_asset_plist(r, "UpdateProduct", outURL, outFileSize, outUncompressedSize,
                                                   outChunkHashes, outChunkSize, outSinf, outSourceTag)) {
            return YES;
        }
    }

    /* Stage 5: ConfiguratorBuy on MZFinance buyProduct */
    if ((nuwa_fp_monotonic_ms() - t0Ms) < 24000LL) {
        NSMutableDictionary *h5 = [baseHdrs mutableCopy];
        h5[@"Content-Type"] = @"application/x-apple-plist";
        if (effCookie.length > 0u) h5[@"Cookie"] = effCookie;
        NSMutableDictionary *b5 = [@{
            @"buyWithoutAuthorization": @"true", @"creditDisplay": @"", @"guid": matchedGuid,
            @"hasAskedToFulfillPreorder": @"true", @"hasDoneAgeCheck": @"true",
            @"kbsync": kbsyncB64, @"needDiv": @"0", @"pricingParameters": @"STDRDL",
            @"productType": @"C", @"salableAdamId": @(itemId), @"serialNumber": serialB64,
        } mutableCopy];
        if (evidStr != nil) b5[@"appExtVrsId"] = evidStr;
        long st = 0;
        NSData *r = nuwa_dd_post_plist([NSString stringWithFormat:@"https://%@%s?guid=%@", buyHost, NUWA_DD_FINANCE_BUY_PRODUCT_PATH, matchedGuid],
                                       h5, b5, YES, &st);
        if (st == 200 && nuwa_dd_parse_asset_plist(r, "ConfiguratorBuy", outURL, outFileSize, outUncompressedSize,
                                                   outChunkHashes, outChunkSize, outSinf, outSourceTag)) {
            return YES;
        }
    }
    return NO;
}

static void nuwa_fp_post_legacy_auto_enroll(id task) {
    id install = nuwa_fp_ivar_object(task, "_install");
    id propsObject = nuwa_fp_ivar_object(install, "_propertyValues");
    if (![propsObject isKindOfClass:[NSDictionary class]]) return;
    NSDictionary *props = (NSDictionary *)propsObject;
    uint64_t dsid = nuwa_fp_number(props[@"account_id"]);
    if (dsid == 0ULL) dsid = nuwa_fp_number(props[@"dsid"]);
    NSString *keybagText = [props[@"keybag_b64"] isKindOfClass:[NSString class]] ? (NSString *)props[@"keybag_b64"] : nil;
    if (keybagText == nil && [props[@"keybag"] isKindOfClass:[NSData class]]) {
        keybagText = [(NSData *)props[@"keybag"] base64EncodedStringWithOptions:0];
    }
    NSString *keybagPath = [props[@"keybag_path"] isKindOfClass:[NSString class]] ? (NSString *)props[@"keybag_path"] : nil;
    NSString *hwHex = [props[@"hw_hex"] isKindOfClass:[NSString class]] ? (NSString *)props[@"hw_hex"] : nil;
    if (dsid == 0ULL || (keybagText == nil && keybagPath == nil)) return;
    char *body = (char *)calloc(1u, 2u * 1024u * 1024u + 4096u);
    if (body == NULL) return;
    if (!nuwa_fp_build_auto_enroll_json(dsid, keybagText.UTF8String, keybagPath.UTF8String,
                                        hwHex.UTF8String, body, 2u * 1024u * 1024u + 4096u)) {
        free(body);
        return;
    }
    char response[8192];
    int status = 0;
    for (uint32_t attempt = 0u; attempt < 3u; ++attempt) {
        if (nuwa_fp_http_post(NUWA_FP_HTTP_HOST, (uint16_t)NUWA_FP_HTTP_PORT,
                              "/v1/fairplay/auto_enroll", body, response, sizeof(response),
                              NUWA_FP_HTTP_TIMEOUT_MS, &status) && status == 200) break;
        if (attempt + 1u < 3u) usleep(nuwa_fp_retry_backoff_ms(attempt) * 1000u);
    }
    free(body);
}

static void nuwa_fp_prepare_download_task(id task) {
    if (task == nil || t_in_dl_hook > 0) return;
    t_in_dl_hook++;
    @autoreleasepool {
        id package = nuwa_fp_ivar_object(task, "_package");
        id install = nuwa_fp_ivar_object(task, "_install");
        id pkgPropsObj = nuwa_fp_ivar_object(package, "_propertyValues");
        id instPropsObj = nuwa_fp_ivar_object(install, "_propertyValues");
        if ([pkgPropsObj isKindOfClass:[NSDictionary class]]) {
            NSDictionary *pkgProps = (NSDictionary *)pkgPropsObj;
            id sinfObj = pkgProps[@"sinf"];
            if ([sinfObj isKindOfClass:[NSData class]]) {
                nuwa_fp_cache_sinf(nuwa_fp_item_id(install), (NSData *)sinfObj);
            }
            if (g_is_appstored && [instPropsObj isKindOfClass:[NSDictionary class]]) {
                NSDictionary *instProps = (NSDictionary *)instPropsObj;
                uint64_t taskDsid = nuwa_fp_number(instProps[@"account_id"]);
                if (taskDsid == 0ULL) taskDsid = nuwa_fp_number(instProps[@"dsid"]);
                NSString *taskSf = [instProps[@"storefront"] isKindOfClass:[NSString class]]
                    ? (NSString *)instProps[@"storefront"] : nil;
                if (!nuwa_fp_armed_exists()) {
                    nuwa_fp_try_enroll_from_account(taskDsid, nil, taskSf, "download_task");
                }
                id dpObj = pkgProps[@"dp_info"];
                size_t dpLen = [dpObj isKindOfClass:[NSData class]] ? (size_t)[(NSData *)dpObj length] : 0u;
                uint64_t itemId = nuwa_fp_item_id(install);
                if (nuwa_fp_should_rewrite_variant(1, 1, 1, dpLen, itemId)) {
                    uint64_t evid = nuwa_fp_number(instProps[@"evid"]);
                    if (evid == 0ULL) evid = nuwa_fp_number(pkgProps[@"evid"]);
                    if (evid == 0ULL) evid = nuwa_fp_number(instProps[@"store_software_version_id"]);
                    if (evid == 0ULL) evid = nuwa_fp_number(instProps[@"external_version_id"]);
                    uint64_t dsid = taskDsid;
                    NSString *sf = taskSf;
                    NSString *assetURL = nil;
                    uint64_t fileSize = 0ULL;
                    uint64_t uncompSize = 0ULL;
                    NSArray<NSString *> *chunkHashes = nil;
                    uint32_t chunkSize = 0u;
                    NSData *sinfData = nil;
                    const char *srcTag = NULL;
                    if (nuwa_dd_fetch_plaintext_asset(itemId, evid, dsid, sf, &assetURL, &fileSize,
                                                      &uncompSize, &chunkHashes, &chunkSize, &sinfData, &srcTag)) {
                        NSURL *newURL = [NSURL URLWithString:assetURL];
                        NSMutableDictionary *mut = (newURL != nil) ? nuwa_fp_mutable_properties(package) : nil;
                        if (mut != nil) {
                            uint64_t oldDisk = nuwa_fp_number(mut[@"disk_usage"]);
                            uint64_t newDisk = (fileSize > 0ULL || uncompSize > 0ULL)
                                ? nuwa_dd_compute_disk_usage(oldDisk, fileSize, uncompSize) : oldDisk;
                            mut[@"package_url"] = newURL;
                            [mut removeObjectForKey:@"dp_info"];
                            [mut removeObjectForKey:@"clear_hash_array"];
                            [mut removeObjectForKey:@"data_promise_id"];
                            [mut removeObjectForKey:@"variant_id"];
                            [mut removeObjectForKey:@"bytes_offset"];
                            [mut removeObjectForKey:@"bytes_remaining"];
                            [mut removeObjectForKey:@"delta_algorithm"];
                            mut[@"compression"] = @0;
                            mut[@"streaming_zip"] = @0;
                            if (fileSize > 0ULL) mut[@"bytes_total"] = @(fileSize);
                            else [mut removeObjectForKey:@"bytes_total"];
                            if (newDisk > 0ULL) mut[@"disk_usage"] = @(newDisk);
                            if (chunkHashes.count > 0u && chunkSize > 0u) {
                                mut[@"hash_array"] = chunkHashes;
                                mut[@"hash_size"] = @(chunkSize);
                                mut[@"hash_type"] = @1;
                            } else {
                                [mut removeObjectForKey:@"hash_array"];
                                [mut removeObjectForKey:@"hash_size"];
                                [mut removeObjectForKey:@"hash_type"];
                            }
                            if (sinfData.length > 0u) {
                                mut[@"sinf"] = sinfData;
                                nuwa_fp_cache_sinf(itemId, sinfData);
                            }
                            if (g_nuwa_fp_log != NULL) {
                                os_log_error(g_nuwa_fp_log,
                                             "NuwaFairPlayStore: Variant-B rewrite OK src=%{public}s item=%llu bytes=%llu sinf=%lu",
                                             srcTag ?: "unknown", (unsigned long long)itemId,
                                             (unsigned long long)fileSize, (unsigned long)sinfData.length);
                            }
                        }
                    } else if (g_nuwa_fp_log != NULL) {
                        os_log_error(g_nuwa_fp_log, "NuwaFairPlayStore: Variant-B rewrite MISS item=%llu dp=%zu",
                                     (unsigned long long)itemId, dpLen);
                    }
                }
            }
        }
        nuwa_fp_post_legacy_auto_enroll(task);
    }
    t_in_dl_hook--;
}

static void nuwa_fp_download_main_hook(id self, SEL cmd) {
    if (g_nuwa_fp_download_main == NULL) return;
    nuwa_fp_prepare_download_task(self);
    g_nuwa_fp_download_main(self, cmd);
}

static void nuwa_fp_download_main_comp_hook(id self, SEL cmd, id handler) {
    if (g_nuwa_fp_download_main_comp == NULL) return;
    nuwa_fp_prepare_download_task(self);
    g_nuwa_fp_download_main_comp(self, cmd, handler);
}

static void nuwa_fp_install_main_hook(id self, SEL cmd) {
    if (g_nuwa_fp_install_main == NULL) return;
    @autoreleasepool {
        id package = nuwa_fp_ivar_object(self, "_package");
        id install = nuwa_fp_ivar_object(self, "_install");
        NSData *sinf = nuwa_fp_cached_sinf(nuwa_fp_item_id(install));
        if (sinf != nil && package != nil) {
            NSMutableDictionary *props = nuwa_fp_mutable_properties(package);
            if (props != nil) {
                props[@"sinf"] = sinf;
                [props removeObjectForKey:@"dp_info"];
            }
        }
        g_nuwa_fp_install_main(self, cmd);
    }
}

static id nuwa_ams_encode_purchase_hook(id self, SEL _cmd) {
    if (g_is_appstored && self != nil) {
        if ([self respondsToSelector:sel_registerName("bag")]) {
            nuwa_dd_capture_bag(((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("bag")));
        }
        if ([self respondsToSelector:sel_registerName("purchaseInfo")]) {
            id info = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("purchaseInfo"));
            SEL ahSel = sel_registerName("additionalHeaders");
            SEL setAhSel = sel_registerName("setAdditionalHeaders:");
            if (info != nil && [info respondsToSelector:ahSel] && [info respondsToSelector:setAhSel]) {
                id ahObj = ((id (*)(id, SEL))objc_msgSend)(info, ahSel);
                if ([ahObj isKindOfClass:[NSDictionary class]] && [(NSDictionary *)ahObj count] > 0u) {
                    NSDictionary *ah = (NSDictionary *)ahObj;
                    NSMutableDictionary *clean = nil;
                    for (id k in ah) {
                        if ([k isKindOfClass:[NSString class]] && nuwa_dd_is_thinning_header([(NSString *)k UTF8String])) {
                            if (clean == nil) clean = [ah mutableCopy];
                            [clean removeObjectForKey:k];
                        }
                    }
                    if (clean != nil) ((void (*)(id, SEL, id))objc_msgSend)(info, setAhSel, clean);
                }
            }
        }
    }
    return g_orig_ams_encode_purchase != NULL ? g_orig_ams_encode_purchase(self, _cmd) : nil;
}

static id nuwa_ams_url_encode_req_hook(id self, SEL _cmd, id req, id params) {
    id effReq = req;
    id effParams = params;
    if (g_is_appstored && t_in_dd_fetch == 0 && self != nil && req != nil) {
        @autoreleasepool {
            NSURL *u = [req respondsToSelector:@selector(URL)] ? ((NSURL *(*)(id, SEL))objc_msgSend)(req, @selector(URL)) : nil;
            NSString *host = u.host;
            NSString *path = u.path;
            BOOL isBuyOrDd = (host != nil && (nuwa_dd_is_buy_host(host.UTF8String) ||
                                              nuwa_dd_str_eq_ci(host.UTF8String, "downloaddispatch.itunes.apple.com")));
            BOOL isDlPath = (path != nil && nuwa_dd_is_download_capture_path(path.UTF8String));
            if (isBuyOrDd || isDlPath) {
                if ([self respondsToSelector:sel_registerName("bag")]) {
                    nuwa_dd_capture_bag(((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("bag")));
                }
                if ([req isKindOfClass:[NSURLRequest class]]) {
                    NSDictionary<NSString *, NSString *> *hdrs = ((NSURLRequest *)req).allHTTPHeaderFields;
                    NSMutableURLRequest *mreq = nil;
                    for (NSString *k in [hdrs allKeys]) {
                        if (nuwa_dd_is_thinning_header(k.UTF8String)) {
                            if (mreq == nil) mreq = [req isKindOfClass:[NSMutableURLRequest class]] ? (NSMutableURLRequest *)req : [(NSURLRequest *)req mutableCopy];
                            [mreq setValue:nil forHTTPHeaderField:k];
                        }
                    }
                    if (mreq != nil) effReq = mreq;
                }
                if (isDlPath && [params isKindOfClass:[NSDictionary class]]) {
                    NSDictionary *pd = (NSDictionary *)params;
                    NSMutableDictionary *cleanPd = nil;
                    for (id pk in [pd allKeys]) {
                        if ([pk isKindOfClass:[NSString class]] && nuwa_dd_is_thinning_param_key([(NSString *)pk UTF8String])) {
                            if (cleanPd == nil) cleanPd = [pd mutableCopy];
                            [cleanPd removeObjectForKey:pk];
                        }
                    }
                    if (cleanPd != nil) effParams = cleanPd;
                }
            }
        }
    }
    return g_orig_ams_url_encode_req != NULL ? g_orig_ams_url_encode_req(self, _cmd, effReq, effParams) : nil;
}

static void nuwa_task_resume_hook(id self, SEL _cmd) {
    if (g_is_appstored && t_in_dd_fetch == 0 && [self isKindOfClass:[NSURLSessionTask class]]) {
        NSURLSessionTask *t = (NSURLSessionTask *)self;
        if (t.originalRequest != nil) nuwa_dd_capture_request(t.originalRequest);
        if (t.currentRequest != nil) nuwa_dd_capture_request(t.currentRequest);
    }
    if (g_orig_task_resume != NULL) g_orig_task_resume(self, _cmd);
}

static void nuwa_ams_did_complete_hook(id self, SEL _cmd, id session, id task, id error) {
    if (g_is_appstored && t_in_dd_fetch == 0 && [task isKindOfClass:[NSURLSessionTask class]]) {
        NSURLSessionTask *t = (NSURLSessionTask *)task;
        if (t.currentRequest != nil) nuwa_dd_capture_request(t.currentRequest);
        if (t.response != nil) nuwa_dd_capture_response(t.response);
    }
    if (g_orig_ams_did_complete != NULL) g_orig_ams_did_complete(self, _cmd, session, task, error);
}

static void nuwa_fp_hook_task(Class cls, const char *name, IMP replacement, void (**original)(id, SEL)) {
    if (cls == Nil || name == NULL || replacement == NULL || original == NULL || *original != NULL) return;
    Method method = class_getInstanceMethod(cls, sel_registerName(name));
    if (method == NULL || strcmp(method_getTypeEncoding(method), "v16@0:8") != 0) return;
    *original = (void (*)(id, SEL))method_setImplementation(method, replacement);
}

static void nuwa_fp_hook_any(Class cls, const char *name, IMP replacement, IMP *original) {
    if (cls == Nil || name == NULL || replacement == NULL || original == NULL || *original != NULL) return;
    Method method = class_getInstanceMethod(cls, sel_registerName(name));
    if (method == NULL) return;
    IMP cur = method_getImplementation(method);
    if (cur == replacement) return;
    *original = method_setImplementation(method, replacement);
}

static void nuwa_fp_install_store_hooks(void) {
    pthread_mutex_lock(&g_hook_mu);
    nuwa_fp_hook_task(objc_getClass("AppInstallDownloadTask"), "main",
                      (IMP)nuwa_fp_download_main_hook, &g_nuwa_fp_download_main);
    nuwa_fp_hook_any(objc_getClass("AppInstallDownloadTask"), "mainWithCompletionHandler:",
                     (IMP)nuwa_fp_download_main_comp_hook, (IMP *)&g_nuwa_fp_download_main_comp);
    nuwa_fp_hook_task(objc_getClass("AppInstallInstallTask"), "main",
                      (IMP)nuwa_fp_install_main_hook, &g_nuwa_fp_install_main);
    if (g_is_appstored) {
        nuwa_fp_hook_any(objc_getClass("AMSPurchaseRequestEncoder"), "encodeRequest",
                         (IMP)nuwa_ams_encode_purchase_hook, (IMP *)&g_orig_ams_encode_purchase);
        nuwa_fp_hook_any(objc_getClass("AMSURLRequestEncoder"), "requestByEncodingRequest:parameters:",
                         (IMP)nuwa_ams_url_encode_req_hook, (IMP *)&g_orig_ams_url_encode_req);
        nuwa_fp_hook_any(objc_getClass("__NSCFLocalSessionTask"), "resume",
                         (IMP)nuwa_task_resume_hook, (IMP *)&g_orig_task_resume);
        if (g_orig_task_resume == NULL) {
            nuwa_fp_hook_any(objc_getClass("NSURLSessionTask"), "resume",
                             (IMP)nuwa_task_resume_hook, (IMP *)&g_orig_task_resume);
        }
        nuwa_fp_hook_any(objc_getClass("AMSURLSession"), "URLSession:task:didCompleteWithError:",
                         (IMP)nuwa_ams_did_complete_hook, (IMP *)&g_orig_ams_did_complete);
    }
    pthread_mutex_unlock(&g_hook_mu);
}

static void nuwa_fp_image_added(const struct mach_header *mh, intptr_t slide) {
    (void)mh;
    (void)slide;
    nuwa_fp_install_store_hooks();
}

__attribute__((constructor)) static void nuwa_fp_store_init(void) {
    if (!nuwa_fp_store_process()) return;
    const char *prog = getprogname();
    g_is_appstored = (prog != NULL && strcmp(prog, "appstored") == 0);
    g_nuwa_fp_log = os_log_create("org.unixnu.fairplay", "store");
    @autoreleasepool {
        nuwa_fp_install_store_hooks();
        _dyld_register_func_for_add_image(nuwa_fp_image_added);
        if (g_nuwa_fp_log != NULL) {
            os_log_error(g_nuwa_fp_log,
                         "NuwaFairPlayStore: init proc=%{public}s armed=%d dl=%d dlC=%d inst=%d enc=%d resume=%d",
                         prog ?: "?", nuwa_fp_armed_exists() ? 1 : 0,
                         g_nuwa_fp_download_main != NULL ? 1 : 0,
                         g_nuwa_fp_download_main_comp != NULL ? 1 : 0,
                         g_nuwa_fp_install_main != NULL ? 1 : 0,
                         g_orig_ams_url_encode_req != NULL ? 1 : 0,
                         g_orig_task_resume != NULL ? 1 : 0);
        }
        if (!nuwa_fp_armed_exists()) {
            if (g_is_appstored) {
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC),
                               dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
                    @autoreleasepool {
                        nuwa_fp_try_enroll_from_account(0ULL, nil, nil, "boot_probe_5s");
                    }
                });
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 25LL * NSEC_PER_SEC),
                               dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
                    @autoreleasepool {
                        nuwa_fp_try_enroll_from_account(0ULL, nil, nil, "boot_probe_25s");
                    }
                });
            } else {
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5LL * NSEC_PER_SEC),
                               dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
                    @autoreleasepool {
                        nuwa_fp_try_enroll_from_account(0ULL, nil, nil, "appstore_probe_5s");
                    }
                });
            }
        }
    }
}
