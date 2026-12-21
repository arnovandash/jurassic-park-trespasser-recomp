#include "linux_guest_profile.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "active_profile.h"
#include "guest_subsystems.h"
#include "guest_thunks.h"
#include "jpt_render_queue.h"
#include "jpt_sync.h"
#include "linux_log.h"
#include "linux_overrides.h"
#include "linux_shutdown.h"
#include "linux_spine.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#else
#include <errno.h>
#include <time.h>
#endif

extern uint32_t g_cur_func;

#define TICK_NS ((int64_t)LX_PROFILE_TICK_MS * 1000000)
#define WINDOW_NS (10LL * 1000000000LL)
#define WORST 6u
#define TOP_FUNCTIONS 30
#define TOP_INCLUSIVE 15
#define TOP_IMPORTS 16
#define TOP_PAIRS 12
#define TOP_HOST 32
#define HOST_LINE 16
#define TOP_OTHER 8
#define IMPORT_SLOTS 1024u
#define PAIR_SLOTS 4096u
#define HOST_SLOTS 4096u
#define OTHER_SLOTS 256u
#define MAX_TABLES 8
#define MAX_MODULES 32
#define MAX_GROUPS 32
#define STACK_BYTES 16384u
#define MAX_STACK_FNS 128u
#define PROBES 64u
#define LINE 2000

enum { ST_LIFTED, ST_IMPORT, ST_OTHER_THREAD, ST_RELEASED, ST_COUNT };
static const char* const k_state_names[ST_COUNT] = { "lifted code", "host imports", "other guest threads", "machine released" };

enum { NB_LIFTED, NB_HOST, NB_GRAPHICS, NB_SYSTEM, NB_OTHER, NB_COUNT };

/* Native sample of a tick: none due, read, the hold failed, or skipped because the run is shutting down. */
enum { HOLD_NONE, HOLD_READ, HOLD_FAILED, HOLD_SKIPPED, HOLD_AWAY };

typedef struct {
    double hold_ns, wait_ns, at_s;
    uint64_t frame;
    int state;
    uint32_t cur, import;
} outlier_t;

/* Frames as the guest thread presents them, against the holds that fell inside them. Written by the guest thread only. */
typedef struct {
    uint64_t frames, slow, slow_held;
    int64_t slow_ns, slow_hold_ns, hold_ns;
} corr_t;

typedef struct {
    uint32_t *self, *native, *incl;
    uint32_t state[ST_COUNT], native_bucket[NB_COUNT], modules[MAX_MODULES];
    uint32_t samples, native_samples, unmapped, dropped, missed_ticks;
    uint32_t native_attempts, native_failed, native_skipped, native_away, backoffs, long_holds;
    uint32_t hold_hist[LX_PROFILE_HOLD_BUCKETS];
    uint64_t frames_at_start;
    int64_t ns;
    double stall_ns, stall_max_ns, wait_ns, wait_max_ns;
    corr_t corr_at_start;
    outlier_t worst[WORST];
    unsigned n_worst;
    lx_profile_slot_t imports[IMPORT_SLOTS];
    lx_profile_slot_t pairs[PAIR_SLOTS];
    lx_profile_slot_t host[HOST_SLOTS];
    lx_profile_slot_t other[OTHER_SLOTS];
} profile_t;

enum { P_WINDOW, P_GAMEPLAY, P_SESSION, P_COUNT };

static profile_t s_profiles[P_COUNT];
static uint32_t* s_vas;
static unsigned s_fn_count;
static const lx_thread_t* s_main;
static jpt_thread_t* s_thread;
static volatile int s_running;
static volatile int s_gameplay;
static volatile uint64_t s_frames, s_gameplay_frames;
static int s_lift116;
static int s_forced_mode = -1;
static lx_profile_mode_t s_mode;
static lx_profile_pace_t s_pace;
static int64_t s_start_ns;
/* Written by the sampler, read by the guest thread at each frame. */
static volatile int64_t s_hold_cum_ns;
static volatile uint32_t s_long_cum;
/* The guest thread's own: all frames, gameplay frames. */
static corr_t s_corr[2];
static int64_t s_frame_at, s_frame_hold_at;
static uint32_t s_frame_long_at;
static const char* const k_mode_names[] = { "off", "light", "detailed" };
#if defined(_WIN32)
static const char* const k_native_names[NB_COUNT] = { "lifted functions", "host code", "graphics driver", "system", "other DLLs" };
#endif

static int same_word(const char* a, const char* b) {
    while (*a && *b && tolower((unsigned char)*a) == *b) a++, b++;
    return !*a && !*b;
}

int lx_profile_mode_parse(const char* value) {
    if (!value || !*value || same_word(value, "light") || same_word(value, "1")) return LX_PROFILE_LIGHT;
    if (same_word(value, "off") || same_word(value, "0")) return LX_PROFILE_OFF;
    if (same_word(value, "detailed") || same_word(value, "full") || same_word(value, "2")) return LX_PROFILE_DETAILED;
    return -1;
}

void lx_profile_force_mode(int mode) { s_forced_mode = mode; }

void lx_profile_pace_init(lx_profile_pace_t* p, unsigned base) {
    memset(p, 0, sizeof *p);
    p->every = p->base = base;
}

int lx_profile_pace_due(lx_profile_pace_t* p) {
    if (!p->every || ++p->tick < p->every) return 0;
    p->tick = 0;
    return 1;
}

int lx_profile_pace_note(lx_profile_pace_t* p, int read, double hold_ns) {
    if (!read) {
        if (++p->fails >= LX_PROFILE_FAIL_LIMIT) p->every = 0;
        return 0;
    }
    p->fails = 0;
    if (hold_ns >= LX_PROFILE_LONG_HOLD_NS) {
        p->fast = 0;
        if (p->every >= LX_PROFILE_EVERY_MAX) return 0;
        p->every = p->every * 2 < LX_PROFILE_EVERY_MAX ? p->every * 2 : LX_PROFILE_EVERY_MAX;
        p->backoffs++;
        return 1;
    }
    if (hold_ns >= LX_PROFILE_FAST_HOLD_NS) {
        p->fast = 0;
        return 0;
    }
    if (++p->fast >= LX_PROFILE_FAST_STREAK) {
        p->fast = 0;
        if (p->every > p->base) p->every = p->every / 2 > p->base ? p->every / 2 : p->base;
    }
    return 0;
}

