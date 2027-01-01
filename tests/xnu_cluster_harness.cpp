// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Compiled twice by test_xnu_clusters.py: XNU bodies in C, ArmCpu in C++.
// The generated .inc files are temporary projections of the supplied sources.
// Model storage, DT access, locks and service calls, NOT the cluster algorithm.
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define assert(test) do { if (!(test)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); exit(2); } } while (0)
typedef bool boolean_t;
typedef int32_t SInt32;
typedef int kern_return_t;
typedef uintptr_t vm_offset_t;
typedef void *cpu_id_t, *time_base_enable_t, *cache_dispatch_t, *platform_error_handler_t;
typedef void *processor_idle_t, *idle_tickle_t, *idle_timer_t, *ipi_handler_t, *perfmon_interrupt_handler_func;
typedef struct processor *processor_t;
enum { KERN_SUCCESS = 0, KERN_FAILURE = 1 };
#include "shared.inc"

struct item { uint32_t reg, kind; char state[8], device[4]; };
static const struct item cpus[] = {
#include "adt.inc"
};
static bool PE_parse_boot_argn(const char *name, void *out, size_t n) {
    static const struct { const char *name; unsigned value; } args[] = {
#include "args.inc"
    };
    for (unsigned i = 0; i < sizeof(args) / sizeof(args[0]); i++) {
        if (!strcmp(args[i].name, name)) {
            assert(n == sizeof(unsigned));
            memcpy(out, &args[i].value, n);
            return true;
        }
    }
    return false;
}

#ifdef __cplusplus
extern "C" {
#endif
__attribute__((noreturn)) void panic(const char *, ...);
const ml_topology_info_t *ml_get_topology_info(void);
int ml_get_cpu_number(uint32_t);
int ml_get_cluster_number(uint32_t);
int ml_get_boot_cpu_number(void);
cluster_type_t ml_get_boot_cluster_type(void);
kern_return_t ml_processor_register(ml_processor_info_t *, processor_t *, ipi_handler_t *, perfmon_interrupt_handler_func *);
kern_return_t processor_start(processor_t);
void negative_control(const char *);
void ml_cpu_init_completed(void);
void bootstrap(unsigned first);
void check_result(void);
extern unsigned registered, callbacks;
#ifdef __cplusplus
}

// IOKit property and thread services. Helpers can run immediately on return
// from the driver or be drained in reverse order after all registrations.
#include "slots.inc"
struct OSData {
    const void *bytes;
    unsigned getLength() const { return 4; }
    const void *getBytesNoCopy() const { return bytes; }
};
struct IOService {
    OSData reg, device;
    OSData *getProperty(const char *s) {
        return !strcmp(s, "reg") ? &reg : !strcmp(s, "device_type") ? &device : nullptr;
    }
};
struct OSSymbol {
    static const OSSymbol *withCStringNoCopy(const char *) { static OSSymbol symbol; return &symbol; }
};
struct IOCPU {
    IOService *probe(IOService *provider, SInt32 *) { return provider; }
    bool start(IOService *provider) { return provider != nullptr; }
    void retain() {}
    void registerService() {}
    void setCPUNumber(unsigned) {}
    void setCPUState(int) {}
};
#define OSDynamicCast(type, x) static_cast<type *>(x)
using wait_result_t = int;
class ArmCpu : public IOCPU {
public:
    uint64_t affinity = 0;
    uint32_t logicalId = 0;
    bool secondary = false, bootInitialized = false;
    const OSSymbol *cpuName = nullptr;
    processor_t machProcessor = nullptr;
    ipi_handler_t ipi_handler = nullptr;
    IOService *probe(IOService *, SInt32 *);
    bool start(IOService *);
    bool finishSecondary();
    void initCPU(bool boot) { bootInitialized = boot; }
    void startSecondary();
    static void drainPending();
    static void startThread(void *, wait_result_t);
};
static unsigned armcpu_smp_step[ARMCPU_SMP_SLOTS], armcpu_smp_fail[ARMCPU_SMP_SLOTS];
static uint32_t armcpu_smp_mpidr[ARMCPU_SMP_SLOTS], armcpu_registered, armcpu_cpu_init_completed;
static int armcpu_smp_psci_rc[ARMCPU_SMP_SLOTS], armcpu_psci[4], gPsciIdleReady;
static bool gPsciIdleInstalled;
static const int kIOCPUStateUninitalized = 0;
static void retargetSpisAfterSmp() {}
using thread_t = void *;
using entry_t = void (*)(void *, wait_result_t);
struct Job { entry_t fn; void *arg; };
static Job jobs[7];
static unsigned scheduled, finished;
static thread_t current_thread() { return nullptr; }
static kern_return_t thread_terminate(thread_t) { return KERN_SUCCESS; }
static void thread_deallocate(thread_t) {}
static kern_return_t kernel_thread_start(entry_t fn, void *arg, thread_t *t) {
    assert(scheduled < 7);
    *t = arg;
    jobs[scheduled++] = {fn, arg};
    return KERN_SUCCESS;
}
#include "driver.inc"

