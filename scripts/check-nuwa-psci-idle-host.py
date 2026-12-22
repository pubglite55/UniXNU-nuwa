#!/usr/bin/env python3
"""Host checks for the nuwa PSCI CPU idle hook XNU patch and its built-in boot args.

The test compiles the patched nuwa_clean_poc/nuwa_idle_migrate_timers/fallback logic on the
host with ARM assembly and kernel types replaced by mocks, and statically checks the patch
header, series placement, and DEVELOPMENT || DEBUG guards.
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

DEVICE = Path(__file__).resolve().parents[1]
PATCH = DEVICE / 'patches/xnu-11417/nuwa-psci-idle.patch'
SERIES = DEVICE / 'patches/xnu-11417/series'
BOOTPOL = DEVICE / 'package/BootWatchdogPolicy.c'


def added_lines(patch_text):
    out = []
    for line in patch_text.splitlines():
        if line.startswith('+++') or line.startswith('---'):
            continue
        if line.startswith('+'):
            out.append(line[1:])
    return '\n'.join(out) + '\n'


def extract_function(code, name):
    pat = re.compile(r'static\s+(?:void|boolean_t)\s+' + re.escape(name) +
                     r'\s*\([^)]*\)\s*\n\{')
    m = pat.search(code)
    if not m:
        raise SystemExit(f'FAIL: could not find {name} in patch')
    start = m.start()
    i = code.index('{', m.end() - 2)
    depth = 0
    while i < len(code):
        if code[i] == '{':
            depth += 1
        elif code[i] == '}':
            depth -= 1
            if depth == 0:
                return code[start:i + 1] + '\n'
        i += 1
    raise SystemExit(f'FAIL: unterminated {name}')


def build_harness(clean_poc, migrate, try_idle):
    return r'''#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#ifndef __ATOMIC_ACQUIRE
#define __ATOMIC_ACQUIRE 2
#endif
#define FALSE 0
#define TRUE 1
#define EndOfAllTime 0xFFFFFFFFFFFFFFFFULL
typedef int boolean_t;
typedef void *cpu_id_t;
typedef struct mpqueue_head { int marker; } mpqueue_head_t;
typedef struct processor_s { int marker; } *processor_t;
struct rtclock_timer_s { mpqueue_head_t queue; uint64_t deadline; };
struct cpu_data_s {
    cpu_id_t cpu_id;
    uint64_t idle_timer_deadline;
    struct rtclock_timer_s rtclock_timer;
};
typedef struct cpu_data_s cpu_data_t;

static cpu_data_t BootCpuData;
static cpu_data_t host_cdp;
static cpu_data_t *host_cdp_ptr = &host_cdp;
static struct processor_s host_proc;
static uint64_t host_ctr;
static uint64_t host_timers_deadline = EndOfAllTime;
static int host_moved;
static int host_dc_count;
static uintptr_t host_dc_addr[64];
static int host_dsb_count;
static uint64_t host_setpop;
static int host_setpop_count;
static volatile uint32_t nuwa_psci_early_gate;
static int host_hook_calls;
static int host_hook_ret = FALSE;
static int host_hook_no_local;
static void *host_hook_cpu;

static boolean_t (*arm64_platform_idle_enter_hook)(cpu_id_t cpu_id, boolean_t no_local_timer,
    boolean_t (*migrate_local_timers)(void)) = NULL;

static cpu_data_t *getCpuDatap(void) { return host_cdp_ptr; }
static processor_t current_processor(void) { return &host_proc; }
static uint64_t running_timers_deadline(processor_t p) { (void)p; return host_timers_deadline; }
static int timer_queue_migrate(mpqueue_head_t *from, mpqueue_head_t *to) {
    if (from != &host_cdp.rtclock_timer.queue || to != &BootCpuData.rtclock_timer.queue) return -1;
    return host_moved;
}
static int setPop(uint64_t time) { host_setpop = time; host_setpop_count++; return 0; }
static void host_dc_cvac(const void *addr) {
    if (host_dc_count < 64) host_dc_addr[host_dc_count] = (uintptr_t)addr;
    host_dc_count++;
}
static void host_dsb(void) { host_dsb_count++; }
static boolean_t host_enter(cpu_id_t cpu_id, boolean_t no_local_timer,
                            boolean_t (*migrate_local_timers)(void)) {
    (void)migrate_local_timers;
    host_hook_calls++;
    host_hook_cpu = cpu_id;
    host_hook_no_local = no_local_timer;
    return host_hook_ret ? TRUE : FALSE;
}
static void reset_counters(void) {
    host_dc_count = 0; host_dsb_count = 0; host_setpop = 0; host_setpop_count = 0;
    host_hook_calls = 0; host_hook_no_local = -1; host_hook_cpu = NULL;
}

/* ---- extracted from patches/xnu-11417/nuwa-psci-idle.patch ---- */
__CLEAN_POC__
__MIGRATE__
__TRY_IDLE__
/* ---- end extracted code ---- */

int main(void) {
    reset_counters();
    host_ctr = 4ULL << 16; /* line = 4 << 4 = 64 */
    nuwa_clean_poc((const void *)(uintptr_t)0x1003u, 130);
    if (host_dsb_count != 1 || host_dc_count != 3) return 1;
    if (host_dc_addr[0] != 0x1000u || host_dc_addr[1] != 0x1040u || host_dc_addr[2] != 0x1080u) return 2;
    reset_counters();
    nuwa_clean_poc((const void *)(uintptr_t)0x2000u, 0);
    if (host_dsb_count != 1 || host_dc_count != 0) return 3;

    host_cdp_ptr = &BootCpuData; host_cdp.idle_timer_deadline = 0; host_cdp.rtclock_timer.deadline = EndOfAllTime;
    host_timers_deadline = EndOfAllTime; host_moved = 0;
    if (nuwa_idle_migrate_timers() != FALSE) return 4; /* boot CPU never migrates */
    host_cdp_ptr = &host_cdp; host_cdp.idle_timer_deadline = 1;
    if (nuwa_idle_migrate_timers() != FALSE) return 5;
    host_cdp.idle_timer_deadline = 0; host_timers_deadline = 123;
    if (nuwa_idle_migrate_timers() != FALSE) return 6;
    host_timers_deadline = EndOfAllTime;
    if (nuwa_idle_migrate_timers() != TRUE) return 7; /* rtclock deadline End -> no migrate */
    host_cdp.rtclock_timer.deadline = 100; host_moved = 0;
    if (nuwa_idle_migrate_timers() != FALSE) return 8;
    host_moved = 2; host_setpop_count = 0;
    if (nuwa_idle_migrate_timers() != TRUE) return 9;
    if (host_cdp.rtclock_timer.deadline != EndOfAllTime || host_setpop_count != 1 || host_setpop != EndOfAllTime) return 10;

    reset_counters();
    host_cdp.cpu_id = (cpu_id_t)(uintptr_t)7;
    arm64_platform_idle_enter_hook = NULL; nuwa_psci_early_gate = 1;
    if (nuwa_try_platform_idle(&host_cdp, &host_proc) != FALSE) return 11; /* no hook -> WFI */
    arm64_platform_idle_enter_hook = host_enter; nuwa_psci_early_gate = 0;
    if (nuwa_try_platform_idle(&host_cdp, &host_proc) != FALSE || host_hook_calls != 0) return 12; /* gate 0 */
    nuwa_psci_early_gate = 1; host_hook_ret = FALSE;
    if (nuwa_try_platform_idle(&host_cdp, &host_proc) != FALSE || host_hook_calls != 1) return 13; /* fallback WFI */
    host_hook_ret = TRUE;
    if (nuwa_try_platform_idle(&host_cdp, &host_proc) != TRUE || host_hook_calls != 2) return 14; /* handled */

    /* no_local_timer flag */
    host_cdp.idle_timer_deadline = 1; host_cdp.rtclock_timer.deadline = EndOfAllTime; host_timers_deadline = EndOfAllTime;
    nuwa_try_platform_idle(&host_cdp, &host_proc);
    if (host_hook_no_local != 0 || host_hook_cpu != host_cdp.cpu_id) return 15;
    host_cdp.idle_timer_deadline = 0; host_cdp.rtclock_timer.deadline = EndOfAllTime;
    nuwa_try_platform_idle(&host_cdp, &host_proc);
    if (host_hook_no_local != 1) return 16;
    host_cdp.rtclock_timer.deadline = 100;
    nuwa_try_platform_idle(&host_cdp, &host_proc);
    if (host_hook_no_local != 0) return 17;
    host_cdp.rtclock_timer.deadline = EndOfAllTime; host_timers_deadline = 99;
    nuwa_try_platform_idle(&host_cdp, &host_proc);
    if (host_hook_no_local != 0) return 18;

    printf("ALL_PSCI_IDLE_HOST_TESTS_OK\n");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default=None, help='C compiler (clang/gcc path)')
    args = parser.parse_args()
    checks = 0
    if not PATCH.is_file():
        raise SystemExit(f'FAIL: missing {PATCH}')
    patch_text = PATCH.read_text(encoding='utf-8')
    added = added_lines(patch_text)

    # Static checks on patch content and series position.
    for needle in (
        'boolean_t (*arm64_platform_idle_enter_hook)',
        'void (*arm64_platform_idle_resume_hook)',
        'volatile uint32_t nuwa_psci_early_gate = 0',
        'nuwa_clean_poc(',
        'nuwa_idle_migrate_timers',
        'nuwa_try_platform_idle',
        'ClearIdlePop(FALSE)',
        'arm64_platform_idle_resume_hook(cpu_data_ptr->cpu_id)',
        'nuwa_clean_poc(&wake_abstime, sizeof(wake_abstime))',
        'nuwa_clean_poc(&cpu_ttep, sizeof(cpu_ttep))',
        '#if DEVELOPMENT || DEBUG',
        'if (!nuwa_try_platform_idle(cpu_data_ptr, processor))',
    ):
        if needle not in added:
            raise SystemExit(f'FAIL: patch missing {needle!r}')
        checks += 1
    if added.count('#if DEVELOPMENT || DEBUG') < 6:
        raise SystemExit('FAIL: expected >=6 DEVELOPMENT || DEBUG guards')
    checks += 1

    series = [ln.split('#', 1)[0].strip() for ln in SERIES.read_text(encoding='utf-8').splitlines()]
    if 'nuwa-psci-idle.patch' not in series:
        raise SystemExit('FAIL: nuwa-psci-idle.patch missing from series')
    if series.index('nuwa-psci-idle.patch') <= series.index('sheng-platform-sleep.patch'):
        raise SystemExit('FAIL: nuwa-psci-idle.patch must come after sheng-platform-sleep.patch')
    checks += 2

    boot = BOOTPOL.read_text(encoding='utf-8')
    if 'armcpu-psci-idle=1' not in boot or 'PE_builtin_boot_args' not in boot:
        raise SystemExit('FAIL: armcpu-psci-idle=1 missing from PE_builtin_boot_args')
    board = tomllib.loads((DEVICE / 'board.toml').read_text(encoding='utf-8'))
    cmdline = ' '.join(board['payload']['kernel_args'])
    if len(cmdline) >= 1000:
        raise SystemExit(f'FAIL: kernel_args too long: {len(cmdline)}')
    checks += 2

    clean = extract_function(added, 'nuwa_clean_poc')
    migrate = extract_function(added, 'nuwa_idle_migrate_timers')
    try_idle = extract_function(added, 'nuwa_try_platform_idle')

    for old, new in (
        ('__asm__ volatile ("mrs %0, ctr_el0" : "=r" (ctr));', 'ctr = host_ctr;'),
        ('__asm__ volatile ("dc cvac, %0" :: "r" (addr) : "memory");', 'host_dc_cvac((const void *)addr);'),
        ('__builtin_arm_dsb(DSB_SY);', 'host_dsb();'),
    ):
        if clean.count(old) != 1:
            raise SystemExit(f'FAIL: clean_poc transform count != 1 for {old!r}')
        clean = clean.replace(old, new)
        checks += 1

    harness = build_harness(clean, migrate, try_idle)
    harness = harness.replace('__CLEAN_POC__', clean).replace('__MIGRATE__', migrate).replace('__TRY_IDLE__', try_idle)
    cc = args.cc or shutil.which('clang') or shutil.which('gcc')
    if not cc:
        raise SystemExit('FAIL: no C compiler found')
    with tempfile.TemporaryDirectory(prefix='nuwa-psci-idle-') as td:
        src = Path(td) / 'harness.c'
        exe = Path(td) / ('harness.exe' if sys.platform == 'win32' else 'harness')
        src.write_text(harness, encoding='utf-8')
        res = subprocess.run([cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', str(src), '-o', str(exe)],
                             text=True, capture_output=True)
        if res.returncode != 0:
            raise SystemExit(f'FAIL: compile failed:\n{res.stdout}{res.stderr}')
        run = subprocess.run([str(exe)], text=True, capture_output=True)
        if run.returncode != 0 or 'ALL_PSCI_IDLE_HOST_TESTS_OK' not in run.stdout:
            raise SystemExit(f'FAIL: host harness rc={run.returncode}\n{run.stdout}{run.stderr}')
    checks += 1
    print(f'PASS: check-nuwa-psci-idle-host ({checks} checks)')


if __name__ == '__main__':
    main()