unsigned lx_profile_hold_bucket(double hold_ns) {
    static const double edges_us[LX_PROFILE_HOLD_BUCKETS - 1] = { 10, 25, 50, 100, 250, 1000, 5000 };
    unsigned b = 0;
    while (b < LX_PROFILE_HOLD_BUCKETS - 1 && hold_ns >= edges_us[b] * 1e3) b++;
    return b;
}

int lx_profile_add(lx_profile_slot_t* table, unsigned cap, uint32_t a, uint32_t b, uint32_t n) {
    unsigned i = ((a * 2654435761u) ^ (b * 0x9E3779B1u)) & (cap - 1u);
    for (unsigned probe = 0; probe < PROBES && probe < cap; probe++, i = (i + 1u) & (cap - 1u)) {
        lx_profile_slot_t* s = &table[i];
        if (s->hits && (s->a != a || s->b != b)) continue;
        s->a = a;
        s->b = b;
        s->hits += n;
        return 1;
    }
    return 0;
}

static int ahead(const lx_profile_slot_t* x, const lx_profile_slot_t* y) {
    if (x->hits != y->hits) return x->hits > y->hits;
    return x->a != y->a ? x->a < y->a : x->b < y->b;
}

static unsigned insert_top(lx_profile_slot_t* top, unsigned have, unsigned n, const lx_profile_slot_t* s) {
    unsigned k;
    if (!s->hits || !n || (have >= n && !ahead(s, &top[n - 1]))) return have;
    /* k < n must be provable: GCC -O3 rejects the loop otherwise (-Warray-bounds with n == 1). */
    k = have < n ? have++ : n - 1;
    for (; k > 0 && ahead(s, &top[k - 1]); k--) top[k] = top[k - 1];
    top[k] = *s;
    return have;
}

unsigned lx_profile_top_slots(const lx_profile_slot_t* table, unsigned cap, lx_profile_slot_t* top, unsigned n) {
    unsigned have = 0;
    for (unsigned i = 0; i < cap; i++) have = insert_top(top, have, n, &table[i]);
    return have;
}

unsigned lx_profile_top_array(const uint32_t* hits, unsigned count, lx_profile_slot_t* top, unsigned n) {
    unsigned have = 0;
    for (unsigned i = 0; i < count; i++) {
        lx_profile_slot_t s = { i, 0, hits[i] };
        have = insert_top(top, have, n, &s);
    }
    return have;
}

const char* lx_profile_group(uint32_t va) { return guest_subsystem_group(k_ranges[guest_subsystem_range(va)].name); }

static int by_u32(const void* a, const void* b) {
    uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
    return x < y ? -1 : x > y;
}

static int fn_index(uint32_t va) {
    unsigned lo = 0, hi = s_fn_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (s_vas[mid] < va) lo = mid + 1;
        else hi = mid;
    }
    return lo < s_fn_count && s_vas[lo] == va ? (int)lo : -1;
}

typedef struct {
    int nb, fn, module;
    uint32_t host_rva;
    unsigned stack_fns;
    int stack_fn[MAX_STACK_FNS];
    double stall_ns, wait_ns; /* the whole hold; until the context was read (the thread may stop only later) */
} native_sample_t;

/* The Windows half holds the guest thread to read its context; lx_profile_pace_note measures each hold and paces the sampling. */
#if defined(_WIN32)
typedef struct {
    uintptr_t start;
    unsigned index;
} body_t;

typedef struct {
    uintptr_t base, end;
    char name[32];
    int bucket;
} module_t;

static HANDLE s_os_thread;
static uintptr_t s_image_lo, s_image_hi, s_code_lo, s_code_hi, s_stack_lo, s_stack_hi;
static const RUNTIME_FUNCTION* s_pdata;
static unsigned s_pdata_count, s_body_count;
static body_t* s_bodies;          /* lifted bodies by native start */
static unsigned* s_body_of_pdata; /* lifted index + 1 of the body an unwind entry starts, 0: host code */
static module_t s_modules[MAX_MODULES];
static unsigned s_module_count;
static uint64_t s_stack[STACK_BYTES / 8];

static int by_start(const void* a, const void* b) {
    uintptr_t x = ((const body_t*)a)->start, y = ((const body_t*)b)->start;
    return x < y ? -1 : x > y;
}

static unsigned pdata_floor(uint32_t rva) {
    unsigned lo = 0, hi = s_pdata_count;
    while (hi - lo > 1) {
        unsigned mid = (lo + hi) / 2;
        if (s_pdata[mid].BeginAddress <= rva) lo = mid;
        else hi = mid;
    }
    return lo;
}

/* The unwind entry of the function holding rva (the primary one of a chained fragment); -1 in leaf code. */
static int pdata_of(uint32_t rva) {
    const RUNTIME_FUNCTION* f;
    unsigned e;
    if (!s_pdata_count || rva < s_pdata[0].BeginAddress) return -1;
    e = pdata_floor(rva);
    if (rva >= s_pdata[e].EndAddress) return -1;
    f = &s_pdata[e];
    for (int hops = 0; hops < 8; hops++) {
        const uint8_t* u = (const uint8_t*)(s_image_lo + (f->UnwindData & ~1u));
        if (!((u[0] >> 3) & UNW_FLAG_CHAININFO)) break;
        f = (const RUNTIME_FUNCTION*)(u + 4 + 2 * ((u[2] + 1u) & ~1u));
    }
    return f == &s_pdata[e] ? (int)e : (int)pdata_floor(f->BeginAddress);
}

/* The lifted function a code address of the executable is in (-1: host code) and the start of its native function. */
static int native_function(uintptr_t ip, uint32_t* start_rva) {
    uint32_t rva = (uint32_t)(ip - s_image_lo), gap;
    int e = pdata_of(rva);
    unsigned lo = 0, hi = s_body_count;
    if (e >= 0) {
        *start_rva = s_pdata[e].BeginAddress;
        return (int)s_body_of_pdata[e] - 1;
    }
    /* A leaf function (no unwind entry): lifted when a lifted body starts in the gap after the last entry below it. */
    gap = s_pdata_count && rva >= s_pdata[0].BeginAddress ? s_pdata[pdata_floor(rva)].EndAddress : 0;
    *start_rva = gap;
    if (!hi || ip < s_bodies[0].start) return -1;
    while (hi - lo > 1) {
        unsigned mid = (lo + hi) / 2;
        if (s_bodies[mid].start <= ip) lo = mid;
        else hi = mid;
    }
    if ((uint32_t)(s_bodies[lo].start - s_image_lo) < gap) return -1;
    *start_rva = (uint32_t)(s_bodies[lo].start - s_image_lo);
    return (int)s_bodies[lo].index;
}

