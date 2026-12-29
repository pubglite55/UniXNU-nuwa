/*
 * MiniSandboxPolicyCore.h
 * 22G100 / XNU 11417.140.69 additive policy decision helpers.
 * SPDX-License-Identifier: APSL-2.0
 */
#ifndef _BSD_KERN_MINISANDBOXPOLICYCORE_H_
#define _BSD_KERN_MINISANDBOXPOLICYCORE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define NM_VALCAT_PLATFORM       1u
#define NM_VALCAT_APP_STORE      4u
#define NM_CS_PLATFORM_BINARY   0x04000000u
#define NM_CS_ADHOC             0x00000002u
#define NM_OSRELEASE            "24.6.0"
#define NM_VERSION              "Darwin Kernel Version 24.6.0: Tue Jul 15 21:54:59 PDT 2025; root:xnu-11417.140.69~16/RELEASE_ARM64_T8110"
#define NM_OSBUILDCONFIG        "release"
#define NM_CPUFAMILY            0xda33d83du
#define NM_CPU_BRAND            "Apple processor"

static inline bool
nm_path_eq_or_under(const char *path, const char *prefix)
{
	size_t n;
	if (path == NULL || prefix == NULL) {
		return false;
	}
	n = strlen(prefix);
	return strncmp(path, prefix, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

static inline bool
nm_prefix(const char *path, const char *prefix)
{
	return path != NULL && prefix != NULL && strncmp(path, prefix, strlen(prefix)) == 0;
}

static inline bool
nm_is_app_bundle_path(const char *path)
{
	static const char priv[] = "/private/var/containers/Bundle/Application/";
	static const char plain[] = "/var/containers/Bundle/Application/";
	return (path != NULL &&
	    ((strncmp(path, priv, sizeof(priv) - 1u) == 0 && path[sizeof(priv) - 1u] != '\0' && path[sizeof(priv) - 1u] != '/') ||
	     (strncmp(path, plain, sizeof(plain) - 1u) == 0 && path[sizeof(plain) - 1u] != '\0' && path[sizeof(plain) - 1u] != '/')));
}

static inline uint32_t
nm_adjust_app_csflags(uint32_t flags, const char *path, bool enabled, bool app_no_platform)
{
	if (enabled && app_no_platform && nm_is_app_bundle_path(path)) {
		flags &= ~NM_CS_PLATFORM_BINARY;
	}
	return flags;
}

static inline uint32_t
nm_choose_validation_category(uint32_t csflags, const char *path)
{
	if ((csflags & NM_CS_PLATFORM_BINARY) != 0u) {
		return NM_VALCAT_PLATFORM;
	}
	return nm_is_app_bundle_path(path) ? NM_VALCAT_APP_STORE : 0u;
}

static inline const char *
nm_skip_extra_slashes(const char *path)
{
	while (path[0] == '/' && path[1] == '/') {
		path++;
	}
	return path;
}

static inline bool
nm_path_is_direct_child(const char *path, const char *dir)
{
	size_t dlen = strlen(dir);
	const char *rest;
	const char *slash;
	if (strncmp(path, dir, dlen) != 0 || path[dlen] != '/') {
		return false;
	}
	rest = path + dlen + 1u;
	while (*rest == '/') {
		rest++;
	}
	if (*rest == '\0' || strcmp(rest, ".") == 0 || strcmp(rest, "..") == 0) {
		return false;
	}
	slash = strchr(rest, '/');
	if (slash == NULL) {
		return true;
	}
	while (*slash == '/') {
		slash++;
	}
	return *slash == '\0';
}

static inline bool
nm_is_jb_leaf_name(const char *leaf)
{
	if (leaf == NULL || leaf[0] == '\0') {
		return false;
	}
	if (nm_path_eq_or_under(leaf, "org.unixnu.metal") ||
	    nm_path_eq_or_under(leaf, "org.unixnu.adreno") ||
	    nm_path_eq_or_under(leaf, "NativeMetal")) {
		return false;
	}
	return strncmp(leaf, "org.coolstar.", 13u) == 0 ||
	    strncmp(leaf, "com.opa334.", 11u) == 0 ||
	    strncmp(leaf, "com.saurik.", 11u) == 0 ||
	    strncmp(leaf, "xyz.willy.", 10u) == 0 ||
	    strncmp(leaf, "com.tigisoftware.", 17u) == 0 ||
	    strncmp(leaf, "ws.hbang.", 9u) == 0 ||
	    strncmp(leaf, "com.ellekit.", 12u) == 0 ||
	    strncmp(leaf, "org.ellekit.", 12u) == 0 ||
	    strncmp(leaf, "com.ex.substitute", 17u) == 0 ||
	    strncmp(leaf, "com.roothide.", 13u) == 0 ||
	    strncmp(leaf, "com.palera1n.", 13u) == 0 ||
	    strncmp(leaf, "science.xnu.undecimus", 21u) == 0 ||
	    strncmp(leaf, "com.electrateam.", 16u) == 0 ||
	    strncmp(leaf, "org.taurine.", 12u) == 0 ||
	    strncmp(leaf, "com.rileytestut.", 16u) == 0 ||
	    strncmp(leaf, "com.SideStore.", 14u) == 0 ||
	    strncmp(leaf, "Sileo", 5u) == 0 ||
	    strncmp(leaf, "Cydia", 5u) == 0 ||
	    strncmp(leaf, "Zebra", 5u) == 0 ||
	    strncmp(leaf, "Filza", 5u) == 0 ||
	    strncmp(leaf, "Dopamine", 8u) == 0 ||
	    strncmp(leaf, "TrollStore", 10u) == 0 ||
	    strncmp(leaf, "RootHide", 8u) == 0 ||
	    strncmp(leaf, "Serotonin", 9u) == 0;
}

static inline bool
nm_is_jb_mobile_library_path(const char *path)
{
	const char *sub = NULL;
	const char *leaf = NULL;
	if (strncmp(path, "/private/var/mobile/Library/", 28u) == 0) {
		sub = path + 28u;
	} else if (strncmp(path, "/var/mobile/Library/", 20u) == 0) {
		sub = path + 20u;
	} else {
		return false;
	}
	while (*sub == '/') {
		sub++;
	}
	if (strncmp(sub, "HTTPStorages/", 13u) == 0) {
		leaf = sub + 13u;
	} else if (strncmp(sub, "Caches/", 7u) == 0) {
		leaf = sub + 7u;
	} else if (strncmp(sub, "Preferences/", 12u) == 0) {
		leaf = sub + 12u;
	} else if (strncmp(sub, "Saved Application State/", 24u) == 0) {
		leaf = sub + 24u;
	} else if (strncmp(sub, "SplashBoard/Snapshots/", 22u) == 0) {
		leaf = sub + 22u;
	} else if (strncmp(sub, "Application Support/", 20u) == 0) {
		leaf = sub + 20u;
	} else if (strncmp(sub, "Cookies/", 8u) == 0) {
		leaf = sub + 8u;
	} else if (strncmp(sub, "WebKit/", 7u) == 0) {
		leaf = sub + 7u;
	} else {
		return false;
	}
	while (*leaf == '/') {
		leaf++;
	}
	return nm_is_jb_leaf_name(leaf);
}

static inline bool
nm_is_hidden_path(const char *path)
{
	static const char *const exact_or_tree[] = {
	    "/private/var/jb", "/private/var/ngpu", "/etc/inject.conf",
	    "/private/etc/inject.conf", "/etc/master.passwd", "/private/etc/master.passwd",
	    "/private/var/root", "/var/root", "/private/var/tmp",
	    "/Library/LaunchDaemons", "/Library/MobileSubstrate",
	    "/Applications/Sileo.app", "/Applications/Cydia.app",
	    "/Applications/Zebra.app", "/Applications/Filza.app",
	    "/Applications/NewTerm.app", "/bin/bash", "/bin/sh",
	    "/bin/chmod", "/bin/cp", "/bin/mv", "/bin/rm", "/bin/mkdir", "/bin/ps", "/bin/df",
	    "/sbin/launchd.ios", "/sbin/mount", "/sbin/ifconfig", "/sbin/route",
	    "/sbin/umount", "/sbin/fsck",
	    "/usr/bin/ssh", "/usr/sbin/sshd",
	    "/private/var/mobile/Library/Preferences/com.saurik.Cydia.plist",
	    "/private/var/hakios", "/private/var/hakios_sapd", "/private/var/hakios_clash",
	    "/private/var/hakios-fonts", "/private/var/unixnu",
	    "/.procursus_strapped", "/.bootstrapped_electra", "/.installed_unc0ver",
	    "/.cydia_no_stash", "/.b", "/jb",
	    "/private/var/db/fuxi-redwood-adi", "/var/db/fuxi-redwood-adi",
	    "/private/var/db/fuxi-absinthe-relay.txt", "/var/db/fuxi-absinthe-relay.txt",
	    "/private/var/mobile/Media/fuxi-absinthe-relay.txt",
	    "/private/var/lib/apt", "/private/var/lib/cydia",
	    "/var/lib/apt", "/var/lib/cydia",
	    "/etc/apt", "/private/etc/apt",
	    "/usr/lib/TweakInject", "/usr/lib/libhooker.dylib",
	    "/usr/lib/libsubstitute.dylib", "/usr/lib/UniXNUAppSync.dylib",
	    "/usr/libexec/cydia"
	};
	size_t i;
	if (path == NULL || path[0] != '/') {
		return false;
	}
	if (nm_is_jb_mobile_library_path(path)) {
		return true;
	}
	for (i = 0u; i < sizeof(exact_or_tree) / sizeof(exact_or_tree[0]); i++) {
		if (nm_path_eq_or_under(path, exact_or_tree[i])) {
			return true;
		}
	}
	return nm_path_eq_or_under(path, "/var/jb") ||
	    nm_path_eq_or_under(path, "/private/var/jb") ||
	    nm_path_eq_or_under(path, "/var/ngpu") ||
	    nm_path_eq_or_under(path, "/private/var/ngpu") ||
	    nm_path_eq_or_under(path, "/private/var/tmp") ||
	    nm_path_eq_or_under(path, "/private/var/hakios") ||
	    nm_path_eq_or_under(path, "/private/var/hakios_sapd") ||
	    nm_path_eq_or_under(path, "/private/var/hakios_clash") ||
	    nm_path_eq_or_under(path, "/private/var/hakios-fonts") ||
	    nm_path_eq_or_under(path, "/brpc") ||
	    nm_path_eq_or_under(path, "/Applications/Sileo.app") ||
	    nm_path_eq_or_under(path, "/Applications/Cydia.app") ||
	    nm_path_eq_or_under(path, "/Applications/Zebra.app") ||
	    nm_path_eq_or_under(path, "/Applications/Filza.app") ||
	    nm_path_eq_or_under(path, "/Applications/NewTerm.app") ||
	    nm_path_eq_or_under(path, "/bin/bash") ||
	    nm_path_eq_or_under(path, "/bin/sh") ||
	    nm_path_eq_or_under(path, "/usr/bin/ssh") ||
	    nm_path_eq_or_under(path, "/usr/sbin/sshd") ||
	    nm_prefix(path, "/usr/libexec/fuxi-") ||
	    nm_prefix(path, "/usr/libexec/unixnu-") ||
	    (nm_prefix(path, "/usr/libexec/") && strncmp(path + 13u, "redwood_", 8u) == 0) ||
	    (nm_prefix(path, "/private/var/log/") && strncmp(path + 17u, "redwood_", 8u) == 0) ||
	    (nm_prefix(path, "/var/log/") && strncmp(path + 9u, "redwood_", 8u) == 0) ||
	    nm_prefix(path, "/System/Library/LaunchDaemons/org.unixnu.") ||
	    nm_prefix(path, "/usr/lib/libFuxi") ||
	    nm_prefix(path, "/usr/lib/libNuwa");
}

static inline bool
nm_should_hide_path(uint32_t category, bool enabled, const char *path)
{
	return enabled && category == NM_VALCAT_APP_STORE && nm_is_hidden_path(path);
}

static inline bool
nm_should_hide_mount(uint32_t category, bool enabled, const char *mnton,
    const char *mntfrom, const char *fstype)
{
	if (!enabled || category != NM_VALCAT_APP_STORE) {
		return false;
	}
	if (fstype != NULL && strcmp(fstype, "bindfs") == 0 &&
	    (mnton == NULL || strcmp(mnton, "/") != 0)) {
		return true;
	}
	return nm_is_hidden_path(mnton) || nm_is_hidden_path(mntfrom) ||
	    (nm_prefix(mnton, "/var/jb") && fstype != NULL &&
	    (strcmp(fstype, "fusefs") == 0 || strcmp(fstype, "unionfs") == 0));
}

static inline bool
nm_is_app_write_denied_dir(const char *path)
{
	static const char *const exact[] = {
	    "/", "/private", "/private/var", "/var", "/Applications",
	    "/private/etc", "/etc", "/Library", "/System", "/usr", "/bin", "/sbin",
	    "/private/var/tmp", "/var/tmp", "/tmp", "/private/var/mobile",
	    "/var/mobile", "/private/var/mobile/Library", "/var/mobile/Library"
	};
	size_t i;
	if (path == NULL || path[0] != '/') {
		return false;
	}
	for (i = 0u; i < sizeof(exact) / sizeof(exact[0]); i++) {
		if (strcmp(path, exact[i]) == 0) {
			return true;
		}
	}
	return nm_is_hidden_path(path) ||
	    nm_path_eq_or_under(path, "/System") ||
	    nm_path_eq_or_under(path, "/usr") ||
	    nm_path_eq_or_under(path, "/bin") ||
	    nm_path_eq_or_under(path, "/sbin") ||
	    nm_path_eq_or_under(path, "/Applications") ||
	    nm_path_eq_or_under(path, "/private/etc") ||
	    nm_path_eq_or_under(path, "/etc") ||
	    nm_path_eq_or_under(path, "/private/var/tmp") ||
	    nm_path_eq_or_under(path, "/var/tmp") ||
	    nm_path_eq_or_under(path, "/tmp") ||
	    nm_path_eq_or_under(path, "/var/jb") ||
	    nm_path_eq_or_under(path, "/private/var/jb") ||
	    nm_path_eq_or_under(path, "/private/var/ngpu") ||
	    nm_path_eq_or_under(path, "/var/ngpu") ||
	    nm_path_eq_or_under(path, "/private/var/hakios") ||
	    nm_path_eq_or_under(path, "/private/var/hakios_sapd") ||
	    nm_path_eq_or_under(path, "/private/var/hakios_clash");
}

static inline bool
nm_is_app_write_denied_path(const char *path)
{
	static const char *const container_roots[] = {
	    "/private/var/tmp", "/var/tmp", "/tmp", "/var/jb", "/private/var/jb",
	    "/private/var/ngpu", "/var/ngpu", "/private/var/hakios",
	    "/private/var/hakios_sapd", "/private/var/hakios_clash"
	};
	size_t i;
	if (path == NULL || path[0] != '/') {
		return false;
	}
	path = nm_skip_extra_slashes(path);
	for (i = 0u; i < sizeof(container_roots) / sizeof(container_roots[0]); i++) {
		if (nm_path_eq_or_under(path, container_roots[i])) {
			return true;
		}
	}
	return nm_is_app_write_denied_dir(path) ||
	    nm_path_is_direct_child(path, "/private") ||
	    nm_path_is_direct_child(path, "/private/var") ||
	    nm_path_is_direct_child(path, "/var") ||
	    nm_path_is_direct_child(path, "/private/var/mobile") ||
	    nm_path_is_direct_child(path, "/var/mobile") ||
	    nm_path_is_direct_child(path, "/private/var/mobile/Library") ||
	    nm_path_is_direct_child(path, "/var/mobile/Library") ||
	    nm_path_eq_or_under(path, "/private/etc") ||
	    nm_path_eq_or_under(path, "/Applications") ||
	    nm_path_eq_or_under(path, "/System") ||
	    nm_path_eq_or_under(path, "/usr") ||
	    nm_path_eq_or_under(path, "/bin") ||
	    nm_path_eq_or_under(path, "/sbin");
}

static inline bool
nm_is_app_readdir_denied_dir(const char *path)
{
	static const char *const exact[] = {
	    "/", "/Applications", "/bin", "/sbin",
	    "/private/var", "/var",
	    "/private/var/tmp", "/var/tmp",
	    "/private/var/mobile", "/var/mobile",
	    "/private/var/mobile/Library/HTTPStorages", "/var/mobile/Library/HTTPStorages",
	    "/private/var/mobile/Library/Saved Application State",
	    "/var/mobile/Library/Saved Application State",
	    "/private/var/mobile/Library/SplashBoard", "/var/mobile/Library/SplashBoard",
	    "/private/var/mobile/Library/Preferences", "/var/mobile/Library/Preferences",
	    "/private/var/mobile/Library/Caches", "/var/mobile/Library/Caches",
	    "/private/var/hakios", "/private/var/hakios_sapd", "/private/var/hakios_clash"
	};
	size_t i;
	if (path == NULL || path[0] != '/') {
		return false;
	}
	path = nm_skip_extra_slashes(path);
	for (i = 0u; i < sizeof(exact) / sizeof(exact[0]); i++) {
		if (strcmp(path, exact[i]) == 0) {
			return true;
		}
	}
	return nm_is_hidden_path(path) ||
	    nm_path_eq_or_under(path, "/var/jb") ||
	    nm_path_eq_or_under(path, "/private/var/jb") ||
	    nm_path_eq_or_under(path, "/var/ngpu") ||
	    nm_path_eq_or_under(path, "/private/var/ngpu");
}

static inline bool
nm_is_hidden_iokit_prop(const char *name)
{
	if (name == NULL || name[0] == '\0') {
		return false;
	}
	return strcmp(name, "debug-enabled") == 0 ||
	    strcmp(name, "boot-manifest-hash") == 0 ||
	    strcmp(name, "IOKitBuildVersion") == 0 ||
	    strcmp(name, "IOKitDiagnostics") == 0 ||
	    strncmp(name, "hakios,", 7u) == 0 ||
	    strncmp(name, "nuwa,", 5u) == 0;
}

static inline bool
nm_is_hidden_iokit_class(const char *class_name)
{
	if (class_name == NULL || class_name[0] == '\0') {
		return false;
	}
	return strcmp(class_name, "FuxiDebugUserClient") == 0 ||
	    strcmp(class_name, "UnixNUDebugUserClient") == 0 ||
	    strcmp(class_name, "debug-enabled") == 0 ||
	    strcmp(class_name, "boot-manifest-hash") == 0 ||
	    strcmp(class_name, "IOKitBuildVersion") == 0 ||
	    strcmp(class_name, "IOKitDiagnostics") == 0 ||
	    nm_prefix(class_name, "hakios,") || nm_prefix(class_name, "nuwa,");
}

static inline bool
nm_should_deny_write(uint32_t category, bool enabled, const char *path, bool is_parent)
{
	if (!enabled || category != NM_VALCAT_APP_STORE) {
		return false;
	}
	if (is_parent) {
		return nm_is_app_write_denied_dir(path);
	}
	return nm_is_app_write_denied_path(path);
}

static inline bool
nm_should_deny_fork(uint32_t category, bool enabled)
{
	return enabled && category == NM_VALCAT_APP_STORE;
}

static inline bool
nm_should_deny_readdir(uint32_t category, bool enabled, const char *path)
{
	return enabled && category == NM_VALCAT_APP_STORE && nm_is_app_readdir_denied_dir(path);
}

static inline bool
nm_should_deny_dir_open(uint32_t category, bool enabled, const char *path)
{
	static const char *const exact[] = {
	    "/Applications", "/Library/Ringtones", "/usr/libexec", "/bin", "/sbin"
	};
	size_t i;
	if (!enabled || category != NM_VALCAT_APP_STORE || path == NULL || path[0] != '/') {
		return false;
	}
	path = nm_skip_extra_slashes(path);
	for (i = 0u; i < sizeof(exact) / sizeof(exact[0]); i++) {
		if (strcmp(path, exact[i]) == 0) {
			return true;
		}
	}
	return false;
}

#define NM_AF_INET   2u
#define NM_AF_INET6  30u

static inline bool
nm_is_loopback_ipv4(uint32_t ipv4_host)
{
	return ((ipv4_host >> 24) == 127u) || (ipv4_host == 0u);
}

static inline bool
nm_is_loopback_ipv6(const uint8_t *ipv6_bytes)
{
	size_t i;
	if (ipv6_bytes == NULL) {
		return false;
	}
	for (i = 0u; i < 10u; i++) {
		if (ipv6_bytes[i] != 0u) {
			return false;
		}
	}
	if (ipv6_bytes[10] == 0u && ipv6_bytes[11] == 0u &&
	    ipv6_bytes[12] == 0u && ipv6_bytes[13] == 0u &&
	    ipv6_bytes[14] == 0u &&
	    (ipv6_bytes[15] == 1u || ipv6_bytes[15] == 0u)) {
		return true;
	}
	if (ipv6_bytes[10] == 0xffu && ipv6_bytes[11] == 0xffu) {
		if (ipv6_bytes[12] == 127u) {
			return true;
		}
		if (ipv6_bytes[12] == 0u && ipv6_bytes[13] == 0u &&
		    ipv6_bytes[14] == 0u && ipv6_bytes[15] == 0u) {
			return true;
		}
	}
	return false;
}

static inline bool
nm_is_jb_probe_port(uint16_t port)
{
	switch (port) {
	case 22u:
	case 44u:
	case 2222u:
	case 2223u:
	case 6969u:
	case 8099u:
	case 19836u:
	case 19837u:
	case 27042u:
		return true;
	default:
		return false;
	}
}

static inline bool
nm_should_deny_connect(uint32_t category, bool enabled, uint32_t family,
    uint16_t port, uint32_t ipv4_host, const uint8_t *ipv6_bytes)
{
	if (!enabled || category != NM_VALCAT_APP_STORE || !nm_is_jb_probe_port(port)) {
		return false;
	}
	if (family == NM_AF_INET) {
		return nm_is_loopback_ipv4(ipv4_host);
	}
	if (family == NM_AF_INET6) {
		return nm_is_loopback_ipv6(ipv6_bytes);
	}
	return false;
}

static inline bool
nm_should_deny_priv(uint32_t category, bool enabled, int priv, int priv_global_proc_info)
{
	return enabled && category == NM_VALCAT_APP_STORE && priv == priv_global_proc_info;
}

static inline bool
nm_should_deny_sysctl(uint32_t category, bool enabled, const char *name)
{
	if (!enabled || category != NM_VALCAT_APP_STORE || name == NULL) {
		return false;
	}
	return strcmp(name, "kern.bootargs") == 0 ||
	    strcmp(name, "kern.exec_inject") == 0 ||
	    strncmp(name, "kern.proc.all", 13u) == 0 ||
	    strncmp(name, "kern.proc.pgrp", 14u) == 0 ||
	    strncmp(name, "kern.proc.tty", 13u) == 0 ||
	    strncmp(name, "kern.proc.uid", 13u) == 0 ||
	    strncmp(name, "kern.proc.ruid", 14u) == 0;
}

static inline bool
nm_should_deny_iokit(uint32_t category, bool enabled, const char *class_name)
{
	return enabled && category == NM_VALCAT_APP_STORE && nm_is_hidden_iokit_class(class_name);
}

static inline bool
nm_sandbox_check_denied(uint32_t category, bool enabled, const char *operation,
    const char *resource)
{
	if (!enabled || category != NM_VALCAT_APP_STORE) {
		return false;
	}
	if (operation == NULL || operation[0] == '\0') {
		return false;
	}
	if (strcmp(operation, "process-fork") == 0 ||
	    strncmp(operation, "process-exec", 12u) == 0 ||
	    strcmp(operation, "mach-task-name") == 0) {
		return true;
	}
	if (strcmp(operation, "iokit-open") == 0) {
		return nm_should_deny_iokit(category, enabled, resource);
	}
	if (strcmp(operation, "file-read*") == 0 || strcmp(operation, "file-read-data") == 0) {
		return nm_should_hide_path(category, enabled, resource);
	}
	if (strcmp(operation, "file-write*") == 0 || strcmp(operation, "file-write-data") == 0) {
		return nm_is_app_write_denied_path(resource);
	}
	return false;
}

static inline bool
nm_teamid_valid(const char *value, size_t length)
{
	size_t i;
	if (value == NULL || length == 0u || length >= 64u) {
		return false;
	}
	for (i = 0u; i < length; i++) {
		unsigned char c = (unsigned char)value[i];
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		    (c >= '0' && c <= '9'))) {
			return false;
		}
	}
	return true;
}

static inline bool
nm_extract_teamid(const char *teamid, const char *appid, char *out, size_t out_size)
{
	size_t length;
	const char *dot;
	if (out == NULL || out_size < 2u) {
		return false;
	}
	out[0] = '\0';
	if (teamid != NULL) {
		length = strlen(teamid);
		if (length < out_size && nm_teamid_valid(teamid, length)) {
			memcpy(out, teamid, length + 1u);
			return true;
		}
	}
	if (appid == NULL) {
		return false;
	}
	dot = strchr(appid, '.');
	if (dot == NULL || (size_t)(dot - appid) != 10u || dot[1] == '\0' || out_size < 11u) {
		return false;
	}
	for (length = 0u; length < 10u; length++) {
		unsigned char c = (unsigned char)appid[length];
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
			return false;
		}
	}
	memcpy(out, appid, 10u);
	out[10] = '\0';
	return true;
}

#endif /* _BSD_KERN_MINISANDBOXPOLICYCORE_H_ */