static void run(Job job) {
    assert(!callbacks && !armcpu_cpu_init_completed);
    job.fn(job.arg, 0);
    ++finished;
    assert(callbacks == (finished == 7) && armcpu_cpu_init_completed == callbacks);
}
int main(int argc, char **argv) {
    // Include providers discovered before boot registration. The driver's real
    // drainPending() determines registration order, not this discovery list.
    static const unsigned orders[][8] = {
        {0, 1, 2, 3, 4, 5, 6, 7}, {0, 4, 1, 6, 2, 5, 7, 3}, {5, 1, 0, 4, 6, 7, 3, 2},
        {6, 0, 2, 4, 1, 7, 5, 3}, {7, 2, 1, 0, 6, 5, 4, 3}
    };
    assert(argc == 2 || argc == 3);
    unsigned first = unsigned(argv[1][0] - '0');
    assert(first >= 3 && first <= 7);
    bootstrap(first);
    ArmCpu drivers[8];
    unsigned discovered = 0;
    for (unsigned id : orders[first - 3]) {
        IOService provider{{&cpus[id].reg}, {cpus[id].device}};
        auto &cpu = drivers[id];
        assert(cpu.probe(&provider, nullptr) == &provider && cpu.start(&provider));
        assert(cpu.logicalId == id && cpu.secondary == (id != 0));
        discovered |= 1u << id;
        assert(registered == ((discovered & 1) ? discovered : 0));
        if (first % 2) {
            while (finished < scheduled) run(jobs[finished]);
        }
    }
    assert(armcpu_registered && registered == 0xff && scheduled == 7);
    while (finished < scheduled) run(jobs[scheduled - finished - 1]);
    for (unsigned id = 1; id < 8; id++) {
        assert(!gPending[id] && !armcpu_smp_fail[id] && armcpu_smp_step[id] == 3);
    }
    check_result();
    if (argc == 3) negative_control(argv[2]);
    printf("first-P=%u mask=07/f8 callbacks=%u\n", first, callbacks);
}
#else

// Host C interfaces. Keep XNU enums, processor/node/pset objects and the Edge
// union (including the C designator order). Unrelated queue types are opaque.
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define TRUE true
#define FALSE false
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define BITMAP_LEN(bits) (((bits) + 63) / 64)
#define __options_decl(type, base, ...) typedef base type; enum __VA_ARGS__
typedef unsigned int uint, cpu_flags_t;
typedef uint64_t bitmap_t, cpumap_t, pset_map_t;
typedef int spl_t, lck_ticket_t, processor_offline_state_t;
typedef int sfi_class_id_t, perfcontrol_class_t, thread_urgency_t;
typedef struct processor_set *processor_set_t;
typedef struct pset_node *pset_node_t;
struct run_queue { unsigned init; };
struct rt_queue { unsigned init; };
struct sched_clutch_root { unsigned init; };
struct timer_call { int unused; };
struct recount_processor { int unused; };
enum { RUNNING_TIMER_MAX = 1, PROCESSOR_OFFLINE_NOT_BOOTED = 0, PROCESSOR_FIRST_BOOT = 0, InitState = 1 };
#include "storage.inc"
struct sched_dispatch_table {
    void (*init)(void);
    void (*pset_init)(processor_set_t);
    void (*rt_init)(processor_set_t);
    void (*processor_init)(processor_t);
    bool multiple_psets_enabled;
    void (*cpu_init_completed)(void);
};
struct group { uint32_t scbg_preferred_cluster; };
typedef struct group *sched_clutch_bucket_group_t;