static int module_bucket(const char* name) {
    static const char* const graphics[] = { "d3d", "dxgi", "nv", "igd", "igx", "amd", "ati", "dxcore", "vulkan" };
    static const char* const system[] = { "ntdll", "kernel", "win32u", "user32", "gdi32", "combase", "ucrtbase", "msvcrt" };
    for (size_t i = 0; i < sizeof graphics / sizeof graphics[0]; i++)
        if (!strncmp(name, graphics[i], strlen(graphics[i]))) return NB_GRAPHICS;
    for (size_t i = 0; i < sizeof system / sizeof system[0]; i++)
        if (!strncmp(name, system[i], strlen(system[i]))) return NB_SYSTEM;
    return NB_OTHER;
}

static int module_of(uintptr_t ip) {
    MEMORY_BASIC_INFORMATION m;
    char path[MAX_PATH];
    const char* name;
    const IMAGE_DOS_HEADER* dos;
    module_t* mod;
    for (unsigned i = 0; i < s_module_count; i++)
        if (ip >= s_modules[i].base && ip < s_modules[i].end) return (int)i;
    if (s_module_count == MAX_MODULES || !VirtualQuery((LPCVOID)ip, &m, sizeof m) || !m.AllocationBase) return -1;
    dos = (const IMAGE_DOS_HEADER*)m.AllocationBase;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || !GetModuleFileNameA((HMODULE)m.AllocationBase, path, sizeof path)) return -1;
    name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    mod = &s_modules[s_module_count];
    mod->base = (uintptr_t)dos;
    mod->end = mod->base + ((const IMAGE_NT_HEADERS*)((const uint8_t*)dos + dos->e_lfanew))->OptionalHeader.SizeOfImage;
    strncpy(mod->name, name, sizeof mod->name - 1);
    mod->name[sizeof mod->name - 1] = 0;
    _strlwr(mod->name);
    mod->bucket = module_bucket(mod->name);
    return (int)s_module_count++;
}

/* A stack word is taken for a return address only when the bytes before it are a call. */
static int after_call(uintptr_t w) {
    const uint8_t* p = (const uint8_t*)w;
    if (w < s_code_lo + 6 || w >= s_code_hi) return 0;
    return p[-5] == 0xE8 || (p[-6] == 0xFF && (p[-5] == 0x15 || (p[-5] & 0xF8) == 0x90)) ||
           (p[-2] == 0xFF && ((p[-1] & 0xF8) == 0xD0 || (p[-1] & 0xF8) == 0x10)) || (p[-3] == 0xFF && (p[-2] & 0xF8) == 0x50);
}

static int native_start(void) {
    HMODULE self = GetModuleHandleA(NULL);
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)((const uint8_t*)self + ((const IMAGE_DOS_HEADER*)self)->e_lfanew);
    const IMAGE_DATA_DIRECTORY* dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    lx_table_t tables[MAX_TABLES];
    unsigned ntables = lx_spine_tables(tables, MAX_TABLES);
    ULONG_PTR low = 0, high = 0;
    s_module_count = 0;
    s_body_count = 0;
    s_image_lo = (uintptr_t)self;
    s_image_hi = s_image_lo + nt->OptionalHeader.SizeOfImage;
    s_pdata = (const RUNTIME_FUNCTION*)(s_image_lo + dd->VirtualAddress);
    s_pdata_count = dd->VirtualAddress ? dd->Size / (unsigned)sizeof(RUNTIME_FUNCTION) : 0;
    if (!s_pdata_count) return 0;
    s_code_lo = s_image_lo + s_pdata[0].BeginAddress;
    s_code_hi = s_image_lo + s_pdata[s_pdata_count - 1].EndAddress;
    GetCurrentThreadStackLimits(&low, &high);
    s_stack_lo = low, s_stack_hi = high;
    s_bodies = (body_t*)malloc((size_t)s_fn_count * sizeof *s_bodies);
    s_body_of_pdata = (unsigned*)calloc(s_pdata_count, sizeof *s_body_of_pdata);
    if (!s_bodies || !s_body_of_pdata) return 0;
    for (unsigned t = 0; t < ntables; t++)
        for (size_t i = 0; i < tables[t].count && s_body_count < s_fn_count; i++) {
            uint32_t va = tables[t].entries[i].va;
            override_fn_t lifted = lx_overrides_lifted(va);
            uintptr_t start = lifted ? (uintptr_t)lifted : (uintptr_t)tables[t].entries[i].fn;
            int index = fn_index(va), e;
            if (index < 0 || start < s_code_lo || start >= s_code_hi) continue;
            s_bodies[s_body_count].start = start;
            s_bodies[s_body_count++].index = (unsigned)index;
            e = pdata_of((uint32_t)(start - s_image_lo));
            if (e >= 0 && s_pdata[e].BeginAddress == (uint32_t)(start - s_image_lo)) s_body_of_pdata[e] = (unsigned)index + 1;
        }
    qsort(s_bodies, s_body_count, sizeof *s_bodies, by_start);
    return DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_os_thread,
                           THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | SYNCHRONIZE, FALSE, 0);
}

static void native_stop(void) {
    if (s_os_thread) CloseHandle(s_os_thread);
    s_os_thread = NULL;
    free(s_bodies);
    free(s_body_of_pdata);
    s_bodies = NULL;
    s_body_of_pdata = NULL;
}

/* Holds the guest thread while its context, its stack and the published state are read: nothing in between may take a
 * lock, allocate, log or look a symbol up, the held thread can own the heap's or the loader's. Every path out resumes it. */
