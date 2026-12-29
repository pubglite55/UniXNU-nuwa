/*
 * Additive nuwa MiniMAC policy for iOS 18.6.2 / 22G100.
 * SPDX-License-Identifier: APSL-2.0
 */
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/kernel.h>
#include <sys/proc_internal.h>
#include <sys/sysctl.h>
#include <sys/vnode_internal.h>
#include <sys/namei.h>
#include <sys/codesign.h>
#include <sys/vnode.h>
#include <sys/priv.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <security/mac_framework.h>
#include <security/mac_policy.h>
#include <pexpert/pexpert.h>
#include <kern/cs_blobs.h>

#include "MiniSandboxPolicyCore.h"

static uint32_t nuwa_minimac_enabled = 1u;
static uint32_t nuwa_hide_jb_apps = 1u;
static uint32_t nuwa_app_no_platform = 1u;
static uint32_t nuwa_minimac_path_denied;
static uint32_t nuwa_minimac_fork_denied;
static uint32_t nuwa_minimac_write_denied;
static uint32_t nuwa_minimac_readdir_denied;
static uint32_t nuwa_minimac_sysctl_denied;
static uint32_t nuwa_minimac_iokit_denied;
static uint32_t nuwa_minimac_connect_denied;
static uint32_t nuwa_minimac_priv_denied;
static char nuwa_jb_diag_comm[32];
static mac_policy_handle_t nuwa_minimac_handle;

extern int csproc_get_validation_category(struct proc *, unsigned int *);

bool
nuwa_minimac_proc_is_app_store(proc_t p)
{
	unsigned int category = 0u;
	return nuwa_minimac_enabled != 0u && nuwa_hide_jb_apps != 0u &&
	    p != PROC_NULL && p != kernproc &&
	    csproc_get_validation_category(p, &category) == 0 &&
	    category == NM_VALCAT_APP_STORE;
}

static bool
nuwa_minimac_category_is_app_store(proc_t p)
{
	return nuwa_hide_jb_apps != 0u && nuwa_minimac_proc_is_app_store(p);
}

static bool
nuwa_minimac_vnode_path(vnode_t vp, char path[MAXPATHLEN])
{
	int length = MAXPATHLEN;
	if (vp == NULLVP || vn_getpath(vp, path, &length) != 0) {
		return false;
	}
	path[MAXPATHLEN - 1] = '\0';
	return true;
}

static bool
nuwa_minimac_component_path(vnode_t dvp, struct componentname *cnp,
    char path[MAXPATHLEN])
{
	int length = MAXPATHLEN;
	size_t base_length;
	size_t name_length;
	if (dvp == NULLVP || cnp == NULL || cnp->cn_nameptr == NULL ||
	    vn_getpath(dvp, path, &length) != 0) {
		return false;
	}
	path[MAXPATHLEN - 1] = '\0';
	base_length = strlen(path);
	name_length = (size_t)cnp->cn_namelen;
	if (name_length == 0u || base_length + name_length + 2u > MAXPATHLEN) {
		return false;
	}
	if (base_length == 0u || path[base_length - 1u] != '/') {
		path[base_length++] = '/';
	}
	memcpy(path + base_length, cnp->cn_nameptr, name_length);
	path[base_length + name_length] = '\0';
	return true;
}

bool
nuwa_minimac_should_strip_platform(const char *path)
{
	return nuwa_minimac_enabled != 0u && nuwa_app_no_platform != 0u &&
	    nm_is_app_bundle_path(path);
}

unsigned int
nuwa_minimac_category_for_csflags(unsigned int csflags, const char *path)
{
	if (nuwa_minimac_enabled == 0u) {
		return 0u;
	}
	return nm_choose_validation_category((uint32_t)csflags, path);
}

uint32_t
nuwa_minimac_csops_status(proc_t queried, uint32_t flags)
{
	if (queried != current_proc() || !nuwa_minimac_proc_is_app_store(queried)) {
		return flags;
	}
	flags |= CS_HARD | CS_KILL | CS_RESTRICT | CS_ENFORCEMENT |
	    CS_REQUIRE_LV | CS_ENTITLEMENTS_VALIDATED;
	if (nuwa_app_no_platform != 0u) {
		flags &= ~(CS_PLATFORM_BINARY | CS_PLATFORM_PATH);
	}
	return flags;
}

