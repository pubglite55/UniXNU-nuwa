// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// Install-only FairPlay handoff hooks for iOS 18.6.2 / 22G100.
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include "NuwaFairPlayHooksCore.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static atomic_uint_fast64_t g_nuwa_fp_marker_sequence = 1u;
static BOOL (*g_nuwa_fp_validate_sinfs_original)(id, SEL, NSError **);
static BOOL (*g_nuwa_fp_validate_sinf_original)(id, SEL, NSError **);
static BOOL (*g_nuwa_fp_finalize_original)(id, SEL, NSError **);

static BOOL nuwa_fp_installer_process(void) {
    const char *name = getprogname();
    return name != NULL && (strcmp(name, "installd") == 0 ||
                            strcmp(name, "com.apple.MobileInstallationHelperService") == 0 ||
                            strcmp(name, "MobileInstallationHelperService") == 0 ||
                            strcmp(name, "installcoordinationd") == 0);
}

static BOOL nuwa_fp_armed(void) {
    struct stat st;
    if (lstat(NUWA_FP_APPS_ARMED_PATH, &st) == 0 && S_ISREG(st.st_mode)) return YES;
    return lstat(NUWA_FP_ARMED_PATH, &st) == 0 && S_ISREG(st.st_mode);
}

static NSString *nuwa_fp_bundle_path(id object) {
    const char *selectors[] = {"bundleURL", "bundleURLForInstallation", "bundlePath"};
    for (size_t i = 0u; i < sizeof(selectors) / sizeof(selectors[0]); ++i) {
        SEL sel = sel_registerName(selectors[i]);
        if (![object respondsToSelector:sel]) continue;
        id value = ((id (*)(id, SEL))objc_msgSend)(object, sel);
        NSString *path = [value isKindOfClass:[NSURL class]] ? [(NSURL *)value path] :
                         ([value isKindOfClass:[NSString class]] ? (NSString *)value : nil);
        if (path != nil && [path hasPrefix:@"/var/containers/Bundle/Application/"]) {
            path = [@"/private" stringByAppendingString:path];
        }
        if (path != nil && nuwa_fp_path_is_safe_bundle(path.fileSystemRepresentation)) return path;
    }
    return nil;
}

static BOOL nuwa_fp_http_decrypt(NSString *bundlePath) {
    char body[2048];
    char response[16384];
    int status = 0;
    if (bundlePath == nil || !nuwa_fp_build_decrypt_json(bundlePath.fileSystemRepresentation, body, sizeof(body))) return NO;
    if (!nuwa_fp_http_post(NUWA_FP_HTTP_HOST, (uint16_t)NUWA_FP_HTTP_PORT,
                           "/v1/fairplay/decrypt", body, response, sizeof(response),
                           NUWA_FP_HTTP_TIMEOUT_MS, &status)) return NO;
    return status == 200;
}