static int native_sample(native_sample_t* out, const lx_thread_t** holder, uint32_t* import, uint32_t* cur) {
    CONTEXT c;
    size_t bytes = 0;
    int64_t t0 = jpt_rq_now_ns(), t1;
    BOOL ok;
    memset(&c, 0, sizeof c);
    out->stall_ns = out->wait_ns = 0.0;
    if (SuspendThread(s_os_thread) == (DWORD)-1) return 0;
    c.ContextFlags = CONTEXT_CONTROL;
    ok = GetThreadContext(s_os_thread, &c);
    t1 = jpt_rq_now_ns();
    if (ok && c.Rsp >= s_stack_lo && c.Rsp < s_stack_hi) {
        bytes = s_stack_hi - c.Rsp < STACK_BYTES ? (size_t)(s_stack_hi - c.Rsp) : STACK_BYTES;
        memcpy(s_stack, (const void*)c.Rsp, bytes & ~(size_t)7);
    }
    *holder = lx_spine_holder();
    *import = lx_spine_import_in();
    *cur = *(volatile uint32_t*)&g_cur_func;
    ResumeThread(s_os_thread);
    out->stall_ns = (double)(jpt_rq_now_ns() - t0);
    out->wait_ns = (double)(t1 - t0);
    if (!ok) return 0;
    out->fn = -1, out->module = -1, out->host_rva = 0, out->stack_fns = 0;
    if (c.Rip >= s_image_lo && c.Rip < s_image_hi) {
        out->fn = native_function(c.Rip, &out->host_rva);
        out->nb = out->fn >= 0 ? NB_LIFTED : NB_HOST;
        if (out->fn >= 0) out->stack_fn[out->stack_fns++] = out->fn;
    } else {
        out->module = module_of(c.Rip);
        out->nb = out->module >= 0 ? s_modules[out->module].bucket : NB_OTHER;
    }
    for (size_t w = 0; w < bytes / 8 && out->stack_fns < MAX_STACK_FNS; w++) {
        uint32_t start;
        int fn, seen = 0;
        if (!after_call((uintptr_t)s_stack[w]) || (fn = native_function((uintptr_t)s_stack[w] - 1, &start)) < 0) continue;
        for (unsigned k = 0; k < out->stack_fns && !seen; k++) seen = out->stack_fn[k] == fn;
        if (!seen) out->stack_fn[out->stack_fns++] = fn;
    }
    return 1;
}

static void wait_period(HANDLE timer) {
    LARGE_INTEGER due;
    due.QuadPart = -10000LL * LX_PROFILE_TICK_MS;
    if (!timer || !SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE) || WaitForSingleObject(timer, INFINITE)) Sleep(LX_PROFILE_TICK_MS);
}

/* The host function at an offset of the executable, from its PDB through DbgHelp, loaded only for the summaries at the
 * end of the run. */
static int host_symbol(uint32_t rva, char* out, size_t cap) {
    typedef BOOL(WINAPI * init_t)(HANDLE, PCSTR, BOOL);
    typedef DWORD64(WINAPI * load_t)(HANDLE, HANDLE, PCSTR, PCSTR, DWORD64, DWORD, PMODLOAD_DATA, DWORD);
    typedef BOOL(WINAPI * from_t)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFO);
    static int s_state;
    static from_t s_from;
    union {
        SYMBOL_INFO info;
        char bytes[sizeof(SYMBOL_INFO) + 255];
    } sym;
    DWORD64 displacement = 0;
    HANDLE process = GetCurrentProcess();
    if (!s_state) {
        HMODULE dbg = LoadLibraryExW(L"dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        init_t init = dbg ? (init_t)(void*)GetProcAddress(dbg, "SymInitialize") : NULL;
        load_t load = dbg ? (load_t)(void*)GetProcAddress(dbg, "SymLoadModuleEx") : NULL;
        char path[MAX_PATH];
        s_state = -1;
        s_from = dbg ? (from_t)(void*)GetProcAddress(dbg, "SymFromAddr") : NULL;
        if (init && load && s_from && GetModuleFileNameA(NULL, path, sizeof path) && init(process, NULL, FALSE) &&
            load(process, NULL, path, NULL, (DWORD64)s_image_lo, (DWORD)(s_image_hi - s_image_lo), NULL, 0))
            s_state = 1;
    }
    if (s_state < 0) return 0;
    memset(&sym, 0, sizeof sym);
    sym.info.SizeOfStruct = sizeof sym.info;
    sym.info.MaxNameLen = 255;
    if (!s_from(process, (DWORD64)s_image_lo + rva, &displacement, &sym.info)) return 0;
    snprintf(out, cap, "%s", sym.info.Name);
    return 1;
}

static const char* module_name(unsigned m) { return m < s_module_count ? s_modules[m].name : "?"; }
#else
static void wait_period(void* unused) {
    struct timespec ts = { 0, LX_PROFILE_TICK_MS * 1000000L };
    (void)unused;
    while (nanosleep(&ts, &ts) && errno == EINTR) {
    }
}
#endif

typedef struct {
    int64_t dt;
    uint32_t missed, cur, import;
    int state, hold, backoff;
    const native_sample_t* ns; /* HOLD_READ and HOLD_FAILED */
    uint64_t frame;
    double at_s;
} tick_t;

static void note_hold(profile_t* p, const tick_t* t) {
    const native_sample_t* ns = t->ns;
    outlier_t o;
    unsigned k;
    p->native_attempts += t->hold == HOLD_READ || t->hold == HOLD_FAILED;
    p->native_failed += t->hold == HOLD_FAILED;
    p->native_skipped += t->hold == HOLD_SKIPPED;
    p->native_away += t->hold == HOLD_AWAY;
    p->backoffs += (uint32_t)t->backoff;
    if (t->hold != HOLD_READ && t->hold != HOLD_FAILED) return;
    p->stall_ns += ns->stall_ns;
    p->wait_ns += ns->wait_ns;
    if (ns->stall_ns > p->stall_max_ns) p->stall_max_ns = ns->stall_ns;
    if (ns->wait_ns > p->wait_max_ns) p->wait_max_ns = ns->wait_ns;
    p->hold_hist[lx_profile_hold_bucket(ns->stall_ns)]++;
    if (ns->stall_ns < LX_PROFILE_LONG_HOLD_NS) return;
    p->long_holds++;
    if (p->n_worst == WORST && ns->stall_ns <= p->worst[WORST - 1].hold_ns) return;
    o.hold_ns = ns->stall_ns, o.wait_ns = ns->wait_ns, o.at_s = t->at_s, o.frame = t->frame;
    o.state = t->state, o.cur = t->cur, o.import = t->import;
    if (p->n_worst < WORST) p->n_worst++;
    for (k = p->n_worst - 1; k > 0 && p->worst[k - 1].hold_ns < o.hold_ns; k--) p->worst[k] = p->worst[k - 1];
    p->worst[k] = o;
}