bool
nuwa_minimac_should_hide_mount(proc_t p, const char *mnton, const char *mntfrom,
    const char *fstype)
{
	return nuwa_minimac_category_is_app_store(p) &&
	    nm_should_hide_mount(NM_VALCAT_APP_STORE, true, mnton, mntfrom, fstype);
}

bool
nuwa_minimac_should_hide_component(proc_t p, vnode_t dvp, struct componentname *cnp)
{
	char path[MAXPATHLEN];
	if (!nuwa_minimac_category_is_app_store(p) ||
	    !nuwa_minimac_component_path(dvp, cnp, path)) {
		return false;
	}
	return nm_should_hide_path(NM_VALCAT_APP_STORE, true, path);
}

static int
nuwa_minimac_vnode_check_lookup_preflight(kauth_cred_t cred, struct vnode *dvp,
    struct label *dlabel, const char *path, size_t pathlen)
{
	#pragma unused(cred, dvp, dlabel, pathlen)
	if (!nuwa_minimac_category_is_app_store(current_proc()) || path == NULL ||
	    !nm_should_hide_path(NM_VALCAT_APP_STORE, true, path)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_path_denied, 1u, __ATOMIC_RELAXED);
	return ENOENT;
}

static int
nuwa_minimac_vnode_check_open(kauth_cred_t cred, struct vnode *vp,
    struct label *label, int acc_mode)
{
	char path[MAXPATHLEN];
	#pragma unused(cred, label)
	if (!nuwa_minimac_category_is_app_store(current_proc()) ||
	    !nuwa_minimac_vnode_path(vp, path)) {
		return 0;
	}
	if ((acc_mode & FWRITE) != 0) {
		if (nm_should_deny_write(NM_VALCAT_APP_STORE, true, path, false)) {
			(void)__atomic_add_fetch(&nuwa_minimac_write_denied, 1u, __ATOMIC_RELAXED);
			return EPERM;
		}
		return 0;
	}
	if (vp != NULLVP && vp->v_type == VDIR &&
	    nm_should_deny_dir_open(NM_VALCAT_APP_STORE, true, path)) {
		(void)__atomic_add_fetch(&nuwa_minimac_readdir_denied, 1u, __ATOMIC_RELAXED);
		return EPERM;
	}
	return 0;
}

static int
nuwa_minimac_vnode_check_create(kauth_cred_t cred, struct vnode *dvp,
    struct label *dlabel, struct componentname *cnp, struct vnode_attr *vap)
{
	char path[MAXPATHLEN];
	#pragma unused(cred, dlabel, cnp, vap)
	if (!nuwa_minimac_category_is_app_store(current_proc()) ||
	    !nuwa_minimac_vnode_path(dvp, path) ||
	    !nm_should_deny_write(NM_VALCAT_APP_STORE, true, path, true)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_write_denied, 1u, __ATOMIC_RELAXED);
	return EPERM;
}

static int
nuwa_minimac_vnode_check_access(kauth_cred_t cred, struct vnode *vp,
    struct label *label, int acc_mode)
{
	char path[MAXPATHLEN];
	#pragma unused(cred, label)
	if ((acc_mode & VWRITE) == 0 || !nuwa_minimac_category_is_app_store(current_proc()) ||
	    !nuwa_minimac_vnode_path(vp, path) ||
	    !nm_should_deny_write(NM_VALCAT_APP_STORE, true, path, false)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_write_denied, 1u, __ATOMIC_RELAXED);
	return EACCES;
}

static int
nuwa_minimac_vnode_check_write(kauth_cred_t active_cred, kauth_cred_t file_cred,
    struct vnode *vp, struct label *label)
{
	char path[MAXPATHLEN];
	#pragma unused(active_cred, file_cred, label)
	if (!nuwa_minimac_category_is_app_store(current_proc()) ||
	    !nuwa_minimac_vnode_path(vp, path) ||
	    !nm_should_deny_write(NM_VALCAT_APP_STORE, true, path, false)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_write_denied, 1u, __ATOMIC_RELAXED);
	return EPERM;
}