static ml_topology_cpu_t cores[8];
static ml_topology_cluster_t clusters[2];
static ml_topology_info_t topology_info = {.cpus = cores, .clusters = clusters};
static int64_t cluster_offsets[2];
static bool cpu_config_correct = true;
static unsigned first_p, starts, allocations, publications, processor_count, real_ncpus = 1;
unsigned registered, callbacks;
void panic(const char *message, ...) {
    va_list args;
    va_start(args, message);
    fprintf(stderr, "registered=0x%02x: ", registered);
    vfprintf(stderr, message, args);
    va_end(args);
    fputc('\n', stderr);
    exit(3);
}
typedef const struct item *DTEntry;
typedef unsigned OpaqueDTEntryIterator;
enum { kSuccess = 0 };
static int SecureDTLookupEntry(const void *parent, const char *name, DTEntry *e) {
    assert(!parent && !strcmp(name, "/cpus")); *e = cpus; return kSuccess;
}
static int SecureDTInitEntryIterator(DTEntry e, unsigned *it) {
    assert(e == cpus); *it = 0; return kSuccess;
}
static int SecureDTIterateEntries(unsigned *it, DTEntry *e) {
    if (*it >= 8) return -1;
    *e = &cpus[(*it)++]; return kSuccess;
}
static int SecureDTGetProperty(DTEntry e, const char *name, const void **p, unsigned *len) {
    if (!strcmp(name, "reg")) { *p = &e->reg; *len = sizeof(e->reg); }
    else if (!strcmp(name, "cluster-type")) { *p = &e->kind; *len = sizeof(e->kind); }
    else if (!strcmp(name, "state")) { *p = e->state; *len = sizeof(e->state); }
    else return -1;
    return kSuccess;
}

// Serial primitives: record lock balance, init and publication order. Master
// queue allocation happens after pset0 publication; for a new pset it precedes it.
static int pset_node_lock, pset_create_lock, sched_available_cores_lock, processor_list_lock;
static int master_cpu;
static struct processor processors[8];
static processor_t processor_array[8], processor_list, processor_list_tail;
static cpu_data_t cpu_data, pool[7], *by_id[8] = {&cpu_data};
static unsigned used;
static struct processor_set extra;
static uint64_t processor_offline_state_map[1];
static int spl;
static int splsched(void) { assert(!spl); return spl++; }
static void splx(int s) { assert(!s && spl == 1); spl = s; }
static void lock(int *value) { assert(*value == 0); *value = 1; }
static void unlock(int *value) { assert(*value == 1); *value = 0; }
#define lck_spin_lock lock
#define lck_spin_unlock unlock
#define lck_mtx_lock lock
#define lck_mtx_unlock unlock
#define lck_ticket_lock(v, group) lock(v)
#define lck_ticket_unlock unlock
#define lck_ticket_init(v, group) (*(v) = 0)
#define simple_lock(v, group) lock(v)
#define simple_unlock unlock
#define simple_lock_init(v, x) ((void)0)
#define bit_set(bits, i) ((bits) |= UINT64_C(1) << (i))
#define atomic_bit_set(p, i, order) bit_set(*(p), i)
#define bitmap_set(bits, i) bit_set((bits)[0], i)
#define bitmap_clear(bits, i) ((bits)[0] &= ~(UINT64_C(1) << (i)))
#define os_atomic_load(p, order) (*(p))
#define os_atomic_or(p, x, order) (*(p) |= (x))
#define OSIncrementAtomic(p) __atomic_fetch_add((p), 1, __ATOMIC_RELAXED)
#define os_atomic_cmpxchg(p, old, next, order) \
    __atomic_compare_exchange_n((p), &(bool){old}, (next), false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)
