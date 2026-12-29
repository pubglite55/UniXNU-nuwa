// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// Install-only FairPlay handoff hooks for iOS 18.6.2 / 22G100.
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include "NuwaFairPlayHooksCore.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <os/log.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static os_log_t g_nuwa_fp_install_log = NULL;
static atomic_uint_fast64_t g_nuwa_fp_marker_sequence = 1u;
static atomic_int g_nuwa_fp_hooked_validate_sinfs = 0;
static atomic_int g_nuwa_fp_hooked_validate_sinf = 0;
static atomic_int g_nuwa_fp_hooked_finalize = 0;
static atomic_int g_nuwa_fp_in_add_image = 0;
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
    if (lstat(NUWA_FP_ARMED_PATH, &st) == 0 && S_ISREG(st.st_mode)) return YES;
    /* installd's sandbox denies lstat() on the state-dir marker (and redwood_fpd cannot create
     * the apps-dir marker), so ask the daemon directly whether credentials are enrolled. */
    return nuwa_fp_daemon_cred_count(1000u) > 0;
}

static const char *nuwa_fp_url_fsrep(id value) {
    if (value == nil) return NULL;
    if ([value isKindOfClass:[NSURL class]]) {
        NSURL *u = (NSURL *)value;
        const char *fs = u.fileSystemRepresentation;
        if (fs != NULL && fs[0] == '/') return fs;
        NSString *p = u.path;
        return p != nil ? p.fileSystemRepresentation : NULL;
    }
    if ([value isKindOfClass:[NSString class]]) {
        return [(NSString *)value fileSystemRepresentation];
    }
    return NULL;
}

static BOOL nuwa_fp_find_app_in_container_dir(const char *containerPath, char *out, size_t cap) {
    int dfd;
    DIR *dir;
    struct dirent *de;
    BOOL found = NO;
    if (containerPath == NULL || containerPath[0] != '/') return NO;
    dfd = open(containerPath, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) return NO;
    dir = fdopendir(dfd);
    if (dir == NULL) {
        close(dfd);
        return NO;
    }
    while ((de = readdir(dir)) != NULL) {
        size_t nlen = strlen(de->d_name);
        char cand[1024];
        int n;
        if (!nuwa_fp_has_app_suffix(de->d_name, nlen)) continue;
        n = snprintf(cand, sizeof(cand), "%s/%s", containerPath, de->d_name);
        if (n > 0 && (size_t)n < sizeof(cand) &&
            nuwa_fp_normalize_bundle_path(cand, out, cap)) {
            found = YES;
            break;
        }
    }
    closedir(dir);
    return found;
}

/*
 * Resolve the finalized live bundle path under /private/var/containers/Bundle/Application/<UUID>/<App>.app.
 * Verified against 22G100 installd Mach-O __objc_classlist: MIInstallableBundle holds
 * bundleContainer -> MIBundleContainer (bundle / containerURL) and journalEntry ->
 * MIInstallationJournalEntry (bundleContainer -> containerURL), rather than direct bundleURL.
 */
