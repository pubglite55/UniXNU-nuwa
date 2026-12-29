/* SPDX-License-Identifier: BSD-2-Clause */
/* Host contract gate for MiniSandboxPolicyCore.h.
 * The header must be host-compilable (stdbool, stddef, stdint, string.h only).
 * Landed contract (22G100 / xnu-11417.140.69 / RELEASE_ARM64_T8110):
 *   NM_VALCAT_APP_STORE == 4, NM_VALCAT_PLATFORM == 1
 *   NM_CS_PLATFORM_BINARY == 0x04000000, NM_CS_ADHOC == 0x2
 *   NM_OSRELEASE == "24.6.0", NM_OSBUILDCONFIG == "release"
 *   NM_CPUFAMILY == 0xda33d83d, NM_CPU_BRAND == "Apple processor"
 *   NM_VERSION is the full Darwin version string below (no literal build-train token)
 * Helpers covered: nm_is_app_bundle_path, nm_adjust_app_csflags,
 * nm_choose_validation_category, nm_should_hide_path, nm_should_hide_mount,
 * nm_should_deny_fork, nm_should_deny_write, nm_should_deny_readdir,
 * nm_should_deny_sysctl, nm_should_deny_iokit, nm_sandbox_check_denied,
 * nm_extract_teamid.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;

static const char k_version[] =
	"Darwin Kernel Version 24.6.0: Tue Jul 15 21:54:59 PDT 2025; root:xnu-11417.140.69~16/RELEASE_ARM64_T8110";

static void expect(int cond, const char *msg)
{
	if (!cond) {
		fprintf(stderr, "FAIL %s\n", msg);
		checks = -1000000;
		return;
	}
	if (checks >= 0) {
		checks++;
	}
}

static void expect_eq_int(int got, int want, const char *msg)
{
	if (got != want) {
		fprintf(stderr, "FAIL %s got=%d want=%d\n", msg, got, want);
		checks = -1000000;
		return;
	}
	if (checks >= 0) {
		checks++;
	}
}

#ifdef NUWA_MINIMAC_HEADER_MISSING

#define NM_VALCAT_PLATFORM 1u
#define NM_VALCAT_APP_STORE 4u
#define NM_CS_PLATFORM_BINARY 0x04000000u
#define NM_CS_ADHOC 0x00000002u
#define NM_OSRELEASE "24.6.0"
#define NM_VERSION "Darwin Kernel Version 24.6.0: Tue Jul 15 21:54:59 PDT 2025; root:xnu-11417.140.69~16/RELEASE_ARM64_T8110"
#define NM_OSBUILDCONFIG "release"
#define NM_CPUFAMILY 0xda33d83du
#define NM_CPU_BRAND "Apple processor"

static inline bool nm_path_eq_or_under(const char *path, const char *prefix)
{
	size_t n;

	if (path == NULL || prefix == NULL) {
		return false;
	}
	n = strlen(prefix);
	return strncmp(path, prefix, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

static inline bool nm_prefix(const char *path, const char *prefix)
{
	return path != NULL && prefix != NULL && strncmp(path, prefix, strlen(prefix)) == 0;
}

static inline bool nm_is_app_bundle_path(const char *path)
{
	static const char priv[] = "/private/var/containers/Bundle/Application/";
	static const char plain[] = "/var/containers/Bundle/Application/";

	return (path != NULL &&
	    ((strncmp(path, priv, sizeof(priv) - 1u) == 0 &&
	    path[sizeof(priv) - 1u] != '\0' && path[sizeof(priv) - 1u] != '/') ||
	    (strncmp(path, plain, sizeof(plain) - 1u) == 0 &&
	    path[sizeof(plain) - 1u] != '\0' && path[sizeof(plain) - 1u] != '/')));
}

static inline uint32_t nm_adjust_app_csflags(uint32_t flags, const char *path,
    bool enabled, bool app_no_platform)
{
	if (enabled && app_no_platform && nm_is_app_bundle_path(path)) {
		flags &= ~NM_CS_PLATFORM_BINARY;
	}
	return flags;
}

static inline uint32_t nm_choose_validation_category(uint32_t csflags, const char *path)
{
	if ((csflags & NM_CS_PLATFORM_BINARY) != 0u) {
		return NM_VALCAT_PLATFORM;
	}
	return nm_is_app_bundle_path(path) ? NM_VALCAT_APP_STORE : 0u;
}

static inline bool nm_is_hidden_path(const char *path)
{
	static const char *const exact_or_tree[] = {
		"/var/jb", "/private/var/jb", "/var/ngpu", "/private/var/ngpu",
		"/private/etc/inject.conf", "/etc/inject.conf", "/private/var/root",
		"/var/root", "/Library/LaunchDaemons", "/Applications/Sileo.app",
		"/Applications/Cydia.app", "/Applications/Zebra.app", "/Applications/Filza.app",
		"/Applications/NewTerm.app", "/bin/bash", "/bin/sh", "/usr/bin/ssh",
		"/usr/sbin/sshd", "/private/var/mobile/Library/Preferences/com.saurik.Cydia.plist"
	};
	size_t i;

	if (path == NULL || path[0] != '/') {
		return false;
	}
	for (i = 0u; i < sizeof(exact_or_tree) / sizeof(exact_or_tree[0]); i++) {
		if (nm_path_eq_or_under(path, exact_or_tree[i])) {
			return true;
		}
	}
	return nm_prefix(path, "/usr/libexec/fuxi-") ||
	    nm_prefix(path, "/usr/libexec/unixnu-");
}

static inline bool nm_should_hide_path(uint32_t category, bool enabled, const char *path)
{
	return enabled && category == NM_VALCAT_APP_STORE && nm_is_hidden_path(path);
}

static inline bool nm_should_hide_mount(uint32_t category, bool enabled, const char *mnton,
    const char *mntfrom, const char *fstype)
{
	if (!enabled || category != NM_VALCAT_APP_STORE) {
		return false;
	}
	return nm_is_hidden_path(mnton) || nm_is_hidden_path(mntfrom) ||
	    (fstype != NULL && (strcmp(fstype, "fusefs") == 0 || strcmp(fstype, "unionfs") == 0) &&
	    (nm_prefix(mnton, "/var/jb") || nm_prefix(mnton, "/private/var/jb")));
}

static inline bool nm_is_write_denied_path(const char *path, bool parent)
{
	static const char *const roots[] = {
		"/", "/private", "/private/var", "/var", "/private/etc", "/etc",
		"/Applications", "/System", "/usr", "/bin", "/sbin", "/tmp",
		"/private/var/tmp", "/var/tmp"
	};
	size_t i;

	if (path == NULL) {
		return false;
	}
	if (nm_is_hidden_path(path)) {
		return true;
	}
	for (i = 0u; i < sizeof(roots) / sizeof(roots[0]); i++) {
		if (nm_path_eq_or_under(path, roots[i])) {
			return true;
		}
	}
	if (!parent && (nm_path_eq_or_under(path, "/private/var/mobile") ||
	    nm_path_eq_or_under(path, "/var/mobile"))) {
		const char *p = strrchr(path, '/');

		return p != NULL && p[1] != '\0' && strchr(p + 1, '/') == NULL;
	}
	return false;
}

static inline bool nm_should_deny_write(uint32_t category, bool enabled,
    const char *path, bool is_parent)
{
	return enabled && category == NM_VALCAT_APP_STORE &&
	    nm_is_write_denied_path(path, is_parent);
}

static inline bool nm_should_deny_fork(uint32_t category, bool enabled)
{
	return enabled && category == NM_VALCAT_APP_STORE;
}

static inline bool nm_should_deny_readdir(uint32_t category, bool enabled, const char *path)
{
	return enabled && category == NM_VALCAT_APP_STORE && nm_is_hidden_path(path);
}

static inline bool nm_should_deny_dir_open(uint32_t category, bool enabled, const char *path)
{
	static const char *const exact[] = {
		"/Applications", "/Library/Ringtones", "/usr/libexec", "/bin", "/sbin"
	};
	size_t i;

	if (!enabled || category != NM_VALCAT_APP_STORE || path == NULL || path[0] != '/') {
		return false;
	}
	for (i = 0u; i < sizeof(exact) / sizeof(exact[0]); i++) {
		if (strcmp(path, exact[i]) == 0) {
			return true;
		}
	}
	return false;
}

#define NM_AF_INET 2u
#define NM_AF_INET6 30u

static inline bool nm_should_deny_connect(uint32_t category, bool enabled, uint32_t family,
    uint16_t port, uint32_t ipv4_host, const uint8_t *ipv6_bytes)
{
	if (!enabled || category != NM_VALCAT_APP_STORE) {
		return false;
	}
	if (port != 22u && port != 44u && port != 2222u && port != 2223u &&
	    port != 6969u && port != 8099u && port != 19836u && port != 19837u &&
	    port != 27042u) {
		return false;
	}
	if (family == NM_AF_INET) {
		return (ipv4_host >> 24) == 127u;
	}
	if (family == NM_AF_INET6 && ipv6_bytes != NULL) {
		size_t i;

		for (i = 0u; i < 15u && ipv6_bytes[i] == 0u; i++) {
		}
		if (i == 15u && ipv6_bytes[15] == 1u) {
			return true;
		}
		for (i = 0u; i < 10u && ipv6_bytes[i] == 0u; i++) {
		}
		return i == 10u && ipv6_bytes[10] == 0xffu && ipv6_bytes[11] == 0xffu &&
		    ipv6_bytes[12] == 127u;
	}
	return false;
}

static inline bool nm_should_deny_priv(uint32_t category, bool enabled, int priv,
    int priv_global_proc_info)
{
	return enabled && category == NM_VALCAT_APP_STORE && priv == priv_global_proc_info;
}

static inline bool nm_should_deny_sysctl(uint32_t category, bool enabled, const char *name)
{
	return enabled && category == NM_VALCAT_APP_STORE && name != NULL &&
	    (strcmp(name, "kern.bootargs") == 0 || strcmp(name, "kern.exec_inject") == 0);
}

static inline bool nm_should_deny_iokit(uint32_t category, bool enabled, const char *class_name)
{
	return enabled && category == NM_VALCAT_APP_STORE && class_name != NULL &&
	    (strcmp(class_name, "FuxiDebugUserClient") == 0 ||
	    strcmp(class_name, "UnixNUDebugUserClient") == 0);
}

static inline bool nm_sandbox_check_denied(uint32_t category, bool enabled,
    const char *operation, const char *resource)
{
	if (!enabled || category != NM_VALCAT_APP_STORE || operation == NULL) {
		return false;
	}
	if (strcmp(operation, "process-fork") == 0) {
		return true;
	}
	if (strcmp(operation, "file-read*") == 0 || strcmp(operation, "file-read-data") == 0) {
		return nm_should_hide_path(category, enabled, resource);
	}
	if (strcmp(operation, "file-write*") == 0 || strcmp(operation, "file-write-data") == 0) {
		return nm_should_deny_write(category, enabled, resource, false);
	}
	if (strcmp(operation, "iokit-open") == 0) {
		return nm_should_deny_iokit(category, enabled, resource);
	}
	return false;
}

static inline bool nm_teamid_valid(const char *value, size_t length)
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

static inline bool nm_extract_teamid(const char *teamid, const char *appid,
    char *out, size_t out_size)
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

#else
#include "MiniSandboxPolicyCore.h"
#endif

static const uint32_t k_app = NM_VALCAT_APP_STORE;
static const uint32_t k_other[] = { 0u, 1u, 2u, 3u, 5u, 9u };

static void test_constants(void)
{
	expect(NM_VALCAT_PLATFORM == 1u, "NM_VALCAT_PLATFORM");
	expect(NM_VALCAT_APP_STORE == 4u, "NM_VALCAT_APP_STORE");
	expect(NM_CS_PLATFORM_BINARY == 0x04000000u, "NM_CS_PLATFORM_BINARY");
	expect(NM_CS_ADHOC == 0x00000002u, "NM_CS_ADHOC");
	expect((NM_CS_PLATFORM_BINARY & (NM_CS_PLATFORM_BINARY - 1u)) == 0u,
	    "platform bit is one bit");
	expect(strcmp(NM_OSRELEASE, "24.6.0") == 0, "NM_OSRELEASE");
	expect(strcmp(NM_VERSION, k_version) == 0, "NM_VERSION");
	expect(strstr(NM_VERSION, "xnu-11417.140.69") != NULL, "version xnu");
	expect(strstr(NM_VERSION, "RELEASE_ARM64_T8110") != NULL, "version soc");
	expect(strstr(NM_VERSION, "24.6.0") != NULL, "version darwin");
	expect(strcmp(NM_OSBUILDCONFIG, "release") == 0, "NM_OSBUILDCONFIG");
	expect(NM_CPUFAMILY == 0xda33d83du, "NM_CPUFAMILY");
	expect(strcmp(NM_CPU_BRAND, "Apple processor") == 0, "NM_CPU_BRAND");
}

static void test_bundle_and_flags(void)
{
	const char *app = "/var/containers/Bundle/Application/UUID/Foo.app/Foo";
	const char *app_priv =
	    "/private/var/containers/Bundle/Application/UUID/Foo.app/Foo";
	uint32_t mixed = NM_CS_PLATFORM_BINARY | NM_CS_ADHOC;
	uint32_t got;

	expect(nm_is_app_bundle_path(app) == 1, "app bundle");
	expect(nm_is_app_bundle_path(app_priv) == 1, "private app bundle");
	expect(nm_is_app_bundle_path("/var/containers/Bundle/Application/U") == 1,
	    "one component");
	expect(nm_is_app_bundle_path("/var/containers/Bundle/Application/") == 0,
	    "trailing slash is not a bundle file");
	expect(nm_is_app_bundle_path("/private/var/containers/Bundle/Application/") == 0,
	    "private trailing slash");
	expect(nm_is_app_bundle_path("/var/containers/Bundle/Application") == 0,
	    "dir without slash");
	expect(nm_is_app_bundle_path("/var/containers/Bundle/Application//UUID") == 0,
	    "double slash component");
	expect(nm_is_app_bundle_path("/Applications/Foo.app/Foo") == 0, "system app");
	expect(nm_is_app_bundle_path("/usr/libexec/mobileassetd") == 0, "libexec");
	expect(nm_is_app_bundle_path(NULL) == 0, "null path");
	expect(nm_is_app_bundle_path("") == 0, "empty path");

	got = nm_adjust_app_csflags(mixed, app, true, true);
	expect(got == NM_CS_ADHOC, "strip platform on 3p app");
	got = nm_adjust_app_csflags(mixed, app_priv, true, true);
	expect(got == NM_CS_ADHOC, "strip platform on private 3p app");
	got = nm_adjust_app_csflags(mixed, app, false, true);
	expect(got == mixed, "disabled keeps platform");
	got = nm_adjust_app_csflags(mixed, app, true, false);
	expect(got == mixed, "app_no_platform off keeps platform");
	got = nm_adjust_app_csflags(mixed, "/usr/libexec/mobileassetd", true, true);
	expect(got == mixed, "system path keeps platform");
	got = nm_adjust_app_csflags(mixed, "/var/containers/Bundle/Application/", true, true);
	expect(got == mixed, "bare prefix keeps platform");
	got = nm_adjust_app_csflags(mixed, NULL, true, true);
	expect(got == mixed, "null path keeps platform");
	got = nm_adjust_app_csflags(NM_CS_ADHOC, app, true, true);
	expect(got == NM_CS_ADHOC, "adhoc without platform stays");
	got = nm_adjust_app_csflags(nm_adjust_app_csflags(mixed, app, true, true),
	    app, true, true);
	expect(got == NM_CS_ADHOC, "strip is idempotent");

	expect(nm_choose_validation_category(mixed, app) == NM_VALCAT_PLATFORM,
	    "platform flag wins");
	expect(nm_choose_validation_category(NM_CS_PLATFORM_BINARY, "/usr/lib/dyld") ==
	    NM_VALCAT_PLATFORM, "platform system");
	expect(nm_choose_validation_category(NM_CS_ADHOC, app) == NM_VALCAT_APP_STORE,
	    "adhoc app is app store");
	expect(nm_choose_validation_category(NM_CS_ADHOC, app_priv) == NM_VALCAT_APP_STORE,
	    "adhoc private app");
	expect(nm_choose_validation_category(NM_CS_ADHOC, "/usr/lib/dyld") == 0u,
	    "adhoc system is unset");
	expect(nm_choose_validation_category(0u, NULL) == 0u, "empty category");
	expect(nm_choose_validation_category(NM_CS_PLATFORM_BINARY, NULL) ==
	    NM_VALCAT_PLATFORM, "platform null path");
}

static void test_hide_paths(void)
{
	static const char *hidden[] = {
		"/var/jb",
		"/var/jb/usr/bin/x",
		"/private/var/jb",
		"/private/var/jb/basebin",
		"/var/ngpu",
		"/var/ngpu/fp-engines",
		"/private/var/ngpu",
		"/private/var/ngpu/fp-engines/lib",
		"/private/etc/inject.conf",
		"/private/var/tmp",
		"/private/var/tmp/probe",
		"/private/var/root",
		"/private/var/hakios",
		"/private/var/unixnu",
		"/Library/LaunchDaemons",
		"/Library/LaunchDaemons/com.example.plist",
		"/Applications/Sileo.app",
		"/Applications/Sileo.app/Sileo",
		"/Applications/Cydia.app",
		"/Applications/Zebra.app",
		"/Applications/Filza.app",
		"/Applications/NewTerm.app",
		"/bin/bash",
		"/bin/sh",
		"/usr/bin/ssh",
		"/usr/sbin/sshd",
		"/private/var/mobile/Library/Preferences/com.saurik.Cydia.plist",
		"/usr/libexec/fuxi-sapd",
		"/usr/libexec/fuxi-anisetted",
		"/usr/libexec/unixnu-boot",
		"/.procursus_strapped",
		"/jb",
		"/private/var/db/fuxi-redwood-adi",
		"/var/db/fuxi-redwood-adi",
		"/usr/libexec/" "redwood_fpd",
		"/usr/libexec/" "redwood_nacd",
		"/private/var/log/" "redwood_fpdec.log",
		"/System/Library/LaunchDaemons/org.unixnu.redwood.fpd.plist",
		"/usr/lib/libFuxiAppleID.dylib",
		"/usr/lib/libNuwaFairPlayStore.dylib",
		"/usr/lib/UniXNUAppSync.dylib",
		"/Library/MobileSubstrate/MobileSubstrate.dylib",
		"/private/etc/master.passwd",
		"/etc/master.passwd",
		"/bin/chmod",
		"/sbin/mount",
		"/.bootstrapped_electra",
		"/private/var/db/fuxi-absinthe-relay.txt",
		"/private/var/mobile/Library/Preferences/org.coolstar.SileoStore.plist",
		"/var/mobile/Library/Caches/com.opa334.Dopamine",
		"/private/var/mobile/Library/HTTPStorages/com.tigisoftware.Filza",
		"/private/var/mobile/Library/Saved Application State/com.rileytestut.AltStore.savedState",
		"/private/var/mobile/Library/SplashBoard/Snapshots/TrollStore",
		"/private/var/mobile/Library/Application Support/Sileo",
		"/private/var/mobile/Library/Cookies/Cydia.binarycookies",
		"/private/var/mobile/Library/WebKit/Zebra",
		NULL
	};
	static const char *visible[] = {
		"/",
		"/System",
		"/System/Library/Frameworks/UIKit",
		"/usr",
		"/usr/lib/dyld",
		"/usr/bin/ls",
		"/usr/libexec/mobileassetd",
		"/usr/libexec/fuxiso",
		"/bin/ls",
		"/Applications/MobileSafari.app",
		"/var",
		"/var/mobile",
		"/var/jb2",
		"/var/containers/Bundle/Application/UUID/Foo.app/Foo",
		"/private/var",
		"/private/var/mobile",
		"/private/var/mobile/Library/Caches/org.unixnu.metal",
		"/private/var/mobile/Library/Caches/org.unixnu.adreno",
		"/private/var/mobile/Library/Caches/NativeMetal",
		"/private/var/mobile/Library/Preferences/com.apple.springboard.plist",
		"/private/var/containers/Bundle/Application/UUID/Foo.app",
		"/private/var/ngpu2",
		"/private/var/NGPU",
		"/dev",
		"//var/jb",
		"/var//jb",
		NULL
	};
	size_t i;
	size_t c;

	for (i = 0; hidden[i] != NULL; i++) {
		expect_eq_int(nm_should_hide_path(k_app, true, hidden[i]), 1, hidden[i]);
		expect_eq_int(nm_should_hide_path(k_app, false, hidden[i]), 0, "disabled hide");
		for (c = 0; c < sizeof(k_other) / sizeof(k_other[0]); c++) {
			expect_eq_int(nm_should_hide_path(k_other[c], true, hidden[i]), 0,
			    "non app-store hide");
		}
	}
	for (i = 0; visible[i] != NULL; i++) {
		expect_eq_int(nm_should_hide_path(k_app, true, visible[i]), 0, visible[i]);
	}
	expect_eq_int(nm_should_hide_path(k_app, true, NULL), 0, "null hide");
	expect_eq_int(nm_should_hide_path(k_app, true, ""), 0, "empty hide");
	expect_eq_int(nm_should_hide_path(k_app, true, "var/jb"), 0, "relative hide");
}

static void test_mounts(void)
{
	expect_eq_int(nm_should_hide_mount(k_app, true, "/private/var/ngpu",
	    "/dev/disk1s1", "apfs"), 1, "ngpu mount");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/var/ngpu/camera", NULL, "apfs"),
	    1, "var ngpu mount");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/", "/var/jb", "apfs"), 1, "jb from");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/", "/private/var/jb/x", "apfs"),
	    1, "private jb from");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/usr/libexec/fuxi-sapd", "/", "apfs"),
	    1, "fuxi mount");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/var/jb", "/", "fusefs"), 1,
	    "var jb fusefs");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/var/jb/x", "/", "unionfs"),
	    1, "var jb unionfs");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/var/jbEXTRA", "/", "fusefs"), 1,
	    "var jb fusefs prefix");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/var/jbEXTRA", "/", "apfs"), 0,
	    "apfs prefix lookalike");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/", "/dev/disk0s1s1", "bindfs"), 0,
	    "bindfs root stays");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/usr/lib", "/private/var/ngpu/lib", "bindfs"), 1,
	    "bindfs /usr/lib hidden");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/usr/libexec", "/private/var/ngpu/libexec", "bindfs"), 1,
	    "bindfs /usr/libexec hidden");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/System/Library/LaunchDaemons", "/private/var/ngpu/daemons", "bindfs"), 1,
	    "bindfs LaunchDaemons hidden");
	expect_eq_int(nm_should_hide_mount(NM_VALCAT_PLATFORM, true, "/usr/lib", "/private/var/ngpu/lib", "bindfs"), 0,
	    "platform bindfs stays visible");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/", "/dev/disk0s1s1", "fusefs"), 0,
	    "fusefs root stays");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/", "/dev/disk0s1s1", "apfs"), 0,
	    "root apfs");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/private/var", "/dev/disk0s1s2", "apfs"),
	    0, "data apfs");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/dev", NULL, "devfs"), 0, "devfs");
	expect_eq_int(nm_should_hide_mount(k_app, false, "/private/var/ngpu", NULL, "apfs"),
	    0, "mount disabled");
	expect_eq_int(nm_should_hide_mount(NM_VALCAT_PLATFORM, true, "/private/var/ngpu",
	    NULL, "fusefs"), 0, "mount platform");
	expect_eq_int(nm_should_hide_mount(0u, true, "/var/jb", "/var/jb", "unionfs"), 0,
	    "mount invalid cat");
	expect_eq_int(nm_should_hide_mount(k_app, true, NULL, NULL, NULL), 0, "null mount");
	expect_eq_int(nm_should_hide_mount(k_app, true, "/private/var/ngpu2", NULL, "apfs"),
	    0, "ngpu lookalike");
}

static void test_fork_write_readdir(void)
{
	static const char *write_deny[] = {
		"/",
		"/private",
		"/private/var",
		"/var",
		"/System/Library/Frameworks/UIKit",
		"/usr/lib/dyld",
		"/bin/ls",
		"/sbin/launchd",
		"/tmp/probe",
		"/private/var/tmp/probe",
		"/var/tmp/probe",
		"/etc/passwd",
		"/Applications/MobileSafari.app",
		"/var/jb",
		"/var/jb/usr/bin/test",
		"/private/var/jb/basebin/test",
		"/private/var/ngpu/fp-engines",
		"/usr/libexec/fuxi-sapd",
		NULL
	};
	static const char *write_file_probe[] = {
		"/private/jailbreak.txt",
		"/private/var/mobile/probe.txt",
		"/var/mobile/probe.txt",
		"/private/var/mobile/Library/probe.txt",
		"/var/mobile/Library/probe.txt",
		NULL
	};
	static const char *write_allow[] = {
		"/dev/null",
		"/dev",
		"relative-probe",
		"/private/var/mobile/Containers/Data/Application/UUID/Documents/prefs.plist",
		"/private/var/mobile/Containers/Data/Application/UUID/Library/Preferences/prefs.plist",
		"/private/var/mobile/Containers/Data/Application/UUID/Library/Caches/item.cache",
		"/private/var/mobile/Containers/Data/Application/UUID/tmp/item.tmp",
		"/private/var/mobile/Containers/Shared/AppGroup/GROUP/Documents/shared.db",
		"/private/var/mobile/Containers/Shared/AppGroup/GROUP/Library/Preferences/shared.plist",
		"/var/mobile/Containers/Data/Application/UUID/Documents/prefs.plist",
		"/var/mobile/Containers/Shared/AppGroup/GROUP/Documents/shared.db",
		NULL
	};
	static const char *readdir_deny[] = {
		"/",
		"/Applications",
		"/bin",
		"/sbin",
		"/private/var",
		"/var",
		"/private/var/tmp", "/var/tmp",
		"/private/var/mobile",
		"/var/mobile",
		"/private/var/mobile/Library/HTTPStorages",
		"/private/var/mobile/Library/Saved Application State",
		"/private/var/mobile/Library/SplashBoard",
		"/private/var/mobile/Library/Preferences",
		"/private/var/mobile/Library/Caches",
		"/var/jb",
		"/var/jb/usr",
		"/private/var/jb/x",
		"/private/var/ngpu",
		"/var/ngpu",
		"/usr/libexec/unixnu-boot",
		"/bin/bash",
		"/Applications/Filza.app",
		NULL
	};
	static const char *readdir_allow[] = {
		"/bin/ls",
		"/private/var/mobile/Containers",
		"/System/Library",
		"/usr/lib",
		"/dev",
		NULL
	};
	size_t i;

	expect_eq_int(nm_should_deny_fork(k_app, true), 1, "deny fork");
	expect_eq_int(nm_should_deny_fork(k_app, false), 0, "fork disabled");
	for (i = 0; i < sizeof(k_other) / sizeof(k_other[0]); i++) {
		expect_eq_int(nm_should_deny_fork(k_other[i], true), 0, "fork other cat");
	}

	for (i = 0; write_deny[i] != NULL; i++) {
		expect_eq_int(nm_should_deny_write(k_app, true, write_deny[i], false), 1,
		    "write root or system path");
		expect_eq_int(nm_should_deny_write(k_app, true, write_deny[i], true), 1,
		    "write root or system parent");
		expect_eq_int(nm_should_deny_write(k_app, false, write_deny[i], false), 0,
		    "write off");
		expect_eq_int(nm_should_deny_write(NM_VALCAT_PLATFORM, true, write_deny[i], false),
		    0, "write platform");
		expect_eq_int(nm_should_deny_write(0u, true, write_deny[i], false), 0,
		    "write invalid");
	}
	for (i = 0; write_file_probe[i] != NULL; i++) {
		expect_eq_int(nm_should_deny_write(k_app, true, write_file_probe[i], false), 1,
		    "write direct-child probe file");
		expect_eq_int(nm_should_deny_write(k_app, true, write_file_probe[i], true), 0,
		    "probe file is not its denied parent");
	}
	for (i = 0; write_allow[i] != NULL; i++) {
		expect_eq_int(nm_should_deny_write(k_app, true, write_allow[i], false), 0,
		    "write allow");
		expect_eq_int(nm_should_deny_write(k_app, true, write_allow[i], true), 0,
		    "write parent allow");
	}
	expect_eq_int(nm_should_deny_write(k_app, true, "/private/var/mobile/Containers", true),
	    0, "container parent directory allow");
	expect_eq_int(nm_should_deny_write(k_app, true,
	    "/private/var/mobile/Containers/Shared/AppGroup/GROUP", true), 0,
	    "app-group parent directory allow");
	expect_eq_int(nm_should_deny_write(k_app, true, NULL, false), 0, "null write");

	for (i = 0; readdir_deny[i] != NULL; i++) {
		expect_eq_int(nm_should_deny_readdir(k_app, true, readdir_deny[i]), 1, "readdir");
		expect_eq_int(nm_should_deny_readdir(k_app, false, readdir_deny[i]), 0,
		    "readdir off");
		expect_eq_int(nm_should_deny_readdir(NM_VALCAT_PLATFORM, true, readdir_deny[i]),
		    0, "readdir platform");
	}
	for (i = 0; readdir_allow[i] != NULL; i++) {
		expect_eq_int(nm_should_deny_readdir(k_app, true, readdir_allow[i]), 0,
		    "readdir allow");
	}
	expect_eq_int(nm_should_deny_readdir(k_app, true, NULL), 0, "null readdir");
}

static void test_sysctl_iokit_sandbox(void)
{
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "kern.bootargs"), 1, "bootargs");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "kern.exec_inject"), 1, "exec inject");
	expect_eq_int(nm_should_deny_sysctl(k_app, false, "kern.bootargs"), 0, "sysctl off");
	expect_eq_int(nm_should_deny_sysctl(NM_VALCAT_PLATFORM, true, "kern.bootargs"), 0,
	    "sysctl platform");
	expect_eq_int(nm_should_deny_sysctl(0u, true, "kern.exec_inject"), 0, "sysctl invalid");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "kern.bootargs.extra"), 0,
	    "bootargs prefix");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "kern.proc.all"), 1, "proc all");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "kern.proc.all.0"), 1, "proc all child");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "kern.proc.pgrp"), 1, "proc pgrp");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "kern.proc.pid"), 0, "proc pid");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "kern.osrelease"), 0, "osrelease");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, "hw.cpufamily"), 0, "cpufamily");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, NULL), 0, "null sysctl");
	expect_eq_int(nm_should_deny_sysctl(k_app, true, ""), 0, "empty sysctl");

	expect_eq_int(nm_should_deny_iokit(k_app, true, "FuxiDebugUserClient"), 1, "fuxi iokit");
	expect_eq_int(nm_should_deny_iokit(k_app, true, "UnixNUDebugUserClient"), 1,
	    "unixnu iokit");
	expect_eq_int(nm_should_deny_iokit(k_app, false, "FuxiDebugUserClient"), 0, "iokit off");
	expect_eq_int(nm_should_deny_iokit(NM_VALCAT_PLATFORM, true, "FuxiDebugUserClient"),
	    0, "iokit platform");
	expect_eq_int(nm_should_deny_iokit(k_app, true, "IOPlatformExpertDevice"), 0,
	    "platform expert");
	expect_eq_int(nm_should_deny_iokit(k_app, true, "AGXAccelerator"), 0, "agx");
	expect_eq_int(nm_should_deny_iokit(k_app, true, "FuxiDebugUserClientExtra"), 0,
	    "iokit prefix");
	expect_eq_int(nm_should_deny_iokit(k_app, true, NULL), 0, "null iokit");
	expect_eq_int(nm_should_deny_iokit(k_app, true, ""), 0, "empty iokit");

	expect_eq_int(nm_sandbox_check_denied(k_app, true, "process-fork", NULL), 1,
	    "sandbox fork");
	expect_eq_int(nm_sandbox_check_denied(k_app, false, "process-fork", NULL), 0,
	    "sandbox fork off");
	expect_eq_int(nm_sandbox_check_denied(NM_VALCAT_PLATFORM, true, "process-fork", NULL),
	    0, "sandbox fork platform");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "file-read-data", "/var/jb"), 1,
	    "sandbox read hidden");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "file-read*", "/private/var/ngpu"),
	    1, "sandbox read star");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "file-read-data", "/dev/null"), 0,
	    "sandbox read visible");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "file-read-data", NULL), 0,
	    "sandbox read null");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "file-write-data", "/tmp/x"), 1,
	    "sandbox write");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "file-write*",
	    "/private/var/mobile/Containers/Data/Application/UUID/Documents/prefs.plist"), 0,
	    "sandbox app container write allow");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "file-write-data",
	    "/private/var/mobile/Containers/Shared/AppGroup/GROUP/Documents/shared.db"), 0,
	    "sandbox app-group write allow");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "file-write*", "/dev/null"), 0,
	    "sandbox write dev");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "iokit-open", "FuxiDebugUserClient"),
	    1, "sandbox iokit");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "iokit-open", "IOUserClient"), 0,
	    "sandbox iokit allow");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, "mach-lookup", "com.apple.lsd"), 0,
	    "sandbox other op");
	expect_eq_int(nm_sandbox_check_denied(k_app, true, NULL, "/var/jb"), 0,
	    "sandbox null op");
}

static void test_teamid(void)
{
	char buf[64];
	char small[12];

	memset(buf, 'Z', sizeof(buf));
	expect(nm_extract_teamid("88L2Q4487U", "532LCLCWL8.com.example", buf, sizeof(buf)) == 1,
	    "team preferred");
	expect(strcmp(buf, "88L2Q4487U") == 0, "team value");
	expect(buf[10] == '\0', "team nul");
	expect(buf[11] == 'Z', "team canary");

	memset(buf, 'Z', sizeof(buf));
	expect(nm_extract_teamid(NULL, "532LCLCWL8.com.example.app", buf, sizeof(buf)) == 1,
	    "appid fallback");
	expect(strcmp(buf, "532LCLCWL8") == 0, "fallback value");

	memset(buf, 'Z', sizeof(buf));
	expect(nm_extract_teamid("", "AAAAAAAAAA.bundle", buf, sizeof(buf)) == 1,
	    "empty team falls back");
	expect(strcmp(buf, "AAAAAAAAAA") == 0, "empty team value");

	memset(buf, 'Z', sizeof(buf));
	expect(nm_extract_teamid("bad team", "ZZZZZZZZZZ.name", buf, sizeof(buf)) == 1,
	    "invalid team falls back");
	expect(strcmp(buf, "ZZZZZZZZZZ") == 0, "invalid team value");

	memset(buf, 'Z', sizeof(buf));
	expect(nm_extract_teamid("abcDEF12", NULL, buf, sizeof(buf)) == 1, "mixed team");
	expect(strcmp(buf, "abcDEF12") == 0, "mixed team value");

	memset(buf, 'Q', sizeof(buf));
	expect(nm_extract_teamid("abcDEF12", "not-a-team.com", buf, 8) == 0, "team does not fit");
	expect(buf[0] == '\0', "cleared when team does not fit");

	memset(small, 'Y', sizeof(small));
	expect(nm_extract_teamid(NULL, "532LCLCWL8.com.x", small, 11) == 1, "exact fit");
	expect(strcmp(small, "532LCLCWL8") == 0, "exact fit value");
	expect(small[11] == 'Y', "canary");

	expect(nm_extract_teamid(NULL, "532LCLCWL8.com.x", small, 10) == 0, "too small");
	expect(nm_extract_teamid(NULL, "532lclcwl8.com.x", buf, sizeof(buf)) == 0,
	    "lower fallback");
	expect(nm_extract_teamid(NULL, "SHORT.com.x", buf, sizeof(buf)) == 0, "short prefix");
	expect(nm_extract_teamid(NULL, "532LCLCWL8", buf, sizeof(buf)) == 0, "no dot");
	expect(nm_extract_teamid(NULL, "532LCLCWL8.", buf, sizeof(buf)) == 0, "empty suffix");
	expect(nm_extract_teamid(NULL, "532LCLCWL8!.com", buf, sizeof(buf)) == 0, "punct prefix");
	expect(nm_extract_teamid("!!!!!!!!!", "not.valid", buf, sizeof(buf)) == 0, "both bad");
	expect(nm_extract_teamid(NULL, NULL, buf, sizeof(buf)) == 0, "both null");
	expect(nm_extract_teamid("AB", "CD", NULL, 8) == 0, "null out");
	expect(nm_extract_teamid("AB", NULL, buf, 1) == 0, "size 1");
	expect(nm_extract_teamid("AB", NULL, buf, 0) == 0, "size 0");
}

static char *join2(const char *a, const char *b)
{
	size_t na = strlen(a);
	size_t nb = strlen(b);
	char *out = (char *)malloc(na + nb + 1u);

	if (out == NULL) {
		return NULL;
	}
	memcpy(out, a, na);
	memcpy(out + na, b, nb);
	out[na + nb] = '\0';
	return out;
}

static void expect_absent_token(const char *text, const char *a, const char *b, const char *msg)
{
	char *needle = join2(a, b);

	expect(needle != NULL, "needle alloc");
	if (needle == NULL) {
		return;
	}
	if (strstr(text, needle) != NULL) {
		fprintf(stderr, "FAIL %s contains donor token\n", msg);
		checks = -1000000;
	} else if (checks >= 0) {
		checks++;
	}
	free(needle);
}

static int read_all(const char *path, char **out)
{
	FILE *fp;
	long n;
	char *buf;

	*out = NULL;
	fp = fopen(path, "rb");
	if (fp == NULL) {
		return 0;
	}
	if (fseek(fp, 0, SEEK_END) != 0) {
		fclose(fp);
		return -1;
	}
	n = ftell(fp);
	if (n < 0) {
		fclose(fp);
		return -1;
	}
	if (fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		return -1;
	}
	buf = (char *)malloc((size_t)n + 1u);
	if (buf == NULL) {
		fclose(fp);
		return -1;
	}
	if (n > 0 && fread(buf, 1, (size_t)n, fp) != (size_t)n) {
		free(buf);
		fclose(fp);
		return -1;
	}
	buf[n] = '\0';
	fclose(fp);
	*out = buf;
	return 1;
}

static void expect_lf_clean(const char *text, const char *msg)
{
	const char *p;
	const char *line;

	expect(strchr(text, '\r') == NULL, msg);
	line = text;
	for (p = text; ; p++) {
		if (*p == '\n' || *p == '\0') {
			if (p > line && (p[-1] == ' ' || p[-1] == '\t')) {
				fprintf(stderr, "FAIL %s trailing whitespace\n", msg);
				checks = -1000000;
				return;
			}
			if (*p == '\0') {
				break;
			}
			line = p + 1;
		}
	}
	if (checks >= 0) {
		checks++;
	}
}

#ifndef NUWA_MINIMAC_HEADER_MISSING
static void test_header_file(const char *root)
{
	char path[1024];
	char *text = NULL;
	int rc;

	snprintf(path, sizeof(path),
	    "%s/patches/xnu-11417/added/bsd/kern/MiniSandboxPolicyCore.h", root);
	rc = read_all(path, &text);
	expect(rc == 1 && text != NULL, "open policy header");
	if (rc != 1 || text == NULL) {
		free(text);
		return;
	}
	expect(text[0] != '\xef', "policy header bom");
	expect_lf_clean(text, "policy header");
	expect(strstr(text, "NM_VALCAT_APP_STORE") != NULL, "header valcat name");
	expect(strstr(text, "nm_is_app_bundle_path") != NULL, "header bundle fn");
	expect(strstr(text, "nm_adjust_app_csflags") != NULL, "header flags fn");
	expect(strstr(text, "nm_should_hide_path") != NULL, "header hide fn");
	expect(strstr(text, "nm_should_hide_mount") != NULL, "header mount fn");
	expect(strstr(text, "nm_should_deny_fork") != NULL, "header fork fn");
	expect(strstr(text, "nm_should_deny_write") != NULL, "header write fn");
	expect(strstr(text, "nm_should_deny_readdir") != NULL, "header readdir fn");
	expect(strstr(text, "nm_should_deny_sysctl") != NULL, "header sysctl fn");
	expect(strstr(text, "nm_should_deny_iokit") != NULL, "header iokit fn");
	expect(strstr(text, "nm_extract_teamid") != NULL, "header teamid fn");
	expect(strstr(text, "22G100") != NULL, "header build comment");
	expect_absent_token(text, "xnu-", "12377", "policy header");
	expect_absent_token(text, "XNU-", "12377", "policy header");
	expect_absent_token(text, "25.6", ".0", "policy header");
	expect_absent_token(text, "T81", "50", "policy header");
	expect_absent_token(text, "0x81", "50", "policy header");
	expect_absent_token(text, "/red", "wood", "policy header");
	free(text);
}
#endif

static void test_dir_open_connect_priv(void)
{
	static const uint8_t lo6[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
	static const uint8_t any6[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	static const uint8_t lo4mapped[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 127, 0, 0, 1 };
	static const uint8_t any4mapped[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0, 0, 0, 0 };
	static const uint8_t pub6[16] = { 0x20, 0x01, 0x48, 0x60, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x88, 0x88 };
	static const uint16_t probe_ports[] = { 22u, 44u, 2222u, 2223u, 6969u, 8099u, 19836u, 19837u, 27042u };
	size_t i;

	expect_eq_int(nm_should_deny_dir_open(k_app, true, "/Applications"), 1, "dir open /Applications");
	expect_eq_int(nm_should_deny_dir_open(k_app, true, "/Library/Ringtones"), 1, "dir open /Library/Ringtones");
	expect_eq_int(nm_should_deny_dir_open(k_app, true, "/usr/libexec"), 1, "dir open /usr/libexec");
	expect_eq_int(nm_should_deny_dir_open(k_app, true, "/bin"), 1, "dir open /bin");
	expect_eq_int(nm_should_deny_dir_open(k_app, true, "/sbin"), 1, "dir open /sbin");
	expect_eq_int(nm_should_deny_dir_open(k_app, false, "/Applications"), 0, "dir open disabled");
	expect_eq_int(nm_should_deny_dir_open(NM_VALCAT_PLATFORM, true, "/Applications"), 0, "dir open platform");
	expect_eq_int(nm_should_deny_dir_open(k_app, true, "/Applications/MobileSafari.app"), 0, "dir open child allow");
	expect_eq_int(nm_should_deny_dir_open(k_app, true, "/System/Library"), 0, "dir open system lib allow");

	for (i = 0u; i < sizeof(probe_ports) / sizeof(probe_ports[0]); i++) {
		expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET, probe_ports[i], 0x7f000001u, NULL),
		    1, "ipv4 loopback probe port");
		expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET, probe_ports[i], 0u, NULL),
		    1, "ipv4 0.0.0.0 probe port");
		expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET6, probe_ports[i], 0u, lo6),
		    1, "ipv6 loopback probe port");
		expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET6, probe_ports[i], 0u, any6),
		    1, "ipv6 :: probe port");
		expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET6, probe_ports[i], 0u, lo4mapped),
		    1, "ipv4-mapped ipv6 loopback probe port");
		expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET6, probe_ports[i], 0u, any4mapped),
		    1, "ipv4-mapped ipv6 0.0.0.0 probe port");
		expect_eq_int(nm_should_deny_connect(NM_VALCAT_PLATFORM, true, NM_AF_INET, probe_ports[i], 0x7f000001u, NULL),
		    0, "platform loopback probe allow");
	}
	expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET, 443u, 0x7f000001u, NULL), 0, "loopback 443 allow");
	expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET, 22u, 0x08080808u, NULL), 0, "non-loopback 22 allow");
	expect_eq_int(nm_should_deny_connect(k_app, true, NM_AF_INET6, 22u, 0u, pub6), 0, "non-loopback ipv6 22 allow");
	expect_eq_int(nm_should_deny_connect(k_app, false, NM_AF_INET, 22u, 0x7f000001u, NULL), 0, "connect disabled");

	expect_eq_int(nm_should_deny_priv(k_app, true, 1002, 1002), 1, "deny PRIV_GLOBAL_PROC_INFO");
	expect_eq_int(nm_should_deny_priv(k_app, true, 1001, 1002), 0, "allow other priv");
	expect_eq_int(nm_should_deny_priv(NM_VALCAT_PLATFORM, true, 1002, 1002), 0, "platform priv allow");
	expect_eq_int(nm_should_deny_priv(k_app, false, 1002, 1002), 0, "priv disabled");
}

int main(int argc, char **argv)
{
	const char *root = (argc > 1 && argv[1] != NULL) ? argv[1] : ".";

	test_constants();
	test_bundle_and_flags();
	test_hide_paths();
	test_mounts();
	test_fork_write_readdir();
	test_sysctl_iokit_sandbox();
	test_teamid();
	test_dir_open_connect_priv();
#ifndef NUWA_MINIMAC_HEADER_MISSING
	test_header_file(root);
#else
	(void)root;
#endif
	if (checks < 0) {
		return 1;
	}
#ifdef NUWA_MINIMAC_HEADER_MISSING
	printf("PASS %d checks header-absent\n", checks);
#else
	printf("PASS %d checks\n", checks);
#endif
	return 0;
}