static int
nuwa_minimac_vnode_check_readdir(kauth_cred_t cred, struct vnode *dvp,
    struct label *dlabel)
{
	char path[MAXPATHLEN];
	#pragma unused(cred, dlabel)
	if (!nuwa_minimac_category_is_app_store(current_proc()) ||
	    !nuwa_minimac_vnode_path(dvp, path) ||
	    !nm_should_deny_readdir(NM_VALCAT_APP_STORE, true, path)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_readdir_denied, 1u, __ATOMIC_RELAXED);
	return EPERM;
}

static int
nuwa_minimac_proc_check_fork(kauth_cred_t cred, struct proc *p)
{
	#pragma unused(cred)
	if (!nuwa_minimac_category_is_app_store(p) ||
	    !nm_should_deny_fork(NM_VALCAT_APP_STORE, true)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_fork_denied, 1u, __ATOMIC_RELAXED);
	return EPERM;
}

static int
nuwa_minimac_system_check_sysctlbyname(kauth_cred_t cred, const char *namestring,
    int *name, size_t namelen, user_addr_t old, size_t oldlen,
    user_addr_t newvalue, size_t newlen)
{
	#pragma unused(cred, name, namelen, old, oldlen)
	if (newvalue != USER_ADDR_NULL || newlen != 0u ||
	    !nuwa_minimac_category_is_app_store(current_proc()) ||
	    !nm_should_deny_sysctl(NM_VALCAT_APP_STORE, true, namestring)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_sysctl_denied, 1u, __ATOMIC_RELAXED);
	return EPERM;
}

static int
nuwa_minimac_iokit_check_filter_properties(kauth_cred_t cred, io_object_t entry)
{
	#pragma unused(cred, entry)
	return nuwa_minimac_category_is_app_store(current_proc()) ? 1 : 0;
}

static int
nuwa_minimac_iokit_check_get_property(kauth_cred_t cred, io_object_t entry,
    const char *name)
{
	#pragma unused(cred, entry)
	if (!nuwa_minimac_category_is_app_store(current_proc()) ||
	    !nm_should_deny_iokit(NM_VALCAT_APP_STORE, true, name)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_iokit_denied, 1u, __ATOMIC_RELAXED);
	return EPERM;
}

static int
nuwa_minimac_socket_check_connect(kauth_cred_t cred, socket_t so,
    struct label *socklabel, struct sockaddr *addr)
{
	uint32_t family = 0u;
	uint16_t port = 0u;
	uint32_t ipv4_host = 0u;
	struct sockaddr_in6 sin6_copy;
	const uint8_t *ipv6_bytes = NULL;
	#pragma unused(cred, so, socklabel)
	if (addr == NULL || !nuwa_minimac_category_is_app_store(current_proc())) {
		return 0;
	}
	if (addr->sa_family == AF_INET) {
		struct sockaddr_in sin_copy;
		if (addr->sa_len < sizeof(sin_copy)) {
			return 0;
		}
		memcpy(&sin_copy, addr, sizeof(sin_copy));
		family = NM_AF_INET;
		port = ntohs(sin_copy.sin_port);
		ipv4_host = ntohl(sin_copy.sin_addr.s_addr);
	} else if (addr->sa_family == AF_INET6) {
		if (addr->sa_len < sizeof(sin6_copy)) {
			return 0;
		}
		memcpy(&sin6_copy, addr, sizeof(sin6_copy));
		family = NM_AF_INET6;
		port = ntohs(sin6_copy.sin6_port);
		ipv6_bytes = (const uint8_t *)&sin6_copy.sin6_addr;
	} else {
		return 0;
	}
	if (!nm_should_deny_connect(NM_VALCAT_APP_STORE, true, family, port,
	    ipv4_host, ipv6_bytes)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_connect_denied, 1u, __ATOMIC_RELAXED);
	return ECONNREFUSED;
}

static int
nuwa_minimac_priv_check(kauth_cred_t cred, int priv)
{
	#pragma unused(cred)
	if (!nm_should_deny_priv(NM_VALCAT_APP_STORE,
	    nuwa_minimac_category_is_app_store(current_proc()),
	    priv, PRIV_GLOBAL_PROC_INFO)) {
		return 0;
	}
	(void)__atomic_add_fetch(&nuwa_minimac_priv_denied, 1u, __ATOMIC_RELAXED);
	return EPERM;
}