#define os_atomic_store(p, x, order) store_##order(p, x)
#define store_relaxed(p, x) (*(p) = (x))
static void store_release(processor_set_t *slot, processor_set_t p) {
    assert(p->pset_id == (int)publications && publications < 2);
    assert(slot == &pset_array[publications] && !*slot && !p->node);
    assert(p->rt_runq.init == publications && p->pset_clutch_root.init == publications);
    ++publications;
    __atomic_store_n(slot, p, __ATOMIC_RELEASE);
}
static processor_set_t allocate_pset(void) {
    assert(pset_create_lock && !allocations && publications == 1 && !pset_array[1]);
    ++allocations;
    return &extra;
}
#define zalloc_permanent_type(t) allocate_pset()
static void sched_rtlocal_init(processor_set_t p) {
    assert(!p->rt_runq.init && p->pset_clutch_root.init == (p != &pset0));
    p->rt_runq.init = 1;
}
static void sched_clutch_root_init(struct sched_clutch_root *root, processor_set_t p) {
    assert(root == &p->pset_clutch_root && !root->init && p->rt_runq.init == (p == &pset0));
    root->init = 1;
}
static void run_queue_init(struct run_queue *q) { assert(!q->init); q->init = 1; }
static cpu_data_t *cpu_data_alloc(bool boot) { assert(!boot && used < 7); return &pool[used++]; }
static void cpu_data_register(cpu_data_t *d) {
    assert(d->cpu_number < 8 && !by_id[d->cpu_number]);
    by_id[d->cpu_number] = d;
}
#define PERCPU_GET_MASTER(name) (&processors[0])
#define PERCPU_GET_RELATIVE(name, base, d) (&processors[(d)->cpu_number])
#define __PERCPU_NAME(name) name
#define IP_NULL NULL
#define THREAD_NULL NULL
#define PROCESSOR_SET_NULL NULL
#define cpu_signal_handler NULL
#define cpu_idle_tickle NULL
#define kvtophys(v) (v)
#define nanoseconds_to_absolutetime(n, p) (*(p) = (n))
#define cpu_data_init(d) assert((d) != NULL)
#define bzero(p, n) memset((p), 0, (n))
// Timers, IRQs, accounting and runqueue contents are outside this test.
#define queue_init(q) ((void)0)
#define smr_cpu_init(p) ((void)0)
#define processor_state_update_idle(p) ((void)0)
#define processor_update_offline_state_locked(p, state) ((void)0)
#define sched_processor_change_mode_locked(p, mode, value) ((void)0)
#define timer_call_setup(t, fn, p) ((void)0)
#define running_timer_clear(p, i) ((void)0)
#define recount_processor_init(p) ((void)0)
#define sched_timeshare_init() ((void)0)
#define sched_clutch_tunables_init() ((void)0)
#define sched_timer_deadline_tracking_init() ((void)0)
#define kpc_register_cpu(d) ((void)0)
#define random_cpu_init(n) ((void)0)
#define kprintf(...) ((void)0)
static void processor_boot(processor_t);
static void check_all_cpus_are_done_starting(int);
#include "kernel.inc"

#if HOST_EDGE
static void check_preferences(bool complete) {
    for (sched_bucket_t b = TH_BUCKET_FIXPRI; b < TH_BUCKET_SCHED_MAX; b++) {
        struct group group = {UINT32_MAX};
        preference(&group, b);
        unsigned want = !HOST_D93 && b < TH_BUCKET_SHARE_UT;
        assert(group.scbg_preferred_cluster == want);
        assert(sched_edge_clutch_bucket_group_preferred_cluster(&group) == (complete ? want : 0));
    }
}
static void check_matrix(void) {
    for (unsigned i = 0; i < 2; i++) {
        processor_set_t p = pset_array[i];
        assert(p && p->foreign_psets[0] == (2u >> i) && p->local_psets[0] == (2u >> i));
        assert(!p->native_psets[0] && !p->remote_psets[0] && !p->sched_edges[i].sce_edge_packed);
        sched_clutch_edge e = p->sched_edges[1 - i];
        bool open = HOST_D93 ? i == 1 : i == 0;
        assert(e.sce_migration_weight == (open ? 64u : 0u));
        assert(e.sce_migration_allowed == (HOST_D93 && open) && e.sce_steal_allowed == open);
    }
}
#endif

