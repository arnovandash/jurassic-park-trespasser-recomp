#include "linux_spine.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "guest_memory.h"
#include "guest_ptr.h"
#include "guest_thunks.h"
#include "host_code.h"
#include "host_os.h"
#include "jpt_render_queue.h"
#include "jpt_sync.h"
#include "linux_crash.h"
#include "linux_log.h"
#include "linux_shutdown.h"
#include "recomp_types.h"
#include "span_kernels.h"

#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__x86_64__)
#include <cpuid.h>
#include <x86intrin.h>
#endif

#define GUEST_STACK_GUARD 0x1000u
#define FPU_CONTROL_DEFAULT 0x027F

uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp;
double g_st[8];
int g_fp_top;
double g_stbuf[X87_RING], *g_stp = g_stbuf + X87_RING / 2;
int64_t g_sti64buf[X87_RING], *g_sti64p = g_sti64buf + X87_RING / 2;
uint16_t g_fpu_cw = FPU_CONTROL_DEFAULT;
uint32_t g_fs_base, g_gs_base, g_es_base;
ptrdiff_t g_mem_base;
/* The lifted C declares it const (lifted_mem_base.h): written here once, before any lifted code runs. */
uintptr_t g_recomp_mem_base;
uint32_t g_cur_func;
uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE];
uint32_t g_icall_trace_idx, g_icall_count;
uint32_t g_recomp_site_lo, g_recomp_site_hi, g_recomp_fixed_lo, g_recomp_fixed_span;

typedef struct {
    uint32_t eax, ecx, edx, ebx, esp, esi, edi, ebp;
    uint32_t fs_base, cur_func, flag_k, flag_a, flag_b, flag_cf;
    int fp_top;
    uint16_t fpu_cw;
    double st[8];
    int64_t sti[8];
} regs_t;

typedef struct run_frame {
    jmp_buf jump;
    struct run_frame* prev;
} run_frame_t;

struct lx_thread {
    regs_t regs;
    uint32_t stack_lo, stack_hi, tib;
    run_frame_t* frame;
    lx_diag_t diag;
};

#define MAX_TABLES 8

typedef struct {
    lx_table_t table;
    uint32_t lo, hi;
} range_table_t;

static range_table_t s_tables[MAX_TABLES];
static unsigned s_ntables;
static jpt_cs_t* s_machine;
static HOS_THREAD_LOCAL lx_thread_t* t_current;
static HOS_THREAD_LOCAL uint32_t t_import_va;
static HOS_THREAD_LOCAL lx_selfmod_interceptor_t t_selfmod_interceptor;
static uint32_t s_selfmod_lo, s_selfmod_hi;
static lx_diag_t s_orphan_diag;
/* Read by the sampling profiler on its own thread (linux_guest_profile.c) while the guest runs: plain stores here. */
static const lx_thread_t* volatile s_holder;
static volatile uint32_t s_import_in;

const lx_thread_t* lx_spine_holder(void) { return s_holder; }
uint32_t lx_spine_import_in(void) { return s_import_in; }

unsigned lx_spine_tables(lx_table_t* out, unsigned cap) {
    unsigned n = s_ntables < cap ? s_ntables : cap;
    for (unsigned i = 0; i < n; i++) out[i] = s_tables[i].table;
    return n;
}

void recomp_x87_recentre(void) {
    double v[8];
    int64_t w[8];
    memcpy(v, g_stp, sizeof v);
    memcpy(w, g_sti64p, sizeof w);
    g_stp = g_stbuf + X87_RING / 2;
    g_sti64p = g_sti64buf + X87_RING / 2;
    memcpy(g_stp, v, sizeof v);
    memcpy(g_sti64p, w, sizeof w);
}

static void save_regs(regs_t* r) {
    r->eax = g_eax, r->ecx = g_ecx, r->edx = g_edx, r->ebx = g_ebx, r->esp = g_esp, r->esi = g_esi, r->edi = g_edi,
    r->ebp = g_ebp;
    r->fs_base = g_fs_base, r->cur_func = g_cur_func;
    r->flag_k = g_flag_k, r->flag_a = g_flag_a, r->flag_b = g_flag_b, r->flag_cf = g_flag_cf;
    r->fp_top = g_fp_top, r->fpu_cw = g_fpu_cw;
    memcpy(r->st, g_stp, sizeof r->st);
    memcpy(r->sti, g_sti64p, sizeof r->sti);
}

