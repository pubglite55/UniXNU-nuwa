#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Verify patches/xnu-11417/native-union-root-checkdirs.patch and exercise checkdirs() refcounts."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PATCH = ROOT / 'patches/xnu-11417/native-union-root-checkdirs.patch'
SERIES = ROOT / 'patches/xnu-11417/series'


def extract_function(source: str, name: str) -> str:
    match = re.search(r'\nstatic int\n' + name + r'\(', source)
    if match is None:
        raise ValueError(f'Missing XNU function: {name}')
    start = source.index('{', match.end())
    level = 1
    end = start + 1
    while level:
        level += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[match.start():end]


def find_xnu_vfs_syscalls() -> Path | None:
    env = os.environ.get('XNU_SOURCE')
    if env:
        candidate = Path(env) / 'bsd/vfs/vfs_syscalls.c'
        if candidate.is_file():
            return candidate
    for base in (ROOT.parent.parent / '.tmp/xnu-11417-src', ROOT / 'out/feeds/xnu-11417.140.69'):
        candidate = base / 'bsd/vfs/vfs_syscalls.c'
        if candidate.is_file():
            return candidate
    return None


HOST_HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef int lck_rw_t;
typedef void *vfs_context_t;
struct mount;
typedef struct mount *mount_t;

struct vnode {
    int32_t v_usecount;
    int32_t v_iocount;
    mount_t v_mountedhere;
    const char *name;
};
typedef struct vnode *vnode_t;

struct mount {
    vnode_t rootvp;
    vnode_t mnt_vnodecovered;
};

struct filedesc {
    vnode_t fd_cdir;
    vnode_t fd_rdir;
};

struct proc {
    int pid;
    struct filedesc p_fd;
};
typedef struct proc *proc_t;

struct cdirargs {
    vnode_t olddp;
    vnode_t newdp;
};

#define PROC_ALLPROCLIST 1
#define PROC_NOWAITTRANS 2
#define PROC_RETURNED 0

static lck_rw_t rootvnode_rw_lock;
static vnode_t rootvnode = NULL;
static int g_panic_count = 0;

static struct proc g_kernproc = { .pid = 0 };
static struct proc g_initproc = { .pid = 1 };
static struct proc g_worker   = { .pid = 42 };
static proc_t kernproc = &g_kernproc;
static proc_t g_procs[4];
static int g_num_procs = 0;

static inline void lck_rw_lock_shared(lck_rw_t *l) { (void)l; }
static inline void lck_rw_unlock_shared(lck_rw_t *l) { (void)l; }
static inline void lck_rw_lock_exclusive(lck_rw_t *l) { (void)l; }
static inline void lck_rw_unlock_exclusive(lck_rw_t *l) { (void)l; }
static inline void proc_dirs_lock_exclusive(proc_t p) { (void)p; }
static inline void proc_dirs_unlock_exclusive(proc_t p) { (void)p; }
static inline void proc_fdlock(proc_t p) { (void)p; }
static inline void proc_fdunlock(proc_t p) { (void)p; }

static int vnode_ref(vnode_t vp) {
    assert(vp != NULL);
    vp->v_usecount++;
    return 0;
}

static void vnode_rele(vnode_t vp) {
    assert(vp != NULL);
    if (vp->v_usecount < 1) {
        g_panic_count++;
        return;
    }
    vp->v_usecount--;
}

static void vnode_put(vnode_t vp) {
    assert(vp != NULL && vp->v_iocount > 0);
    vp->v_iocount--;
}

static int VFS_ROOT(mount_t mp, vnode_t *vpp, vfs_context_t ctx) {
    (void)ctx;
    assert(mp != NULL && mp->rootvp != NULL);
    mp->rootvp->v_iocount++;
    *vpp = mp->rootvp;
    return 0;
}

static void proc_iterate(int flags, int (*cb)(proc_t, void *), void *arg,
                         int (*filter)(proc_t, void *), void *farg) {
    (void)flags; (void)filter; (void)farg;
    for (int i = 0; i < g_num_procs; ++i) {
        cb(g_procs[i], arg);
    }
}