void bootstrap(unsigned first) {
    first_p = first;
    ml_parse_cpu_topology();
    assert(cpu_config_correct && topology_info.num_cpus == 8 && topology_info.num_clusters == 2);
    assert(topology_info.boot_cpu == cores && topology_info.boot_cluster == clusters && !ml_get_boot_cpu_number());
    assert(cluster_offsets[0] == 0 && cluster_offsets[1] == -1);
    assert(clusters[0].cpu_mask == 7 && clusters[1].cpu_mask == 248);
    for (unsigned i = 0; i < 8; i++) {
        cluster_type_t type = i < 3 ? CLUSTER_TYPE_E : CLUSTER_TYPE_P;
        assert(cores[i].cpu_id == i && cores[i].phys_id == cpus[i].reg);
        assert(cores[i].cluster_id == (i >= 3) && cores[i].cluster_type == type);
        assert(topology_info.cluster_type_num_cpus[type] == (i < 3 ? 3u : 5u));
        assert(topology_info.cluster_type_num_clusters[type] == 1);
    }
    processor_bootstrap();
    assert(publications == 1 && pset_array[0] == &pset0 && !pset_array[1]);
    assert(pset_find(0, NULL) == &pset0 && !pset_find(1, NULL));
    assert(pset0.node == &pset_node0 && !pset0.pset_list && pset0.cpu_bitmask == 1);
    root_scheduler();
#if HOST_EDGE
    assert(ecore_node == &pset_node0 && pcore_node == &pset_node1 && ecore_node->node_list == pcore_node);
    assert(!pcore_node->psets && !pcore_node->pset_map && !pcore_node->node_list);
    assert(pset0.pset_cluster_type == PSET_AMP_E && ecore_node->pset_cluster_type == PSET_AMP_E);
    assert(pcore_node->pset_cluster_type == PSET_AMP_P && pset0.pset_type == CLUSTER_TYPE_E);
    assert(cluster_type_to_pset_node(CLUSTER_TYPE_E) == ecore_node);
    assert(sched_edge_max_clusters == 2 && sched_edge_available_pset_bitmask[0] == 1);
    assert(sched_amp_spill_deferred_ipi == 1 && sched_amp_pcores_preempt_immediate_ipi == 1);
    check_preferences(false);
#endif
}
static void processor_boot(processor_t p) {
    unsigned i = (unsigned)p->cpu_id;
    assert(i < 8 && !pset_create_lock && !pset_node_lock && processor_array[i] == p);
    assert(!(registered & (1u << i)) && p->runq.init == 1 && by_id[i]);
    if (i >= 3 && !(registered & 248)) assert(i == first_p);
    registered |= 1u << i;
    unsigned k = i >= 3;
    cpu_data_t *d = by_id[i];
    assert(d->cpu_phys_id == cpus[i].reg && d->cpu_cluster_type == cores[i].cluster_type);
    assert(d->cpu_cluster_id == k && d->cpu_tpidr_el0 == ((k << 12) | i));
    processor_set_t ps = pset_find(k, NULL);
    assert(ps && ps == pset_array[k] && ps == p->processor_set && !ps->pset_list);
    assert(ps->pset_id == (int)k && ps->pset_cluster_id == k && ps->node && ps->node->psets == ps);
    assert(ps->node->pset_map == (1u << k) && ps->node->pset_recommended_map == (1u << k));
    assert(ps->cpu_bitmask == (registered & clusters[k].cpu_mask));
    assert(allocations == !!(registered & 248) && publications == 1 + allocations);
#if HOST_EDGE
    assert(ps->pset_type == cores[i].cluster_type && ps->node == (k ? pcore_node : ecore_node));
    assert(ps->pset_cluster_type == (k ? PSET_AMP_P : PSET_AMP_E));
    assert(!ps->foreign_psets[0] && !ps->sched_edges[k].sce_edge_packed);
#endif
}
// ArmCpu counts calls that return, not the hardware's online state.
kern_return_t processor_start(processor_t p) {
    assert(p && p->cpu_id > 0 && p->cpu_id < 8 && !callbacks);
    unsigned bit = 1u << p->cpu_id;
    assert((registered & bit) && !(starts & bit));
    starts |= bit;
    return KERN_SUCCESS;
}
static void check_all_cpus_are_done_starting(int kind) {
    // Boundary only, not an online-CPU simulation: the callback precedes this wait.
    assert(kind == PROCESSOR_FIRST_BOOT && registered == 255 && starts == 254 && !callbacks);
#if HOST_EDGE
    check_matrix();
#endif
    ++callbacks;
}
void negative_control(const char *name) {
    if (!strcmp(name, "duplicate")) ml_cpu_init_completed();
    else if (!strcmp(name, "bad-type")) (void)cluster_type_to_pset_cluster_type(MAX_CPU_TYPES);
    else if (!strcmp(name, "bad-node")) (void)cluster_type_to_pset_node(MAX_CPU_TYPES);
    assert(false); // none of these XNU paths should return
}
void check_result(void) {
    assert(HOST_EDGE && callbacks == 1 && real_ncpus == 8 && processor_count == 8 && !spl);
    assert(pset_array[1] == &extra && pset0.cpu_set_count == 3 && extra.cpu_set_count == 5);
    assert(!pset0.cpu_set_low && pset0.cpu_set_hi == 2 && extra.cpu_set_low == 3 && extra.cpu_set_hi == 7);
    assert(pset0.cpu_bitmask == 7 && extra.cpu_bitmask == 248);
#if HOST_EDGE
    assert(sched_edge_available_pset_bitmask[0] == 3 && !pset0.sched_lock && !extra.sched_lock);
    check_preferences(true);
    check_matrix();
#endif
}
#endif