static void record(profile_t* p, const tick_t* t) {
    const native_sample_t* ns = t->hold == HOLD_READ ? t->ns : NULL;
    int fn;
    p->samples++;
    p->ns += t->dt;
    p->missed_ticks += t->missed;
    p->state[t->state]++;
    if (t->state == ST_LIFTED) {
        if ((fn = fn_index(t->cur)) >= 0) p->self[fn]++;
        else p->unmapped++;
    } else if (t->state == ST_IMPORT) {
        p->dropped += !lx_profile_add(p->imports, IMPORT_SLOTS, t->import, 0, 1);
        p->dropped += !lx_profile_add(p->pairs, PAIR_SLOTS, t->import, t->cur, 1);
    } else if (t->state == ST_OTHER_THREAD) {
        p->dropped += !lx_profile_add(p->other, OTHER_SLOTS, t->cur, 0, 1);
    }
    note_hold(p, t);
    if (!ns) return;
    p->native_samples++;
    p->native_bucket[ns->nb]++;
    if (ns->fn >= 0) p->native[ns->fn]++;
    if (ns->nb == NB_HOST) p->dropped += !lx_profile_add(p->host, HOST_SLOTS, ns->host_rva, (uint32_t)t->state, 1);
    if (ns->module >= 0 && ns->module < MAX_MODULES) p->modules[ns->module]++;
    for (unsigned k = 0; k < ns->stack_fns; k++) p->incl[ns->stack_fn[k]]++;
}

static void reset(profile_t* p) {
    uint32_t *self = p->self, *native = p->native, *incl = p->incl;
    memset(p, 0, sizeof *p);
    p->self = self, p->native = native, p->incl = incl;
    if (self) memset(self, 0, s_fn_count * sizeof *self);
    if (native) memset(native, 0, s_fn_count * sizeof *native);
    if (incl) memset(incl, 0, s_fn_count * sizeof *incl);
}

static double share(uint32_t n, uint32_t total) { return total ? 100.0 * n / total : 0.0; }

static double ms_per_frame(const profile_t* p, uint32_t hits, uint64_t frames) {
    return p->samples && frames ? (double)hits * ((double)p->ns / 1e6) / p->samples / (double)frames : 0.0;
}

/* Native samples are one tick in `every`: each stands for the run's time over their count. */
static double native_ms_per_frame(const profile_t* p, uint32_t hits, uint64_t frames) {
    return p->native_samples && frames ? (double)hits * ((double)p->ns / 1e6) / p->native_samples / (double)frames : 0.0;
}

static void appendf(char* line, int* n, const char* fmt, ...) {
    va_list ap;
    int w;
    if (*n >= LINE - 1) return;
    va_start(ap, fmt);
    w = vsnprintf(line + *n, (size_t)(LINE - *n), fmt, ap);
    va_end(ap);
    if (w > 0) *n = *n + w < LINE - 1 ? *n + w : LINE - 1;
}

static const char* import_name(uint32_t thunk) {
    const char* name = thunk ? ht_name(thunk) : NULL;
    return name ? name : "?";
}

static const char* replacement(uint32_t va) {
    int st = lx_overrides_state(va);
    return st == OVERRIDE_INSTALLED ? "native replacement installed" : st >= 0 ? "replacement listed, not installed" : "lifted";
}

static void log_functions(const profile_t* p, const char* when, uint64_t frames) {
    lx_profile_slot_t top[TOP_FUNCTIONS];
    unsigned n_top = lx_profile_top_array(p->self, s_fn_count, top, TOP_FUNCTIONS);
    char line[LINE];
    for (unsigned first = 0; first < n_top; first += 10) {
        int n = 0;
        for (unsigned k = first; k < n_top && k < first + 10; k++) {
            uint32_t i = top[k].a, va = s_vas[i];
            appendf(line, &n, "%s#%u sub_%08X self %.3f ms/frame %.1f%%", k > first ? "; " : "", k + 1, va,
                    ms_per_frame(p, p->self[i], frames), share(p->self[i], p->samples));
            if (p->native_samples)
                appendf(line, &n, ", native %.1f%%, inclusive %u samples %.3f ms/frame %.1f%%", share(p->native[i], p->native_samples),
                        p->incl[i], native_ms_per_frame(p, p->incl[i], frames), share(p->incl[i], p->native_samples));
            appendf(line, &n, " [%s: %s] %s", s_lift116 ? lx_profile_group(va) : "n/a",
                    s_lift116 ? k_ranges[guest_subsystem_range(va)].name : "Build 117 addresses", replacement(va));
        }
        lx_log("profile", "%s, lifted functions by self samples %u-%u: %s", when, first + 1,
               first + 10 < n_top ? first + 10 : n_top, line);
    }
    if (p->native_samples) {
        int n = 0;
        n_top = lx_profile_top_array(p->incl, s_fn_count, top, TOP_INCLUSIVE);
        for (unsigned k = 0; k < n_top; k++)
            appendf(line, &n, "%ssub_%08X %.3f ms/frame %.1f%%", k ? ", " : "", s_vas[top[k].a],
                    native_ms_per_frame(p, top[k].hits, frames), share(top[k].hits, p->native_samples));
        if (n) lx_log("profile", "%s, lifted functions by inclusive samples (native stack): %s", when, line);
    }
}

static void log_groups(const profile_t* p, const char* when, uint64_t frames) {
    const char* name[MAX_GROUPS];
    uint32_t hits[MAX_GROUPS];
    unsigned groups = 0;
    char line[LINE];
    int n = 0;
    if (!s_lift116) {
        lx_log("profile", "%s, work groups: n/a (the subsystem ranges are Build 116 addresses)", when);
        return;
    }
    for (unsigned i = 0; i < s_fn_count; i++) {
        const char* g;
        unsigned k = 0;
        if (!p->self[i]) continue;
        g = lx_profile_group(s_vas[i]);
        while (k < groups && strcmp(name[k], g)) k++;
        if (k == groups) {
            if (groups == MAX_GROUPS) continue;
            name[groups] = g, hits[groups++] = 0;
        }
        hits[k] += p->self[i];
    }
    for (unsigned pass = 0; pass < groups; pass++) {
        unsigned best = pass;
        for (unsigned k = pass + 1; k < groups; k++)
            if (hits[k] > hits[best]) best = k;
        if (best != pass) {
            const char* tn = name[pass];
            uint32_t th = hits[pass];
            name[pass] = name[best], hits[pass] = hits[best];
            name[best] = tn, hits[best] = th;
        }
        appendf(line, &n, "%s%s %.3f ms/frame %.1f%%", pass ? ", " : "", name[pass], ms_per_frame(p, hits[pass], frames),
                share(hits[pass], p->samples));
    }
    appendf(line, &n, "%shost imports %.3f ms/frame %.1f%%", n ? ", " : "", ms_per_frame(p, p->state[ST_IMPORT], frames),
            share(p->state[ST_IMPORT], p->samples));
    lx_log("profile", "%s, main guest thread by work group (self samples; matrix and vertex work is inside geometry): %s", when,
           line);
}