__XNU_FUNCTIONS__

static int simulate_place_mount_and_checkdirs(mount_t mp, vnode_t vp) {
    mp->mnt_vnodecovered = vp;
    vp->v_mountedhere = mp;
    assert(vnode_ref(vp) == 0);
    return checkdirs(vp, NULL);
}

static void simulate_dounmount(mount_t mp) {
    vnode_t covered = mp->mnt_vnodecovered;
    if (covered != NULL) {
        mp->mnt_vnodecovered = NULL;
        covered->v_mountedhere = NULL;
        vnode_rele(covered);
    }
}

static void reset_world(vnode_t base_root) {
    g_panic_count = 0;
    base_root->v_usecount = 1; /* bsd_init single ref shared by rootvnode and kernproc->p_fd.fd_cdir */
    base_root->v_iocount = 0;
    base_root->v_mountedhere = NULL;
    rootvnode = base_root;
    g_kernproc.p_fd.fd_cdir = base_root;
    g_kernproc.p_fd.fd_rdir = NULL;
    assert(vnode_ref(base_root) == 0);
    g_initproc.p_fd.fd_cdir = base_root;
    g_initproc.p_fd.fd_rdir = NULL;
    g_procs[0] = &g_kernproc;
    g_procs[1] = &g_initproc;
    g_num_procs = 2;
}