static NSString *nuwa_fp_bundle_path(id object) {
    char norm[1024];
    SEL sel_bc = sel_registerName("bundleContainer");
    SEL sel_bun = sel_registerName("bundle");
    SEL sel_burl = sel_registerName("bundleURL");
    SEL sel_curl = sel_registerName("containerURL");
    SEL sel_je = sel_registerName("journalEntry");
    id bc = nil;
    if (object == nil) return nil;
    if ([object respondsToSelector:sel_bc]) {
        bc = ((id (*)(id, SEL))objc_msgSend)(object, sel_bc);
    }
    if (bc != nil && [bc respondsToSelector:sel_bun]) {
        id b = ((id (*)(id, SEL))objc_msgSend)(bc, sel_bun);
        if (b != nil && [b respondsToSelector:sel_burl]) {
            const char *p = nuwa_fp_url_fsrep(((id (*)(id, SEL))objc_msgSend)(b, sel_burl));
            if (p != NULL && nuwa_fp_normalize_bundle_path(p, norm, sizeof(norm))) {
                return [NSString stringWithUTF8String:norm];
            }
        }
    }
    if ([object respondsToSelector:sel_bun]) {
        id b = ((id (*)(id, SEL))objc_msgSend)(object, sel_bun);
        if (b != nil && [b respondsToSelector:sel_burl]) {
            const char *p = nuwa_fp_url_fsrep(((id (*)(id, SEL))objc_msgSend)(b, sel_burl));
            if (p != NULL && nuwa_fp_normalize_bundle_path(p, norm, sizeof(norm))) {
                return [NSString stringWithUTF8String:norm];
            }
        }
    }
    if (bc != nil && [bc respondsToSelector:sel_curl]) {
        const char *cp = nuwa_fp_url_fsrep(((id (*)(id, SEL))objc_msgSend)(bc, sel_curl));
        if (nuwa_fp_find_app_in_container_dir(cp, norm, sizeof(norm))) {
            return [NSString stringWithUTF8String:norm];
        }
    }
    if ([object respondsToSelector:sel_je]) {
        id je = ((id (*)(id, SEL))objc_msgSend)(object, sel_je);
        if (je != nil && [je respondsToSelector:sel_bc]) {
            id jbc = ((id (*)(id, SEL))objc_msgSend)(je, sel_bc);
            if (jbc != nil && [jbc respondsToSelector:sel_curl]) {
                const char *cp = nuwa_fp_url_fsrep(((id (*)(id, SEL))objc_msgSend)(jbc, sel_curl));
                if (nuwa_fp_find_app_in_container_dir(cp, norm, sizeof(norm))) {
                    return [NSString stringWithUTF8String:norm];
                }
            }
        }
    }
    const char *selectors[] = {"bundleURL", "bundleURLForInstallation", "bundlePath"};
    for (size_t i = 0u; i < sizeof(selectors) / sizeof(selectors[0]); ++i) {
        SEL sel = sel_registerName(selectors[i]);
        if (![object respondsToSelector:sel]) continue;
        const char *p = nuwa_fp_url_fsrep(((id (*)(id, SEL))objc_msgSend)(object, sel));
        if (p != NULL && nuwa_fp_normalize_bundle_path(p, norm, sizeof(norm))) {
            return [NSString stringWithUTF8String:norm];
        }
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
                           NUWA_FP_DECRYPT_TIMEOUT_MS, &status)) return NO;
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
    if (bundlePath == nil) {
        if (g_nuwa_fp_install_log != NULL) {
            os_log_error(g_nuwa_fp_install_log, "NuwaFairPlayInstall: finalize bundle path unresolved for %{public}s",
                         object_getClassName(object));
        }
        return;
    }
    scInfoPath = [bundlePath stringByAppendingPathComponent:@"SC_Info"];
    if (lstat(scInfoPath.fileSystemRepresentation, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    if (nuwa_fp_http_decrypt(bundlePath)) {
        if (g_nuwa_fp_install_log != NULL) {
            os_log_error(g_nuwa_fp_install_log, "NuwaFairPlayInstall: http decrypt OK bundle=%{public}@",
                         bundlePath.lastPathComponent);
        }
        return;
    }
    if (nuwa_fp_write_marker(bundlePath, markerPath, sizeof(markerPath))) {
        if (g_nuwa_fp_install_log != NULL) {
            os_log_error(g_nuwa_fp_install_log, "NuwaFairPlayInstall: marker fallback queued bundle=%{public}@",
                         bundlePath.lastPathComponent);
        }
        nuwa_fp_wait_for_marker_removal(markerPath);
    } else if (g_nuwa_fp_install_log != NULL) {
        os_log_error(g_nuwa_fp_install_log, "NuwaFairPlayInstall: marker fallback write failed errno=%d bundle=%{public}@",
                     errno, bundlePath.lastPathComponent);
    }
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

static BOOL nuwa_fp_install_one(Class cls, const char *selectorName, const char *encoding,
                                IMP replacement, IMP *original, atomic_int *doneFlag) {
    Method method;
    if (cls == Nil || selectorName == NULL || encoding == NULL || replacement == NULL ||
        original == NULL || doneFlag == NULL) return NO;
    if (atomic_load_explicit(doneFlag, memory_order_acquire) != 0) return NO;
    method = class_getInstanceMethod(cls, sel_registerName(selectorName));
    if (method == NULL || strcmp(method_getTypeEncoding(method), encoding) != 0) return NO;
    if (atomic_exchange_explicit(doneFlag, 1, memory_order_acq_rel) != 0) return NO;
    *original = method_setImplementation(method, replacement);
    return YES;
}

static void nuwa_fp_install_apply_hooks(void) {
    int installed = 0;
    installed += nuwa_fp_install_one(objc_getClass("MIInstallableBundle"), "_validateSinfsWithError:",
                                     "B24@0:8^@16", (IMP)nuwa_fp_validate_sinfs_hook,
                                     (IMP *)&g_nuwa_fp_validate_sinfs_original,
                                     &g_nuwa_fp_hooked_validate_sinfs) ? 1 : 0;
    installed += nuwa_fp_install_one(objc_getClass("MIExecutableBundle"), "validateSinfWithError:",
                                     "B24@0:8^@16", (IMP)nuwa_fp_validate_sinf_hook,
                                     (IMP *)&g_nuwa_fp_validate_sinf_original,
                                     &g_nuwa_fp_hooked_validate_sinf) ? 1 : 0;
    installed += nuwa_fp_install_one(objc_getClass("MIInstallableBundle"), "finalizeInstallationWithError:",
                                     "B24@0:8^@16", (IMP)nuwa_fp_finalize_hook,
                                     (IMP *)&g_nuwa_fp_finalize_original,
                                     &g_nuwa_fp_hooked_finalize) ? 1 : 0;
    if (installed > 0 && g_nuwa_fp_install_log != NULL) {
        os_log_error(g_nuwa_fp_install_log, "NuwaFairPlayInstall: hooked=%d in %{public}s (sinfs=%d sinf=%d finalize=%d)",
                     installed, getprogname() ?: "?",
                     atomic_load_explicit(&g_nuwa_fp_hooked_validate_sinfs, memory_order_relaxed),
                     atomic_load_explicit(&g_nuwa_fp_hooked_validate_sinf, memory_order_relaxed),
                     atomic_load_explicit(&g_nuwa_fp_hooked_finalize, memory_order_relaxed));
    }
}

static void nuwa_fp_install_on_add_image(const struct mach_header *mh, intptr_t slide) {
    (void)mh;
    (void)slide;
    if (atomic_load_explicit(&g_nuwa_fp_hooked_validate_sinfs, memory_order_acquire) != 0 &&
        atomic_load_explicit(&g_nuwa_fp_hooked_validate_sinf, memory_order_acquire) != 0 &&
        atomic_load_explicit(&g_nuwa_fp_hooked_finalize, memory_order_acquire) != 0) {
        return;
    }
    if (atomic_exchange_explicit(&g_nuwa_fp_in_add_image, 1, memory_order_acq_rel) != 0) return;
    nuwa_fp_install_apply_hooks();
    atomic_store_explicit(&g_nuwa_fp_in_add_image, 0, memory_order_release);
}

__attribute__((constructor)) static void nuwa_fp_install_init(void) {
    if (!nuwa_fp_installer_process()) return;
    g_nuwa_fp_install_log = os_log_create("org.unixnu.nuwa.fairplay", "install");
    nuwa_fp_install_apply_hooks();
    if (atomic_load_explicit(&g_nuwa_fp_hooked_validate_sinfs, memory_order_acquire) == 0 ||
        atomic_load_explicit(&g_nuwa_fp_hooked_validate_sinf, memory_order_acquire) == 0 ||
        atomic_load_explicit(&g_nuwa_fp_hooked_finalize, memory_order_acquire) == 0) {
        atomic_store_explicit(&g_nuwa_fp_in_add_image, 1, memory_order_release);
        _dyld_register_func_for_add_image(nuwa_fp_install_on_add_image);
        atomic_store_explicit(&g_nuwa_fp_in_add_image, 0, memory_order_release);
        nuwa_fp_install_apply_hooks();
    }
}