static BOOL nuwa_fp_write_marker(NSString *bundlePath, char *outPath, size_t outCapacity) {
    uint64_t pid = (uint64_t)getpid();
    uint64_t sequence = (uint64_t)atomic_fetch_add_explicit(&g_nuwa_fp_marker_sequence, 1u, memory_order_relaxed);
    char temporary[1200];
    int n;
    int fd;
    const char *path = bundlePath.fileSystemRepresentation;
    size_t length;
    size_t offset = 0u;
    if (path == NULL || !nuwa_fp_path_is_safe_bundle(path) ||
        !nuwa_fp_format_marker_path(pid, sequence, outPath, outCapacity)) return NO;
    length = strlen(path);
    n = snprintf(temporary, sizeof(temporary), "%s.tmp.%llu", outPath, (unsigned long long)pid);
    if (n <= 0 || (size_t)n >= sizeof(temporary)) return NO;
    fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return NO;
    while (offset < length) {
        ssize_t written = write(fd, path + offset, length - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { close(fd); unlink(temporary); return NO; }
        offset += (size_t)written;
    }
    if (write(fd, "\n", 1u) != 1 || fchmod(fd, 0644) != 0 || close(fd) != 0 || rename(temporary, outPath) != 0) {
        unlink(temporary);
        return NO;
    }
    return YES;
}

static void nuwa_fp_wait_for_marker_removal(const char *path) {
    const uint32_t steps = nuwa_fp_marker_wait_steps(NUWA_FP_MARKER_WAIT_MAX_MS);
    struct timespec delay;
    delay.tv_sec = 0;
    delay.tv_nsec = (long)NUWA_FP_MARKER_WAIT_STEP_MS * 1000000L;
    for (uint32_t step = 0u; step < steps; ++step) {
        if (access(path, F_OK) != 0) return;
        while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {}
        delay.tv_sec = 0;
        delay.tv_nsec = (long)NUWA_FP_MARKER_WAIT_STEP_MS * 1000000L;
    }
    (void)unlink(path);
}

static void nuwa_fp_request_decrypt(id object) {
    NSString *bundlePath = nuwa_fp_bundle_path(object);
    NSString *scInfoPath;
    struct stat st;
    char markerPath[1200];
    if (bundlePath == nil) return;
    scInfoPath = [bundlePath stringByAppendingPathComponent:@"SC_Info"];
    if (lstat(scInfoPath.fileSystemRepresentation, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    if (nuwa_fp_http_decrypt(bundlePath)) return;
    if (nuwa_fp_write_marker(bundlePath, markerPath, sizeof(markerPath)))
        nuwa_fp_wait_for_marker_removal(markerPath);
}

static BOOL nuwa_fp_validate_sinf_common(BOOL (*original)(id, SEL, NSError **),
                                         id self, SEL cmd, NSError **error) {
    BOOL ok;
    NSError *failure = nil;
    if (original == NULL) return NO;
    ok = original(self, cmd, error);
    if (ok) return YES;
    if (error != NULL) failure = *error;
    if (nuwa_fp_armed() && failure != nil &&
        nuwa_fp_should_ignore_sinf_error(1, [failure.domain isEqualToString:@"MIInstallerErrorDomain"], failure.code)) {
        if (error != NULL) *error = nil;
        return YES;
    }
    return NO;
}

static BOOL nuwa_fp_validate_sinfs_hook(id self, SEL cmd, NSError **error) {
    return nuwa_fp_validate_sinf_common(g_nuwa_fp_validate_sinfs_original, self, cmd, error);
}

static BOOL nuwa_fp_validate_sinf_hook(id self, SEL cmd, NSError **error) {
    return nuwa_fp_validate_sinf_common(g_nuwa_fp_validate_sinf_original, self, cmd, error);
}

static BOOL nuwa_fp_finalize_hook(id self, SEL cmd, NSError **error) {
    BOOL ok;
    SEL placeholderSel = sel_registerName("isPlaceholderInstall");
    if (g_nuwa_fp_finalize_original == NULL) return NO;
    ok = g_nuwa_fp_finalize_original(self, cmd, error);
    if (!ok) return NO;
    if ([self respondsToSelector:placeholderSel] &&
        ((BOOL (*)(id, SEL))objc_msgSend)(self, placeholderSel) != NO) return YES;
    if (!nuwa_fp_should_finalize(nuwa_fp_armed(), 0)) return YES;
    nuwa_fp_request_decrypt(self);
    return YES;
}

static void nuwa_fp_install_one(Class cls, const char *selectorName, const char *encoding,
                                IMP replacement, IMP *original) {
    Method method;
    if (cls == Nil || selectorName == NULL || encoding == NULL || replacement == NULL || original == NULL) return;
    method = class_getInstanceMethod(cls, sel_registerName(selectorName));
    if (method == NULL || strcmp(method_getTypeEncoding(method), encoding) != 0) return;
    *original = method_setImplementation(method, replacement);
}

__attribute__((constructor)) static void nuwa_fp_install_init(void) {
    if (!nuwa_fp_installer_process()) return;
    nuwa_fp_install_one(objc_getClass("MIInstallableBundle"), "_validateSinfsWithError:",
                        "B24@0:8^@16", (IMP)nuwa_fp_validate_sinfs_hook,
                        (IMP *)&g_nuwa_fp_validate_sinfs_original);
    nuwa_fp_install_one(objc_getClass("MIExecutableBundle"), "validateSinfWithError:",
                        "B24@0:8^@16", (IMP)nuwa_fp_validate_sinf_hook,
                        (IMP *)&g_nuwa_fp_validate_sinf_original);
    nuwa_fp_install_one(objc_getClass("MIInstallableBundle"), "finalizeInstallationWithError:",
                        "B24@0:8^@16", (IMP)nuwa_fp_finalize_hook,
                        (IMP *)&g_nuwa_fp_finalize_original);
}
