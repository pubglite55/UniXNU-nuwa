// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// Store-only FairPlay task hooks for iOS 18.6.2 / 22G100.
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include "NuwaFairPlayHooksCore.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static pthread_mutex_t g_nuwa_fp_sinf_lock = PTHREAD_MUTEX_INITIALIZER;
static nuwa_fp_sinf_lru g_nuwa_fp_sinf_cache;
static NSMutableDictionary<NSNumber *, NSData *> *g_nuwa_fp_sinf_data;
static int g_nuwa_fp_sinf_ready = 0;
static void (*g_nuwa_fp_download_main)(id, SEL);
static void (*g_nuwa_fp_install_main)(id, SEL);

static BOOL nuwa_fp_store_process(void) {
    const char *name = getprogname();
    return name != NULL && (strcmp(name, "appstored") == 0 || strcmp(name, "AppStore") == 0);
}

static uint64_t nuwa_fp_number(id value) {
    if ([value respondsToSelector:@selector(unsignedLongLongValue)])
        return (uint64_t)[value unsignedLongLongValue];
    return 0u;
}

static id nuwa_fp_ivar_object(id object, const char *name) {
    Class cls;
    Ivar ivar;
    if (object == nil || name == NULL) return nil;
    cls = object_getClass(object);
    ivar = cls != Nil ? class_getInstanceVariable(cls, name) : NULL;
    return ivar != NULL ? object_getIvar(object, ivar) : nil;
}

static NSMutableDictionary *nuwa_fp_mutable_properties(id object) {
    id existing = nuwa_fp_ivar_object(object, "_propertyValues");
    Ivar ivar;
    Class cls;
    if ([existing isKindOfClass:[NSMutableDictionary class]]) return (NSMutableDictionary *)existing;
    if (![existing isKindOfClass:[NSDictionary class]]) return nil;
    cls = object_getClass(object);
    ivar = cls != Nil ? class_getInstanceVariable(cls, "_propertyValues") : NULL;
    if (ivar == NULL) return nil;
    NSMutableDictionary *copy = [(NSDictionary *)existing mutableCopy];
    object_setIvar(object, ivar, copy);
    return copy;
}

static uint64_t nuwa_fp_item_id(id install) {
    id props = nuwa_fp_ivar_object(install, "_propertyValues");
    if (![props isKindOfClass:[NSDictionary class]]) return 0u;
    uint64_t item = nuwa_fp_number(((NSDictionary *)props)[@"item_id"]);
    if (item == 0u) item = nuwa_fp_number(((NSDictionary *)props)[@"adam_id"]);
    return item;
}