static void log_imports(const profile_t* p, const char* when, uint64_t frames) {
    lx_profile_slot_t top[TOP_IMPORTS > TOP_PAIRS ? TOP_IMPORTS : TOP_PAIRS];
    char line[LINE];
    int n = 0;
    unsigned n_top = lx_profile_top_slots(p->imports, IMPORT_SLOTS, top, TOP_IMPORTS);
    for (unsigned k = 0; k < n_top; k++)
        appendf(line, &n, "%s%s %.3f ms/frame %.1f%%", k ? ", " : "", import_name(top[k].a), ms_per_frame(p, top[k].hits, frames),
                share(top[k].hits, p->samples));
    if (n) lx_log("profile", "%s, host imports: %s", when, line);
    n = 0;
    n_top = lx_profile_top_slots(p->pairs, PAIR_SLOTS, top, TOP_PAIRS);
    for (unsigned k = 0; k < n_top; k++)
        appendf(line, &n, "%s%s from sub_%08X %.3f ms/frame", k ? ", " : "", import_name(top[k].a), top[k].b,
                ms_per_frame(p, top[k].hits, frames));
    if (n) lx_log("profile", "%s, host imports by calling lifted function: %s", when, line);
    n = 0;
    n_top = lx_profile_top_slots(p->other, OTHER_SLOTS, top, TOP_OTHER);
    for (unsigned k = 0; k < n_top; k++)
        appendf(line, &n, "%ssub_%08X %.1f%%", k ? ", " : "", top[k].a, share(top[k].hits, p->samples));
    if (n) lx_log("profile", "%s, other guest threads holding the machine: %s", when, line);
}

#if defined(_WIN32)
static const char* host_kind(const char* name) {
    if (strstr(name, "trampoline") || strstr(name, "ht_invoke") || strstr(name, "spine")) return "import spine";
    if (strstr(name, "x87") || strstr(name, "fpu") || strstr(name, "ftol") || strstr(name, "_fp")) return "floating point";
    if (strstr(name, "dispatch") || strstr(name, "find_entry") || strstr(name, "resolve") || strstr(name, "icall"))
        return "dispatch";
    if (!strncmp(name, "gm_", 3) || strstr(name, "accessible") || strstr(name, "guest_ptr") || strstr(name, "mem"))
        return "memory access";
    return "other host code";
}

static void log_native(const profile_t* p, const char* when, uint64_t frames, int symbols) {
    lx_profile_slot_t top[TOP_HOST];
    char line[LINE], name[128];
    int n = 0;
    unsigned n_top;
    if (!p->native_samples) return;
    for (int b = 0; b < NB_COUNT; b++)
        if (p->native_bucket[b])
            appendf(line, &n, "%s%s %.1f%%", n ? ", " : "", k_native_names[b], share(p->native_bucket[b], p->native_samples));
    lx_log("profile", "%s, main thread instruction pointer (%u samples): %s", when, p->native_samples, line);
    n_top = lx_profile_top_slots(p->host, HOST_SLOTS, top, TOP_HOST);
    for (unsigned first = 0; first < n_top; first += HOST_LINE) {
        const unsigned last = first + HOST_LINE < n_top ? first + HOST_LINE : n_top;
        n = 0;
        for (unsigned k = first; k < last; k++) {
            int named = symbols && host_symbol(top[k].a, name, sizeof name);
            appendf(line, &n, "%sexe+0x%07X%s%s (%s) %.3f ms/frame %.1f%%", k > first ? ", " : "", top[k].a, named ? " " : "",
                    named ? name : "", k_state_names[top[k].b < ST_COUNT ? top[k].b : 0], native_ms_per_frame(p, top[k].hits, frames),
                    share(top[k].hits, p->native_samples));
        }
        if (n) lx_log("profile", "%s, hottest host functions %u-%u (state the guest thread was in): %s", when, first + 1, last, line);
    }
    n = 0;
    if (symbols) {
        static const char* const kinds[] = { "import spine", "floating point", "dispatch", "memory access", "other host code" };
        uint32_t direct[5] = { 0 };
        for (unsigned i = 0; i < HOST_SLOTS; i++) {
            const char* kind;
            if (!p->host[i].hits || p->host[i].b != ST_LIFTED) continue;
            kind = host_symbol(p->host[i].a, name, sizeof name) ? host_kind(name) : "other host code";
            for (unsigned k = 0; k < 5; k++)
                if (!strcmp(kind, kinds[k])) direct[k] += p->host[i].hits;
        }
        n = 0;
        for (unsigned k = 0; k < 5; k++)
            appendf(line, &n, "%s%s %.3f ms/frame %.1f%%", k ? ", " : "", kinds[k], native_ms_per_frame(p, direct[k], frames),
                    share(direct[k], p->native_samples));
        lx_log("profile", "%s, host code run directly by lifted code (not in an import): %s", when, line);
    }
    n = 0;
    for (unsigned m = 0; m < MAX_MODULES; m++)
        if (share(p->modules[m], p->native_samples) >= 0.5)
            appendf(line, &n, "%s%s %.1f%%", n ? ", " : "", module_name(m), share(p->modules[m], p->native_samples));
    if (n) lx_log("profile", "%s, DLLs: %s", when, line);
}

static void log_holds(const profile_t* p, const char* when, uint64_t frames) {
    static const char* const edges[LX_PROFILE_HOLD_BUCKETS] = { "<10 us", "<25 us", "<50 us", "<100 us", "<250 us", "<1 ms", "<5 ms", ">=5 ms" };
    const uint32_t holds = p->native_attempts;
    char line[LINE];
    int n = 0;
    if (!holds && !p->native_skipped && !p->native_away) return;
    for (unsigned b = 0; b < LX_PROFILE_HOLD_BUCKETS; b++) appendf(line, &n, "%s%s %u", b ? ", " : "", edges[b], p->hold_hist[b]);
    lx_log("profile", "%s, guest thread holds (%s): %u tried, %u read, %u failed, %u skipped while shutting down, %u not tried with the machine elsewhere, %u back-offs; "
           "held %.1f us on average, %.1f us at most (context read after %.1f us on average, %.1f us at most), %.3f ms per "
           "frame, %u of 1 ms or more; distribution %s", when, k_mode_names[s_mode], holds, p->native_samples, p->native_failed,
           p->native_skipped, p->native_away, p->backoffs, holds ? p->stall_ns / holds / 1e3 : 0.0, p->stall_max_ns / 1e3,
           holds ? p->wait_ns / holds / 1e3 : 0.0, p->wait_max_ns / 1e3, frames ? p->stall_ns / 1e6 / (double)frames : 0.0,
           p->long_holds, line);
    n = 0;
    for (unsigned k = 0; k < p->n_worst; k++) {
        const outlier_t* o = &p->worst[k];
        appendf(line, &n, "%s%.2f ms (context read after %.2f ms) in %s", k ? "; " : "", o->hold_ns / 1e6, o->wait_ns / 1e6,
                k_state_names[o->state]);
        if (o->state == ST_IMPORT) appendf(line, &n, " %s from sub_%08X", import_name(o->import), o->cur);
        else if (o->state == ST_LIFTED) appendf(line, &n, " sub_%08X", o->cur);
        appendf(line, &n, ", frame %llu at %.1f s", (unsigned long long)o->frame, o->at_s);
    }
    if (n) lx_log("profile", "%s, longest holds: %s", when, line);
}
#endif