int main(void) {
    (void)kernproc;
    (void)g_worker;
    struct vnode orig_root = { .name = "orig_root" };
    struct vnode sysos_root = { .name = "sysos_root" };
    struct mount sysos_mp = { .rootvp = &sysos_root };

    /* 1. SystemOS union mount over "/": olddp must retain usecount=1 for mnt_vnodecovered. */
    reset_world(&orig_root);
    assert(orig_root.v_usecount == 2);
    assert(simulate_place_mount_and_checkdirs(&sysos_mp, &orig_root) == 0);
#ifdef EXPECT_UNPATCHED_BUG
    assert(orig_root.v_usecount == 0);
    simulate_dounmount(&sysos_mp);
    assert(g_panic_count == 1);
    printf("PASS unpatched-repro\n");
    return 0;
#else
    struct vnode layer2_root = { .name = "layer2_root" };
    struct vnode sub_dir = { .name = "sub_dir" };
    struct vnode sub_mount_root = { .name = "sub_mount_root" };
    struct mount layer2_mp = { .rootvp = &layer2_root };
    struct mount sub_mp = { .rootvp = &sub_mount_root };
    assert(g_panic_count == 0);
    assert(orig_root.v_usecount == 1);
    assert(orig_root.v_iocount == 0);
    assert(rootvnode == &sysos_root);
    assert(g_kernproc.p_fd.fd_cdir == &sysos_root);
    assert(g_initproc.p_fd.fd_cdir == &sysos_root);
    assert(sysos_root.v_usecount == 2);
    assert(sysos_root.v_iocount == 0);

    /* 2. Nested union mount over "/" then unmount layer2 and sysos cleanly. */
    assert(simulate_place_mount_and_checkdirs(&layer2_mp, &sysos_root) == 0);
    assert(sysos_root.v_usecount == 1);
    assert(rootvnode == &layer2_root);
    assert(g_kernproc.p_fd.fd_cdir == &layer2_root);
    assert(g_initproc.p_fd.fd_cdir == &layer2_root);
    assert(layer2_root.v_usecount == 2);

    vnode_rele(g_initproc.p_fd.fd_cdir);
    g_initproc.p_fd.fd_cdir = NULL;
    assert(layer2_root.v_usecount == 1);

    simulate_dounmount(&layer2_mp);
    assert(sysos_root.v_usecount == 0);
    simulate_dounmount(&sysos_mp);
    assert(orig_root.v_usecount == 0);
    assert(g_panic_count == 0);

    /* 3. Non-root mount: kernproc and rootvnode untouched, user proc cdir/rdir updated. */
    reset_world(&orig_root);
    sub_dir.v_usecount = 2;
    assert(vnode_ref(&sub_dir) == 0);
    g_worker.p_fd.fd_cdir = &sub_dir;
    g_worker.p_fd.fd_rdir = &sub_dir;
    g_procs[2] = &g_worker;
    g_num_procs = 3;
    assert(simulate_place_mount_and_checkdirs(&sub_mp, &sub_dir) == 0);
    assert(rootvnode == &orig_root);
    assert(g_kernproc.p_fd.fd_cdir == &orig_root);
    assert(g_worker.p_fd.fd_cdir == &sub_mount_root);
    assert(g_worker.p_fd.fd_rdir == &sub_mount_root);
    assert(sub_mount_root.v_usecount == 2);
    assert(sub_dir.v_usecount == 2);
    simulate_dounmount(&sub_mp);
    assert(sub_dir.v_usecount == 1);
    assert(g_panic_count == 0);

    printf("PASS patched-checkdirs\n");
    return 0;
#endif
}
'''


def main() -> int:
    if not PATCH.is_file():
        raise SystemExit(f'Missing patch: {PATCH}')
    series_lines = [line.split('#', 1)[0].strip() for line in SERIES.read_text(encoding='utf-8').splitlines()]
    if PATCH.name not in series_lines:
        raise SystemExit(f'{PATCH.name} not listed in {SERIES}')
    patch_text = PATCH.read_text(encoding='utf-8')
    if '#if DEVELOPMENT || DEBUG' not in patch_text:
        raise SystemExit(f'{PATCH.name} must guard behavior with #if DEVELOPMENT || DEBUG for RELEASE parity')

    vfs_syscalls = find_xnu_vfs_syscalls()
    if vfs_syscalls is None:
        print('PASS: patch metadata & series verified (xnu-11417 source absent; skipped host C harness)')
        return 0

    compiler = shutil.which(os.environ.get('CC', '')) or shutil.which('clang') or shutil.which('gcc') or shutil.which('cc')
    if compiler is None:
        raise SystemExit('No C compiler available on host')

    orig_text = vfs_syscalls.read_text(encoding='utf-8')
    # Normalize CRLF to LF for git apply on Windows checkouts.
    lf_orig = orig_text.replace('\r\n', '\n')
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        vfs_dir = work / 'bsd/vfs'
        vfs_dir.mkdir(parents=True)
        target = vfs_dir / 'vfs_syscalls.c'
        target.write_bytes(lf_orig.encode('utf-8'))
        # Apply all series patches touching vfs_syscalls.c in exact order.
        for name in series_lines:
            if not name:
                continue
            p = ROOT / 'patches/xnu-11417' / name
            if 'bsd/vfs/vfs_syscalls.c' in p.read_text(encoding='utf-8', errors='replace'):
                subprocess.run(['git', 'apply', '--include=bsd/vfs/vfs_syscalls.c', str(p)], cwd=work, check=True)
        patched_text = target.read_text(encoding='utf-8')

        suffix = '.exe' if os.name == 'nt' else ''
        for label, src, extra in (
            ('unpatched', lf_orig, ['-DEXPECT_UNPATCHED_BUG']),
            ('release-parity', patched_text, ['-DEXPECT_UNPATCHED_BUG']),
            ('patched-dev', patched_text, ['-DDEVELOPMENT=1']),
        ):
            funcs = extract_function(src, 'checkdirs_callback') + '\n' + extract_function(src, 'checkdirs')
            c_file = work / f'host_{label}.c'
            exe = work / f'host_{label}{suffix}'
            c_file.write_text(HOST_HARNESS.replace('__XNU_FUNCTIONS__', funcs), encoding='utf-8')
            cmd = [compiler, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                   '-Wno-unused-parameter', *extra, str(c_file), '-o', str(exe)]
            subprocess.run(cmd, check=True)
            res = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
            if 'PASS' not in res.stdout:
                raise SystemExit(f'{label} did not print PASS: {res.stdout!r}')
    print('PASS: native-union-root-checkdirs (series apply + unpatched repro + RELEASE parity + DEVELOPMENT refcount fix)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