static void nuwa_fp_cache_sinf(uint64_t item, NSData *sinf) {
    char path[256];
    int fd;
    size_t offset = 0u;
    if (item == 0u || ![sinf isKindOfClass:[NSData class]] ||
        !nuwa_fp_sinf_size_valid((size_t)sinf.length) ||
        !nuwa_fp_format_sinf_path(item, path, sizeof(path))) return;
    pthread_mutex_lock(&g_nuwa_fp_sinf_lock);
    if (!g_nuwa_fp_sinf_ready) {
        nuwa_fp_sinf_lru_init(&g_nuwa_fp_sinf_cache);
        g_nuwa_fp_sinf_data = [[NSMutableDictionary alloc] initWithCapacity:NUWA_FP_SINF_LRU_CAPACITY];
        g_nuwa_fp_sinf_ready = 1;
    }
    {
        uint64_t victim = 0u;
        uint64_t oldest = UINT64_MAX;
        for (size_t i = 0u; i < NUWA_FP_SINF_LRU_CAPACITY; ++i) {
            const nuwa_fp_sinf_entry *entry = &g_nuwa_fp_sinf_cache.entries[i];
            if (entry->item_id == item) { victim = 0u; break; }
            if (entry->item_id != 0u && entry->stamp < oldest) { oldest = entry->stamp; victim = entry->item_id; }
        }
        [g_nuwa_fp_sinf_data setObject:sinf forKey:@(item)];
        (void)nuwa_fp_sinf_lru_put(&g_nuwa_fp_sinf_cache, item, (const uint8_t *)sinf.bytes, (size_t)sinf.length);
        if (victim != 0u && g_nuwa_fp_sinf_cache.entries[0].item_id != victim &&
            g_nuwa_fp_sinf_cache.entries[1].item_id != victim && g_nuwa_fp_sinf_cache.entries[2].item_id != victim &&
            g_nuwa_fp_sinf_cache.entries[3].item_id != victim && g_nuwa_fp_sinf_cache.entries[4].item_id != victim &&
            g_nuwa_fp_sinf_cache.entries[5].item_id != victim && g_nuwa_fp_sinf_cache.entries[6].item_id != victim &&
            g_nuwa_fp_sinf_cache.entries[7].item_id != victim) [g_nuwa_fp_sinf_data removeObjectForKey:@(victim)];
    }
    pthread_mutex_unlock(&g_nuwa_fp_sinf_lock);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    while (offset < (size_t)sinf.length) {
        ssize_t n = write(fd, (const uint8_t *)sinf.bytes + offset, (size_t)sinf.length - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { (void)ftruncate(fd, 0); break; }
        offset += (size_t)n;
    }
    (void)fchmod(fd, 0600);
    (void)close(fd);
}

static NSData *nuwa_fp_read_sinf_file(uint64_t item) {
    char path[256];
    struct stat st;
    int fd;
    uint8_t *bytes;
    size_t offset = 0u;
    NSData *result = nil;
    if (!nuwa_fp_format_sinf_path(item, path, sizeof(path))) return nil;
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
    const nuwa_fp_sinf_entry *entry;
    NSData *result = nil;
    pthread_mutex_lock(&g_nuwa_fp_sinf_lock);
    if (g_nuwa_fp_sinf_ready) {
        entry = nuwa_fp_sinf_lru_get(&g_nuwa_fp_sinf_cache, item);
        if (entry != NULL) result = [NSData dataWithBytes:entry->bytes length:entry->length];
    }
    pthread_mutex_unlock(&g_nuwa_fp_sinf_lock);
    return result != nil ? result : nuwa_fp_read_sinf_file(item);
}

static void nuwa_fp_apply_cached_sinf(id task) {
    id package = nuwa_fp_ivar_object(task, "_package");
    id install = nuwa_fp_ivar_object(task, "_install");
    uint64_t item = nuwa_fp_item_id(install);
    NSData *sinf = nuwa_fp_cached_sinf(item);
    NSMutableDictionary *props;
    if (sinf == nil || package == nil) return;
    props = nuwa_fp_mutable_properties(package);
    if (props != nil) props[@"sinf"] = sinf;
}

static void nuwa_fp_post_auto_enroll(id task) {
    id install = nuwa_fp_ivar_object(task, "_install");
    id propsObject = nuwa_fp_ivar_object(install, "_propertyValues");
    NSDictionary *props;
    uint64_t dsid;
    NSString *keybagText = nil;
    NSString *keybagPath = nil;
    NSString *hwHex = nil;
    NSString *bodyString;
    char *body = NULL;
    char response[8192];
    int status = 0;
    if (![propsObject isKindOfClass:[NSDictionary class]]) return;
    props = (NSDictionary *)propsObject;
    dsid = nuwa_fp_number(props[@"account_id"]);
    if (dsid == 0u) dsid = nuwa_fp_number(props[@"dsid"]);
    id b64 = props[@"keybag_b64"];
    if ([b64 isKindOfClass:[NSString class]]) keybagText = (NSString *)b64;
    id rawKeybag = props[@"keybag"];
    if (keybagText == nil && [rawKeybag isKindOfClass:[NSData class]])
        keybagText = [(NSData *)rawKeybag base64EncodedStringWithOptions:0];
    id pathObject = props[@"keybag_path"];
    if ([pathObject isKindOfClass:[NSString class]]) keybagPath = (NSString *)pathObject;
    id hwObject = props[@"hw_hex"];
    if ([hwObject isKindOfClass:[NSString class]]) hwHex = (NSString *)hwObject;
    if (dsid == 0u || (keybagText == nil && keybagPath == nil)) return;
    body = (char *)calloc(1u, 2u * 1024u * 1024u + 4096u);
    if (body == NULL) return;
    if (!nuwa_fp_build_auto_enroll_json(dsid, keybagText.UTF8String, keybagPath.UTF8String,
                                        hwHex.UTF8String, body, 2u * 1024u * 1024u + 4096u)) {
        free(body);
        return;
    }
    bodyString = [NSString stringWithUTF8String:body];
    free(body);
    if (bodyString == nil) return;
    for (uint32_t attempt = 0u; attempt < 3u; ++attempt) {
        if (nuwa_fp_http_post(NUWA_FP_HTTP_HOST, (uint16_t)NUWA_FP_HTTP_PORT,
                              "/v1/fairplay/auto_enroll", bodyString.UTF8String,
                              response, sizeof(response), NUWA_FP_HTTP_TIMEOUT_MS, &status) && status == 200) break;
        if (attempt + 1u < 3u) usleep(nuwa_fp_retry_backoff_ms(attempt) * 1000u);
    }
}

static void nuwa_fp_download_main_hook(id self, SEL cmd) {
    if (g_nuwa_fp_download_main == NULL) return;
    @autoreleasepool {
        id package = nuwa_fp_ivar_object(self, "_package");
        id propsObject = nuwa_fp_ivar_object(package, "_propertyValues");
        id install = nuwa_fp_ivar_object(self, "_install");
        if ([propsObject isKindOfClass:[NSDictionary class]]) {
            NSDictionary *props = (NSDictionary *)propsObject;
            id sinfObject = props[@"sinf"];
            if ([sinfObject isKindOfClass:[NSData class]]) nuwa_fp_cache_sinf(nuwa_fp_item_id(install), (NSData *)sinfObject);
        }
        nuwa_fp_post_auto_enroll(self);
        // 22G100 appstored exposes `main` on both task classes. The donor's
        // `mainWithCompletionHandler:` is not installed on this build.
        // Variant-A/B negotiation stays gated until its 22G100 AMS ABI is mapped.
        g_nuwa_fp_download_main(self, cmd);
    }
}

static void nuwa_fp_install_main_hook(id self, SEL cmd) {
    if (g_nuwa_fp_install_main == NULL) return;
    @autoreleasepool {
        nuwa_fp_apply_cached_sinf(self);
        g_nuwa_fp_install_main(self, cmd);
    }
}

static void nuwa_fp_hook_task(Class cls, const char *name, IMP replacement,
                              void (**original)(id, SEL)) {
    Method method;
    if (cls == Nil || name == NULL || replacement == NULL || original == NULL) return;
    method = class_getInstanceMethod(cls, sel_registerName(name));
    if (method == NULL || strcmp(method_getTypeEncoding(method), "v16@0:8") != 0) return;
    *original = (void (*)(id, SEL))method_setImplementation(method, replacement);
}

__attribute__((constructor)) static void nuwa_fp_store_init(void) {
    if (!nuwa_fp_store_process()) return;
    @autoreleasepool {
        nuwa_fp_hook_task(objc_getClass("AppInstallDownloadTask"), "main",
                          (IMP)nuwa_fp_download_main_hook, &g_nuwa_fp_download_main);
        nuwa_fp_hook_task(objc_getClass("AppInstallInstallTask"), "main",
                          (IMP)nuwa_fp_install_main_hook, &g_nuwa_fp_install_main);
    }
}