static void load_regs(const regs_t* r) {
    g_eax = r->eax, g_ecx = r->ecx, g_edx = r->edx, g_ebx = r->ebx, g_esp = r->esp, g_esi = r->esi, g_edi = r->edi,
    g_ebp = r->ebp;
    g_fs_base = r->fs_base, g_cur_func = r->cur_func;
    g_flag_k = r->flag_k, g_flag_a = r->flag_a, g_flag_b = r->flag_b, g_flag_cf = r->flag_cf;
    g_fp_top = r->fp_top, g_fpu_cw = r->fpu_cw;
    g_stp = g_stbuf + X87_RING / 2;
    g_sti64p = g_sti64buf + X87_RING / 2;
    memcpy(g_stp, r->st, sizeof r->st);
    memcpy(g_sti64p, r->sti, sizeof r->sti);
}

static lx_guest_fn search(lx_table_t table, uint32_t va) {
    size_t lo = 0, hi = table.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (table.entries[mid].va == va) return table.entries[mid].fn;
        if (table.entries[mid].va < va) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

lx_guest_fn lx_find_entry(uint32_t va) {
    for (unsigned i = 0; i < s_ntables; i++)
        if (va >= s_tables[i].lo && va <= s_tables[i].hi) {
            lx_guest_fn fn = search(s_tables[i].table, va);
            if (fn) return fn;
        }
    return NULL;
}

void lx_spine_add_table(lx_table_t table) {
    if (!table.count || s_ntables == MAX_TABLES) return;
    s_tables[s_ntables].table = table;
    s_tables[s_ntables].lo = table.entries[0].va;
    s_tables[s_ntables].hi = table.entries[table.count - 1].va;
    s_ntables++;
}

static lx_diag_t* diag_slot(void) { return t_current ? &t_current->diag : &s_orphan_diag; }
const lx_diag_t* lx_diag(void) { return diag_slot(); }
void lx_diag_reset(void) { memset(diag_slot(), 0, sizeof(lx_diag_t)); }
uint32_t lx_current_import_va(void) { return t_import_va; }

void lx_abort(lx_status_t status, uint32_t va, const char* what) {
    lx_diag_t* d = diag_slot();
    d->status = status;
    d->va = va;
    d->caller = g_cur_func;
    snprintf(d->what, sizeof d->what, "%s", what ? what : "");
    if (t_current && t_current->frame) longjmp(t_current->frame->jump, 1);
    lx_log("spine", "fatal outside a run frame: status %d va 0x%08X", (int)status, va);
    abort();
}

void recomp_not_lifted(uint32_t va) { lx_abort(LX_NOT_LIFTED, va, "function not lifted"); }

#define MAX_REACHED 512
#define THUNK_SLOTS ((GM_THUNK_HI - GM_THUNK_LO) / HT_STRIDE)
static uint32_t s_reached[MAX_REACHED];
static unsigned s_nreached;
static uint8_t s_reached_bit[(THUNK_SLOTS + 7u) / 8u];

/* Every import passes here: a bit per thunk slot, not a search of the list. */
static void note_reached(uint32_t va) {
    const uint32_t slot = (va - GM_THUNK_LO) / HT_STRIDE;
    if (va < GM_THUNK_LO || slot >= THUNK_SLOTS) return;
    if (s_reached_bit[slot >> 3] & (1u << (slot & 7u))) return;
    s_reached_bit[slot >> 3] |= (uint8_t)(1u << (slot & 7u));
    if (s_nreached < MAX_REACHED) s_reached[s_nreached++] = va;
}

unsigned lx_reached_imports(const uint32_t** vas) {
    if (vas) *vas = s_reached;
    return s_nreached;
}

uint32_t lx_guest_eip(void) { return g_cur_func; }

/* The split reads the time stamp counter when it is invariant (two reads per import, ~14000 imports a frame): a few
 * nanoseconds instead of the system clock's ~30. Ticks become nanoseconds with the ratio of each frame's interval. */
static int s_tsc;
static double s_ns_per_tick = 1.0;

static int tsc_invariant(void) {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    int r[4];
    __cpuid(r, (int)0x80000000);
    if ((unsigned)r[0] < 0x80000007u) return 0;
    __cpuid(r, (int)0x80000007);
    return (r[3] >> 8) & 1;
#elif defined(__x86_64__)
    unsigned a, b, c, d;
    if (!__get_cpuid(0x80000000u, &a, &b, &c, &d) || a < 0x80000007u) return 0;
    if (!__get_cpuid(0x80000007u, &a, &b, &c, &d)) return 0;
    return (d >> 8) & 1;
#else
    return 0;
#endif
}

static inline int64_t split_now(void) {
#if defined(_M_X64) || defined(__x86_64__)
    if (s_tsc) return (int64_t)__rdtsc();
#endif
    return jpt_rq_now_ns();
}

double lx_spine_ns_per_tick(void) { return s_ns_per_tick; }

/* Nanoseconds per unit of the thread's processor time; 0 when it cannot be read. */
static double s_cpu_ns_per_unit;

/* Busy for about 2 ms once: the first frame needs a ratio before any interval has been measured. The thread runs the whole
 * time, so its processor time over the same interval gives the rate of a cycle count (a preemption would only raise it). */
static void calibrate_split_clock(void) {
    static int done;
    int64_t t0, n0, t1, n1;
    uint64_t c0 = 0, c1 = 0;
    int cpu;
    if (done) return;
    done = 1;
    s_tsc = tsc_invariant();
    s_ns_per_tick = 1.0;
    cpu = hos_thread_cpu(&c0);
    t0 = split_now(), n0 = jpt_rq_now_ns();
    do n1 = jpt_rq_now_ns();
    while (n1 - n0 < 2000000);
    t1 = split_now();
    if (cpu == HOS_CPU_NS) s_cpu_ns_per_unit = 1.0;
    else if (cpu == HOS_CPU_CYCLES && hos_thread_cpu(&c1) == cpu && c1 > c0) s_cpu_ns_per_unit = (double)(n1 - n0) / (double)(c1 - c0);
    if (!s_tsc) return;
    if (t1 > t0) s_ns_per_tick = (double)(n1 - n0) / (double)(t1 - t0);
    else s_tsc = 0;
}

typedef struct {
    int64_t ticks[LX_TIME_MODES];
    int64_t since, take_ticks, take_ns;
    unsigned long long imports, clock_reads;
    uint64_t cpu_at;
    int mode, cpu_known;
} time_split_t;

static HOS_THREAD_LOCAL time_split_t t_split;

/* Charges the time since the last switch to the mode it was in; returns that mode. */
static int split_to(int mode, int64_t now) {
    const int was = t_split.mode;
    if (t_split.since) t_split.ticks[was] += now - t_split.since;
    t_split.since = now;
    t_split.mode = mode;
    t_split.clock_reads++;
    return was;
}

void lx_spine_take_time_split(lx_time_split_t* out) {
    const int64_t now = split_now(), now_ns = jpt_rq_now_ns();
    const int mode = t_split.mode;
    double ns_per_tick = s_ns_per_tick;
    uint64_t cpu = 0;
    const int cpu_read = s_cpu_ns_per_unit > 0.0 && hos_thread_cpu(&cpu) != HOS_CPU_NONE;
    out->cpu_ms = cpu_read && t_split.cpu_known && cpu >= t_split.cpu_at ? (double)(cpu - t_split.cpu_at) * s_cpu_ns_per_unit / 1e6 : -1.0;
    split_to(mode, now);
    if (t_split.take_ticks && now > t_split.take_ticks && now_ns - t_split.take_ns >= 1000000)
        ns_per_tick = (double)(now_ns - t_split.take_ns) / (double)(now - t_split.take_ticks);
    if (s_tsc) s_ns_per_tick = ns_per_tick;
    for (int i = 0; i < LX_TIME_MODES; i++) out->ms[i] = (double)t_split.ticks[i] * ns_per_tick / 1e6;
    out->imports = t_split.imports;
    out->clock_reads = t_split.clock_reads;
    memset(&t_split, 0, sizeof t_split);
    t_split.mode = mode;
    t_split.since = now;
    t_split.take_ticks = now;
    t_split.take_ns = now_ns;
    t_split.cpu_at = cpu;
    t_split.cpu_known = cpu_read;
}

double lx_spine_clock_cost_ns(void) {
    static double cost;
    if (cost <= 0.0) {
        enum { READS = 4096 };
        const int64_t begin = jpt_rq_now_ns();
        volatile int64_t sink = 0;
        for (int i = 0; i < READS; i++) sink += split_now();
        cost = (double)(jpt_rq_now_ns() - begin) / (READS + 1);
        (void)sink;
    }
    return cost;
}

#define IMPORT_COST_SLOTS 8192u
#define IMPORT_COST_TOP 14u

typedef struct {
    unsigned long long calls, ticks;
} import_cost_t;

/* [scope][thunk slot]; the pointer is set only on the profiled thread, so other guest threads pay one null test. */
static HOS_THREAD_LOCAL import_cost_t* t_import_cost;
static HOS_THREAD_LOCAL unsigned t_import_gameplay;
static import_cost_t* s_import_tables;
static unsigned long long s_import_frames[2], s_import_unlisted;
static double s_import_update_ns;

static void import_cost_add(uint32_t va, int64_t ticks) {
    import_cost_t* c = t_import_cost;
    uint32_t i;
    if (!c) return;
    i = (va - GM_THUNK_LO) / HT_STRIDE;
    if (va < GM_THUNK_LO || i >= IMPORT_COST_SLOTS) {
        s_import_unlisted++;
        return;
    }
    c[i].calls++;
    c[i].ticks += (unsigned long long)ticks;
    if (t_import_gameplay) {
        c[IMPORT_COST_SLOTS + i].calls++;
        c[IMPORT_COST_SLOTS + i].ticks += (unsigned long long)ticks;
    }
}

void lx_spine_import_profile_enable(int on) {
    if (!on) {
        t_import_cost = NULL;
        return;
    }
    if (!s_import_tables) s_import_tables = (import_cost_t*)calloc(2u * IMPORT_COST_SLOTS, sizeof *s_import_tables);
    if (!s_import_tables) return;
    if (s_import_update_ns <= 0.0) {
        enum { UPDATES = 1 << 16 };
        const int64_t begin = jpt_rq_now_ns();
        t_import_cost = s_import_tables;
        for (unsigned i = 0; i < UPDATES; i++) import_cost_add(GM_THUNK_LO + (i & 255u) * HT_STRIDE, 1);
        s_import_update_ns = (double)(jpt_rq_now_ns() - begin) / UPDATES;
        memset(s_import_tables, 0, 2u * IMPORT_COST_SLOTS * sizeof *s_import_tables);
        s_import_unlisted = 0;
        t_import_gameplay = 0;
    }
    t_import_cost = s_import_tables;
}

void lx_spine_import_profile_frame(int gameplay) {
    if (!t_import_cost) return;
    t_import_gameplay = gameplay != 0;
    s_import_frames[0]++;
    if (gameplay) s_import_frames[1]++;
}

static unsigned import_top(const import_cost_t* table, unsigned* order, unsigned max, unsigned long long* calls, double* ms) {
    unsigned n = 0;
    *calls = 0;
    *ms = 0.0;
    for (unsigned i = 0; i < IMPORT_COST_SLOTS; i++) {
        unsigned at;
        if (!table[i].calls) continue;
        *calls += table[i].calls;
        *ms += (double)table[i].ticks * s_ns_per_tick / 1e6;
        for (at = n; at > 0 && table[order[at - 1]].ticks < table[i].ticks; at--)
            if (at < max) order[at] = order[at - 1];
        if (at < max) {
            order[at] = i;
            if (n < max) n++;
        }
    }
    return n;
}

unsigned lx_spine_import_costs(int scope, lx_import_cost_t* out, unsigned max) {
    unsigned order[IMPORT_COST_TOP], n;
    unsigned long long calls;
    double ms;
    if (!s_import_tables || scope < 0 || scope > 1) return 0;
    n = import_top(s_import_tables + (size_t)scope * IMPORT_COST_SLOTS, order, max < IMPORT_COST_TOP ? max : IMPORT_COST_TOP, &calls, &ms);
    for (unsigned k = 0; k < n; k++) {
        const import_cost_t* e = &s_import_tables[(size_t)scope * IMPORT_COST_SLOTS + order[k]];
        out[k].name = ht_name(GM_THUNK_LO + order[k] * HT_STRIDE);
        out[k].calls = e->calls;
        out[k].ms = (double)e->ticks * s_ns_per_tick / 1e6;
    }
    return n;
}

void lx_spine_log_import_profile(void) {
    static const char* const names[2] = { "session", "gameplay" };
    double gameplay_calls_per_frame = 0.0;
    if (!s_import_tables) return;
    for (int scope = 1; scope >= 0; scope--) {
        const import_cost_t* table = s_import_tables + (size_t)scope * IMPORT_COST_SLOTS;
        unsigned order[IMPORT_COST_TOP], n;
        unsigned long long calls;
        double ms, frames = s_import_frames[scope] ? (double)s_import_frames[scope] : 1.0;
        char line[1800];
        size_t used;
        n = import_top(table, order, IMPORT_COST_TOP, &calls, &ms);
        if (!calls) continue;
        if (scope == 1) gameplay_calls_per_frame = (double)calls / frames;
        used = (size_t)snprintf(line, sizeof line,
                                "imports of the presenting guest thread, %s (%llu frames): %.1f calls and %.3f ms per frame inclusive (waits and "
                                "guest callbacks included); each: calls per frame, ms per frame, ns per call: ",
                                names[scope], s_import_frames[scope], (double)calls / frames, ms / frames);
        for (unsigned k = 0; k < n && used < sizeof line; k++) {
            const import_cost_t* e = &table[order[k]];
            const char* name = ht_name(GM_THUNK_LO + order[k] * HT_STRIDE);
            used += (size_t)snprintf(line + used, sizeof line - used, "%s%s %.1f, %.3f, %.0f", k ? "; " : "", name ? name : "?",
                                     (double)e->calls / frames, (double)e->ticks * s_ns_per_tick / 1e6 / frames,
                                     (double)e->ticks * s_ns_per_tick / (double)e->calls);
        }
        lx_log("perf-detail", "%s", line);
    }
    lx_log("perf-detail", "import profile cost: one table update %.1f ns (measured, hot cache), %.3f ms per gameplay frame at %.0f imports per "
           "frame; %llu imports outside the %u-slot table", s_import_update_ns, s_import_update_ns * gameplay_calls_per_frame / 1e6,
           gameplay_calls_per_frame, s_import_unlisted, IMPORT_COST_SLOTS);
}

/* Guest threads waiting for the machine lock. The lock is not fair, so a thread that only polls (never sleeps or waits) would keep
 * the others from ever running; the import path hands the machine over now and then while any thread is waiting. */
static int s_waiting;
static unsigned s_import_calls;

#define YIELD_EVERY 64
#define YIELD_NS 100000

static void import_trampoline(void) {
    uint32_t va = t_import_va, esp = g_esp, eax = 0, edx = 0;
    const uint32_t outer = s_import_in;
    const int64_t begin = split_now();
    const int was = split_to(LX_TIME_IMPORTS, begin);
    s_import_in = va;
    t_split.imports++;
    note_reached(va);
    lx_crash_import(va);
    if (lx_shutdown_state() == LX_QUIT_REQUESTED) lx_shutdown_poll();
    if (ht_is_raw(va)) {
        int64_t end;
        ht_call_raw(va);
        s_import_in = outer;
        end = split_now();
        split_to(was, end);
        import_cost_add(va, end - begin);
        return;
    }
    if (__atomic_load_n(&s_waiting, __ATOMIC_RELAXED) && (++s_import_calls & (YIELD_EVERY - 1)) == 0) {
        lx_blocking_t b;
        struct timespec pause = { 0, YIELD_NS };
        lx_blocking_begin(&b);
        nanosleep(&pause, NULL);
        lx_blocking_end(&b);
    }
    if (!ht_invoke_ex(va, &esp, g_ecx, &eax, &edx)) lx_abort(LX_FATAL_ABI, va, ht_name(va));
    s_import_in = outer;
    {
        const int64_t end = split_now();
        split_to(was, end);
        import_cost_add(va, end - begin);
    }
    g_esp = esp;
    g_eax = eax;
    g_edx = edx;
}

static void bad_dispatch_trampoline(void) {
    lx_abort(LX_BAD_DISPATCH, t_import_va, "call to an address that is not lifted code or a thunk");
}

static int is_import(uint32_t va) { return ht_is_thunk(va); }

recomp_func_t recomp_lookup(uint32_t va) {
    if (va >= s_selfmod_lo && va < s_selfmod_hi) {
        recomp_func_t kernel;
        if (t_selfmod_interceptor) return t_selfmod_interceptor(va);
        if ((kernel = span_kernels_find(va))) return kernel;
    }
    return lx_find_entry(va);
}

void lx_spine_intercept_selfmod(lx_selfmod_interceptor_t interceptor) { t_selfmod_interceptor = interceptor; }
recomp_func_t recomp_lookup_manual(uint32_t va) { return guest_host_code_find(va); }

recomp_func_t recomp_lookup_import(uint32_t va) {
    t_import_va = va;
    return ht_is_thunk(va) ? import_trampoline : bad_dispatch_trampoline;
}

void lx_spine_init(lx_table_t main_table, lx_table_t selfmod_table) {
    s_nreached = 0;
    s_ntables = 0;
    lx_spine_add_table(main_table);
    lx_spine_add_table(selfmod_table);
    g_mem_base = (ptrdiff_t)(uintptr_t)gm_base();
    g_recomp_mem_base = (uintptr_t)gm_base();
    g_recomp_site_lo = main_table.count ? main_table.entries[0].va : 0;
    g_recomp_site_hi = main_table.count ? main_table.entries[main_table.count - 1].va + 1 : 0;
    /* SelfMod targets are resolved at every call, as on x86, so a span can be intercepted (lx_spine_intercept_selfmod). */
    s_selfmod_lo = selfmod_table.count ? selfmod_table.entries[0].va : 0;
    s_selfmod_hi = selfmod_table.count ? selfmod_table.entries[selfmod_table.count - 1].va + 1 : 0;
    if (s_selfmod_lo > g_recomp_site_lo && s_selfmod_lo < g_recomp_site_hi) g_recomp_site_hi = s_selfmod_lo;
    g_recomp_fixed_lo = g_recomp_fixed_span = 0;
    recomp_is_import = is_import;
    if (!s_machine) s_machine = jpt_cs_new();
    calibrate_split_clock();
}

lx_thread_t* lx_thread_new(uint32_t stack_bytes) {
    lx_thread_t* t = (lx_thread_t*)calloc(1, sizeof *t);
    uint32_t tib_fields[16] = { 0 };
    if (!t) return NULL;
    t->stack_lo = gm_alloc_pages(0, stack_bytes, "guest stack");
    t->tib = gm_heap_alloc(0x1000, 1);
    if (!t->stack_lo || !t->tib) {
        lx_thread_free(t);
        return NULL;
    }
    t->stack_hi = t->stack_lo + ((stack_bytes + GM_PAGE - 1) & ~(GM_PAGE - 1));
    tib_fields[0] = 0xFFFFFFFFu;
    tib_fields[1] = t->stack_hi;
    tib_fields[2] = t->stack_lo;
    tib_fields[6] = t->tib;
    gp_copy_out(t->tib, tib_fields, sizeof tib_fields);
    t->regs.esp = t->stack_hi - 0x10;
    t->regs.fs_base = t->tib;
    t->regs.fpu_cw = FPU_CONTROL_DEFAULT;
    return t;
}

void lx_thread_free(lx_thread_t* t) {
    if (!t) return;
    if (t->stack_lo) gm_release(t->stack_lo);
    if (t->tib) gm_heap_free(t->tib);
    free(t);
}

uint32_t lx_thread_stack_top(const lx_thread_t* t) { return t->stack_hi; }
uint32_t lx_thread_tib(const lx_thread_t* t) { return t->tib; }
lx_thread_t* lx_thread_current(void) { return t_current; }

/* A hold or a wait this long is a stall worth naming. These are read and written only with the machine held. */
#define LONG_STALL_NS 8000000.0
#define LONG_WAIT_LOGS 24u

static int64_t s_hold_since;
static struct {
    int64_t end;
    double ms;
    uint32_t import_va, func, tib;
} s_long_hold;
static lx_long_wait_t s_long_wait;

static double ticks_ms(int64_t ticks) { return (double)ticks * s_ns_per_tick / 1e6; }

static void note_release(uint32_t import_va) {
    const int64_t now = split_now();
    const double held = s_hold_since ? ticks_ms(now - s_hold_since) : 0.0;
    if (held * 1e6 < LONG_STALL_NS) return;
    s_long_hold.end = now;
    s_long_hold.ms = held;
    s_long_hold.import_va = import_va;
    s_long_hold.func = g_cur_func;
    s_long_hold.tib = t_current ? t_current->tib : 0;
}

/* The presenting thread is the one that takes its time split each frame. */
static void note_wait(int64_t begin, int64_t end) {
    const double waited = ticks_ms(end - begin);
    const int held_by_one = s_long_hold.end >= begin;
    const char* name;
    if (waited * 1e6 < LONG_STALL_NS || !t_split.take_ticks) return;
    s_long_wait.waits++;
    s_long_wait.wait_ms = waited;
    s_long_wait.hold_ms = held_by_one ? s_long_hold.ms : 0.0;
    s_long_wait.import_va = held_by_one ? s_long_hold.import_va : 0;
    s_long_wait.func = held_by_one ? s_long_hold.func : 0;
    if (s_long_wait.waits > LONG_WAIT_LOGS) return;
    name = held_by_one && s_long_hold.import_va ? ht_name(s_long_hold.import_va) : NULL;
    if (held_by_one)
        lx_log("spine", "machine wait of %.1f ms on the presenting thread: the holder (TIB 0x%08X) kept it %.1f ms, in %s%s, last lifted function sub_%08X",
               waited, s_long_hold.tib, s_long_hold.ms, name ? name : "lifted code", name ? " (an import)" : "", s_long_hold.func);
    else
        lx_log("spine", "machine wait of %.1f ms on the presenting thread: no single hold of 8 ms or more ended meanwhile", waited);
}

void lx_spine_last_long_wait(lx_long_wait_t* out) { *out = s_long_wait; }

#define LONG_RELEASE_NS 20000000.0
#define LONG_RELEASE_LOGS 48u

static void note_released(const lx_blocking_t* b) {
    static unsigned logged;
    const double ms = ticks_ms(split_now() - b->since);
    const char* name;
    if (ms * 1e6 < LONG_RELEASE_NS || !t_split.take_ticks || logged >= LONG_RELEASE_LOGS) return;
    logged++;
    name = b->import_va ? ht_name(b->import_va) : NULL;
    lx_log("spine", "machine released %.1f ms on the presenting thread, in %s, last lifted function sub_%08X", ms,
           name ? name : "lifted code", g_cur_func);
}

/* mode: what this thread does once it holds the machine. */
static void enter_machine(int mode) {
    const int64_t begin = split_now();
    int64_t end;
    split_to(LX_TIME_MACHINE_WAIT, begin);
    __atomic_add_fetch(&s_waiting, 1, __ATOMIC_RELAXED);
    jpt_cs_enter(s_machine);
    __atomic_sub_fetch(&s_waiting, 1, __ATOMIC_RELAXED);
    end = split_now();
    s_hold_since = end;
    note_wait(begin, end);
    split_to(mode, end);
}

void lx_thread_attach(lx_thread_t* t) {
    enter_machine(LX_TIME_LIFTED);
    load_regs(&t->regs);
    t_current = t;
    s_holder = t;
}

void lx_thread_detach(void) {
    if (!t_current) return;
    note_release(0);
    save_regs(&t_current->regs);
    t_current = NULL;
    s_holder = NULL;
    jpt_cs_leave(s_machine);
}

void lx_blocking_begin(lx_blocking_t* b) {
    b->thread = t_current;
    if (!b->thread) return;
    /* Recorded draws are replayed by the thread that recorded them, before another guest thread can take the machine. */
    ht_batch_flush();
    note_release(s_import_in);
    b->import_va = s_import_in;
    b->since = split_now();
    b->time_mode = split_to(LX_TIME_RELEASED, b->since);
    save_regs(&b->thread->regs);
    t_current = NULL;
    s_holder = NULL;
    jpt_cs_leave(s_machine);
}

void lx_blocking_end(lx_blocking_t* b) {
    if (!b->thread) return;
    enter_machine(b->time_mode);
    load_regs(&b->thread->regs);
    t_current = b->thread;
    s_holder = b->thread;
    note_released(b);
}

static void push32(uint32_t value) {
    g_esp -= 4;
    if (!gp_write_u32(g_esp, value)) lx_abort(LX_FATAL_ABI, g_esp, "guest stack is not writable");
}

uint32_t lx_call_guest(uint32_t va, int convention, int argc, const uint32_t* args, uint32_t this_ecx, uint32_t* edx_out) {
    lx_guest_fn fn = lx_find_entry(va);
    uint32_t saved_esp = g_esp, saved_ebx = g_ebx, saved_esi = g_esi, saved_edi = g_edi, saved_ebp = g_ebp;
    uint32_t saved_k = g_flag_k, saved_a = g_flag_a, saved_b = g_flag_b, saved_cf = g_flag_cf, saved_func = g_cur_func;
    uint32_t after_call, result, result_high;
    int stdcall_like = convention != LX_CDECL;

    if (!fn && !ht_is_thunk(va)) {
        char what[96];
        snprintf(what, sizeof what, "host call to 0x%08X, which is not lifted code or a thunk", va);
        lx_abort(LX_BAD_DISPATCH, va, what);
    }
    if (argc < 0 || argc > 64) lx_abort(LX_FATAL_ABI, va, "argument count");
    if (t_current && saved_esp - 4u * (uint32_t)(argc + 2) < t_current->stack_lo + GUEST_STACK_GUARD)
        lx_abort(LX_FATAL_ABI, va, "guest stack overflow");
    for (int i = argc - 1; i >= 0; i--) push32(args[i]);
    push32(RECOMP_RETADDR);
    g_ecx = convention == LX_THISCALL ? this_ecx : g_ecx;
    after_call = stdcall_like ? saved_esp : saved_esp - 4u * (uint32_t)argc;
    if (fn) {
        const uint32_t import_in = s_import_in;
        const int was = split_to(LX_TIME_LIFTED, split_now());
        s_import_in = 0;
        fn();
        s_import_in = import_in;
        split_to(was, split_now());
    } else {
        t_import_va = va;
        import_trampoline();
    }
    if (g_esp != after_call) {
        char what[96];
        snprintf(what, sizeof what, "stack imbalance after 0x%08X: esp 0x%08X, expected 0x%08X", va, g_esp, after_call);
        lx_abort(LX_FATAL_ABI, va, what);
    }
    result = g_eax;
    result_high = g_edx;
    g_esp = saved_esp;
    g_ebx = saved_ebx, g_esi = saved_esi, g_edi = saved_edi, g_ebp = saved_ebp;
    g_flag_k = saved_k, g_flag_a = saved_a, g_flag_b = saved_b, g_flag_cf = saved_cf, g_cur_func = saved_func;
    if (edx_out) *edx_out = result_high;
    return result;
}

lx_status_t lx_run(void (*body)(void*), void* arg) {
    run_frame_t frame;
    lx_thread_t* t = t_current;
    if (!t) return LX_FATAL_ABI;
    frame.prev = t->frame;
    t->frame = &frame;
    memset(&t->diag, 0, sizeof t->diag);
    if (setjmp(frame.jump) == 0) {
        body(arg);
        t->frame = frame.prev;
        return LX_OK;
    }
    t->frame = frame.prev;
    return t->diag.status;
}