static corr_t corr_since(const corr_t* start) {
    corr_t c;
    memcpy(&c, (const void*)&s_corr[0], sizeof c);
    c.frames -= start->frames, c.slow -= start->slow, c.slow_held -= start->slow_held;
    c.slow_ns -= start->slow_ns, c.slow_hold_ns -= start->slow_hold_ns, c.hold_ns -= start->hold_ns;
    return c;
}

static void log_frames(const char* when, const corr_t* c) {
    if (!c->frames) return;
    lx_log("profile", "%s, frames of %lld ms or more: %llu of %llu (%.1f ms), %llu of them with a hold of 1 ms or more; holds "
           "%.2f ms inside them (%.2f%%), %.2f ms over all frames", when, LX_PROFILE_SLOW_FRAME_NS / 1000000,
           (unsigned long long)c->slow, (unsigned long long)c->frames, c->slow_ns / 1e6, (unsigned long long)c->slow_held,
           c->slow_hold_ns / 1e6, c->slow_ns ? 100.0 * (double)c->slow_hold_ns / (double)c->slow_ns : 0.0, c->hold_ns / 1e6);
}

static void log_profile(const profile_t* p, const char* when, uint64_t frames, int symbols, const corr_t* corr) {
    char line[LINE];
    int n = 0;
    if (!p->samples) return;
    for (int s = 0; s < ST_COUNT; s++)
        appendf(line, &n, "%s%s %.1f%% %.3f ms/frame", s ? ", " : "", k_state_names[s], share(p->state[s], p->samples),
                ms_per_frame(p, p->state[s], frames));
    lx_log("profile", "%s: %u samples, one per %.2f ms (%u ticks missed), %.1f s, %llu frames; main guest thread: %s; %u "
           "samples in no listed function, %u past the bounded tables", when, p->samples, (double)p->ns / 1e6 / p->samples,
           p->missed_ticks, (double)p->ns / 1e9, (unsigned long long)frames, line, p->unmapped, p->dropped);
    log_functions(p, when, frames);
    log_groups(p, when, frames);
    log_imports(p, when, frames);
#if defined(_WIN32)
    log_native(p, when, frames, symbols);
    log_holds(p, when, frames);
#else
    (void)symbols;
#endif
    log_frames(when, corr);
}

static void read_published(const lx_thread_t** holder, uint32_t* import, uint32_t* cur) {
    *holder = lx_spine_holder();
    *import = lx_spine_import_in();
    *cur = *(volatile uint32_t*)&g_cur_func;
}

#if defined(_WIN32)
/* A native sample when one is due: never once the run is shutting down, and less often while holds run long. */
static int take_native(tick_t* t, native_sample_t* native, const lx_thread_t** holder) {
    int read;
    if (!s_os_thread || !lx_profile_pace_due(&s_pace)) return HOLD_NONE;
    if (!s_running || lx_shutdown_state() != LX_RUNNING) return HOLD_SKIPPED;
    /* A thread blocked outside the machine is only stopped when the system lets it go: suspending it then waits that long. */
    if (lx_spine_holder() != s_main) return HOLD_AWAY;
    read = native_sample(native, holder, &t->import, &t->cur);
    t->backoff = lx_profile_pace_note(&s_pace, read, native->stall_ns);
    s_hold_cum_ns = s_hold_cum_ns + (int64_t)native->stall_ns;
    if (native->stall_ns >= LX_PROFILE_LONG_HOLD_NS) s_long_cum = s_long_cum + 1u;
    t->ns = native;
    return read ? HOLD_READ : HOLD_FAILED;
}
#endif

static uint32_t sampler(void* unused) {
    int64_t last = jpt_rq_now_ns();
#if defined(_WIN32)
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#else
    void* timer = NULL;
#endif
    (void)unused;
    while (s_running) {
        const lx_thread_t* holder = NULL;
        tick_t t;
#if defined(_WIN32)
        native_sample_t native;
#endif
        int64_t now;
        wait_period(timer);
        if (!s_running) break;
        memset(&t, 0, sizeof t);
#if defined(_WIN32)
        t.hold = take_native(&t, &native, &holder);
        if (t.hold != HOLD_READ)
#endif
            read_published(&holder, &t.import, &t.cur);
        t.state = !holder ? ST_RELEASED : holder != s_main ? ST_OTHER_THREAD : t.import ? ST_IMPORT : ST_LIFTED;
        now = jpt_rq_now_ns();
        t.dt = now - last;
        t.missed = t.dt > TICK_NS + TICK_NS / 2 ? (uint32_t)((t.dt + TICK_NS / 2) / TICK_NS - 1) : 0;
        t.frame = s_frames;
        t.at_s = (double)(now - s_start_ns) / 1e9;
        last = now;
        record(&s_profiles[P_WINDOW], &t);
        record(&s_profiles[P_SESSION], &t);
        if (s_gameplay) record(&s_profiles[P_GAMEPLAY], &t);
        if (s_profiles[P_WINDOW].ns >= WINDOW_NS) {
            const uint64_t frames = s_frames;
            const corr_t window = corr_since(&s_profiles[P_WINDOW].corr_at_start);
            log_profile(&s_profiles[P_WINDOW], "last 10 s", frames - s_profiles[P_WINDOW].frames_at_start, 0, &window);
            reset(&s_profiles[P_WINDOW]);
            s_profiles[P_WINDOW].frames_at_start = frames;
            memcpy(&s_profiles[P_WINDOW].corr_at_start, (const void*)&s_corr[0], sizeof(corr_t));
        }
    }
#if defined(_WIN32)
    if (timer) CloseHandle(timer);
#endif
    return 0;
}