static struct mac_policy_ops nuwa_minimac_ops = {
	.mpo_proc_check_fork = nuwa_minimac_proc_check_fork,
	.mpo_priv_check = nuwa_minimac_priv_check,
	.mpo_socket_check_connect = nuwa_minimac_socket_check_connect,
	.mpo_system_check_sysctlbyname = nuwa_minimac_system_check_sysctlbyname,
	.mpo_iokit_check_filter_properties = nuwa_minimac_iokit_check_filter_properties,
	.mpo_iokit_check_get_property = nuwa_minimac_iokit_check_get_property,
	.mpo_vnode_check_lookup_preflight = nuwa_minimac_vnode_check_lookup_preflight,
	.mpo_vnode_check_open = nuwa_minimac_vnode_check_open,
	.mpo_vnode_check_create = nuwa_minimac_vnode_check_create,
	.mpo_vnode_check_access = nuwa_minimac_vnode_check_access,
	.mpo_vnode_check_readdir = nuwa_minimac_vnode_check_readdir,
	.mpo_vnode_check_write = nuwa_minimac_vnode_check_write
};

static struct mac_policy_conf nuwa_minimac_conf = {
	.mpc_name = "nuwa_minimac",
	.mpc_fullname = "Nuwa additive stock-parity policy",
	.mpc_field_off = NULL,
	.mpc_labelnames = NULL,
	.mpc_labelname_count = 0,
	.mpc_ops = &nuwa_minimac_ops,
	.mpc_loadtime_flags = 0,
	.mpc_runtime_flags = 0
};

void
nuwa_minimac_init(void)
{
	PE_parse_boot_argn("nuwa_minimac", &nuwa_minimac_enabled, sizeof(nuwa_minimac_enabled));
	PE_parse_boot_argn("nuwa_hide_jb_apps", &nuwa_hide_jb_apps, sizeof(nuwa_hide_jb_apps));
	PE_parse_boot_argn("nuwa_app_no_platform", &nuwa_app_no_platform, sizeof(nuwa_app_no_platform));
	if (nuwa_minimac_enabled != 0u) {
		(void)mac_policy_register(&nuwa_minimac_conf, &nuwa_minimac_handle, NULL);
	}
}

SYSCTL_UINT(_hw, OID_AUTO, nuwa_minimac_stats, CTLFLAG_RD | CTLFLAG_LOCKED,
    &nuwa_minimac_path_denied, 0, "APP_STORE path-hide decisions");
SYSCTL_UINT(_hw, OID_AUTO, nuwa_minimac_fork_denied, CTLFLAG_RD | CTLFLAG_LOCKED,
    &nuwa_minimac_fork_denied, 0, "APP_STORE fork denials");
SYSCTL_UINT(_hw, OID_AUTO, nuwa_minimac_write_denied, CTLFLAG_RD | CTLFLAG_LOCKED,
    &nuwa_minimac_write_denied, 0, "APP_STORE write denials");
SYSCTL_UINT(_hw, OID_AUTO, nuwa_minimac_readdir_denied, CTLFLAG_RD | CTLFLAG_LOCKED,
    &nuwa_minimac_readdir_denied, 0, "APP_STORE readdir denials");
SYSCTL_UINT(_hw, OID_AUTO, nuwa_minimac_sysctl_denied, CTLFLAG_RD | CTLFLAG_LOCKED,
    &nuwa_minimac_sysctl_denied, 0, "APP_STORE sysctl denials");
SYSCTL_UINT(_hw, OID_AUTO, nuwa_minimac_iokit_denied, CTLFLAG_RD | CTLFLAG_LOCKED,
    &nuwa_minimac_iokit_denied, 0, "APP_STORE IOKit property denials");
SYSCTL_UINT(_hw, OID_AUTO, nuwa_minimac_connect_denied, CTLFLAG_RD | CTLFLAG_LOCKED,
    &nuwa_minimac_connect_denied, 0, "APP_STORE loopback probe connect denials");
SYSCTL_UINT(_hw, OID_AUTO, nuwa_minimac_priv_denied, CTLFLAG_RD | CTLFLAG_LOCKED,
    &nuwa_minimac_priv_denied, 0, "APP_STORE global proc info priv denials");
SYSCTL_STRING(_hw, OID_AUTO, nuwa_jb_diag_comm, CTLFLAG_RW | CTLFLAG_LOCKED,
    nuwa_jb_diag_comm, sizeof(nuwa_jb_diag_comm), "process name selected for MiniMAC diagnostics");