static void release(void) {
    for (int i = 0; i < P_COUNT; i++) {
        free(s_profiles[i].self);
        free(s_profiles[i].native);
        free(s_profiles[i].incl);
        s_profiles[i].self = s_profiles[i].native = s_profiles[i].incl = NULL;
    }
    free(s_vas);
    s_vas = NULL;
    s_fn_count = 0;
#if defined(_WIN32)
    native_stop();
#endif
}

void lx_profile_start(void) {
    lx_table_t tables[MAX_TABLES];
    unsigned ntables, total = 0, unique = 0;
    int native = 0, mode = s_forced_mode >= 0 ? s_forced_mode : lx_profile_mode_parse(getenv("JPT_GUEST_PROFILE"));
    if (s_thread) return;
    release();
    if (mode < 0) {
        lx_log("profile", "JPT_GUEST_PROFILE=%s is not off, light or detailed: light", getenv("JPT_GUEST_PROFILE"));
        mode = LX_PROFILE_LIGHT;
    }
    s_mode = (lx_profile_mode_t)mode;
    if (s_mode == LX_PROFILE_OFF) {
        lx_log("profile", "guest CPU profile off (JPT_GUEST_PROFILE=off)");
        return;
    }
    ntables = lx_spine_tables(tables, MAX_TABLES);
    for (unsigned t = 0; t < ntables; t++) total += (unsigned)tables[t].count;
    if (!total || !(s_vas = (uint32_t*)malloc(total * sizeof *s_vas))) return;
    for (unsigned t = 0; t < ntables; t++)
        for (size_t i = 0; i < tables[t].count; i++) s_vas[unique++] = tables[t].entries[i].va;
    qsort(s_vas, total, sizeof *s_vas, by_u32);
    unique = 0;
    for (unsigned i = 0; i < total; i++)
        if (!unique || s_vas[unique - 1] != s_vas[i]) s_vas[unique++] = s_vas[i];
    s_fn_count = unique;
    for (int i = 0; i < P_COUNT; i++) {
        memset(&s_profiles[i], 0, sizeof s_profiles[i]);
        s_profiles[i].self = (uint32_t*)calloc(s_fn_count, sizeof(uint32_t));
        s_profiles[i].native = (uint32_t*)calloc(s_fn_count, sizeof(uint32_t));
        s_profiles[i].incl = (uint32_t*)calloc(s_fn_count, sizeof(uint32_t));
        if (!s_profiles[i].self || !s_profiles[i].native || !s_profiles[i].incl) {
            release();
            return;
        }
    }
    s_main = lx_thread_current();
    s_lift116 = jpt_active_lift() == JPT_LIFT_116;
    s_frames = s_gameplay_frames = 0;
    s_gameplay = 0;
    memset(s_corr, 0, sizeof s_corr);
    s_hold_cum_ns = 0, s_long_cum = 0;
    s_frame_at = s_frame_hold_at = 0, s_frame_long_at = 0;
    lx_profile_pace_init(&s_pace, s_mode == LX_PROFILE_DETAILED ? 1u : LX_PROFILE_LIGHT_EVERY);
#if defined(_WIN32)
    native = native_start();
    if (!native) native_stop();
#endif
    s_start_ns = jpt_rq_now_ns();
    s_running = 1;
    if (!(s_thread = jpt_thread_create(sampler, NULL))) {
        s_running = 0;
        release();
        return;
    }
    lx_log("profile", "guest CPU profile (%s, JPT_GUEST_PROFILE=off|light|detailed): the main guest thread sampled every %d ms, "
           "%u lifted functions mapped, %s; logged every 10 s and for gameplay and the session at the end of the run",
           k_mode_names[s_mode], LX_PROFILE_TICK_MS, s_fn_count,
           !native ? "published state only (lifted function, import, machine holder; no inclusive samples)"
           : s_mode == LX_PROFILE_DETAILED ? "native instruction pointer and stack read while the thread is held, every sample"
                                           : "native instruction pointer and stack read while the thread is held, one sample in "
                                             "ten, fewer while holds run long");
}

static void add_frame(corr_t* c, int64_t frame_ns, int64_t held_ns, int long_hold) {
    c->frames++;
    c->hold_ns += held_ns;
    if (frame_ns < LX_PROFILE_SLOW_FRAME_NS) return;
    c->slow++;
    c->slow_ns += frame_ns;
    c->slow_hold_ns += held_ns;
    c->slow_held += (uint64_t)long_hold;
}

void lx_profile_frame(int gameplay) {
    int64_t now, hold;
    uint32_t longs;
    s_gameplay = gameplay;
    s_frames++;
    if (gameplay) s_gameplay_frames++;
    if (!s_thread) return;
    now = jpt_rq_now_ns(), hold = s_hold_cum_ns, longs = s_long_cum;
    if (s_frame_at) {
        add_frame(&s_corr[0], now - s_frame_at, hold - s_frame_hold_at, longs != s_frame_long_at);
        if (gameplay) add_frame(&s_corr[1], now - s_frame_at, hold - s_frame_hold_at, longs != s_frame_long_at);
    }
    s_frame_at = now, s_frame_hold_at = hold, s_frame_long_at = longs;
}

void lx_profile_stop(void) {
    static const corr_t zero;
    if (!s_thread) return;
    s_running = 0;
    jpt_thread_destroy(s_thread);
    s_thread = NULL;
    {
        const corr_t gameplay = s_corr[1], session = corr_since(&zero);
        log_profile(&s_profiles[P_GAMEPLAY], "gameplay", s_gameplay_frames, 1, &gameplay);
        log_profile(&s_profiles[P_SESSION], "session", s_frames, 1, &session);
    }
#if defined(_WIN32)
    native_stop();
#endif
}

int lx_profile_last(uint32_t va, lx_profile_counts_t* out) {
    const profile_t* p = &s_profiles[P_SESSION];
    lx_profile_slot_t top;
    int i = s_vas ? fn_index(va) : -1;
    memset(out, 0, sizeof *out);
    if (s_thread || !p->self) return 0;
    out->mode = (int)s_mode;
    out->samples = p->samples;
    out->native_samples = p->native_samples;
    out->native_attempts = p->native_attempts;
    out->native_failed = p->native_failed;
    out->frames = s_corr[0].frames;
    out->slow_frames = s_corr[0].slow;
    for (int s = 0; s < ST_COUNT; s++) out->state[s] = p->state[s];
    if (i >= 0) out->self = p->self[i], out->native = p->native[i], out->inclusive = p->incl[i];
    if (lx_profile_top_slots(p->imports, IMPORT_SLOTS, &top, 1)) out->top_import = top.a;
    return 1;
}
