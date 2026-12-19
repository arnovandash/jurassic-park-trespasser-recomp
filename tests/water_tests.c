/*
 * Byte-exact comparison of the host kernels (water, occlusion) with the lifted functions they replace, which the
 * build copies out of src/recomp/gen (lifted_sub_*) and compiles with the generated code's options.
 * Each case runs both from the same guest state; everything the guest can observe afterwards must be
 * identical: memory, registers, flags, the x87 model, the backedge counter and every yield.
 * On x86 the guest addresses the code uses live in g_window, which the fixed image base puts there; on a 64-bit host the
 * window is mapped at RECOMP_MEM_BASE. --export FILE writes cases for tools/kernel_unicorn.py.
 */
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <sys/mman.h>
#endif
#include "test_profile.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bump_spans.h"
#include "occlusion_kernel.h"
#include "polygon_submit.h"
#include "vertex_shade.h"
#include "water_kernels.h"

void lifted_sub_0060E3F0(void);
void lifted_sub_00559240(void);
void lifted_alt_sub_00559240(void);
void lifted_sub_00638670(void);
void lifted_sub_00630D90(void);
void lifted_alt_sub_0060E3F0(void);
void lifted_alt_sub_00638670(void);
void lifted_alt_sub_00630D90(void);
#ifdef WATER_SPAN_KERNELS
#include "polygon_partition.h"
#include "render_bounds.h"
#include "span_kernels.h"
#include "lift_regions.h"
#include "geometry_kernels.h"
void lifted_sub_0048F760(void);
void lifted_alt_sub_0048F760(void);
void lifted_sub_00633720(void);
void lifted_alt_sub_00633720(void);
void plain_memory_wait(void);
void lifted_region_0053A6C9(void);
void lifted_alt_region_0053A6C9(void);
void lifted_region_0055C933(void);
void lifted_alt_region_0055C933(void);
void lifted_region_0055CAC4(void);
void lifted_alt_region_0055CAC4(void);
void lifted_region_0055DB7A(void);
void lifted_alt_region_0055DB7A(void);
void lifted_region_0055904E(void);
void lifted_alt_region_0055904E(void);
void lifted_region_0055B931(void);
void lifted_alt_region_0055B931(void);
void lifted_sub_0053A4A0(void);
void lifted_alt_sub_0053A4A0(void);
void lifted_sub_0055DD20(void);
void lifted_alt_sub_0055DD20(void);
void lifted_sub_0063DC60(void);
void lifted_sub_0063DA50(void);
void lifted_sub_0063F360(void);
void lifted_sub_0063F5E0(void);
void lifted_sub_00640FE0(void);
void lifted_alt_sub_0063DC60(void);
void lifted_alt_sub_0063DA50(void);
void lifted_alt_sub_0063F360(void);
void lifted_alt_sub_0063F5E0(void);
void lifted_alt_sub_00640FE0(void);
void sub_0052B250(void);
void sub_0052B340(void);
void sub_0052B3B0(void);
#include "polygon_sort.h"

/* The CRT's atexit, which a Gouraud walker calls once to register its exit handler: a cdecl return. */
void sub_00626B57(void) {
    g_eax = 0;
    g_esp += 4;
}
#endif

uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp;
double g_st[8];
int g_fp_top;
#ifdef RECOMP_X87_RING
double g_stbuf[X87_RING], *g_stp = g_stbuf + X87_RING / 2;
int64_t g_sti64buf[X87_RING], *g_sti64p = g_sti64buf + X87_RING / 2;
void recomp_x87_recentre(void) {
    double v[8];
    int64_t w[8];
    memcpy(v, g_stp, sizeof v), memcpy(w, g_sti64p, sizeof w);
    g_stp = g_stbuf + X87_RING / 2, g_sti64p = g_sti64buf + X87_RING / 2;
    memcpy(g_stp, v, sizeof v), memcpy(g_sti64p, w, sizeof w);
}
#define X87_TOP g_stp
#define X87_TOP_I64 g_sti64p
#else
#define X87_TOP g_st
#define X87_TOP_I64 g_st_i64
#endif
uint16_t g_fpu_cw;
uint32_t g_cur_func;
uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE], g_icall_trace_idx, g_icall_count;
static void stub_set_render_state(void);
static void stub_draw_primitive(void);
static void stub_set_stage_state(void);
static void stub_ftol(void);
#define FAKE_SET_RENDER_STATE 0x7E000058u
#define FAKE_DRAW_PRIMITIVE 0x7E000070u
#define FAKE_SET_STAGE_STATE 0x7E0000A0u
#define FAKE_FTOL 0x7E000100u
#ifdef RECOMP_ICALL_SITE_RANGE
uint32_t g_recomp_site_lo, g_recomp_site_hi, g_recomp_fixed_lo, g_recomp_fixed_span;
#endif

#define G(va) ((void*)ADDR(va))
#ifndef WATER_QUICK_DEFAULT
#define WATER_QUICK_DEFAULT 0
#endif
static FILE* g_export;
static int g_export_kind = -1;

#ifdef WATER_SPAN_KERNELS
static recomp_func_t walk_lookup(uint32_t va);
#endif

recomp_func_t recomp_lookup(uint32_t va) {
    switch (va) {
    case FAKE_SET_RENDER_STATE: return stub_set_render_state;
    case FAKE_DRAW_PRIMITIVE: return stub_draw_primitive;
    case FAKE_SET_STAGE_STATE: return stub_set_stage_state;
    case FAKE_FTOL: return stub_ftol;
#ifdef WATER_SPAN_KERNELS
    case 0x00633720u: return lifted_sub_00633720;
    case 0x00633721u: return lifted_sub_00633720; /* a camera the terrain region does not stand for */
    default: return walk_lookup(va);
#endif
    }
    return NULL;
}
recomp_func_t recomp_lookup_manual(uint32_t va) {
    (void)va;
    return NULL;
}
recomp_func_t recomp_lookup_import(uint32_t va) {
    (void)va;
    return NULL;
}

#ifdef WATER_SPAN_KERNELS
#define REGION_LO 0x0063B000u /* the SelfMod section: the span walkers patch their own immediates */
#else
#define REGION_LO 0x00640000u
#endif
#define REGION_HI 0x00810000u
#define ARENA 0x00760000u
#define ARENA_END 0x007F0000u
#define STACK_TOP 0x0080F000u
#define DAMPING 0x006474D4u
#define NUMERATOR 0x00647B54u
#define INV_SQRT 0x006715A4u
#define ALPHA_OFFSET 0x0073F708u
#define ALPHA_SCALE 0x0073F70Cu
#define ALPHA_TABLE 0x0073F710u
#define ALPHA_ENTRIES 0x8000u
#define EPSILON_ON 0x0066CC98u
#define EPSILON_VALUE 0x00651C20u
#define EPSILON_USED 0x00741110u
#define OCCLUDED_COUNT 0x007410F8u
#define VISIBLE_COUNT 0x007410FCu
#define P_DEVICE 0x006D0E9Cu
#define P_WRAP_U 0x006D2108u
#define P_WRAP_V 0x006D2109u
#define P_FOG_SENT 0x006D2101u
#define P_SHADE_SENT 0x006D2103u
#define P_SPECULAR_SENT 0x006D2104u
#define P_FOG_ENTRIES 0x00732874u
#define P_FOG_TABLE 0x00732878u
#define P_OFFSET_X 0x007382B8u
#define P_OFFSET_Y 0x007382BCu
#define P_FTOL_IMPORT 0x00645290u
#define P_MODE_TABLE 0x00559C5Cu /* the address-mode switch's jump table, in .text */
/* The vertex fan, the calls' arguments and saved registers: below the stack pointer the function returns with. */
#define DEAD_STACK (STACK_TOP - 0x8000u)

#ifdef RECOMP_FLAT_MEMORY
static uint8_t g_window[0x600000];

static int map_window(void) {
    uintptr_t lo = (uintptr_t)g_window, hi = lo + sizeof g_window;
    if (lo <= P_MODE_TABLE && hi >= REGION_HI) return 1;
    printf("guest window 0x%08X-0x%08X does not cover 0x%08X-0x%08X: link at /BASE:0x00400000 /FIXED\n", (unsigned)lo,
           (unsigned)hi, REGION_LO, REGION_HI);
    return 0;
}
#else
#define WINDOW_LO 0x00500000u

static int map_window(void) {
    void* at = G(WINDOW_LO);
#ifdef _WIN32
    void* window = VirtualAlloc(at, REGION_HI - WINDOW_LO, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    void* window = mmap(at, REGION_HI - WINDOW_LO, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (window == MAP_FAILED) window = NULL;
#endif
    if (window == at) return 1;
    printf("the guest window could not be mapped\n");
    return 0;
}
#endif
static uint8_t g_initial[REGION_HI - REGION_LO];
static uint8_t g_after[REGION_HI - REGION_LO];

typedef struct {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi, cur_func;
} yield_t;

typedef struct {
    uint32_t regs[8], flags[4], cur_func, backedges, alias;
    double st[8];
    int64_t st_i64[8];
    int fp_top, x87_position;
    uint16_t cw;
    unsigned yields;
    yield_t yield[64];
} machine_t;

static machine_t g_run;
static uint64_t g_rng = 0x9E3779B97F4A7C15ull;

static uint32_t rnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}

static uint32_t rnd_below(uint32_t n) { return n ? rnd() % n : 0; }

static float rnd_range(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xFFFFFF) / 16777216.0f; }

static float as_float(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

/* Inputs: ordinary values; with finite extremes also zero, negative zero, denormals, FLT_MAX and the
 * smallest normal; with non-finite ones also infinities and NaNs. */
enum { ORDINARY, FINITE_EXTREMES, NON_FINITE };

static float rnd_float(float lo, float hi, int extremes) {
    static const uint32_t special[] = { 0x00000000u, 0x80000000u, 0x00000001u, 0x807FFFFFu, 0x7F7FFFFFu,
                                        0x00800000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC00001u };
    unsigned finite = 6, all = sizeof special / sizeof special[0];
    if (extremes != ORDINARY && rnd_below(64) == 0)
        return as_float(special[rnd_below(extremes == NON_FINITE ? all : finite)]);
    return rnd_range(lo, hi);
}

/* Divisors stay ordinary unless the group allows non-finite results. */
static float rnd_divisor(float lo, float hi, int extremes) {
    return rnd_float(lo, hi, extremes == NON_FINITE ? NON_FINITE : ORDINARY);
}

static void put32(uint32_t va, uint32_t v) { memcpy(G(va), &v, 4); }
static void putf(uint32_t va, float v) { memcpy(G(va), &v, 4); }

static uint32_t get32(uint32_t va) {
    uint32_t v;
    memcpy(&v, G(va), 4);
    return v;
}

/* Calls the polygon code makes through the device, logged in guest memory (so compared): arguments, registers and
 * flags at the call, and DrawPrimitive's vertices. */
static uint32_t g_log_base, g_log_at, g_log_end;
static void log32(uint32_t v) {
    if (g_log_at + 4 > g_log_end) return;
    put32(g_log_at, v);
    g_log_at += 4;
}

static void log_call(uint32_t kind, int args) {
    log32(kind);
    log32(g_eax), log32(g_ecx), log32(g_edx), log32(g_ebx), log32(g_esp), log32(g_ebp), log32(g_esi), log32(g_edi);
    if (g_export) {
        log32(recomp_eflags(g_flag_k, g_flag_a, g_flag_b, g_flag_cf, 1) & 0x8C5u);
        log32(0), log32(0), log32(0), log32(0);
    } else {
        log32(g_flag_k), log32(g_flag_a), log32(g_flag_b), log32(g_flag_cf), log32(g_cur_func);
    }
    for (int i = 0; i < args; i++) log32(get32(g_esp + 4 + 4 * i));
}

static void stub_return(uint32_t kind, int args) {
    g_eax = 0x5EED0000u ^ (kind << 8) ^ g_log_at;
    g_ecx = 0xC0C00000u ^ g_log_at;
    g_edx = 0xD0D00000u ^ g_log_at;
    g_esp += 4 + 4 * args;
}

static void stub_set_render_state(void) {
    log_call(1, 3);
    stub_return(1, 3);
}

static void stub_set_stage_state(void) {
    log_call(2, 4);
    stub_return(2, 4);
}

static int g_shade_expands = 1;

/* Logged specular words: in a shaded case their fog alpha may be one step from the original's, expanded by the consumer or
 * by the kernel's own fallback. */
static uint32_t g_fog_words[1024], g_fog_word_count;
static unsigned long long g_fog_steps;

static void stub_draw_primitive(void) {
    uint32_t verts = get32(g_esp + 16), n = get32(g_esp + 20);
    /* A shaded draw gets the colours its consumer computes before the vertices are compared. */
    const int shaded = vertex_shade_take(verts, n) && g_shade_expands;
    if (shaded) vertex_shade_expand(G(verts), n);
    log_call(3, 6);
    for (uint32_t i = 0; i < n && i < 256 && g_fog_word_count < 1024; i++)
        g_fog_words[g_fog_word_count++] = g_log_at + (i * 8 + 5) * 4;
    for (uint32_t i = 0; i < n * 8 && i < 256 * 8; i++) log32(get32(verts + i * 4));
    stub_return(3, 6);
}

/* msvcrt's _ftol as native32 runs it. */
static void stub_ftol(void) {
    int64_t q = fp_st0_to_i64(RECOMP_X87_ST(0), X87_TOP_I64[0], 0x0C7F);
    (void)RECOMP_X87_POP();
    g_eax = (uint32_t)q;
    g_edx = (uint32_t)((uint64_t)q >> 32);
    g_esp += 4;
}

/* The material's lighting table, allocated on first use. */
void sub_0050C9C0(void) {
    uint32_t self = g_ecx;
    log_call(4, 0);
    if (!get32(self + 0x54)) put32(self + 0x54, 0x7A000000u | (g_log_at & 0xFFFFu));
    g_eax = get32(self + 0x54);
    g_esp += 4;
}

static uint32_t g_arena;
static uint32_t alloc(uint32_t bytes) {
    uint32_t at = (g_arena + 15) & ~15u;
    g_arena = at + bytes;
    if (g_arena > ARENA_END) {
        fprintf(stderr, "arena exhausted\n");
        exit(2);
    }
    return at;
}

static void record_yield(void) {
    yield_t* y;
    if (g_run.yields < 64) {
        y = &g_run.yield[g_run.yields];
        y->eax = g_eax, y->ecx = g_ecx, y->edx = g_edx, y->ebx = g_ebx;
        y->esp = g_esp, y->ebp = g_ebp, y->esi = g_esi, y->edi = g_edi, y->cur_func = g_cur_func;
    }
    g_run.yields++;
}

typedef struct {
    uint32_t regs[8], flags[4], backedges, cur_func;
    double st[8];
    int64_t st_i64[8];
    int fp_top;
    uint16_t cw;
    int hook;
} start_t;

static void random_start(start_t* s, int hook) {
    for (int i = 0; i < 8; i++) s->regs[i] = rnd();
    s->regs[4] = STACK_TOP;
    for (int i = 0; i < 4; i++) s->flags[i] = rnd();
    for (int i = 0; i < 8; i++) {
        uint64_t b = ((uint64_t)rnd() << 32) | rnd();
        memcpy(&s->st[i], &b, 8);
        s->st_i64[i] = (int64_t)(((uint64_t)rnd() << 32) | rnd());
    }
    s->fp_top = (int)rnd_below(8);
    s->backedges = hook && rnd_below(2) ? 0x10000u - rnd_below(600) : rnd_below(0x8000);
    s->cur_func = rnd();
    s->hook = hook;
}

static void enter(const start_t* s) {
    memcpy(G(REGION_LO), g_initial, sizeof g_initial);
    g_eax = s->regs[0], g_ecx = s->regs[1], g_edx = s->regs[2], g_ebx = s->regs[3];
    g_esp = s->regs[4], g_ebp = s->regs[5], g_esi = s->regs[6], g_edi = s->regs[7];
    g_flag_k = s->flags[0], g_flag_a = s->flags[1], g_flag_b = s->flags[2], g_flag_cf = s->flags[3];
#ifdef RECOMP_X87_RING
    g_stp = g_stbuf + X87_RING / 2, g_sti64p = g_sti64buf + X87_RING / 2;
#endif
    memcpy(X87_TOP, s->st, sizeof s->st);
    memcpy(X87_TOP_I64, s->st_i64, sizeof s->st_i64);
    g_fp_top = s->fp_top;
    g_fpu_cw = s->cw;
    g_backedges = s->backedges;
    g_cur_func = s->cur_func;
    g_alias_entry = 0;
    recomp_yield_hook = s->hook ? record_yield : NULL;
    memset(&g_run, 0, sizeof g_run);
    g_log_at = g_log_base;
}

static void leave(machine_t* m) {
    uint32_t regs[8] = { g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi };
    unsigned yields = g_run.yields;
    yield_t yield[64];
    memcpy(yield, g_run.yield, sizeof yield);
    memset(m, 0, sizeof *m);
    memcpy(m->regs, regs, sizeof regs);
    m->flags[0] = g_flag_k, m->flags[1] = g_flag_a, m->flags[2] = g_flag_b, m->flags[3] = g_flag_cf;
    m->cur_func = g_cur_func;
    m->backedges = g_backedges;
    m->alias = g_alias_entry;
    memcpy(m->st, X87_TOP, sizeof m->st);
    memcpy(m->st_i64, X87_TOP_I64, sizeof m->st_i64);
    m->fp_top = g_fp_top;
#ifdef RECOMP_X87_RING
    m->x87_position = (int)(g_stp - g_stbuf);
#endif
    m->cw = g_fpu_cw;
    m->yields = yields;
    memcpy(m->yield, yield, sizeof yield);
}

enum { SAME, NAN_PAYLOAD, DIFFERENT };

typedef struct {
    unsigned long same, nan_payload, different;
} tally_t;

/* [0] finite inputs, where the lifted code has one answer; [1] inputs with infinities or NaNs. */
static tally_t g_kernel[2], g_compiler[2];
static int g_non_finite;
static uint8_t g_alt[REGION_HI - REGION_LO];

static int is_nan(uint32_t x) { return (x & 0x7F800000u) == 0x7F800000u && (x & 0x007FFFFFu); }

/* Memory the function leaves below the stack pointer is dead: only compared when g_dead_hi is 0. */
static uint32_t g_dead_lo, g_dead_hi;
static int dead(size_t i) { return REGION_LO + i >= g_dead_lo && REGION_LO + i < g_dead_hi; }

static void run(recomp_func_t f, const start_t* s, machine_t* m, uint8_t* memory) {
    enter(s);
    f();
    leave(m);
    if (memory) memcpy(memory, G(REGION_LO), REGION_HI - REGION_LO);
}

/* NAN_PAYLOAD: the machines agree and every differing word is a NaN in both, only its payload or sign
 * differs: which NaN operand an SSE2 operation returns follows the operand order the C compiler chose. */
static int g_contract;

/* Contract-only comparison for a function whose callers leave eax, ecx, edx, the flags and the x87 values unread and
 * that the host runs without the lifted sort's backedges: the registers it preserves, the stack pointer, the x87
 * position, the stable entry and memory are compared. */
static void mask_contract(machine_t* m) {
    m->regs[0] = m->regs[1] = m->regs[2] = 0;
    memset(m->flags, 0, sizeof m->flags);
    memset(m->st, 0, sizeof m->st), memset(m->st_i64, 0, sizeof m->st_i64);
    m->backedges = 0, m->yields = 0;
    memset(m->yield, 0, sizeof m->yield);
}

static int g_fog_tolerance;

static int fog_step(uint32_t va, uint32_t x, uint32_t y) {
    const int d = (int)(x >> 24) - (int)(y >> 24);
    if (!g_fog_tolerance || (x ^ y) & 0x00FFFFFFu || d < -1 || d > 1) return 0;
    for (uint32_t i = 0; i < g_fog_word_count; i++)
        if (g_fog_words[i] == va) return 1;
    return 0;
}

static int classify(const machine_t* a, const uint8_t* ma, const machine_t* b, const uint8_t* mb) {
    int nan = 0;
    if (g_contract) {
        machine_t x = *a, y = *b;
        mask_contract(&x), mask_contract(&y);
        if (memcmp(&x, &y, sizeof x)) return DIFFERENT;
    } else if (memcmp(a, b, sizeof *a)) return DIFFERENT;
    for (size_t i = 0; i < REGION_HI - REGION_LO; i += 4) {
        uint32_t x, y;
        memcpy(&x, ma + i, 4);
        memcpy(&y, mb + i, 4);
        if (x == y || dead(i)) continue;
        if (fog_step((uint32_t)(REGION_LO + i), x, y)) {
            g_fog_steps++;
            continue;
        }
        if (!is_nan(x) || !is_nan(y)) return DIFFERENT;
        nan = 1;
    }
    return nan ? NAN_PAYLOAD : SAME;
}

static void tally(tally_t* t, int result) {
    if (result == SAME) t->same++;
    else if (result == NAN_PAYLOAD) t->nan_payload++;
    else t->different++;
}

static void report(const char* what, unsigned long n, const machine_t* a, const uint8_t* ma, const machine_t* b,
                   const uint8_t* mb) {
    static unsigned reported;
    if (reported++ >= 10) return;
    printf("FAIL %s case %lu:", what, n);
    for (size_t i = 0; i < REGION_HI - REGION_LO; i += 4) {
        uint32_t x, y;
        memcpy(&x, ma + i, 4);
        memcpy(&y, mb + i, 4);
        if (x != y && !dead(i) && !fog_step((uint32_t)(REGION_LO + i), x, y)) {
            printf(" memory at 0x%08X: lifted %08X, kernel %08X;", (unsigned)(REGION_LO + i), x, y);
            break;
        }
    }
    for (int i = 0; i < 8; i++)
        if (a->regs[i] != b->regs[i]) printf(" reg%d %08X/%08X", i, a->regs[i], b->regs[i]);
    for (int i = 0; i < 4; i++)
        if (a->flags[i] != b->flags[i]) printf(" flag%d %08X/%08X", i, a->flags[i], b->flags[i]);
    if (memcmp(a->st, b->st, sizeof a->st) || memcmp(a->st_i64, b->st_i64, sizeof a->st_i64) || a->fp_top != b->fp_top ||
        a->x87_position != b->x87_position)
        printf(" x87 state");
    if (a->backedges != b->backedges || a->yields != b->yields || memcmp(a->yield, b->yield, sizeof a->yield))
        printf(" backedges %u/%u yields %u/%u", a->backedges, b->backedges, a->yields, b->yields);
    for (unsigned y = 0; y < a->yields && y < 64; y++) {
        static const char* const names[] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi", "func" };
        const uint32_t* x = (const uint32_t*)&a->yield[y];
        const uint32_t* z = (const uint32_t*)&b->yield[y];
        for (unsigned r = 0; r < 9; r++)
            if (x[r] != z[r]) printf(" yield %u %s %08X/%08X", y, names[r], x[r], z[r]);
    }
    if (a->cur_func != b->cur_func) printf(" g_cur_func %08X/%08X", a->cur_func, b->cur_func);
    printf("\n");
}

static void put_runs(const uint8_t* now, const uint8_t* before) {
    size_t i = 0, size = REGION_HI - REGION_LO;
    while (i < size) {
        size_t start, end;
        uint32_t head[2];
        if (now[i] == before[i]) {
            i++;
            continue;
        }
        start = end = i;
        while (i < size && i - end < 16) {
            if (now[i] != before[i]) end = i;
            i++;
        }
        head[0] = (uint32_t)start, head[1] = (uint32_t)(end - start + 1);
        fwrite(head, 4, 2, g_export);
        fwrite(now + start, 1, head[1], g_export);
        i = end + 1;
    }
    {
        const uint32_t done[2] = { 0, 0 };
        fwrite(done, 4, 2, g_export);
    }
}

/* One case for tools/kernel_unicorn.py: the start, and what the lifted code left (the kernel's was compared with it). */
static void export_case(uint32_t kind, const start_t* s, const machine_t* after) {
    static uint8_t previous[REGION_HI - REGION_LO];
    uint32_t head[24] = { 0x45534143u, kind };
    memcpy(head + 2, s->regs, 32);
    head[10] = s->cw, head[11] = g_dead_lo, head[12] = g_dead_hi;
    memcpy(head + 13, after->regs, 32);
    head[21] = recomp_eflags(after->flags[0], after->flags[1], after->flags[2], after->flags[3], 1);
    head[22] = g_log_base, head[23] = g_log_end;
    fwrite(head, 4, 24, g_export);
    put_runs(g_initial, previous);
    put_runs(g_after, g_initial);
    memcpy(previous, g_initial, sizeof previous);
}

/* A shaded polygon leaves its words, not its colours and fog, in the scratch eax a yield inside the loop publishes. */
static int g_shaded_scratch;

static void compare(const char* what, unsigned long n, recomp_func_t lifted, recomp_func_t lifted_alt,
                    recomp_func_t kernel, const start_t* s) {
    static machine_t a, b, c;
    int result;
    run(lifted, s, &a, g_after);
    if (g_export && !g_non_finite) {
        const uint32_t kind = g_export_kind >= 0 ? (uint32_t)g_export_kind : !strcmp(what, "water_rows") ? 0
                              : !strcmp(what, "water_wave_step") ? 1 : !strcmp(what, "occlusion_test") ? 2 : 3;
        export_case(kind, s, &a);
    }
    run(lifted_alt, s, &c, g_alt);
    g_fog_word_count = 0;
    run(kernel, s, &b, NULL);
    for (unsigned y = 0; g_shaded_scratch && y < b.yields && y < 64; y++) b.yield[y].eax = a.yield[y].eax;
    tally(&g_compiler[g_non_finite], classify(&a, g_after, &c, g_alt));
    g_fog_tolerance = g_shaded_scratch;
    result = classify(&a, g_after, &b, (const uint8_t*)G(REGION_LO));
    tally(&g_kernel[g_non_finite], result);
    if (result != SAME && !g_non_finite) report(what, n, &a, g_after, &b, (const uint8_t*)G(REGION_LO));
    g_fog_tolerance = 0;
    if (result == DIFFERENT && g_non_finite && getenv("WATER_NAN_DETAIL")) {
        const uint8_t* mb = (const uint8_t*)G(REGION_LO);
        unsigned words = 0;
        size_t first = 0;
        for (size_t i = 0; i < REGION_HI - REGION_LO; i += 4) {
            uint32_t x, y;
            memcpy(&x, g_after + i, 4);
            memcpy(&y, mb + i, 4);
            if (x == y || dead(i) || (is_nan(x) && is_nan(y))) continue;
            if (!words++) first = i;
        }
        printf("NaN beyond payload, %s case %lu: %u words", what, n, words);
        if (words) {
            uint32_t x, y;
            memcpy(&x, g_after + first, 4);
            memcpy(&y, mb + first, 4);
            printf(", first at 0x%08X lifted %08X kernel %08X", (unsigned)(REGION_LO + first), x, y);
        }
        for (int r = 0; r < 8; r++)
            if (a.regs[r] != b.regs[r]) printf(", reg%d %08X/%08X", r, a.regs[r], b.regs[r]);
        for (int f = 0; f < 4; f++)
            if (a.flags[f] != b.flags[f]) printf(", flag%d %08X/%08X", f, a.flags[f], b.flags[f]);
        if (memcmp(a.st, b.st, sizeof a.st) || memcmp(a.st_i64, b.st_i64, sizeof a.st_i64)) printf(", x87 values");
        printf("\n");
    }
    if (result == NAN_PAYLOAD && getenv("WATER_NAN_DETAIL")) {
        const uint8_t* mb = (const uint8_t*)G(REGION_LO);
        for (size_t i = 0; i < REGION_HI - REGION_LO; i += 4)
            if (memcmp(g_after + i, mb + i, 4)) {
                uint32_t x, y;
                memcpy(&x, g_after + i, 4);
                memcpy(&y, mb + i, 4);
                printf("NaN %s case %lu at 0x%08X: lifted %08X kernel %08X\n", what, n, (unsigned)(REGION_LO + i), x, y);
                break;
            }
    }
}

static const uint16_t k_control_words[] = { 0x0F7F, 0x027F, 0x067F, 0x0A7F };

static void shared_tables(int realistic) {
    for (uint32_t i = 0; i < 4096; i++) put32(INV_SQRT + i * 4, realistic ? rnd() & 0x007FFFFFu : rnd());
    for (uint32_t i = 0; i < ALPHA_ENTRIES; i++) *(uint16_t*)G(ALPHA_TABLE + i * 2) = (uint16_t)rnd();
}

/* One CEntityWater row call: the node, its CSimWaveVar2D, heights, spans, the texture row, the arguments. */
static void rows_case(unsigned long n, int extremes, int hook, int width_max) {
    g_non_finite = extremes == NON_FINITE;
    uint32_t width = 3 + rnd_below((uint32_t)width_max), rows = 3 + rnd_below(12), stride = width + rnd_below(3);
    uint32_t pitch = rnd_below(4) ? stride : stride + rnd_below(5);
    uint32_t heights, spans, sim, node, dest, row;
    start_t s;
    g_arena = ARENA;
    heights = alloc((rows + 2) * (pitch > stride ? pitch : stride) * 4 + 64);
    for (uint32_t i = 0; i < (rows + 2) * (pitch > stride ? pitch : stride) + 16; i++)
        putf(heights + i * 4, rnd_float(-4.0f, 4.0f, extremes));
    spans = alloc(rows * 8);
    for (uint32_t r = 0; r < rows; r++) {
        int32_t first = (int32_t)rnd_below(width + 6) - 2, last = first + (int32_t)rnd_below(width + 6) - 4;
        put32(spans + r * 8, (uint32_t)first);
        put32(spans + r * 8 + 4, (uint32_t)last);
    }
    sim = alloc(0x100);
    for (uint32_t i = 0; i < 0x100; i += 4) put32(sim + i, rnd());
    putf(sim + 0x18, rnd_float(0.05f, 2.0f, extremes));
    putf(sim + 0x2C, rnd_float(0.05f, 2.0f, extremes));
    put32(sim + 0x38, width + 2 - rnd_below(3));
    put32(sim + 0x3C, stride);
    put32(sim + 0x44, heights);
    put32(sim + 0x50, pitch);
    put32(sim + 0x98, spans);
    node = alloc(16);
    put32(node, sim);
    dest = alloc((width + 16) * 2);
    for (uint32_t i = 0; i < width + 16; i++) *(uint16_t*)G(dest + i * 2) = (uint16_t)rnd();
    row = rnd_below(rows);
    putf(ALPHA_OFFSET, extremes == NON_FINITE && rnd_below(40) == 0 ? as_float(0x7FC00000u) : rnd_range(-3.0f, 3.0f));
    putf(ALPHA_SCALE, extremes == NON_FINITE && rnd_below(40) == 0 ? as_float(0x7F800000u) : rnd_range(-5000.0f, 5000.0f));
    if (extremes == ORDINARY) {
        putf(ALPHA_OFFSET, 1.0f);
        putf(ALPHA_SCALE, rnd_range(1.0f, 30.0f));
    }
    for (uint32_t i = 0; i < 16; i++) put32(STACK_TOP - 0x100 + i * 4, rnd());
    put32(STACK_TOP, RECOMP_RETADDR);
    put32(STACK_TOP + 4, rnd());
    put32(STACK_TOP + 8, dest + 2);
    put32(STACK_TOP + 0xC, row);
    putf(STACK_TOP + 0x10, rnd_float(-50.0f, 50.0f, extremes));
    putf(STACK_TOP + 0x14, rnd_float(-1.0f, 1.0f, extremes));
    putf(STACK_TOP + 0x18, rnd_float(-1.0f, 1.0f, extremes));
    for (uint32_t i = 0x1C; i <= 0x28; i += 4) put32(STACK_TOP + i, rnd());
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.regs[1] = node;
    s.cw = k_control_words[rnd_below(4)];
    compare("water_rows", n, lifted_sub_0060E3F0, lifted_alt_sub_0060E3F0, water_rows, &s);
}

/* One CSimWaveVar2D step: amplitudes, previous amplitudes (sometimes the same buffer), coefficients. */
static void wave_case(unsigned long n, int extremes, int hook, int width_max) {
    g_non_finite = extremes == NON_FINITE;
    uint32_t width = 3 + rnd_below((uint32_t)width_max), rows = 1 + rnd_below(10), stride = width + 2;
    uint32_t cells = (rows + 4) * stride, amp, prev, coef, spans, sim;
    int32_t first_row = 1 + (int32_t)rnd_below(2), last_row = first_row + (int32_t)rnd_below(rows + 1) - 1;
    start_t s;
    g_arena = ARENA;
    amp = alloc(cells * 4 + 32) + 16;
    prev = rnd_below(8) == 0 ? amp : alloc(cells * 4 + 32) + 16;
    coef = alloc(cells * 4 + 32) + 16;
    for (uint32_t i = 0; i < cells; i++) {
        putf(amp + i * 4, rnd_float(-2.0f, 2.0f, extremes));
        if (prev != amp) putf(prev + i * 4, rnd_float(-2.0f, 2.0f, extremes));
        putf(coef + i * 4, rnd_float(0.0f, 1.0f, extremes));
    }
    spans = alloc((rows + 4) * 8);
    for (uint32_t r = 0; r < rows + 4; r++) {
        int32_t first = 1 + (int32_t)rnd_below(width), last = first + (int32_t)rnd_below(width) - 2;
        if (last > (int32_t)width) last = (int32_t)width;
        put32(spans + r * 8, (uint32_t)first);
        put32(spans + r * 8 + 4, (uint32_t)last);
    }
    sim = alloc(0x100);
    for (uint32_t i = 0; i < 0x100; i += 4) put32(sim + i, rnd());
    putf(sim + 0x08, rnd_float(0.0f, 3.0f, extremes));
    putf(sim + 0x0C, rnd_float(0.0f, 1.0f, extremes));
    putf(sim + 0x20, rnd_divisor(0.01f, 1.0f, extremes));
    put32(sim + 0x44, amp);
    put32(sim + 0x50, stride);
    put32(sim + 0x58, prev);
    put32(sim + 0x7C, coef);
    put32(sim + 0x8C, (uint32_t)first_row);
    put32(sim + 0x90, (uint32_t)last_row);
    put32(sim + 0x98, spans);
    putf(DAMPING, rnd_float(0.1f, 2.0f, extremes));
    putf(NUMERATOR, rnd_float(0.5f, 4.0f, extremes));
    for (uint32_t i = 0; i < 16; i++) put32(STACK_TOP - 0x100 + i * 4, rnd());
    put32(STACK_TOP, RECOMP_RETADDR);
    putf(STACK_TOP + 4, rnd_divisor(0.001f, 0.1f, extremes));
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.regs[1] = sim;
    s.cw = k_control_words[rnd_below(4)];
    compare("water_wave_step", n, lifted_sub_00638670, lifted_alt_sub_00638670, water_wave_step, &s);
}

/* An occluder set and a point array: planes either random or placed just behind every point (the result then
 * hangs on the last rounding, the epsilon and the sign of zero), so both answers come up. */
static unsigned long g_occluded, g_visible;

static uint32_t occluder_planes(uint32_t data, uint32_t points, uint32_t planes, int extremes) {
    uint32_t table = alloc(planes * 16 + 16);
    for (uint32_t p = 0; p < planes; p++) {
        float nx = rnd_float(-1.0f, 1.0f, extremes), ny = rnd_float(-1.0f, 1.0f, extremes),
              nz = rnd_float(-1.0f, 1.0f, extremes), d = rnd_float(-40.0f, 10.0f, extremes);
        if (rnd_below(3)) {
            float most = -1e30f;
            for (uint32_t i = 0; i < points; i++) {
                float px, py, pz, dot;
                memcpy(&px, G(data + i * 12), 4);
                memcpy(&py, G(data + i * 12 + 4), 4);
                memcpy(&pz, G(data + i * 12 + 8), 4);
                dot = nz * pz + ny * py + nx * px;
                if (dot > most) most = dot;
            }
            d = -most - (rnd_below(4) ? rnd_range(0.0f, 0.5f) : 0.0f);
        }
        putf(table + p * 16, nx);
        putf(table + p * 16 + 4, ny);
        putf(table + p * 16 + 8, nz);
        putf(table + p * 16 + 12, d);
    }
    return table;
}

static void occlusion_setup(uint32_t occluders, uint32_t points, uint32_t planes_max, int extremes, int empty) {
    uint32_t data, array, items, set;
    g_arena = ARENA;
    data = alloc(points * 12 + 16);
    for (uint32_t i = 0; i < points * 3; i++) putf(data + i * 4, rnd_float(-10.0f, 10.0f, extremes));
    array = alloc(16);
    put32(array, points);
    put32(array + 4, data);
    items = alloc(occluders * 4 + 16);
    for (uint32_t o = 0; o < occluders; o++) {
        uint32_t occluder = alloc(0x40), planes = empty && rnd_below(6) == 0 ? 0 : 1 + rnd_below(planes_max);
        for (uint32_t k = 0; k < 0x40; k += 4) put32(occluder + k, rnd());
        put32(occluder + 0x28, planes);
        put32(occluder + 0x2C, occluder_planes(data, points, planes, extremes));
        put32(items + o * 4, occluder);
    }
    set = alloc(16);
    put32(set, occluders);
    put32(set + 4, items);
    *(uint8_t*)G(EPSILON_ON) = (uint8_t)(rnd_below(2) ? rnd() : 0);
    putf(EPSILON_VALUE, rnd_float(-0.01f, 0.01f, extremes));
    put32(EPSILON_USED, rnd());
    put32(OCCLUDED_COUNT, rnd());
    put32(VISIBLE_COUNT, rnd());
    for (uint32_t i = 0; i < 16; i++) put32(STACK_TOP - 0x40 + i * 4, rnd());
    put32(STACK_TOP, RECOMP_RETADDR);
    put32(STACK_TOP + 4, set);
    put32(STACK_TOP + 8, array);
    put32(STACK_TOP + 0xC, rnd());
}

static void occlusion_case(unsigned long n, int extremes, int hook) {
    uint32_t occluders = rnd_below(10) ? 1 + rnd_below(6) : 0, points = rnd_below(10) ? 1 + rnd_below(12) : 0;
    start_t s;
    g_non_finite = extremes == NON_FINITE;
    occlusion_setup(occluders, points, 9, extremes, 1);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.cw = 0x027F;
    compare("occlusion_test", n, lifted_sub_00630D90, lifted_alt_sub_00630D90, occlusion_test, &s);
    if ((g_eax & 0xFF) == 1) g_occluded++;
    else g_visible++;
}

/* A polygon for the per-polygon submission: material, fog table, vertices and the states last sent, with the cases
 * that change its path (address modes, clamped z, lit above or below the threshold, fog saturated or negative). */
static unsigned long g_polygon_paths[8];
static uint32_t g_polygon_self, g_polygon_vertices, g_fog_entries;

static void polygon_setup(int extremes, uint32_t max_vertices) {
    uint32_t dev, vtable, mat, holder, owner, poly, list, self, table, entries, n;
    int table_extremes;
    float threshold;
    g_arena = ARENA;
    g_log_base = alloc(0x4000);
    g_log_end = g_log_base + 0x4000;
    vtable = alloc(0xB0);
    for (uint32_t k = 0; k < 0xB0; k += 4) put32(vtable + k, rnd());
    put32(vtable + 0x58, FAKE_SET_RENDER_STATE);
    put32(vtable + 0x70, FAKE_DRAW_PRIMITIVE);
    put32(vtable + 0xA0, FAKE_SET_STAGE_STATE);
    dev = alloc(16);
    put32(dev, vtable);
    put32(P_DEVICE, dev);
    put32(P_FTOL_IMPORT, FAKE_FTOL);
    put32(P_MODE_TABLE, 0x00559268u);
    put32(P_MODE_TABLE + 4, 0x005592A5u);
    put32(P_MODE_TABLE + 8, 0x005592D6u);
    put32(P_MODE_TABLE + 12, 0x00559315u);
    *(uint8_t*)G(P_WRAP_U) = (uint8_t)(rnd_below(4) ? rnd_below(2) : rnd());
    *(uint8_t*)G(P_WRAP_V) = (uint8_t)(rnd_below(4) ? rnd_below(2) : rnd());
    *(uint8_t*)G(P_FOG_SENT) = (uint8_t)(rnd_below(4) ? rnd_below(2) : rnd());
    *(uint8_t*)G(P_SHADE_SENT) = (uint8_t)(rnd_below(4) ? 1 : rnd());
    *(uint8_t*)G(P_SPECULAR_SENT) = (uint8_t)(rnd_below(4) ? 0 : rnd());
    putf(0x006474D0u, 0.0f);
    putf(0x006474D4u, 0.5f);
    putf(0x00645C34u, 1.0f);
    put32(0x0064C49Cu, 0x3F7FFFFEu);
    { double one = 1.0; memcpy(G(0x00646570u), &one, 8); }
    put32(0x0064E70Cu, 0x3F800000u);
    putf(0x0064E710u, 0.15384616f);
    putf(0x0064DBCCu, 255.0f);
    putf(0x0064E708u, 0.99f);
    entries = rnd_below(16) ? 1 + rnd_below(64) : rnd_below(2);
    if (g_fog_entries) entries = g_fog_entries;
    table = alloc(entries * 4 + 8);
    /* A shaded case needs a table the shader can hold more often than the extremes would leave one. */
    table_extremes = g_fog_entries && rnd_below(8) ? ORDINARY : extremes;
    for (uint32_t i = 0; i < entries + 2; i++) putf(table + i * 4, rnd_float(0.0f, 1.2f, table_extremes));
    put32(P_FOG_ENTRIES, entries);
    put32(P_FOG_TABLE, table);
    putf(P_OFFSET_X, rnd_float(-1.0f, 1.0f, extremes));
    putf(P_OFFSET_Y, rnd_float(-1.0f, 1.0f, extremes));
    mat = alloc(0x60);
    for (uint32_t k = 0; k < 0x60; k += 4) put32(mat + k, rnd());
    put32(mat + 0x2C, rnd_below(8) ? rnd_below(200) : rnd_below(2));
    threshold = (float)(int32_t)get32(mat + 0x2C);
    put32(mat + 0x14, rnd_below(16) ? get32(mat + 0x2C) + 1 + rnd_below(300) : get32(mat + 0x2C) + rnd_below(2));
    putf(mat + 0x30, rnd_float(0.0f, 1.0f, extremes));
    put32(mat + 0x54, rnd_below(6) ? 0x7B000000u | rnd_below(0x10000) : 0);
    holder = alloc(16);
    put32(holder + 8, mat);
    owner = alloc(0x30);
    put32(owner + 0x2C, holder);
    n = g_polygon_vertices ? g_polygon_vertices : rnd_below(12) ? 3 + rnd_below(10) : rnd_below(max_vertices + 1);
    list = alloc(n * 4 + 4);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = alloc(0x24);
        put32(list + i * 4, v);
        putf(v + 4, rnd_below(8) ? rnd_float(0.0f, 1.0f, extremes) : rnd_float(-0.5f, 1.5f, extremes));
        putf(v + 0xC, rnd_float(0.0f, 3440.0f, extremes));
        putf(v + 0x10, rnd_float(0.0f, 1440.0f, extremes));
        putf(v + 0x14, rnd_below(8) ? rnd_float(0.0f, 1.0f, extremes) : rnd_float(-0.5f, 1.5f, extremes));
        putf(v + 0x18, rnd_float(-0.2f * threshold, threshold * 2.0f + 2.0f, extremes));
        put32(v + 0x1C, rnd());
        put32(v + 0x20, rnd());
    }
    poly = alloc(0x80);
    for (uint32_t k = 0; k < 0x80; k += 4) put32(poly + k, rnd());
    put32(poly, n);
    put32(poly + 4, list);
    put32(poly + 0xC, owner);
    put32(poly + 0x78, rnd_below(8) ? rnd_below(4) : rnd_below(8));
    self = alloc(0x20);
    putf(self + 0x10, rnd_float(0.0f, 1.0f, extremes));
    for (uint32_t i = 0; i < 64; i++) put32(STACK_TOP - 0x100 + i * 4, rnd());
    put32(STACK_TOP, RECOMP_RETADDR);
    put32(STACK_TOP + 4, poly);
    put32(STACK_TOP + 8, rnd());
    g_polygon_paths[get32(poly + 0x78) & 7]++;
    g_polygon_self = self;
}

static void polygon_case(unsigned long n, int extremes, int hook, uint32_t max_vertices) {
    start_t s;
    uint32_t self;
    g_non_finite = extremes == NON_FINITE;
    polygon_setup(extremes, max_vertices);
    self = g_polygon_self;
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.regs[1] = self;
    s.cw = 0x027F;
    g_dead_lo = DEAD_STACK, g_dead_hi = STACK_TOP;
    compare("polygon_submit", n, lifted_sub_00559240, lifted_alt_sub_00559240, polygon_submit, &s);
    g_dead_lo = g_dead_hi = 0;
    g_log_base = g_log_end = 0;
}

static double seconds(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* Time with the game's water texture shape: a 256-texel row, and 256x256 cells of simulation (eight
 * 256x128 steps). */
static float getf(uint32_t va) {
    float v;
    memcpy(&v, G(va), 4);
    return v;
}

/* The wave model over a minute of game time at several frame rates: the real kernel stepped as CWaveData::Step (0x00636FB0)
 * steps it, with the physics' disturbances landing between water steps as in the game (10 ms steps plus the rest above
 * 2.5 ms, CXob::PD_Integrate; -0.015 times a box's vertical speed under each submerged element,
 * CSimWave2D::CreateDisturbance). Stepped once a frame its energy grows with the frame rate; paced by water_cadence it
 * stays what the 20 Hz frames the model was built for give it, at any rate. */
#define CAD_W 220
#define CAD_H 144
#define CAD_DX 0.184f
#define CAD_SOURCES 6
#define CAD_CHECKS 3

typedef struct {
    uint32_t sim;
    float step_max, required, timestore;
    uint64_t rng;
} cad_water_t;

typedef struct {
    double rms, grid, turning;
    float most;
    unsigned nonfinite;
} cad_stats_t;

static uint32_t cad_amp(const cad_water_t* w) { return get32(w->sim + 0x44); }
static uint32_t cad_vel(const cad_water_t* w) { return get32(w->sim + 0x7C); }
static float cad_get(uint32_t a, int x, int y) { return getf(a + (uint32_t)(y * CAD_W + x) * 4); }

static double cad_noise(cad_water_t* w) {
    double sum = 0;
    for (int i = 0; i < 12; i++) {
        w->rng ^= w->rng << 13, w->rng ^= w->rng >> 7, w->rng ^= w->rng << 17;
        sum += (double)(w->rng >> 11) / 9007199254740992.0;
    }
    return sum - 6.0;
}

static void cad_setup(cad_water_t* w) {
    uint32_t a, b, v, spans;
    float vmax = 0;
    g_arena = ARENA;
    a = alloc(CAD_W * CAD_H * 4);
    b = alloc(CAD_W * CAD_H * 4);
    v = alloc(CAD_W * CAD_H * 4);
    spans = alloc(CAD_H * 8);
    w->sim = alloc(0x100);
    memset(G(w->sim), 0, 0x100);
    for (int y = 0; y < CAD_H; y++) {
        put32(spans + (uint32_t)y * 8, 1);
        put32(spans + (uint32_t)y * 8 + 4, CAD_W - 2);
        for (int x = 0; x < CAD_W; x++) {
            uint32_t i = (uint32_t)(y * CAD_W + x) * 4;
            float depth = (x < 30 ? x / 30.0f : 1.0f) * 0.3f, speed = sqrtf(9.8f * depth) / CAD_DX;
            float factor = x < 2 || y == 0 || x == CAD_W - 1 || y == CAD_H - 1 ? 0.0f : speed * speed;
            putf(a + i, 0.0f);
            putf(b + i, 0.0f);
            putf(v + i, factor);
            if (factor > vmax) vmax = factor;
        }
    }
    w->step_max = sqrtf(1.8f / (8.0f * vmax + 25.0f));
    putf(w->sim + 0x08, 0.1f);
    putf(w->sim + 0x0C, 25.0f);
    putf(w->sim + 0x1C, w->step_max);
    putf(w->sim + 0x20, w->step_max);
    put32(w->sim + 0x44, a);
    put32(w->sim + 0x50, CAD_W);
    put32(w->sim + 0x58, b);
    put32(w->sim + 0x7C, v);
    put32(w->sim + 0x8C, 1);
    put32(w->sim + 0x90, CAD_H - 2);
    put32(w->sim + 0x98, spans);
    putf(DAMPING, 0.5f);
    putf(NUMERATOR, 2.0f);
    w->required = w->timestore = 0.0f;
    w->rng = 0x9E3779B97F4A7C15ull;
}

/* CSimWaveVar2D::Iterate (the kernel), SwapPrev, sStepPrev. */
static void cad_iterate(cad_water_t* w, float dt) {
    uint32_t current = get32(w->sim + 0x44);
    recomp_yield_hook = NULL;
    put32(STACK_TOP, RECOMP_RETADDR);
    putf(STACK_TOP + 4, dt);
    g_esp = STACK_TOP;
    g_ecx = w->sim;
    water_wave_step();
    put32(w->sim + 0x44, get32(w->sim + 0x58));
    put32(w->sim + 0x58, current);
    putf(w->sim + 0x20, dt);
}

static void cad_step(cad_water_t* w, float s) {
    int n;
    if (s <= w->step_max * 0.001f) return;
    n = (int)(s / w->step_max) + 1;
    for (int i = 0; i < n; i++) cad_iterate(w, s / (float)n);
}

static void cad_disturb(cad_water_t* w, float mx, float my, float height) {
    const float radius = 0.25f, inc = CAD_DX / radius;
    uint32_t a = cad_amp(w), v = cad_vel(w);
    int x1 = (int)((mx - radius) / CAD_DX), x2 = (int)((mx + radius) / CAD_DX), y1 = (int)((my - radius) / CAD_DX),
        y2 = (int)((my + radius) / CAD_DX);
    float most = 0;
    for (int y = y1; y <= y2; y++)
        for (int x = x1; x <= x2; x++)
            if (getf(v + (uint32_t)(y * CAD_W + x) * 4) != 0.0f) most = fmaxf(most, fabsf(cad_get(a, x, y)));
    if (0.4f - most <= 0.0f) return;
    if (height > 0.4f - most) height = 0.4f - most;
    if (height < most - 0.4f) height = most - 0.4f;
    for (int x = x1; x <= x2; x++) {
        double rx = (x * CAD_DX - mx) / radius;
        double vx = ((sin(3.14159265358979 * rx) - sin(3.14159265358979 * (rx + inc))) / 3.14159265358979 - inc) /
                    (4.0 * inc * inc);
        for (int y = y1; y <= y2; y++) {
            double ry = (y * CAD_DX - my) / radius, val;
            uint32_t at = a + (uint32_t)(y * CAD_W + x) * 4;
            val = vx * ((sin(3.14159265358979 * ry) - sin(3.14159265358979 * (ry + inc))) / 3.14159265358979 - inc);
            if (val <= 0 || getf(v + (uint32_t)(y * CAD_W + x) * 4) == 0.0f) continue;
            putf(at, getf(at) + (float)(val * height));
        }
    }
}

static void cad_physics(cad_water_t* w, float dt) {
    float t = dt + w->timestore;
    int steps = 0;
    w->timestore = 0.0f;
    while (t > 0.01f) {
        t -= 0.01f;
        steps++;
    }
    if (t > 0.0025f) steps++;
    else w->timestore = t;
    while (steps--)
        for (int s = 0; s < CAD_SOURCES; s++)
            cad_disturb(w, (8 + s * 4) * CAD_DX * 2.2f, (40 + s * 11) * CAD_DX, (float)(-0.015 * 2.0 * cad_noise(w)));
}

static cad_stats_t cad_stats(const cad_water_t* w) {
    cad_stats_t st = { 0, 0, 0, 0, 0 };
    uint32_t a = cad_amp(w);
    double sum2 = 0, lap2 = 0, turns = 0, inner = 0;
    for (int y = 2; y < CAD_H - 2; y++)
        for (int x = 32; x < CAD_W - 2; x++) {
            float h = cad_get(a, x, y), l = cad_get(a, x - 1, y), r = cad_get(a, x + 1, y);
            double lap = h - 0.25 * ((double)l + r + cad_get(a, x, y - 1) + cad_get(a, x, y + 1));
            if (!isfinite(h)) {
                st.nonfinite++;
                continue;
            }
            inner++;
            sum2 += (double)h * h;
            lap2 += lap * lap;
            if ((h - l) * (r - h) < 0) turns++;
            if (fabsf(h) > st.most) st.most = fabsf(h);
        }
    st.rms = inner ? sqrt(sum2 / inner) : 0;
    st.grid = inner ? sqrt(lap2 / inner) : 0;
    st.turning = inner ? turns / inner : 0;
    return st;
}

static uint32_t cad_hash(const cad_water_t* w) {
    const uint8_t* p = (const uint8_t*)G(cad_amp(w));
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < (size_t)CAD_W * CAD_H * 4; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

/* frames_ms: the frame times, repeated. paced: water_cadence decides the steps; else one Step per frame, as before. */
static uint32_t cad_run(const int* frames_ms, int count, int paced, double seconds, cad_stats_t at[CAD_CHECKS]) {
    cad_water_t w;
    double now = 0;
    int f = 0, check = 0;
    cad_setup(&w);
    while (check < CAD_CHECKS) {
        float dt = (float)frames_ms[f++ % count] / 1000.0f;
        cad_physics(&w, dt);
        if (paced) {
            water_cadence_t c;
            w.required += dt;
            c = water_cadence(w.required, getf(w.sim + 0x1C));
            if (c.steps > 0) cad_step(&w, (float)c.steps * c.step);
            w.required = c.carry;
        } else {
            cad_step(&w, dt);
        }
        now += dt;
        if (now >= seconds * (check + 1) / CAD_CHECKS) at[check++] = cad_stats(&w);
    }
    return cad_hash(&w);
}

static int cad_report(const char* name, const cad_stats_t* s) {
    printf("  %-24s rms %.5f, grid-scale %.5f, max |h| %.4f, turning %.2f, non-finite %u (at the end; grid-scale at "
           "1/3 %.5f)\n", name, s[CAD_CHECKS - 1].rms, s[CAD_CHECKS - 1].grid, s[CAD_CHECKS - 1].most,
           s[CAD_CHECKS - 1].turning, s[CAD_CHECKS - 1].nonfinite, s[0].grid);
    for (int i = 0; i < CAD_CHECKS; i++)
        if (s[i].nonfinite || !(s[i].most < 1.0f)) return 0;
    return 1;
}

static int within(double a, double b, double ratio) { return a <= b * ratio && b <= a * ratio; }

static int wave_cadence_cases(void) {
    static const int f20[] = { 50 }, f30[] = { 33, 33, 34 }, f60[] = { 15, 16, 16, 15, 16, 16, 15, 16, 16, 16 },
                     f120[] = { 8, 8, 9, 8, 8 }, f144[] = { 7, 7, 7, 6, 7, 7 };
    const double seconds = 60.0;
    cad_stats_t frame20[CAD_CHECKS], frame60[CAD_CHECKS], frame144[CAD_CHECKS], paced30[CAD_CHECKS],
        paced60[CAD_CHECKS], paced120[CAD_CHECKS], paced144[CAD_CHECKS], again[CAD_CHECKS];
    uint32_t h60, h60_again;
    int ok = 1;
    water_cadence_t c = water_cadence(0.016f, 0.05007f);
    /* the policy: whole steps of just under sStepMax, the rest carried, a long stall capped */
    ok &= c.steps == 0 && c.carry == 0.016f;
    c = water_cadence(0.06f, 0.05007f);
    ok &= c.steps == 1 && fabsf(c.step - 0.05007f * 0.999f) < 1e-7f && fabsf(c.carry - (0.06f - c.step)) < 1e-6f;
    c = water_cadence(10.0f, 0.05007f);
    ok &= c.steps == WATER_CATCH_UP_STEPS && c.carry == 0.0f;
    ok &= water_cadence(0.0f, 0.05f).steps < 0 && water_cadence(0.05f, 0.0f).steps < 0;
    printf("wave model, %.0f s of game time with the physics' disturbances (real kernel):\n", seconds);
    cad_run(f20, 1, 0, seconds, frame20);
    cad_run(f60, 10, 0, seconds, frame60);
    cad_run(f144, 6, 0, seconds, frame144);
    cad_run(f30, 3, 1, seconds, paced30);
    h60 = cad_run(f60, 10, 1, seconds, paced60);
    cad_run(f120, 5, 1, seconds, paced120);
    cad_run(f144, 6, 1, seconds, paced144);
    h60_again = cad_run(f60, 10, 1, seconds, again);
    ok &= cad_report("a step per frame, 20 Hz", frame20);
    ok &= cad_report("a step per frame, 60 Hz", frame60);
    ok &= cad_report("a step per frame, 144 Hz", frame144);
    ok &= cad_report("paced, 30 Hz", paced30);
    ok &= cad_report("paced, 60 Hz", paced60);
    ok &= cad_report("paced, 120 Hz", paced120);
    ok &= cad_report("paced, 144 Hz", paced144);
    /* the defect: per frame, the energy follows the frame rate */
    ok &= frame60[CAD_CHECKS - 1].rms > 2.0 * frame20[CAD_CHECKS - 1].rms;
    ok &= frame144[CAD_CHECKS - 1].rms > frame60[CAD_CHECKS - 1].rms;
    /* paced: the same water at every rate, the 20 Hz frames' water, and no slow build-up at the grid's scale */
    ok &= within(paced30[CAD_CHECKS - 1].rms, paced60[CAD_CHECKS - 1].rms, 1.3);
    ok &= within(paced120[CAD_CHECKS - 1].rms, paced60[CAD_CHECKS - 1].rms, 1.3);
    ok &= within(paced144[CAD_CHECKS - 1].rms, paced60[CAD_CHECKS - 1].rms, 1.3);
    ok &= within(paced60[CAD_CHECKS - 1].rms, frame20[CAD_CHECKS - 1].rms, 1.5);
    ok &= within(paced60[CAD_CHECKS - 1].grid, frame20[CAD_CHECKS - 1].grid, 1.5);
    for (int i = 1; i < CAD_CHECKS; i++) ok &= paced60[i].grid <= paced60[0].grid * 1.3;
    ok &= h60 == h60_again;
    printf("wave model pacing: %s (paced 60 Hz twice: %08X %08X)\n", ok ? "ok" : "FAIL", h60, h60_again);
    return ok;
}

static unsigned long g_rows_fallbacks;

static void rows_fallback(void) {
    g_rows_fallbacks++;
    lifted_sub_0060E3F0();
}

static void benchmark(void) {
    double t0, lifted_rows, kernel_rows, lifted_wave, kernel_wave;
    start_t s;
    int calls = 400;
    {
        uint32_t width = 256, heights, spans, sim, node, dest;
        g_arena = ARENA;
        heights = alloc(260 * 260 * 4);
        for (uint32_t i = 0; i < 260 * 260; i++) putf(heights + i * 4, rnd_range(-1.0f, 1.0f));
        spans = alloc(8);
        put32(spans, 4);
        put32(spans + 4, width - 6);
        sim = alloc(0x100);
        putf(sim + 0x18, 0.5f);
        putf(sim + 0x2C, 0.5f);
        put32(sim + 0x38, width);
        put32(sim + 0x3C, 260);
        put32(sim + 0x44, heights + 260 * 4);
        put32(sim + 0x50, 260);
        put32(sim + 0x98, spans);
        node = alloc(16);
        put32(node, sim);
        dest = alloc(600);
        putf(ALPHA_OFFSET, 1.0f);
        putf(ALPHA_SCALE, 15.5f);
        put32(STACK_TOP + 8, dest);
        put32(STACK_TOP + 0xC, 0);
        putf(STACK_TOP + 0x10, 10.0f);
        putf(STACK_TOP + 0x14, 0.3f);
        putf(STACK_TOP + 0x18, -0.2f);
        memcpy(g_initial, G(REGION_LO), sizeof g_initial);
        random_start(&s, 0);
        s.regs[1] = node;
        s.cw = 0x0F7F;
        enter(&s);
        t0 = seconds();
        for (int i = 0; i < calls; i++) {
            g_esp = STACK_TOP;
            g_ecx = node;
            put32(STACK_TOP + 8, dest);
            put32(STACK_TOP + 0xC, 0);
            lifted_sub_0060E3F0();
        }
        lifted_rows = (seconds() - t0) / calls;
        /* Installed, the kernel checks its inputs first; without a lifted body to hand them to, it does not. */
        double best[2] = { 1e9, 1e9 };
        for (int run = 0; run < 14; run++) {
            const int checked = run & 1;
            water_rows_lifted = checked ? lifted_sub_0060E3F0 : NULL;
            enter(&s);
            t0 = seconds();
            for (int i = 0; i < calls; i++) {
                g_esp = STACK_TOP;
                g_ecx = node;
                put32(STACK_TOP + 8, dest);
                put32(STACK_TOP + 0xC, 0);
                water_rows();
            }
            const double each = (seconds() - t0) / calls;
            if (each < best[checked]) best[checked] = each;
        }
        water_rows_lifted = NULL;
        kernel_rows = best[1];
        printf("benchmark: 256-texel row kernel, best of 7: %.2f us unchecked, %.2f us with its inputs checked\n",
               best[0] * 1e6, best[1] * 1e6);
    }
    {
        uint32_t amp, prev, coef, spans, sim, stride = 258;
        g_arena = ARENA;
        amp = alloc(stride * 132 * 4);
        prev = alloc(stride * 132 * 4);
        coef = alloc(stride * 132 * 4);
        for (uint32_t i = 0; i < stride * 132; i++) {
            putf(amp + i * 4, rnd_range(-0.1f, 0.1f));
            putf(prev + i * 4, rnd_range(-0.1f, 0.1f));
            putf(coef + i * 4, rnd_range(0.0f, 1.0f));
        }
        spans = alloc(132 * 8);
        for (uint32_t r = 0; r < 132; r++) {
            put32(spans + r * 8, 1);
            put32(spans + r * 8 + 4, 256);
        }
        sim = alloc(0x100);
        putf(sim + 0x08, 1.0f);
        putf(sim + 0x0C, 0.1f);
        putf(sim + 0x20, 0.2f);
        put32(sim + 0x44, amp);
        put32(sim + 0x50, stride);
        put32(sim + 0x58, prev);
        put32(sim + 0x7C, coef);
        put32(sim + 0x8C, 1);
        put32(sim + 0x90, 128);
        put32(sim + 0x98, spans);
        putf(DAMPING, 1.0f);
        putf(NUMERATOR, 2.0f);
        putf(STACK_TOP + 4, 0.03f);
        memcpy(g_initial, G(REGION_LO), sizeof g_initial);
        random_start(&s, 0);
        s.regs[1] = sim;
        enter(&s);
        t0 = seconds();
        for (int i = 0; i < 8; i++) {
            g_esp = STACK_TOP;
            g_ecx = sim;
            putf(STACK_TOP + 4, 0.03f);
            lifted_sub_00638670();
        }
        lifted_wave = (seconds() - t0) / 4;
        enter(&s);
        t0 = seconds();
        for (int i = 0; i < 8; i++) {
            g_esp = STACK_TOP;
            g_ecx = sim;
            putf(STACK_TOP + 4, 0.03f);
            water_wave_step();
        }
        kernel_wave = (seconds() - t0) / 4;
    }
    printf("benchmark: 256-texel row lifted %.2f us, kernel %.2f us (x%.1f); 256x256 step lifted %.2f ms, kernel %.2f ms "
           "(x%.1f)\n", lifted_rows * 1e6, kernel_rows * 1e6, lifted_rows / kernel_rows, lifted_wave * 1e3,
           kernel_wave * 1e3, lifted_wave / kernel_wave);
}

/* A box's eight corners behind the six planes of the first occluder: every plane of every point is tested. */
static void occlusion_benchmark(void) {
    double t0, lifted, kernel;
    start_t s;
    int calls = 20000;
    uint32_t array;
    occlusion_setup(4, 8, 6, ORDINARY, 0);
    array = MEM32(STACK_TOP + 8);
    for (uint32_t i = 0; i < 8 * 3; i++) putf(MEM32(MEM32(STACK_TOP + 8) + 4) + i * 4, (float)(i % 5) - 2.0f);
    for (uint32_t o = 0; o < 4; o++) {
        uint32_t occluder = MEM32(MEM32(MEM32(STACK_TOP + 4) + 4) + o * 4), table = alloc(6 * 16);
        put32(occluder + 0x28, 6);
        put32(occluder + 0x2C, table);
        for (uint32_t p = 0; p < 6; p++) {
            putf(table + p * 16, p == 0 ? 1.0f : 0.0f);
            putf(table + p * 16 + 4, p == 1 ? 1.0f : 0.0f);
            putf(table + p * 16 + 8, p == 2 ? 1.0f : 0.0f);
            putf(table + p * 16 + 12, -100.0f);
        }
    }
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, 0);
    s.cw = 0x027F;
    enter(&s);
    t0 = seconds();
    for (int i = 0; i < calls; i++) {
        g_esp = STACK_TOP;
        put32(STACK_TOP + 8, array);
        lifted_sub_00630D90();
    }
    lifted = (seconds() - t0) / calls;
    enter(&s);
    t0 = seconds();
    for (int i = 0; i < calls; i++) {
        g_esp = STACK_TOP;
        put32(STACK_TOP + 8, array);
        occlusion_test();
    }
    kernel = (seconds() - t0) / calls;
    printf("benchmark: occlusion test (8 corners x 6 planes) lifted %.3f us, kernel %.3f us (x%.1f)\n",
           lifted * 1e6, kernel * 1e6, lifted / kernel);
}

/* Boxes in sight of 24 occluders, as most in the game: each occluder refuses the first corner at one of its first planes. */
static void occlusion_benchmark_visible(void) {
    enum { OCCLUDERS = 24, CLIP_PLANES = 5, BOXES = 64, CALLS = 100000 };
    double times[2];
    start_t s;
    uint32_t array, data;
    occlusion_setup(OCCLUDERS, 8 * BOXES, CLIP_PLANES, ORDINARY, 0);
    array = MEM32(STACK_TOP + 8);
    data = MEM32(array + 4);
    put32(array, 8);
    for (uint32_t o = 0; o < OCCLUDERS; o++) {
        uint32_t occluder = MEM32(MEM32(MEM32(STACK_TOP + 4) + 4) + o * 4), table = alloc(CLIP_PLANES * 16), front = rnd_below(4);
        put32(occluder + 0x28, CLIP_PLANES);
        put32(occluder + 0x2C, table);
        for (uint32_t p = 0; p < CLIP_PLANES; p++) {
            for (uint32_t k = 0; k < 3; k++) putf(table + p * 16 + k * 4, rnd_range(-1.0f, 1.0f));
            putf(table + p * 16 + 12, p == front ? 100.0f : 0.0f);
        }
    }
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, 0);
    s.cw = 0x027F;
    for (int kernel = 0; kernel < 2; kernel++) {
        const double t0 = (enter(&s), seconds());
        for (uint32_t i = 0; i < CALLS; i++) {
            g_esp = STACK_TOP;
            put32(STACK_TOP + 8, array);
            put32(array + 4, data + i * 37 % BOXES * 8 * 12);
            if (kernel) occlusion_test();
            else lifted_sub_00630D90();
        }
        times[kernel] = (seconds() - t0) / CALLS;
    }
    printf("benchmark: occlusion test (box in sight of 24 occluders) lifted %.3f us, kernel %.3f us (x%.1f)\n", times[0] * 1e6,
           times[1] * 1e6, times[0] / times[1]);
}

static unsigned long g_polygon_fallbacks;

static void counted_polygon_fallback(void) {
    g_polygon_fallbacks++;
    lifted_sub_00559240();
}

/* A ten-vertex fan, lit below the threshold, with fog: the common case in the game. */
static void polygon_benchmark_size(uint32_t vertices) {
    double t0, lifted = 1e9, kernel = 1e9;
    start_t s;
    int calls = 20000;
    uint32_t self, poly;
    g_polygon_vertices = vertices;
    polygon_setup(ORDINARY, vertices);
    g_polygon_vertices = 0;
    poly = get32(STACK_TOP + 4);
    if (get32(poly + 0x78) > 3) put32(poly + 0x78, 1);
    self = g_polygon_self;
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, 0);
    s.regs[1] = self;
    s.cw = 0x027F;
    g_polygon_fallbacks = 0;
    for (int run = 0; run < 5; run++) {
        double t;
        polygon_submit_lifted = lifted_sub_00559240;
        enter(&s);
        t0 = seconds();
        for (int i = 0; i < calls; i++) {
            g_esp = STACK_TOP, g_ecx = self, g_log_at = g_log_base;
            lifted_sub_00559240();
        }
        if ((t = (seconds() - t0) / calls) < lifted) lifted = t;
        enter(&s);
        polygon_submit_lifted = counted_polygon_fallback;
        t0 = seconds();
        for (int i = 0; i < calls; i++) {
            g_esp = STACK_TOP, g_ecx = self, g_log_at = g_log_base;
            polygon_submit();
        }
        if ((t = (seconds() - t0) / calls) < kernel) kernel = t;
    }
    polygon_submit_lifted = lifted_sub_00559240;
    printf("benchmark: polygon submission (%u vertices, best of 5) lifted %.3f us, host %.3f us (x%.1f); host path %d of %d\n",
           vertices, lifted * 1e6, kernel * 1e6, lifted / kernel, 5 * calls - (int)g_polygon_fallbacks, 5 * calls);
    g_log_base = g_log_end = 0;
}

/* The shaded path against the plain one on polygons it takes: scales in range, half above the lighting threshold. */
static void shaded_benchmark_size(uint32_t vertices) {
    double best[2] = { 1e9, 1e9 };
    start_t s;
    const int calls = 20000;
    uint32_t self, poly, mat, list;
    vertex_shade_stats_t st;
    g_polygon_vertices = vertices;
    g_fog_entries = VERTEX_SHADE_FOG_ENTRIES;
    polygon_setup(ORDINARY, vertices);
    g_fog_entries = 0;
    g_polygon_vertices = 0;
    poly = get32(STACK_TOP + 4);
    if (get32(poly + 0x78) > 3) put32(poly + 0x78, 1);
    mat = get32(get32(get32(poly + 0xC) + 0x2C) + 8);
    put32(mat + 0x2C, 100);
    put32(mat + 0x14, 300);
    putf(mat + 0x30, 0.25f);
    put32(mat + 0x54, 0x7B000001u);
    list = get32(poly + 4);
    for (uint32_t i = 0; i < vertices; i++) putf(get32(list + i * 4) + 0x18, i & 1 ? 150.0f : 40.0f + (float)(i % 50));
    self = g_polygon_self;
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, 0);
    s.regs[1] = self;
    s.cw = 0x027F;
    vertex_shade_reset();
    g_shade_expands = 0;
    for (int run = 0; run < 7; run++)
        for (int on = 0; on < 2; on++) {
            double t0, t;
            vertex_shade_enable(on);
            enter(&s);
            t0 = seconds();
            for (int i = 0; i < calls; i++) {
                g_esp = STACK_TOP, g_ecx = self, g_log_at = g_log_base;
                polygon_submit();
            }
            if ((t = (seconds() - t0) / calls) < best[on]) best[on] = t;
        }
    vertex_shade_stats(&st);
    vertex_shade_enable(0);
    g_shade_expands = 1;
    printf("benchmark: polygon submission with colours left to the vertex shader (%u vertices, best of 7) processor %.3f us, shaded "
           "%.3f us (x%.2f); %llu of %d calls shaded\n",
           vertices, best[0] * 1e6, best[1] * 1e6, best[0] / best[1], st.polygons, 7 * calls);
    g_log_base = g_log_end = 0;
}

static void polygon_benchmark(void) {
    static const uint32_t sizes[] = { 3, 4, 10, 40 };
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) polygon_benchmark_size(sizes[i]);
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) shaded_benchmark_size(sizes[i]);
}

/* polygon_submit with shading on against the lifted function: the stub expands what the kernel left to the shader. */
static int shaded_polygon_cases(unsigned long per_kind) {
    vertex_shade_stats_t total, st;
    memset(&total, 0, sizeof total);
    for (unsigned long n = 0; n < per_kind * 2; n++) {
        const int extremes = n % 4 == 3 ? FINITE_EXTREMES : n % 4 == 2 ? NON_FINITE : ORDINARY;
        vertex_shade_reset();
        vertex_shade_enable(1);
        g_shaded_scratch = 1;
        g_fog_entries = VERTEX_SHADE_FOG_ENTRIES;
        polygon_case(n, extremes, (int)(n & 1), n % 5 ? 24 : 4);
        g_fog_entries = 0;
        g_shaded_scratch = 0;
        vertex_shade_enable(0);
        vertex_shade_stats(&st);
        total.polygons += st.polygons;
        total.vertices += st.vertices;
        total.out_of_range += st.out_of_range;
        total.expanded_vertices += st.expanded_vertices;
        total.fog_refused += st.fog_refused;
    }
    printf("shaded polygon cases: %llu polygons of %llu vertices left to the shader, %llu fell back mid-polygon, %llu vertices "
           "expanded on the processor; %llu logged fog alphas one step from the original, %llu fog positions refused\n",
           total.polygons, total.vertices, total.out_of_range, total.expanded_vertices, g_fog_steps, total.fog_refused);
    return total.polygons > per_kind / 10 && total.out_of_range > 0;
}

#ifdef RECOMP_FLAT_MEMORY
/* The bump scanline routine (SelfMod 0x00640FE0) run natively from the game's own bytes, against the span model
 * (bump_linear_spans), the guest-order texel walk and the shader's closed form, pixel for pixel. */
#define SELFMOD_VA 0x0063B000u
#define B_TEXTURE_BITMAP 0x00737E88u
#define B_SUB_BUMP 0x00737E98u
#define B_LIGHT_THETA 0x00737410u
#define B_CLUT 0x00737F00u
#define B_TILE_MASK 0x006699F8u
#define B_TILE_STEP_U 0x006699FCu
#define B_TEXTURE_LINE 0x00737F34u
#define B_DELTA 0x00737EA0u
#define B_NEG_DU 0x00737E90u
#define B_NEG_DV 0x00737E40u
#define B_SCREEN 0x00737EC0u
#define B_SCREEN_LINE 0x00737EC4u
#define B_EVEN_ROWS 0x00737F68u
#define B_CLAMP_UV 0x00737F64u
#define B_SCREEN_W 640u
#define B_ROWS 48u

static int load_selfmod(void) {
    FILE* f = fopen(WATER_GAME_EXE, "rb");
    uint8_t head[0x400];
    uint32_t pe, sections, optional;
    DWORD old;
    int ok = 0;
    if (!f) return 0;
    if (fread(head, 1, sizeof head, f) == sizeof head) {
        memcpy(&pe, head + 0x3C, 4);
        sections = *(uint16_t*)(head + pe + 6);
        optional = *(uint16_t*)(head + pe + 20);
        for (uint32_t i = 0; i < sections && pe + 24 + optional + 40 * (i + 1) <= sizeof head; i++) {
            const uint8_t* s = head + pe + 24 + optional + 40 * i;
            uint32_t va, raw_size, raw;
            memcpy(&va, s + 12, 4);
            memcpy(&raw_size, s + 16, 4);
            memcpy(&raw, s + 20, 4);
            if (memcmp(s, "SelfMod", 7) || 0x00400000u + va != SELFMOD_VA) continue;
            ok = !fseek(f, (long)raw, SEEK_SET) && fread(G(SELFMOD_VA), 1, raw_size, f) == raw_size &&
                 VirtualProtect(G(SELFMOD_VA), raw_size, PAGE_EXECUTE_READWRITE, &old);
        }
    }
    fclose(f);
    return ok;
}

typedef struct {
    uint32_t screen, texels, texel_count, width;
    int bytes_texels; /* 1: the 8-bit textured routine */
    bump_walk_t walk;
    bump_pixel_t pixel;
    int written_outside;
    unsigned long spans, pixels, shader_differ;
} bump_case_t;

static void bump_reference_span(void* context, const bump_span_t* s) {
    bump_case_t* c = (bump_case_t*)context;
    bump_walk_state_t w = s->start;
    for (int32_t k = 0; k < s->n; k++) {
        uint16_t out;
        uint32_t texel, shader;
        if (w.index >= c->texel_count || s->x0 + k < 0 || s->x0 + k >= (int32_t)c->width) {
            c->written_outside = 1;
            return;
        }
        if (c->bytes_texels) {
            out = c->pixel.clut[c->pixel.clut_base + ((const uint8_t*)G(c->texels))[w.index]];
            *(uint16_t*)G(c->screen + 2u * (s->dst_index + (uint32_t)k)) = out;
            shader = texture_shader_pixel(s, s->x0 + k, &c->walk, (const uint8_t*)G(c->texels), c->pixel.clut,
                                          c->pixel.clut_base);
        } else {
            texel = ((const uint16_t*)G(c->texels))[w.index];
            if (bump_texel_rgb565(&c->pixel, (uint16_t)texel, 0, &out))
                *(uint16_t*)G(c->screen + 2u * (s->dst_index + (uint32_t)k)) = out;
            shader = bump_shader_pixel(s, s->x0 + k, &c->walk, (const uint16_t*)G(c->texels), &c->pixel, 0);
        }
        if (shader != out) c->shader_differ++;
        c->pixels++;
        bump_walk_step(&w, &c->walk);
    }
    c->spans++;
}

static void bump_bounds_span(void* context, const bump_span_t* s) {
    bump_case_t* c = (bump_case_t*)context;
    bump_walk_state_t w = s->start;
    if (s->x0 < 0 || s->x0 + s->n > (int32_t)c->width) c->written_outside = 1;
    for (int32_t k = 0; k < s->n && !c->written_outside; k++) {
        if (w.index >= c->texel_count) c->written_outside = 1;
        bump_walk_step(&w, &c->walk);
    }
}

/* A sub-triangle the primitive could hand over: edges, the U/V walk, and a tiled or untiled texel page. */
static void bump_setup(bump_case_t* c, uint32_t* pscan, uint32_t* pdtri) {
    uint32_t edge, clut, sub, w = 8u << rnd_below(6), h = 8u << rnd_below(6), tiled = rnd_below(3) != 0;
    uint32_t rows = 1 + rnd_below(B_ROWS - 1), y0 = rnd_below(4);
    g_arena = ARENA;
    c->width = B_SCREEN_W;
    c->screen = alloc(B_SCREEN_W * (B_ROWS + 8) * 2);
    for (uint32_t i = 0; i < B_SCREEN_W * (B_ROWS + 8) / 2; i++) put32(c->screen + i * 4, rnd());
    c->texel_count = 512u * (tiled ? h : 256u);
    c->texels = alloc(c->texel_count * 2);
    for (uint32_t i = 0; i < c->texel_count / 2; i++) put32(c->texels + i * 4, rnd());
    clut = alloc(0x5000 * 2);
    for (uint32_t i = 0; i < 0x5000 / 2; i++) put32(clut + i * 4, rnd());
    sub = alloc(1024);
    for (uint32_t i = 0; i < 1024; i++) *(uint8_t*)G(sub + i) = (uint8_t)(rnd_below(8) ? rnd_below(32) : rnd_below(64));
    c->pixel.clut = (const uint16_t*)G(clut);
    c->pixel.clut_base = (rnd_below(8) << 11);
    c->pixel.bump = (const uint8_t*)G(sub);
    c->pixel.light_theta = rnd() & 0x3F0u;
    put32(B_TEXTURE_BITMAP, c->texels);
    put32(B_SUB_BUMP, sub);
    put32(B_LIGHT_THETA, c->pixel.light_theta);
    put32(B_CLUT, clut + 2 * c->pixel.clut_base);
    put32(B_TILE_MASK, tiled ? (h - 1) << 9 | (w - 1) : 0xFFFFFFFFu);
    put32(B_TILE_STEP_U, tiled ? w - 1 : 0xFFFFFFFFu);
    put32(B_TEXTURE_LINE, 512);
    put32(B_CLAMP_UV, tiled ? 0 : 1);
    put32(B_SCREEN, c->screen);
    put32(B_SCREEN_LINE, B_SCREEN_W);
    put32(B_EVEN_ROWS, rnd_below(6) ? 0 : 1);
    {
        int32_t du_int = (int32_t)rnd_below(5) - 2, dv_int = (int32_t)rnd_below(3) - 1;
        uint32_t du_frac = rnd() & 0xFFFF0000u, dv_frac = rnd() & 0xFFFF0000u;
        int32_t step = (tiled ? (du_int & (int32_t)(w - 1)) : du_int) + dv_int * 512;
        put32(B_DELTA, (uint32_t)(step + 512));
        put32(B_DELTA + 4, (uint32_t)step);
        put32(B_DELTA + 8, du_frac);
        put32(B_DELTA + 12, dv_frac);
        put32(B_NEG_DU, rnd());
        put32(B_NEG_DU + 4, (uint32_t)((int32_t)rnd_below(5) - 2));
        put32(B_NEG_DV, rnd());
        put32(B_NEG_DV + 4, (uint32_t)(((int32_t)rnd_below(3) - 1) * 512));
    }
    edge = alloc(0x60);
    for (uint32_t i = 0; i < 0x60; i += 4) put32(edge + i, rnd());
    put32(edge + 0x38, (uint32_t)((int32_t)rnd_below(0x30000) - 0x18000));
    put32(edge + 0x3C, (uint32_t)((int32_t)rnd_below(0x20000) - 0x10000));
    put32(edge + 0x38 + 0x10, rnd());
    put32(edge + 0x38 + 0x14, (uint32_t)((int32_t)rnd_below(3) - 1));
    put32(edge + 0x38 + 0x18, rnd());
    put32(edge + 0x38 + 0x1C, (uint32_t)(((int32_t)rnd_below(3) - 1) * 512));
    *pscan = alloc(0x40);
    for (uint32_t i = 0; i < 0x40; i += 4) put32(*pscan + i, rnd());
    put32(*pscan, (200u + rnd_below(200)) << 16 | rnd_below(0x10000));
    put32(*pscan + 4, rnd_below(0x10000));
    put32(*pscan + 0x10, rnd());
    put32(*pscan + 0x14, tiled ? rnd_below(1024) : 4096u + rnd_below(256));
    put32(*pscan + 0x18, rnd());
    put32(*pscan + 0x1C, tiled ? rnd_below(h) * 512u : (64u + rnd_below(64)) * 512u);
    put32(*pscan + 0x20, 512);
    *pdtri = alloc(0x60);
    for (uint32_t i = 0; i < 0x60; i += 4) put32(*pdtri + i, rnd());
    put32(*pdtri, y0);
    put32(*pdtri + 4, y0 + rows);
    put32(*pdtri + 8, y0 * B_SCREEN_W);
    put32(*pdtri + 0xC, (uint32_t)((int32_t)rnd_below(0x500000) - 0x80000));
    put32(*pdtri + 0x10, (uint32_t)((int32_t)rnd_below(0x40000) - 0x20000));
    put32(*pdtri + 0x58, edge);
    bump_walk_from_guest(&c->walk);
}

static int bump_native_cases(unsigned long cases, int bytes_texels) {
    typedef void(__cdecl * scanline_fn)(uint32_t, uint32_t);
    static uint8_t before[0x80000], native[0x80000];
    uint32_t va = bytes_texels ? TEXTURE_LINEAR_SCANLINE_VA : BUMP_LINEAR_SCANLINE_VA;
    scanline_fn native_fn = (scanline_fn)(uintptr_t)va;
    unsigned long ran = 0, differ = 0, state_differ = 0, skipped = 0, spans = 0, pixels = 0, shader_differ = 0;
    if (!load_selfmod()) {
        printf("bump scanlines: SKIP (%s not readable)\n", WATER_GAME_EXE);
        return 1;
    }
    while (ran < cases && skipped < cases * 20) {
        bump_case_t c;
        uint32_t pscan, pdtri, bytes;
        memset(&c, 0, sizeof c);
        c.bytes_texels = bytes_texels;
        bump_setup(&c, &pscan, &pdtri);
        bytes = g_arena - ARENA;
        memcpy(before, G(ARENA), bytes);
        bump_linear_spans(pscan, pdtri, &c.walk, bump_bounds_span, &c);
        memcpy(G(ARENA), before, bytes);
        if (c.written_outside) {
            skipped++;
            continue;
        }
        native_fn(pscan, pdtri);
        memcpy(native, G(ARENA), bytes);
        memcpy(G(ARENA), before, bytes);
        bump_linear_spans(pscan, pdtri, &c.walk, bump_reference_span, &c);
        if (memcmp(G(c.screen), native + (c.screen - ARENA), B_SCREEN_W * (B_ROWS + 8) * 2)) {
            if (differ++ < 5) printf("FAIL bump case %lu: pixels differ from the native routine\n", ran);
        }
        if (memcmp(G(pscan), native + (pscan - ARENA), 0x40) ||
            memcmp(G(pdtri), native + (pdtri - ARENA), 0x60)) {
            if (state_differ++ < 5) printf("FAIL bump case %lu: scanline state differs from the native routine\n", ran);
        }
        spans += c.spans;
        pixels += c.pixels;
        shader_differ += c.shader_differ;
        ran++;
    }
    printf("%s scanlines vs native 0x%08X: %lu cases (%lu spans, %lu pixels): pixels differ in %lu, state in %lu; "
           "shader closed form differs in %lu pixels\n", bytes_texels ? "8-bit textured" : "bump", va, ran, spans,
           pixels, differ, state_differ, shader_differ);
    return !differ && !state_differ && !shader_differ && ran == cases;
}

static void first_span(void* context, const bump_span_t* s) {
    bump_span_t* first = (bump_span_t*)context;
    if (!first->n) *first = *s;
}

/* Issues #9 and #10: a top-row left edge just below x = 0 (16.16 fx in [-1.0, 0)) makes 0x00641142 store its first
 * pixel at pvScreen - 2, one pixel before the surface, and nowhere else outside it. */
static int bump_top_row_underflow(void) {
    typedef void(__cdecl * scanline_fn)(uint32_t, uint32_t);
    static const int32_t edges[] = { -1, -0x8000, -0x10000 };
    enum { CANARY = 64, PIXELS = 3416 };
    scanline_fn native_fn = (scanline_fn)(uintptr_t)BUMP_LINEAR_SCANLINE_VA;
    int ok = 1;
    if (!load_selfmod()) {
        printf("bump top-row underflow: SKIP (%s not readable)\n", WATER_GAME_EXE);
        return 1;
    }
    for (size_t i = 0; i < sizeof edges / sizeof edges[0]; i++) {
        bump_case_t c;
        bump_span_t first;
        uint8_t scan_state[0x40], tri_state[0x60];
        uint32_t pscan, pdtri, block, screen, outside = 0;
        memset(&c, 0, sizeof c);
        bump_setup(&c, &pscan, &pdtri);
        block = alloc(CANARY + PIXELS * 2 + CANARY);
        memset(G(block), 0xCC, CANARY + PIXELS * 2 + CANARY);
        screen = block + CANARY;
        put32(B_SCREEN, screen);
        put32(B_SCREEN_LINE, PIXELS);
        put32(B_EVEN_ROWS, 0);
        put32(pscan, (uint32_t)edges[i]);
        put32(pdtri, 0);
        put32(pdtri + 4, 1);
        put32(pdtri + 8, 0);
        put32(pdtri + 0xC, 5u << 16);
        memcpy(scan_state, G(pscan), sizeof scan_state);
        memcpy(tri_state, G(pdtri), sizeof tri_state);
        memset(&first, 0, sizeof first);
        bump_linear_spans(pscan, pdtri, &c.walk, first_span, &first);
        memcpy(G(pscan), scan_state, sizeof scan_state);
        memcpy(G(pdtri), tri_state, sizeof tri_state);
        native_fn(pscan, pdtri);
        for (uint32_t k = 0; k < CANARY; k++) {
            if (k < CANARY - 2 && *(uint8_t*)G(block + k) != 0xCC) outside++;
            if (*(uint8_t*)G(screen + PIXELS * 2 + k) != 0xCC) outside++;
        }
        if (first.x0 != -1 || first.dst_index != 0xFFFFFFFFu || first.n != 5 || outside ||
            *(uint16_t*)G(screen - 2) == 0xCCCC || *(uint16_t*)G(screen + 6) == 0xCCCC || *(uint16_t*)G(screen + 8) != 0xCCCC) {
            printf("FAIL bump top-row underflow fx=%d: model x0 %d index 0x%08X n %d, %u canary bytes changed\n",
                   edges[i], first.x0, first.dst_index, first.n, outside);
            ok = 0;
        }
    }
    printf("bump top-row underflow: native 0x00640FE0 stores one pixel at pvScreen - 2 for fx in [-1.0, 0): %s\n",
           ok ? "ok" : "FAILED");
    return ok;
}
#else
static int bump_native_cases(unsigned long cases, int bytes_texels) {
    (void)cases;
    printf("%s scanlines: the native SelfMod routine runs on x86 only\n", bytes_texels ? "8-bit textured" : "bump");
    return 1;
}

static int bump_top_row_underflow(void) {
    printf("bump top-row underflow: the native SelfMod routine runs on x86 only\n");
    return 1;
}
#endif

/* An alias entry (a lifted label entered from outside) runs the lifted body. */
static int alias_reaches_lifted(void) {
    int called;
    water_rows_lifted = record_yield;
    g_run.yields = 0;
    g_alias_entry = 0x0060E42Fu;
    water_rows();
    called = g_run.yields == 1;
    g_alias_entry = 0;
    water_rows_lifted = NULL;
    if (!called) printf("FAIL alias entry did not reach the lifted body\n");
    occlusion_test_lifted = record_yield;
    g_run.yields = 0;
    g_alias_entry = 0x00630DAFu;
    occlusion_test();
    if (g_run.yields != 1) {
        printf("FAIL occlusion alias entry did not reach the lifted body\n");
        called = 0;
    }
    g_alias_entry = 0;
    occlusion_test_lifted = NULL;
    polygon_submit_lifted = record_yield;
    g_run.yields = 0;
    g_alias_entry = 0x005593A3u;
    polygon_submit();
    if (g_run.yields != 1) {
        printf("FAIL polygon submission alias entry did not reach the lifted body\n");
        called = 0;
    }
    g_alias_entry = 0;
    polygon_submit_lifted = NULL;
    return called;
}

/* The numbers the real kernel produces for a known wave field: what changes in the texture, and what the observer is given
 * (the wave heights' differences), so the refraction's input can be read off exactly. */
static struct {
    unsigned long n;
    double a_min, a_max, b_min, b_max;
} g_dump;

static void dump_observer(uintptr_t texel, double a, double b) {
    (void)texel;
    if (!g_dump.n || a < g_dump.a_min) g_dump.a_min = a;
    if (!g_dump.n || a > g_dump.a_max) g_dump.a_max = a;
    if (!g_dump.n || b < g_dump.b_min) g_dump.b_min = b;
    if (!g_dump.n || b > g_dump.b_max) g_dump.b_max = b;
    g_dump.n++;
}

static int water_dump(void) {
    enum { W = 256, H = 256, STRIDE = 260, FIRST = 4, LAST = W - 6 };
    const float amplitude = 0.05f, wavelength = 24.0f;
    uint32_t heights, spans, sim, node, dest;
    double want_a_min = 1e30, want_a_max = -1e30, want_b_min = 1e30, want_b_max = -1e30;
    unsigned long changed = 0, distinct = 0, hist[65536 / 64] = { 0 };
    int ok = 1;
    start_t st;
    g_arena = ARENA;
    heights = alloc(STRIDE * STRIDE * 4);
    for (int y = 0; y < STRIDE; y++)
        for (int x = 0; x < STRIDE; x++)
            putf(heights + (uint32_t)(y * STRIDE + x) * 4,
                 amplitude * sinf(6.2831853f * (float)x / wavelength) * cosf(6.2831853f * (float)y / (wavelength * 1.5f)));
    spans = alloc(H * 8);
    for (uint32_t r = 0; r < H; r++) {
        put32(spans + r * 8, FIRST);
        put32(spans + r * 8 + 4, LAST);
    }
    sim = alloc(0x100);
    putf(sim + 0x18, 0.5f);
    putf(sim + 0x2C, 0.5f);
    put32(sim + 0x38, W);
    put32(sim + 0x3C, STRIDE);
    put32(sim + 0x44, heights);
    put32(sim + 0x50, STRIDE);
    put32(sim + 0x98, spans);
    node = alloc(16);
    put32(node, sim);
    dest = alloc(H * W * 2 + 64);
    memset(G(dest), 0xFF, H * W * 2);
    putf(ALPHA_OFFSET, 1.0f);
    putf(ALPHA_SCALE, 7.5f);
    putf(STACK_TOP + 0x10, 10.0f);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&st, 0);
    st.regs[1] = node;
    st.cw = 0x0F7F;
    enter(&st);
    water_rows_observer = dump_observer;
    memset(&g_dump, 0, sizeof g_dump);
    for (uint32_t row = 0; row < H - 6; row++) {
        g_esp = STACK_TOP;
        g_ecx = node;
        put32(STACK_TOP + 8, dest + row * W * 2 + 2);
        put32(STACK_TOP + 0xC, row);
        putf(STACK_TOP + 0x10, 10.0f);
        putf(STACK_TOP + 0x14, 0.3f);
        putf(STACK_TOP + 0x18, -0.2f);
        water_rows();
        /* The walker widens a span by 4 on each side and clamps it to [1, width - 2). */
        for (int x = 1; x < W - 2; x++) {
            double h = *(const float*)G(heights + ((uint32_t)row * STRIDE + (uint32_t)x) * 4);
            double ha = *(const float*)G(heights + ((uint32_t)row * STRIDE + (uint32_t)x + 1) * 4);
            double hb = *(const float*)G(heights + ((uint32_t)(row + 1) * STRIDE + (uint32_t)x) * 4);
            if (h - ha < want_a_min) want_a_min = h - ha;
            if (h - ha > want_a_max) want_a_max = h - ha;
            if (h - hb < want_b_min) want_b_min = h - hb;
            if (h - hb > want_b_max) want_b_max = h - hb;
        }
    }
    water_rows_observer = NULL;
    for (unsigned long i = 0; i < (unsigned long)H * W; i++) {
        uint16_t word = *(const uint16_t*)G(dest + i * 2);
        if (word != 0xFFFF) {
            changed++;
            if (!hist[word / 64]++) distinct++;
        }
    }
    printf("water_rows on a known wave field (%.2f amplitude, %.0f cells): %lu texels changed, %lu distinct 64-code buckets, "
           "observer %lu texels\n  a %.9g..%.9g (expected %.9g..%.9g)\n  b %.9g..%.9g (expected %.9g..%.9g)\n", amplitude,
           wavelength, changed, distinct, g_dump.n, g_dump.a_min, g_dump.a_max, want_a_min, want_a_max, g_dump.b_min,
           g_dump.b_max, want_b_min, want_b_max);
    ok = changed > 0 && g_dump.n == (unsigned long)(W - 3) * (H - 6) && fabs(g_dump.a_min - want_a_min) < 1e-9 && fabs(g_dump.a_max - want_a_max) < 1e-9 &&
         fabs(g_dump.b_min - want_b_min) < 1e-9 && fabs(g_dump.b_max - want_b_max) < 1e-9 && want_a_max > 0.0;
    if (!ok) printf("water_rows numeric dump: FAILED\n");
    return ok;
}

void sub_00626BA0(void);

#ifdef WATER_SPAN_KERNELS
/* The SelfMod affine span walkers (span_kernels.c) against their lifted bodies: random triangles over shared textures,
 * each patch state of the immediates, skipped rows, first calls, yields and rows that write over the walker's state. */
#define SPAN_SELFMOD 0x0063B000u
#define SPAN_SELFMOD_BYTES 0xA000u
#define SPAN_TEX ARENA
#define SPAN_CLUT (ARENA + 0x20000u)
#define SPAN_BUMP (ARENA + 0x40000u)
#define SPAN_CASES (ARENA + 0x41000u)

enum { SPAN_ORDINARY, SPAN_EXPORT, SPAN_BENCH };
static uint32_t g_span_bench_width = 160;

typedef struct {
    uint32_t tex_cache, clut_cache, bump_cache, tex_imm, clut_imm, bump_imm, guard;
} span_site_t;

static const span_site_t k_span_site[SPAN_KINDS] = {
    { 0x00738180u, 0x0073817Cu, 0, 0x0063DD59u, 0x0063DD64u, 0, 0 },
    { 0x00738178u, 0x00738174u, 0, 0x0063DB43u, 0x0063DB63u, 0, 0 },
    { 0x00738198u, 0x00738194u, 0, 0x0063F492u, 0x0063F4B6u, 0, 0x00738098u },
    { 0x007381A0u, 0x0073819Cu, 0, 0x0063F712u, 0x0063F732u, 0, 0x00738000u },
    { 0x007381CCu, 0x007381C8u, 0x007381D0u, 0x006410F4u, 0x00641121u, 0x00641116u, 0 },
};
static const char* const k_span_name[SPAN_KINDS] = { "span_plain", "span_keyed", "span_lit_keyed", "span_lit", "span_bump" };
static void (*const k_span_lifted[SPAN_KINDS])(void) = { lifted_sub_0063DC60, lifted_sub_0063DA50, lifted_sub_0063F360,
                                                         lifted_sub_0063F5E0, lifted_sub_00640FE0 };
static void (*const k_span_alt[SPAN_KINDS])(void) = { lifted_alt_sub_0063DC60, lifted_alt_sub_0063DA50,
                                                      lifted_alt_sub_0063F360, lifted_alt_sub_0063F5E0,
                                                      lifted_alt_sub_00640FE0 };
static int g_selfmod_loaded;

/* The game's SelfMod bytes, so an exported case carries the code tools/kernel_unicorn.py runs. */
static int load_selfmod_bytes(const char* path) {
    FILE* f = fopen(path, "rb");
    uint8_t head[0x400];
    uint32_t pe, sections, optional;
    int ok = 0;
    if (!f) return 0;
    if (fread(head, 1, sizeof head, f) == sizeof head) {
        memcpy(&pe, head + 0x3C, 4);
        sections = pe < 0x300 ? *(uint16_t*)(head + pe + 6) : 0;
        optional = pe < 0x300 ? *(uint16_t*)(head + pe + 20) : 0;
        for (uint32_t i = 0; i < sections && pe + 24 + optional + 40 * (i + 1) <= sizeof head; i++) {
            const uint8_t* s = head + pe + 24 + optional + 40 * i;
            uint32_t va, raw_size, raw;
            memcpy(&va, s + 12, 4);
            memcpy(&raw_size, s + 16, 4);
            memcpy(&raw, s + 20, 4);
            if (memcmp(s, "SelfMod", 7) || 0x00400000u + va != SPAN_SELFMOD || raw_size > SPAN_SELFMOD_BYTES) continue;
            ok = !fseek(f, (long)raw, SEEK_SET) && fread(G(SPAN_SELFMOD), 1, raw_size, f) == raw_size;
        }
    }
    fclose(f);
    return ok;
}

static void span_tables(void) {
    for (uint32_t i = 0; i < 0x20000u; i += 4) {
        uint32_t r = rnd();
        for (int b = 0; b < 4; b++)
            if (((r >> (8 * b)) & 0xC0u) == 0) r &= ~(0xFFu << (8 * b));
        put32(SPAN_TEX + i, r);
        put32(SPAN_CLUT + i, rnd());
    }
    for (uint32_t i = 0; i < 0x400u; i += 4) put32(SPAN_BUMP + i, rnd());
}

static uint32_t rnd_signed(int32_t lo, int32_t hi) { return (uint32_t)(lo + (int32_t)rnd_below((uint32_t)(hi - lo))); }

static void span_setup(span_kind_t kind, int mode) {
    const span_site_t* site = &k_span_site[kind];
    const int bench = mode == SPAN_BENCH, alias = mode == SPAN_ORDINARY && rnd_below(12) == 0;
    const uint32_t pitch = bench ? 640 : 64 + rnd_below(600), rows = bench ? 40 : alias ? 1 + rnd_below(4) : 1 + rnd_below(40);
    const uint32_t screen_bytes = (rows + 4) * pitch * 2 + 8192, x0 = bench ? 200 : rnd_below(pitch);
    const uint32_t line0 = bench ? 0 : rnd_below(pitch), bits = 1 + rnd_below(16);
    const int32_t y0 = (int32_t)rnd_below(2000) - 1000;
    uint32_t screen_buf, screen, scan, tri, inc;
    int tex_same = bench || rnd_below(4), clut_same = bench || rnd_below(4), bump_same = bench || rnd_below(4);
    int stale;
    g_arena = SPAN_CASES;
    screen_buf = alloc(screen_bytes);
    for (uint32_t i = 0; i < screen_bytes; i += 4) put32(screen_buf + i, rnd());
    screen = screen_buf + pitch * 2 + 1024;
    /* A row drawn over pscan leaves the next rows anywhere within 64K pixels: the triangle stays out of their reach. */
    scan = alias ? (screen + 2 * (line0 + x0) + 4 * rnd_below(4)) & ~3u : alloc(0x40);
    tri = alias ? ARENA_END - 0x100u : alloc(0x60), inc = alias ? ARENA_END - 0xA0u : alloc(0x40);
    for (uint32_t i = 0; i < 0x40; i += 4) put32(scan + i, rnd()), put32(inc + i, rnd());
    for (uint32_t i = 0; i < 0x60; i += 4) put32(tri + i, rnd());
    put32(scan, (x0 << 16) | (rnd() & 0xFFFFu));
    put32(scan + 4, rnd_below(4) ? rnd() & 0xFFFFu : rnd());
    put32(inc, bench ? rnd_signed(-0x8000, 0x8000) : rnd_signed(-(4 << 16), 4 << 16));
    put32(inc + 4, rnd_below(4) ? rnd_signed(-0x10000, 0x10000) : rnd());
    put32(tri, (uint32_t)y0);
    put32(tri + 4, (uint32_t)(bench || rnd_below(10) ? y0 + (int32_t)rows : y0 - (int32_t)rnd_below(3)));
    put32(tri + 8, line0);
    put32(tri + 0xC, bench ? g_span_bench_width << 16 : rnd_signed(-(60 << 16), 240 << 16));
    put32(tri + 0x10, bench ? 0 : rnd_signed(-(3 << 16), 3 << 16));
    put32(tri + 0x58, inc - 0x38);

    put32(0x00737E88u, SPAN_TEX);
    put32(0x00737F00u, SPAN_CLUT);
    put32(0x00737E98u, SPAN_BUMP);
    put32(0x00737EC0u, screen);
    put32(0x00737EC4u, pitch);
    put32(0x00737F68u, bench || rnd_below(3) ? 0 : rnd_below(2) ? 1 : rnd());
    put32(0x006699F8u, bench ? 0xFFFFu : rnd_below(6) ? (1u << bits) - 1 : rnd() & 0xFFFFu);
    for (uint32_t va = 0x00737EA0u; va <= 0x00737EACu; va += 4) put32(va, rnd());
    put32(0x00737E40u, rnd()), put32(0x00737E44u, rnd()), put32(0x00737E90u, rnd()), put32(0x00737E94u, rnd());
    put32(0x007373ECu, rnd()), put32(0x00737F04u, rnd()), put32(0x00737410u, rnd()), put32(0x0073805Cu, rnd());
    if (kind != SPAN_BUMP) bump_same = 1;
    stale = !(tex_same && clut_same && bump_same);
    put32(site->tex_cache, tex_same ? SPAN_TEX : rnd());
    put32(site->clut_cache, clut_same ? SPAN_CLUT : rnd());
    put32(site->tex_imm, stale ? rnd() : SPAN_TEX);
    put32(site->clut_imm, stale ? rnd() : SPAN_CLUT);
    if (site->bump_cache) {
        put32(site->bump_cache, bump_same ? SPAN_BUMP : rnd());
        put32(site->bump_imm, stale ? rnd() : SPAN_BUMP);
    }
    if (site->guard) *(uint8_t*)G(site->guard) = (uint8_t)(rnd() | (mode != SPAN_ORDINARY || rnd_below(8) ? 1u : 0u));
    for (uint32_t i = 0; i < 16; i++) put32(STACK_TOP - 0x40 + i * 4, rnd());
    put32(STACK_TOP, RECOMP_RETADDR);
    put32(STACK_TOP + 4, scan);
    put32(STACK_TOP + 8, tri);
}

static void span_case(unsigned long n, span_kind_t kind, int hook, int mode) {
    start_t s;
    g_non_finite = 0;
    span_setup(kind, mode);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.cw = 0x027F;
    g_export_kind = 4 + (int)kind;
    compare(k_span_name[kind], n, k_span_lifted[kind], k_span_alt[kind], span_kernel_entry(kind), &s);
    g_export_kind = -1;
}

/* The kept globals' lookup must answer as a test of the range against every one of them. */
static int span_kept_lookup(void) {
    unsigned long checked = 0, hits = 0, wrong = 0;
    for (int k = 0; k < SPAN_KINDS; k++) {
        uint32_t kept[64];
        const int n = span_kernel_kept((span_kind_t)k, kept, 64);
        for (int i = 0; i < n; i++)
            for (int64_t d = -12; d <= 12; d++)
                for (uint64_t len = 1; len <= 12; len++) {
                    const uint64_t lo = (uint64_t)((int64_t)kept[i] + d);
                    int want = 0;
                    for (int j = 0; j < n; j++) want |= lo < (uint64_t)kept[j] + 4u && kept[j] < lo + len;
                    hits += (unsigned long)want;
                    wrong += (unsigned long)(span_kernel_hits_kept((span_kind_t)k, lo, len) != want);
                    checked++;
                }
        wrong += (unsigned long)span_kernel_hits_kept((span_kind_t)k, 0x10u, 0x40u);
        wrong += (unsigned long)!span_kernel_hits_kept((span_kind_t)k, 0x10u, 0xFFFFFFFFull);
    }
    printf("span kept globals: %lu ranges, %lu reach one, %lu answered differently\n", checked, hits, wrong);
    return checked && hits && !wrong;
}

/* Every kind must have run natively and through each way back to the lifted body the cases can reach. */
static int span_cases(unsigned long per_kind) {
    span_kernel_stats_t st;
    int ok = span_kept_lookup();
    span_tables();
    span_kernels_uninstall();
    for (int k = 0; k < SPAN_KINDS; k++) {
        span_kernel_set_lifted((span_kind_t)k, k_span_lifted[k]);
        for (unsigned long n = 0; n < per_kind; n++) span_case(n, (span_kind_t)k, (int)(n & 1), SPAN_ORDINARY);
    }
    span_kernels_stats(&st);
    for (int k = 0; k < SPAN_KINDS; k++) {
        const uint64_t* c = st.calls[k];
        printf("span cases %s: %llu native (%llu px), fallbacks: %llu first call, %llu yield, %llu alias, %llu size\n",
               k_span_name[k], (unsigned long long)c[SPAN_NATIVE], (unsigned long long)st.pixels[k],
               (unsigned long long)c[SPAN_FALLBACK_GUARD], (unsigned long long)c[SPAN_FALLBACK_YIELD],
               (unsigned long long)c[SPAN_FALLBACK_ALIAS], (unsigned long long)c[SPAN_FALLBACK_SIZE]);
        if (!c[SPAN_NATIVE] || !c[SPAN_FALLBACK_YIELD] || !c[SPAN_FALLBACK_ALIAS] ||
            ((k == SPAN_LIT || k == SPAN_LIT_KEYED) && !c[SPAN_FALLBACK_GUARD]))
            ok = 0;
    }
    if (!ok) printf("span cases: a path was never taken\n");
    return ok;
}

/* The host replacements for stretches of lifted functions (lift_regions.c) against the lifted stretch, extracted from its
 * function by tools/extract_region.cmake and run as the hook runs it: the host function, then the lifted instructions
 * when it declines. */
#define REGION_POLY (ARENA + 0x100u)
#define REGION_ARRAY (ARENA + 0x1000u)
#define REGION_VERTICES (ARENA + 0x8000u)
#define REGION_FRAME (STACK_TOP - 0x100u)

enum { REGION_PLAIN, REGION_AREA_ALIAS, REGION_COUNTER_ALIAS, REGION_YIELD_EDGE };

static void native_region_0053A6C9(void) {
    if (!lift_region_0053A6C9()) lifted_region_0053A6C9();
}

static void region_polygon(int variant, int extremes, uint32_t count) {
    const uint32_t area = REGION_POLY + 0x34u, counter = REGION_FRAME - 8u;
    const uint32_t shared = rnd_below(count);
    uint32_t vertex[512];
    for (uint32_t i = 0; i < count; i++) {
        vertex[i] = i && rnd_below(8) == 0 ? vertex[rnd_below(i)] : REGION_VERTICES + 0x20u * i;
        put32(REGION_ARRAY + 4u * i, 0);
    }
    if (variant == REGION_AREA_ALIAS) vertex[shared] = area - 0xCu + (uint32_t)((int32_t)rnd_below(11) - 7);
    if (variant == REGION_COUNTER_ALIAS) vertex[shared] = counter - 0xCu + (uint32_t)((int32_t)rnd_below(11) - 7);
    for (uint32_t i = 0; i < count; i++) {
        put32(REGION_ARRAY + 4u * i, vertex[i]);
        if (vertex[i] >= REGION_VERTICES) {
            for (uint32_t f = 0; f < 0x20u; f += 4) put32(vertex[i] + f, rnd());
            putf(vertex[i] + 0xCu, rnd_float(-1000.0f, 1000.0f, extremes));
            putf(vertex[i] + 0x10u, rnd_float(-1000.0f, 1000.0f, extremes));
        }
    }
    put32(REGION_POLY, count);
    put32(REGION_POLY + 4u, REGION_ARRAY);
    putf(area, rnd_float(-10.0f, 10.0f, ORDINARY));
}

static void region_case(unsigned long n, int variant, int extremes, int hook) {
    start_t s;
    const uint32_t count = variant == REGION_YIELD_EDGE ? 3u + rnd_below(300) : 3u + rnd_below(variant ? 8 : 38);
    g_non_finite = extremes == NON_FINITE;
    region_polygon(variant, extremes, count);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.regs[0] = count, s.regs[5] = REGION_FRAME, s.regs[6] = REGION_POLY;
    if (variant == REGION_YIELD_EDGE) s.backedges = 0x10000u - (count - 2u) + (uint32_t)((int32_t)rnd_below(7) - 3);
    s.cw = 0x027F;
    compare("lift_region_polygon_area", n, lifted_region_0053A6C9, lifted_alt_region_0053A6C9, native_region_0053A6C9, &s);
}

/* Each way through the host function must have been taken: native, declined at an alias, declined before a yield. */
static int region_cases(unsigned long per_kind) {
    lift_region_stats_t before, after;
    int ok;
    lift_regions_set_enabled(1);
    lift_regions_reset_stats();
    for (unsigned long n = 0; n < per_kind; n++) region_case(n, REGION_PLAIN, ORDINARY, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind; n++) region_case(n, REGION_PLAIN, FINITE_EXTREMES, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind; n++) region_case(n, REGION_PLAIN, NON_FINITE, (int)(n & 1));
    lift_regions_stats(&before);
    for (unsigned long n = 0; n < per_kind / 2; n++) region_case(n, REGION_AREA_ALIAS, ORDINARY, 0);
    for (unsigned long n = 0; n < per_kind / 2; n++) region_case(n, REGION_COUNTER_ALIAS, ORDINARY, 1);
    lift_regions_stats(&after);
    ok = before.native[LIFT_REGION_POLYGON_AREA] && after.native[LIFT_REGION_POLYGON_AREA] == before.native[LIFT_REGION_POLYGON_AREA] &&
         after.lifted[LIFT_REGION_POLYGON_AREA] > before.lifted[LIFT_REGION_POLYGON_AREA];
    for (unsigned long n = 0; n < per_kind; n++) region_case(n, REGION_YIELD_EDGE, ORDINARY, 1);
    lift_regions_stats(&after);
    ok = ok && after.lifted[LIFT_REGION_POLYGON_AREA] > before.lifted[LIFT_REGION_POLYGON_AREA];
    lift_regions_set_enabled(0);
    for (unsigned long n = 0; n < 20; n++) region_case(n, REGION_PLAIN, ORDINARY, 0);
    lift_regions_stats(&before);
    lift_regions_set_enabled(1);
    printf("region cases polygon_area: %llu native (%llu triangles), %llu left to the lifted stretch\n",
           (unsigned long long)after.native[LIFT_REGION_POLYGON_AREA], (unsigned long long)after.work[LIFT_REGION_POLYGON_AREA],
           (unsigned long long)before.lifted[LIFT_REGION_POLYGON_AREA]);
    if (!ok) printf("region cases: a path was never taken\n");
    return ok;
}

/* The TL vertex loops of sub_0055B560 and sub_0055D8B0 (lift_region_0055C933, 0055CAC4, 0055DB7A): random depths across
 * the fog table, vertex pointers shared between vertices, a second polygon, and the aliases and yields that must leave
 * them to the lifted loop. */
#define FOG_POLY (ARENA + 0x200u)
#define FOG_POLY_REST (ARENA + 0x240u)
#define FOG_ARRAY (ARENA + 0x2000u)
#define FOG_TABLE_AT (ARENA + 0x3000u)
#define FOG_VERTEX_AT (ARENA + 0x10000u)
#define FOG_OBJECT (ARENA + 0x280u)
#define LIT_MATERIAL (ARENA + 0x4000u)
#define FOG_STACK_OUT (REGION_FRAME - 0x1800u)
#define FOG_GLOBAL_OUT 0x00738340u

enum { FOG_PLAIN, FOG_VERTEX_IN_OUTPUT, FOG_VERTEX_IN_FRAME, FOG_YIELD_EDGE };

static void native_region_0055904E(void) {
    if (!lift_region_0055904E()) lifted_region_0055904E();
}

static void native_region_0055C933(void) {
    if (!lift_region_0055C933()) lifted_region_0055C933();
}

static void native_region_0055CAC4(void) {
    if (!lift_region_0055CAC4()) lifted_region_0055CAC4();
}

static void native_region_0055DB7A(void) {
    if (!lift_region_0055DB7A()) lifted_region_0055DB7A();
}

static const struct {
    const char* name;
    recomp_func_t lifted, alt, native;
    int (*host)(void);
    int32_t polygon;
    int from_edi;
    uint32_t out;
} k_fog_loop[] = {
    { "lift_region_fog_vertices_gouraud", lifted_region_0055C933, lifted_alt_region_0055C933, native_region_0055C933,
      lift_region_0055C933, -0x24, 0, FOG_GLOBAL_OUT },
    { "lift_region_fog_vertices_flat", lifted_region_0055CAC4, lifted_alt_region_0055CAC4, native_region_0055CAC4,
      lift_region_0055CAC4, -0x24, 0, FOG_GLOBAL_OUT },
    { "lift_region_fog_vertices", lifted_region_0055DB7A, lifted_alt_region_0055DB7A, native_region_0055DB7A,
      lift_region_0055DB7A, -0xC, 1, FOG_GLOBAL_OUT },
    { "lift_region_fog_vertices_material", lifted_region_0055904E, lifted_alt_region_0055904E, native_region_0055904E,
      lift_region_0055904E, 8, 1, FOG_STACK_OUT },
};
#define FOG_LOOPS (sizeof k_fog_loop / sizeof k_fog_loop[0])

static uint32_t fog_polygon(int variant, int extremes, uint32_t n, uint32_t out) {
    const uint32_t count = 1u + rnd_below(rnd_below(4) ? 64 : 3);
    for (uint32_t i = 0; i < count; i++) putf(FOG_TABLE_AT + 4u * i, rnd_float(0.0f, 7.0f, extremes));
    put32(0x00732874u, count);
    put32(0x00732878u, FOG_TABLE_AT);
    putf(0x007382B8u, rnd_float(-64.0f, 64.0f, extremes));
    putf(0x007382BCu, rnd_float(-64.0f, 64.0f, extremes));
    put32(0x006474D0u, 0), put32(0x006474D4u, 0x3F000000u), put32(0x00645C34u, 0x3F800000u);
    put32(0x0064E72Cu, 0x3F7D70A4u), put32(0x0064E730u, 0x3F800000u), put32(0x0064E734u, 0x3E1D89D9u);
    put32(0x0064DBCCu, 0x437F0000u);
    put32(0x0064E708u, 0x3F7D70A4u), put32(0x0064E70Cu, 0x3F800000u), put32(0x0064E710u, 0x3E1D89D9u);
    put32(P_FTOL_IMPORT, FAKE_FTOL);
    putf(FOG_OBJECT + 0x10u, rnd_float(0.5f, 2.0f, extremes));
    for (uint32_t poly = 0; poly < 2; poly++) {
        const uint32_t at = poly ? FOG_POLY_REST : FOG_POLY, array = FOG_ARRAY + 0x400u * poly;
        put32(at, n), put32(at + 4u, array);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t v = FOG_VERTEX_AT + 0x40u * (rnd_below(4) ? i + 0x80u * poly : rnd_below(n));
            if (variant == FOG_VERTEX_IN_OUTPUT && i == n / 2) v = out + rnd_below(0x20u * n - 4u);
            if (variant == FOG_VERTEX_IN_FRAME && i == n / 2) v = REGION_FRAME - 0x30u + rnd_below(0x20);
            put32(array + 4u * i, v);
        }
    }
    for (uint32_t i = 0; i < 0x100u; i++) {
        const uint32_t v = FOG_VERTEX_AT + 0x40u * i;
        for (uint32_t f = 0; f < 0x24u; f += 4) put32(v + f, rnd());
        putf(v + 4u, rnd_below(8) ? rnd_float(0.0f, 1.2f, extremes) : rnd_float(-0.5f, 2.0f, extremes));
        putf(v + 0xCu, rnd_float(-2000.0f, 2000.0f, extremes));
        putf(v + 0x10u, rnd_float(-2000.0f, 2000.0f, extremes));
        putf(v + 0x14u, rnd_below(4) ? rnd_float(0.0f, 1.0f, extremes) : rnd_float(0.98f, 1.5f, extremes));
    }
    for (uint32_t i = 0; i < 0x20u * 0x80u; i += 4) put32(out + i, rnd());
    return count;
}

static void fog_case(unsigned long n, size_t loop, int variant, int extremes, int hook) {
    start_t s;
    const uint32_t vertices = variant == FOG_YIELD_EDGE ? 1u + rnd_below(128) : 1u + rnd_below(rnd_below(3) ? 12 : 128);
    g_non_finite = extremes == NON_FINITE;
    fog_polygon(variant, extremes, vertices, k_fog_loop[loop].out);
    for (uint32_t i = 0; i < 0x140u; i += 4) put32(REGION_FRAME - 0x140u + i, rnd());
    if (k_fog_loop[loop].out == FOG_STACK_OUT) put32(REGION_FRAME - 0x20u, FOG_OBJECT);
    put32(REGION_FRAME + (uint32_t)k_fog_loop[loop].polygon,
          k_fog_loop[loop].from_edi ? (rnd_below(8) ? FOG_POLY_REST : FOG_POLY) : (rnd_below(2) ? FOG_POLY_REST : FOG_POLY));
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.regs[3] = vertices - 1u, s.regs[4] = REGION_FRAME - 0x180u, s.regs[5] = REGION_FRAME, s.regs[7] = FOG_POLY;
    if (k_fog_loop[loop].out == FOG_STACK_OUT) s.regs[6] = FOG_STACK_OUT;
    if (variant == FOG_YIELD_EDGE) s.backedges = 0x10000u - vertices + (uint32_t)((int32_t)rnd_below(7) - 3);
    s.cw = 0x027F;
    g_export_kind = k_fog_loop[loop].out == FOG_STACK_OUT ? 15 : loop == 0 ? 13 : loop == 1 ? 14 : 16;
    compare(k_fog_loop[loop].name, n, k_fog_loop[loop].lifted, k_fog_loop[loop].alt, k_fog_loop[loop].native, &s);
    g_export_kind = -1;
}

static int fog_region_cases(unsigned long per_kind) {
    lift_region_stats_t before, after;
    const lift_region_kind_t k = LIFT_REGION_FOG_VERTICES;
    int ok;
    lift_regions_set_enabled(1);
    lift_regions_reset_stats();
    for (unsigned long n = 0; n < per_kind; n++) fog_case(n, n % FOG_LOOPS, FOG_PLAIN, ORDINARY, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind; n++) fog_case(n, n % FOG_LOOPS, FOG_PLAIN, FINITE_EXTREMES, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind; n++) fog_case(n, n % FOG_LOOPS, FOG_PLAIN, NON_FINITE, (int)(n & 1));
    lift_regions_stats(&before);
    for (unsigned long n = 0; n < per_kind / 2; n++) fog_case(n, n % FOG_LOOPS, FOG_VERTEX_IN_OUTPUT, ORDINARY, 0);
    for (unsigned long n = 0; n < per_kind / 2; n++) fog_case(n, n % FOG_LOOPS, FOG_VERTEX_IN_FRAME, ORDINARY, 1);
    lift_regions_stats(&after);
    ok = before.native[k] && after.native[k] == before.native[k] && after.lifted[k] > before.lifted[k];
    if (!ok)
        printf("region cases fog_vertices: aliases ran natively (%llu to %llu) or never declined (%llu to %llu)\n",
               (unsigned long long)before.native[k], (unsigned long long)after.native[k],
               (unsigned long long)before.lifted[k], (unsigned long long)after.lifted[k]);
    before = after;
    for (unsigned long n = 0; n < per_kind; n++) fog_case(n, n % FOG_LOOPS, FOG_YIELD_EDGE, ORDINARY, 1);
    lift_regions_stats(&after);
    ok = ok && after.lifted[k] > before.lifted[k];
    printf("region cases fog_vertices: %llu native (%llu vertices), %llu left to the lifted stretch\n",
           (unsigned long long)after.native[k], (unsigned long long)after.work[k], (unsigned long long)after.lifted[k]);
    if (!ok) printf("region cases fog_vertices: a path was never taken\n");
    return ok;
}

static int ascending(const void* a, const void* b) {
    const double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

#define BENCH_RUNS 15

/* ns per call over BENCH_RUNS batches, lifted and host alternating: median [10th..90th percentile]. */
static void bench_region(const start_t* s, void (*prepare)(void), recomp_func_t lifted, int (*host)(void)) {
    const int calls = 4000;
    double ns[2][BENCH_RUNS];
    for (int run = 0; run < 2 * BENCH_RUNS; run++) {
        const int side = run & 1;
        double t0;
        enter(s);
        t0 = seconds();
        for (int i = 0; i < calls; i++) {
            prepare();
            if (side) (void)host();
            else lifted();
        }
        ns[side][run / 2] = (seconds() - t0) * 1e9 / calls;
    }
    for (int side = 0; side < 2; side++) qsort(ns[side], BENCH_RUNS, sizeof ns[side][0], ascending);
    printf(" %.0f [%.0f..%.0f] / %.0f [%.0f..%.0f]", ns[0][BENCH_RUNS / 2], ns[0][1], ns[0][BENCH_RUNS - 2],
           ns[1][BENCH_RUNS / 2], ns[1][1], ns[1][BENCH_RUNS - 2]);
}

static uint32_t g_bench_count, g_bench_out;

static void prepare_fog(void) {
    g_ebx = g_bench_count - 1u, g_ebp = REGION_FRAME, g_esp = REGION_FRAME - 0x180u, g_edi = FOG_POLY;
    g_esi = g_bench_out;
}

static void fog_region_benchmark(void) {
    static const uint32_t counts[] = { 3, 4, 16, 64 };
    for (size_t loop = 0; loop < FOG_LOOPS; loop++) {
        printf("benchmark: %s, ns per polygon, lifted / host:", k_fog_loop[loop].name);
        for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
            start_t s;
            g_non_finite = 0;
            g_bench_count = counts[c], g_bench_out = k_fog_loop[loop].out;
            fog_polygon(FOG_PLAIN, ORDINARY, counts[c], g_bench_out);
            put32(REGION_FRAME + (uint32_t)k_fog_loop[loop].polygon, FOG_POLY);
            if (g_bench_out == FOG_STACK_OUT) put32(REGION_FRAME - 0x20u, FOG_OBJECT);
            memcpy(g_initial, G(REGION_LO), sizeof g_initial);
            random_start(&s, 0);
            s.regs[4] = REGION_FRAME - 0x180u, s.regs[5] = REGION_FRAME, s.cw = 0x027F;
            printf(" | %u vertices:", counts[c]);
            bench_region(&s, prepare_fog, k_fog_loop[loop].lifted, k_fog_loop[loop].host);
        }
        printf("\n");
    }
}

/* The lit loop of sub_0055B560 (lift_region_0055B931). */
enum { LIT_PLAIN, LIT_NO_TABLE, LIT_VERTEX_IN_OUTPUT, LIT_VERTEX_IN_FRAME, LIT_MATERIAL_IN_OUTPUT, LIT_YIELD_EDGE };

static void native_region_0055B931(void) {
    if (!lift_region_0055B931()) lifted_region_0055B931();
}

static void lit_setup(int variant, int extremes, uint32_t n) {
    uint32_t limit, material = LIT_MATERIAL;
    fog_polygon(FOG_PLAIN, extremes, n, FOG_GLOBAL_OUT);
    for (uint32_t i = 0; i < 0x180u; i += 4) put32(REGION_FRAME - 0x180u + i, rnd());
    put32(0x0064C49Cu, 0x3F7FFFFEu);
    { double one = 1.0; memcpy(G(0x00646570u), &one, 8); }
    for (uint32_t i = 0; i < 0x60u; i += 4) put32(LIT_MATERIAL + i, rnd());
    limit = rnd_below(8) ? rnd_below(200) : rnd_below(2);
    put32(LIT_MATERIAL + 0x2Cu, limit);
    put32(LIT_MATERIAL + 0x14u, rnd_below(16) ? limit + 1u + rnd_below(300) : limit + rnd_below(2));
    putf(LIT_MATERIAL + 0x30u, rnd_float(0.0f, 1.0f, extremes));
    put32(LIT_MATERIAL + 0x54u, variant == LIT_NO_TABLE ? 0u : 0x7A000000u);
    for (uint32_t i = 0; i < 0x100u; i++) {
        const uint32_t v = FOG_VERTEX_AT + 0x40u * i;
        putf(v + 0x18u, rnd_below(8) ? rnd_float(-10.0f, (float)limit + 300.0f, extremes) : (float)limit);
    }
    if (variant == LIT_VERTEX_IN_OUTPUT) put32(FOG_ARRAY + 4u * (n / 2), FOG_GLOBAL_OUT + rnd_below(0x20u * n - 4u));
    if (variant == LIT_VERTEX_IN_FRAME) put32(FOG_ARRAY + 4u * (n / 2), REGION_FRAME - 0x154u + rnd_below(0x130));
    if (variant == LIT_MATERIAL_IN_OUTPUT) {
        material = FOG_GLOBAL_OUT - 0x40u + 4u * rnd_below(8);
        put32(material + 0x54u, 0x7A000000u);
    }
    g_log_base = ARENA + 0x5000u, g_log_end = g_log_base + 0x1000u;
    put32(REGION_FRAME - 0x24u, FOG_POLY);
    put32(REGION_FRAME - 0x1Cu, material);
    put32(REGION_FRAME - 0x18u, n - 1u);
}

static void lit_case(unsigned long number, int variant, int extremes, int hook) {
    start_t s;
    const uint32_t n = 1u + rnd_below(rnd_below(3) ? 12 : 128);
    g_non_finite = extremes == NON_FINITE;
    lit_setup(variant, extremes, n);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.regs[4] = REGION_FRAME - 0x180u, s.regs[5] = REGION_FRAME, s.regs[6] = n - 1u;
    if (variant == LIT_YIELD_EDGE) s.backedges = 0x10000u - n + (uint32_t)((int32_t)rnd_below(7) - 3);
    s.cw = 0x027F;
    g_export_kind = 17;
    compare("lift_region_lit_vertices", number, lifted_region_0055B931, lifted_alt_region_0055B931, native_region_0055B931,
            &s);
    g_export_kind = -1;
}

/* Every group ran natively on plain inputs and was declined on the aliased ones and at a yield. */
static int region_paths(const char* what, lift_region_kind_t k, const lift_region_stats_t* plain,
                        const lift_region_stats_t* declined) {
    lift_region_stats_t now;
    int ok;
    lift_regions_stats(&now);
    ok = plain->native[k] && declined->native[k] == plain->native[k] && declined->lifted[k] > plain->lifted[k] &&
         now.lifted[k] > declined->lifted[k];
    printf("region cases %s: %llu native (%llu vertices), %llu left to the lifted stretch%s\n", what,
           (unsigned long long)now.native[k], (unsigned long long)now.work[k], (unsigned long long)now.lifted[k],
           ok ? "" : " -- A PATH WAS NEVER TAKEN OR AN ALIAS RAN NATIVELY");
    return ok;
}

static int lit_region_cases(unsigned long per_kind) {
    lift_region_stats_t plain, aliased;
    int ok = 1;
    lift_regions_set_enabled(1);

    lift_regions_reset_stats();
    for (unsigned long n = 0; n < 3 * per_kind; n++) lit_case(n, LIT_PLAIN, (int)(n % 3), (int)(n & 1));
    lift_regions_stats(&plain);
    for (unsigned long n = 0; n < per_kind; n++) lit_case(n, LIT_NO_TABLE + (int)(n % 4), ORDINARY, (int)(n & 1));
    lift_regions_stats(&aliased);
    for (unsigned long n = 0; n < per_kind; n++) lit_case(n, LIT_YIELD_EDGE, ORDINARY, 1);
    ok = region_paths("lit_vertices", LIFT_REGION_LIT_VERTICES, &plain, &aliased) && ok;

    return ok;
}

static void prepare_lit(void) {
    g_esi = g_bench_count - 1u, g_ebp = REGION_FRAME, g_esp = REGION_FRAME - 0x180u;
    put32(REGION_FRAME - 0x18u, g_bench_count - 1u);
}

static void lit_region_benchmark(void) {
    static const uint32_t counts[] = { 3, 4, 16, 64 };
    start_t s;
    g_non_finite = 0;
    printf("benchmark: lift_region_lit_vertices, ns per polygon, lifted / host:");
    for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
        g_bench_count = counts[c];
        lit_setup(LIT_PLAIN, ORDINARY, counts[c]);
        memcpy(g_initial, G(REGION_LO), sizeof g_initial);
        random_start(&s, 0);
        s.regs[4] = REGION_FRAME - 0x180u, s.regs[5] = REGION_FRAME, s.cw = 0x027F;
        printf(" | %u vertices:", counts[c]);
        bench_region(&s, prepare_lit, lifted_region_0055B931, lift_region_0055B931);
    }
    printf("\n");
}

/* Lifted code reads guest memory without volatile (RECOMP_MEM_PLAIN). A wait loop on a flag another thread sets must still
 * end, with a yield hook installed and without one. */
#define PLAIN_FLAG 0x00760100u
static volatile long g_plain_waited;

#ifdef _WIN32
static DWORD WINAPI plain_waiter(LPVOID unused) {
    (void)unused;
    plain_memory_wait();
    InterlockedExchange(&g_plain_waited, 1);
    return 0;
}
#else
static void* plain_waiter(void* unused) {
    (void)unused;
    plain_memory_wait();
    __atomic_store_n(&g_plain_waited, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
#endif

static void plain_yield(void) {}

static int plain_wait_case(const char* name, void (*hook)(void)) {
    int waited_ms = 0;
    put32(PLAIN_FLAG, 0);
    g_plain_waited = 0;
    g_backedges = 0;
    recomp_yield_hook = hook;
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, plain_waiter, NULL, 0, NULL);
    if (!thread) return 0;
    Sleep(50);
    *(volatile uint32_t*)G(PLAIN_FLAG) = 1;
    while (!g_plain_waited && waited_ms < 3000) Sleep(10), waited_ms += 10;
    if (g_plain_waited) CloseHandle(thread);
#else
    pthread_t thread;
    if (pthread_create(&thread, NULL, plain_waiter, NULL)) return 0;
    struct timespec tick = { 0, 10000000 };
    nanosleep(&(struct timespec){ 0, 50000000 }, NULL);
    *(volatile uint32_t*)G(PLAIN_FLAG) = 1;
    while (!__atomic_load_n(&g_plain_waited, __ATOMIC_SEQ_CST) && waited_ms < 3000) nanosleep(&tick, NULL), waited_ms += 10;
    if (g_plain_waited) pthread_join(thread, NULL);
#endif
    recomp_yield_hook = NULL;
    printf("plain memory wait loop %s: %s\n", name, g_plain_waited ? "ended" : "never saw the flag");
    return g_plain_waited != 0;
}

static int plain_memory_cases(void) {
    const int with_hook = plain_wait_case("with a yield hook", plain_yield);
    if (!with_hook) {
        printf("plain memory: a wait loop never ended with a yield hook; stopping\n");
        fflush(stdout);
        exit(1);
    }
    return plain_wait_case("without a yield hook", NULL);
}

static void region_benchmark(void) {
    static const uint32_t counts[] = { 3, 4, 6, 8, 12, 24 };
    printf("benchmark: polygon area region, ns per call (lifted / host):");
    for (size_t c = 0; c < sizeof counts / sizeof counts[0]; c++) {
        const int calls = 200000;
        start_t s;
        double t0, lifted, native;
        g_non_finite = 0;
        region_polygon(REGION_PLAIN, ORDINARY, counts[c]);
        memcpy(g_initial, G(REGION_LO), sizeof g_initial);
        random_start(&s, 0);
        s.regs[0] = counts[c], s.regs[5] = REGION_FRAME, s.regs[6] = REGION_POLY;
        enter(&s);
        t0 = seconds();
        for (int i = 0; i < calls; i++) {
            g_eax = counts[c], g_ebp = REGION_FRAME, g_esi = REGION_POLY;
            lifted_region_0053A6C9();
        }
        lifted = seconds() - t0;
        enter(&s);
        t0 = seconds();
        for (int i = 0; i < calls; i++) {
            g_eax = counts[c], g_ebp = REGION_FRAME, g_esi = REGION_POLY;
            lift_region_0053A6C9();
        }
        native = seconds() - t0;
        printf(" %u vertices %.0f/%.0f", counts[c], lifted * 1e9 / calls, native * 1e9 / calls);
    }
    printf("\n");
}

/* Rows as short as the game's (most are a few dozen pixels): the time per row shows the fixed cost, per pixel the rest. */
static void span_benchmark(void) {
    static const uint32_t widths[] = { 8, 16, 24, 32, 48, 64, 96, 160 };
    for (int k = 0; k < SPAN_KINDS; k++) {
        printf("benchmark: %s per 40-row call, ns per row (lifted / host):", k_span_name[k]);
        for (size_t w = 0; w < sizeof widths / sizeof widths[0]; w++) {
            const int calls = (int)(400000u / widths[w]);
            uint8_t scan_bytes[0x24], tri_bytes[0x14];
            uint32_t scan, tri;
            double t0, lifted, kernel;
            span_tables();
            g_span_bench_width = widths[w];
            span_setup((span_kind_t)k, SPAN_BENCH);
            scan = get32(STACK_TOP + 4), tri = get32(STACK_TOP + 8);
            memcpy(scan_bytes, G(scan), sizeof scan_bytes);
            memcpy(tri_bytes, G(tri), sizeof tri_bytes);
            recomp_yield_hook = NULL;
            span_kernel_set_lifted((span_kind_t)k, k_span_lifted[k]);
            lifted = kernel = 1e9;
            for (int rep = 0; rep < 5; rep++) {
                double took;
                t0 = seconds();
                for (int i = 0; i < calls; i++) {
                    memcpy(G(scan), scan_bytes, sizeof scan_bytes), memcpy(G(tri), tri_bytes, sizeof tri_bytes);
                    g_esp = STACK_TOP, g_backedges = 0;
                    k_span_lifted[k]();
                }
                took = (seconds() - t0) / calls / 40.0;
                if (took < lifted) lifted = took;
                t0 = seconds();
                for (int i = 0; i < calls; i++) {
                    memcpy(G(scan), scan_bytes, sizeof scan_bytes), memcpy(G(tri), tri_bytes, sizeof tri_bytes);
                    g_esp = STACK_TOP, g_backedges = 0;
                    span_kernel_entry((span_kind_t)k)();
                }
                took = (seconds() - t0) / calls / 40.0;
                if (took < kernel) kernel = took;
            }
            printf(" %u px %.0f/%.0f", widths[w], lifted * 1e9, kernel * 1e9);
        }
        printf("\n");
    }
    g_span_bench_width = 160;
}

static void span_benchmark_160(void) {
    const int calls = 4000;
    span_kernel_stats_t before, after;
    span_tables();
    for (int k = 0; k < SPAN_KINDS; k++) {
        uint8_t scan_bytes[0x24], tri_bytes[0x14];
        uint32_t scan, tri;
        double t0, lifted, kernel;
        span_setup((span_kind_t)k, SPAN_BENCH);
        scan = get32(STACK_TOP + 4), tri = get32(STACK_TOP + 8);
        memcpy(scan_bytes, G(scan), sizeof scan_bytes);
        memcpy(tri_bytes, G(tri), sizeof tri_bytes);
        recomp_yield_hook = NULL;
        span_kernel_set_lifted((span_kind_t)k, k_span_lifted[k]);
        t0 = seconds();
        for (int i = 0; i < calls; i++) {
            memcpy(G(scan), scan_bytes, sizeof scan_bytes), memcpy(G(tri), tri_bytes, sizeof tri_bytes);
            g_esp = STACK_TOP, g_backedges = 0;
            k_span_lifted[k]();
        }
        lifted = (seconds() - t0) / calls;
        span_kernels_stats(&before);
        t0 = seconds();
        for (int i = 0; i < calls; i++) {
            memcpy(G(scan), scan_bytes, sizeof scan_bytes), memcpy(G(tri), tri_bytes, sizeof tri_bytes);
            g_esp = STACK_TOP, g_backedges = 0;
            span_kernel_entry((span_kind_t)k)();
        }
        kernel = (seconds() - t0) / calls;
        span_kernels_stats(&after);
        printf("benchmark: %s (40 rows, %.0f px) lifted %.2f us, host %.2f us (x%.1f); host path %llu of %d\n",
               k_span_name[k], (double)(after.pixels[k] - before.pixels[k]) / calls, lifted * 1e6, kernel * 1e6,
               lifted / kernel, (unsigned long long)(after.calls[k][SPAN_NATIVE] - before.calls[k][SPAN_NATIVE]), calls);
    }
}

/* A render polygon's bounds (render_bounds.c): vertices as screen floats or arbitrary bits, each early return, every
 * rounding mode, yields, and vertex pointers into the routine's own frame. */
#define B_BORDER 0x00732A68u
static unsigned long g_bounds_paths[2];

static uint32_t f_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static uint32_t bounds_coordinate(int wild) {
    return wild ? rnd() : rnd_below(8) ? f_bits(rnd_range(0.0f, 2048.0f)) : f_bits(rnd_range(-4.0f, 4.0f));
}

/* fixed: that many vertices, none in the frame (0: a random polygon). */
static void bounds_setup(int wild, uint32_t max_vertices, uint32_t fixed) {
    const uint32_t count = fixed ? fixed : rnd_below(12) ? 1 + rnd_below(max_vertices) : rnd_below(2);
    const int alias = !fixed && rnd_below(24) == 0, narrow = !fixed && rnd_below(3) == 0;
    const float bx = (float)rnd_below(1024), by = (float)rnd_below(768);
    uint32_t self, verts;
    g_arena = ARENA;
    self = alloc(0x80);
    for (uint32_t i = 0; i < 0x80; i += 4) put32(self + i, rnd());
    verts = alloc(4 * (count + 1));
    put32(self, count);
    put32(self + 4, verts);
    put32(self + 0x74, rnd_below(3) ? 0 : 1);
    for (uint32_t i = 0; i <= count; i++) {
        const uint32_t v = alias && i == count / 2 ? STACK_TOP - 0x20 : alloc(0x20);
        if (v < STACK_TOP - 0x40)
            for (uint32_t f = 0; f < 0x20; f += 4) put32(v + f, rnd());
        put32(v + 4, bounds_coordinate(wild));
        put32(v + 0xC, narrow ? f_bits(bx + rnd_range(0.0f, 0.9f)) : bounds_coordinate(wild));
        put32(v + 0x10, narrow && rnd_below(2) ? f_bits(by + rnd_range(0.0f, 0.9f)) : bounds_coordinate(wild));
        put32(verts + 4 * i, v);
    }
    put32(B_BORDER, rnd_below(6) ? 0x3F000000u : bounds_coordinate(1));
    for (uint32_t i = 0; i < 16; i++) put32(STACK_TOP - 0x40 + i * 4, rnd());
    put32(STACK_TOP, RECOMP_RETADDR);
    put32(STACK_TOP + 4, rnd_below(2) ? rnd() & ~0xFFu : rnd() | 1u);
    g_polygon_self = self;
}

static void bounds_case(unsigned long n, int wild, int hook) {
    start_t s;
    g_non_finite = 0;
    bounds_setup(wild, 40, 0);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.regs[1] = g_polygon_self;
    s.cw = k_control_words[rnd_below(4)];
    g_export_kind = 9;
    compare("render_bounds", n, lifted_sub_0053A4A0, lifted_alt_sub_0053A4A0, render_bounds, &s);
    g_export_kind = -1;
    g_bounds_paths[g_eax & 0xFFu ? 1 : 0]++;
}

static void bounds_benchmark(void) {
    const int calls = 200000;
    start_t s;
    double t0, lifted, kernel;
    uint32_t self;
    put32(B_BORDER, 0x3F000000u);
    bounds_setup(0, 10, 10);
    self = g_polygon_self;
    put32(self + 0x74, 0);
    put32(STACK_TOP + 4, 0);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, 0);
    s.cw = 0x027F;
    render_bounds_lifted = lifted_sub_0053A4A0;
    enter(&s);
    t0 = seconds();
    for (int i = 0; i < calls; i++) {
        g_esp = STACK_TOP, g_ecx = self, g_backedges = 0;
        lifted_sub_0053A4A0();
    }
    lifted = (seconds() - t0) / calls;
    enter(&s);
    t0 = seconds();
    for (int i = 0; i < calls; i++) {
        g_esp = STACK_TOP, g_ecx = self, g_backedges = 0;
        render_bounds();
    }
    kernel = (seconds() - t0) / calls;
    printf("benchmark: render polygon bounds (10 vertices) lifted %.1f ns, host %.1f ns (x%.1f)\n", lifted * 1e9,
           kernel * 1e9, lifted / kernel);
}

/* The render polygon list's occlusion pass (polygon_partition.c): flagged candidates and occluders with random
 * rectangles and depths, vertex counts from none to six, vertices as screen floats or arbitrary bits, depth keys with
 * the top bit set, yields, and vertex pointers into the routine's own frame. */
#define PP_SCALE 0x006474D4u
static unsigned long g_partition_hits, g_partition_misses;

static uint32_t partition_coordinate(int wild) { return wild ? rnd() : f_bits(rnd_range(-100.0f, 300.0f)); }

static uint32_t partition_setup(uint32_t max_polygons, int wild, int stack_alias, int top_bit_keys, int fixed) {
    const uint32_t count = fixed ? (uint32_t)fixed : rnd_below(10) == 0 ? rnd_below(4) : 1 + rnd_below(max_polygons);
    uint32_t object, base;
    g_arena = ARENA;
    object = alloc(8);
    base = alloc(0x7C * count + 4);
    put32(object, count);
    put32(object + 4, base);
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t p = base + i * 0x7C, vertices = rnd_below(7), table = alloc(4 * (vertices + 1));
        uint8_t* const m = (uint8_t*)G(p);
        const int32_t x0 = (int32_t)rnd_below(240) - 20, y0 = (int32_t)rnd_below(240) - 20;
        uint32_t zmin = f_bits(rnd_range(0.5f, 100.0f)), zmax = zmin + rnd_below(1u << 22) - (rnd_below(4) == 0 ? 1u << 22 : 0);
        for (uint32_t f = 0; f < 0x7C; f += 4) put32(p + f, rnd());
        if (top_bit_keys && rnd_below(2)) zmin = rnd(), zmax = rnd();
        if (rnd_below(8) == 0) zmax = zmin;
        m[0x71] = rnd_below(5) ? (rnd_below(4) ? 1 : (uint8_t)(rnd() | 2)) : 0;
        m[0x73] = rnd_below(2) ? (uint8_t)(1 + rnd_below(255)) : 0;
        put32(p + 0x74, rnd_below(5) ? 0 : rnd());
        put32(p + 0x4C, wild ? rnd() : (uint32_t)x0);
        put32(p + 0x50, wild ? rnd() : (uint32_t)y0);
        put32(p + 0x54, wild ? rnd() : (uint32_t)(x0 + (int32_t)rnd_below(70) - 5));
        put32(p + 0x58, wild ? rnd() : (uint32_t)(y0 + (int32_t)rnd_below(70) - 5));
        put32(p + 0x5C, zmin);
        put32(p + 0x60, zmax);
        put32(p, vertices);
        put32(p + 4, table);
        for (uint32_t v = 0; v <= vertices; v++) {
            const uint32_t vertex = stack_alias && i == count / 2 && v == 1 ? STACK_TOP - 0x40 : alloc(0x20);
            if (vertex < STACK_TOP - 0x60)
                for (uint32_t f = 0; f < 0x20; f += 4) put32(vertex + f, rnd());
            put32(vertex + 0xC, partition_coordinate(wild));
            put32(vertex + 0x10, partition_coordinate(wild));
            put32(table + 4 * v, vertex);
        }
    }
    putf(PP_SCALE, rnd_below(8) ? rnd_range(0.25f, 2.0f) : rnd_float(-4.0f, 4.0f, FINITE_EXTREMES));
    for (uint32_t i = 0; i < 24; i++) put32(STACK_TOP - 0x60 + i * 4, rnd());
    put32(STACK_TOP, RECOMP_RETADDR);
    put32(STACK_TOP + 4, object);
    put32(STACK_TOP + 8, rnd());
    return base;
}

static void partition_count(uint32_t base, uint32_t polygons) {
    for (uint32_t i = 0; i < polygons; i++) {
        const uint32_t p = base + i * 0x7C, at = p - REGION_LO;
        if (!g_initial[at + 0x71] || !g_initial[at + 0x73]) continue;
        if (g_after[at + 0x71] == 1) g_partition_hits++;
        else g_partition_misses++;
    }
}

static void partition_case(unsigned long n, int wild, int hook, int level, uint32_t max_polygons, int stack_alias,
                           int top_bit_keys) {
    static const int strategies[3] = { POLYGON_PARTITION_AUTO, POLYGON_PARTITION_SCAN, POLYGON_PARTITION_SORTED };
    start_t s;
    uint32_t base, polygons;
    g_non_finite = wild;
    if (getenv("PP_TRACE")) printf("pp case %lu level %d hook %d wild %d alias %d\n", n, level, hook, wild, stack_alias);
    base = partition_setup(max_polygons, wild, stack_alias, top_bit_keys, 0);
    polygons = get32(get32(STACK_TOP + 4));
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.cw = k_control_words[rnd_below(4)];
    g_dead_lo = DEAD_STACK, g_dead_hi = STACK_TOP;
    g_contract = 1;
    polygon_partition_set_level(level);
    polygon_partition_set_strategy(strategies[(n / 3) % 3]);
    compare("polygon_partition", n, lifted_sub_0055DD20, lifted_alt_sub_0055DD20, polygon_partition, &s);
    polygon_partition_set_strategy(POLYGON_PARTITION_AUTO);
    g_contract = 0;
    g_dead_lo = g_dead_hi = 0;
    partition_count(base, polygons);
    if (getenv("PP_DUMP"))
        for (uint32_t i = 0; i < polygons; i++) {
            const uint32_t p = base + i * 0x7C, at = p - REGION_LO;
            uint32_t a;
            memcpy(&a, g_after + at + 0x34, 4);
            if (a != get32(p + 0x34)) {
                const uint32_t cnt = get32(p), tab = get32(p + 4);
                printf("  poly %u at %08X count %u after %08X flags %02X %02X scale %08X:", i, p, cnt, a,
                       g_initial[at + 0x71], g_initial[at + 0x73], get32(PP_SCALE));
                for (uint32_t v = 0; v < cnt; v++) printf(" (%08X %08X)", get32(get32(tab + 4 * v) + 0xC), get32(get32(tab + 4 * v) + 0x10));
                printf("\n");
            }
        }
}

/* Every strategy (scan, depth-sorted prefix) at every SIMD level against the lifted body; the larger frames grow the
 * kernel's scratch past its first size. Without a yield hook only the vertex-overlap cases reach the lifted body. */
static int partition_cases(unsigned long per_kind) {
    const int best = polygon_partition_best_level();
    polygon_partition_stats_t st;
    int counted;
    polygon_partition_lifted = lifted_sub_0055DD20;
    polygon_partition_reset_stats();
    for (unsigned long n = 0; n < per_kind * 2; n++) partition_case(n, 0, 0, (int)(n % 3), 60, 0, 0);
    polygon_partition_stats(&st);
    counted = st.calls == 2ull * per_kind && st.native + st.fallbacks[POLYGON_PARTITION_FALLBACK_AREA] == st.calls &&
              st.sorted_calls > 0 && st.compares > 0;
    printf("polygon partition counters, %llu kernel calls of the unhooked cases: %llu native (%llu sorted), %llu vertex overlap, "
           "%.1f candidates, %.0f occluders and %.0f occluder tests per native call%s\n",
           st.calls, st.native, st.sorted_calls, st.fallbacks[POLYGON_PARTITION_FALLBACK_AREA],
           st.native ? (double)st.candidates / (double)st.native : 0.0, st.native ? (double)st.occluders / (double)st.native : 0.0,
           st.native ? (double)st.compares / (double)st.native : 0.0, counted ? "" : " (FAIL: the counts do not add up)");
    for (unsigned long n = 0; n < per_kind * 2; n++) partition_case(n, 0, 1, (int)(n % 3), 60, 0, 0);
    for (unsigned long n = 0; n < per_kind; n++) partition_case(n, 0, (int)(n & 1), (int)(n % 3), 400, 0, 0);
    for (unsigned long n = 0; n < per_kind / 8 + 3; n++) partition_case(n, 0, 0, (int)(n % 3), 1500, 0, 0);
    for (unsigned long n = 0; n < per_kind / 2; n++) partition_case(n, 0, 0, (int)(n % 3), 60, 0, 1);
    for (unsigned long n = 0; n < per_kind / 2; n++) partition_case(n, 1, (int)(n & 1), (int)(n % 3), 60, 0, 0);
    for (unsigned long n = 0; n < per_kind / 2; n++) partition_case(n, 0, (int)(n & 1), (int)(n % 3), 40, 1, 0);
    polygon_partition_stats(&st);
    printf("polygon partition cases: %lu candidates hit, %lu candidates clear; levels up to %d; largest frame %llu polygons\n",
           g_partition_hits, g_partition_misses, best, st.largest);
    return g_partition_hits && g_partition_misses && counted && st.largest > 1024;
}

static void partition_flag(uint32_t base, uint32_t polygons, uint32_t every, int mostly) {
    for (uint32_t k = 0; k < polygons; k++)
        if ((k % every == 0) != mostly) ((uint8_t*)G(base + k * 0x7C))[0x71] = 1;
}

static void partition_benchmark_size(uint32_t polygons, uint32_t every, int spread, int mostly) {
    const int calls = polygons > 1000 ? 2000 : 20000;
    start_t s;
    uint32_t base, object;
    double t0, lifted, times[2][3];
    const char* const names[3] = { "scalar", "SSE2", "AVX2" };
    for (int pass = 0; pass < 1; pass++) {
        base = partition_setup(polygons, 0, 0, 0, polygons);
        for (uint32_t i = 0; i < polygons; i++) {
            const uint32_t p = base + i * 0x7C;
            uint8_t* const m = (uint8_t*)G(p);
            m[0x71] = 1;
            m[0x73] = (i % every == 0) != mostly;
            put32(p + 0x74, 0);
            put32(p + 0x4C, rnd_below(1200)), put32(p + 0x50, rnd_below(700));
            put32(p + 0x54, get32(p + 0x4C) + 20 + rnd_below(80)), put32(p + 0x58, get32(p + 0x50) + 20 + rnd_below(80));
            if (spread) {
                const float front = rnd_range(1.0f, 100.0f);
                put32(p + 0x5C, f_bits(front)), put32(p + 0x60, f_bits(front + rnd_range(0.0f, 4.0f)));
            } else {
                put32(p + 0x5C, f_bits(rnd_range(1.0f, 50.0f))), put32(p + 0x60, f_bits(rnd_range(50.0f, 100.0f)));
            }
        }
    }
    object = get32(STACK_TOP + 4);
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, 0);
    s.cw = 0x027F;
    polygon_partition_lifted = lifted_sub_0055DD20;
    enter(&s);
    t0 = seconds();
    for (int i = 0; i < calls; i++) {
        partition_flag(base, polygons, every, mostly);
        put32(STACK_TOP + 4, object);
        g_esp = STACK_TOP, g_backedges = 0;
        lifted_sub_0055DD20();
    }
    lifted = (seconds() - t0) / calls;
    const uint32_t strided = (polygons + every - 1) / every, candidates = mostly ? polygons - strided : strided;
    printf("benchmark: render polygon occlusion pass (%u polygons, %u candidates, %u occluders, depths %s) lifted %.0f ns", polygons,
           candidates, polygons - candidates, spread ? "spread" : "overlapping", lifted * 1e9);
    for (int strategy = 0; strategy < 2; strategy++) {
        polygon_partition_set_strategy(strategy ? POLYGON_PARTITION_SORTED : POLYGON_PARTITION_SCAN);
        printf(strategy ? " | sorted:" : " | scan:");
        for (int level = 0; level <= polygon_partition_best_level(); level++) {
            polygon_partition_set_level(level);
            enter(&s);
            t0 = seconds();
            for (int i = 0; i < calls; i++) {
                partition_flag(base, polygons, every, mostly);
                put32(STACK_TOP + 4, object);
                g_esp = STACK_TOP, g_backedges = 0;
                polygon_partition();
            }
            times[strategy][level] = (seconds() - t0) / calls;
            printf(" %s %.0f ns (x%.1f)", names[level], times[strategy][level] * 1e9, lifted / times[strategy][level]);
        }
    }
    polygon_partition_set_strategy(POLYGON_PARTITION_AUTO);
    printf("\n");
}

/* Three runs per size, few to many candidates: the scan and the depth-sorted pass at each SIMD level. */
static void partition_benchmark(void) {
    /* { polygons, stride, spread depths, candidates are all but the strided ones }. 1357/39: the in-game average. */
    static const uint32_t sizes[][4] = { { 120, 10, 0, 0 }, { 400, 10, 0, 0 }, { 400, 3, 0, 0 }, { 1500, 10, 0, 0 },
                                         { 1500, 4, 0, 0 }, { 400, 10, 1, 0 }, { 1500, 10, 1, 0 }, { 1500, 4, 1, 0 },
                                         { 1357, 39, 0, 1 }, { 1357, 39, 1, 1 }, { 1500, 2, 0, 0 }, { 1500, 2, 1, 0 } };
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++)
        for (int run = 0; run < 3; run++) partition_benchmark_size(sizes[i][0], sizes[i][1], (int)sizes[i][2], (int)sizes[i][3]);
}
/* The engine's std::sort of polygon pointers by the unsigned key at +0x60 against the lifted bodies, every register, flag,
 * backedge and byte compared, the stack below the return address included. Keys run from all distinct to all equal,
 * some slots share a polygon, and in the alias kind some polygons' keys are words of the array being sorted. Guards with
 * the least and the greatest key stop the unguarded scans when such keys move under them. */
enum { SORT_QUICK, SORT_INSERTION, SORT_UNGUARDED, SORT_KINDS };
enum { SORT_GUARD = 1 };
static unsigned long g_sort_ordered, g_sort_unordered;

static uint32_t sort_setup(uint32_t count, int pattern, int alias, uint32_t* first) {
    const uint32_t objects = count ? count : 1;
    uint32_t base, low, high;
    g_arena = ARENA;
    low = alloc(0x64), high = alloc(0x64);
    put32(low + 0x60, 0), put32(high + 0x60, 0xFFFFFFFFu);
    base = alloc(0x64 * objects);
    *first = alias > 1 ? STACK_TOP - 0x200u - 4 * count : alloc(4 * (count + 2 * SORT_GUARD)) + 4 * SORT_GUARD;
    put32(*first - 4, low), put32(*first + 4 * count, high);
    for (uint32_t i = 0; i < objects; i++) {
        const uint32_t o = base + 0x64 * i;
        uint32_t k;
        switch (pattern) {
        case 0: k = rnd(); break;
        case 1: k = rnd_below(8); break;
        case 2: k = rnd_below(2) ? 0x80000000u + rnd_below(4) : rnd_below(4); break;
        case 3: k = i; break;
        case 4: k = count - i; break;
        case 5: k = i < count / 2 ? i : count - i; break;
        default: k = 7; break;
        }
        for (uint32_t f = 0; f < 0x60; f += 4) put32(o + f, rnd());
        put32(o + 0x60, k);
    }
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t slot = pattern < 3 && rnd_below(6) == 0 ? rnd_below(objects) : i;
        put32(*first + 4 * i, base + 0x64 * slot);
    }
    if (alias == 1)
        for (uint32_t i = 0; i < count / 8 + 1 && count; i++) put32(*first + 4 * rnd_below(count), *first + 4 * rnd_below(count) - 0x60);
    return base;
}

static int sort_ordered(uint32_t first, uint32_t count) {
    for (uint32_t i = 1; i < count; i++)
        if (get32(get32(first + 4 * i) + 0x60) < get32(get32(first + 4 * (i - 1)) + 0x60)) return 0;
    return 1;
}

static void compare_kernel(const char* what, unsigned long n, uint32_t kind, recomp_func_t lifted, recomp_func_t kernel,
                           const start_t* s) {
    static machine_t a, b;
    int result;
    run(lifted, s, &a, g_after);
    if (g_export) export_case(kind, s, &a);
    run(kernel, s, &b, NULL);
    result = classify(&a, g_after, &b, (const uint8_t*)G(REGION_LO));
    tally(&g_kernel[0], result);
    if (result != SAME) report(what, n, &a, g_after, &b, (const uint8_t*)G(REGION_LO));
}

static void sort_case(unsigned long n, int which, int alias, int hook) {
    static const char* const names[SORT_KINDS] = { "polygon_sort", "polygon_insertion_sort", "polygon_unguarded_insertion" };
    static const recomp_func_t lifted[SORT_KINDS] = { sub_0052B250, sub_0052B340, sub_0052B3B0 };
    static const recomp_func_t kernels[SORT_KINDS] = { polygon_sort, polygon_insertion_sort, polygon_unguarded_insertion };
    const uint32_t count = which == SORT_QUICK ? (rnd_below(8) ? rnd_below(700) : rnd_below(20)) : rnd_below(which == SORT_INSERTION ? 40 : 300);
    const int pattern = (int)rnd_below(7), whole = rnd_below(16) != 0;
    uint32_t first, begin = 0;
    start_t s;
    g_non_finite = 0;
    g_dead_lo = g_dead_hi = 0;
    /* Keys that move under the quicksort can stop its scans at the guards and repeat a range forever, the x86's too: its
     * alias kind is an array within the stack the host keeps off its fast path, below the frames the sort writes. */
    if (alias && which == SORT_QUICK) alias = 2;
    sort_setup(count, pattern, alias, &first);
    if (which == SORT_UNGUARDED && count) {
        put32(first, get32(first - 4));
        begin = rnd_below(count < 17 ? count + 1 : 17);
    }
    put32(STACK_TOP, RECOMP_RETADDR);
    put32(STACK_TOP + 4, first + 4 * begin);
    put32(STACK_TOP + 8, whole ? first + 4 * count : first + 4 * begin - (which == SORT_QUICK ? 4 * rnd_below(3) : 0));
    put32(STACK_TOP + 0xC, which == SORT_INSERTION ? rnd() : 0);
    put32(STACK_TOP + 0x10, rnd());
    memcpy(g_initial, G(REGION_LO), sizeof g_initial);
    random_start(&s, hook);
    s.cw = 0x027F;
    compare_kernel(names[which], n, 10u + (uint32_t)which, lifted[which], kernels[which], &s);
    if (which == SORT_QUICK && whole && count) {
        put32(STACK_TOP + 8, first + 4 * (count < 16 ? count : 16));
        g_esp = STACK_TOP;
        polygon_insertion_sort();
        if (count > 16) {
            put32(STACK_TOP + 4, first + 64), put32(STACK_TOP + 8, first + 4 * count);
            g_esp = STACK_TOP;
            polygon_unguarded_insertion();
        }
        if (sort_ordered(first, count)) g_sort_ordered++;
        else g_sort_unordered++;
    }
}

static int sort_cases(unsigned long per_kind) {
    const unsigned long before = g_kernel[0].different + g_kernel[0].nan_payload;
    polygon_sort_stats_t st;
    polygon_sort_lifted = sub_0052B250;
    polygon_insertion_sort_lifted = sub_0052B340;
    polygon_unguarded_insertion_lifted = sub_0052B3B0;
    for (int which = 0; which < SORT_KINDS; which++) {
        for (unsigned long n = 0; n < per_kind; n++) sort_case(n, which, 0, 0);
        for (unsigned long n = 0; n < per_kind / 4; n++) sort_case(n, which, 1, 0);
        for (unsigned long n = 0; n < per_kind / 8; n++) sort_case(n, which, (int)(n & 1), 1);
    }
    polygon_sort_stats(&st);
    printf("polygon sort cases: quicksort, insertion and unguarded insertion against the lifted bodies; %llu quicksorts, "
           "%llu on the host arrays, %llu handed to the lifted body; the quicksort followed by both insertion sorts left "
           "%lu arrays ordered, %lu not\n", st.quick, st.host, st.lifted, g_sort_ordered, g_sort_unordered);
    return g_kernel[0].different + g_kernel[0].nan_payload == before && g_sort_ordered && !g_sort_unordered && st.host &&
           st.quick > st.host && st.lifted;
}

/* The quicksort loop alone, then the whole std::sort (with the two insertion sorts), lifted and native, best of three. */
static void sort_benchmark(uint32_t count, int pattern) {
    const int calls = count > 2000 ? 200 : 2000;
    static uint32_t saved[4096];
    uint32_t first;
    double best[2][2] = { { 1e9, 1e9 }, { 1e9, 1e9 } };
    start_t s;
    sort_setup(count, pattern, 0, &first);
    memcpy(saved, G(first), 4 * count);
    random_start(&s, 0);
    s.cw = 0x027F;
    enter(&s);
    for (int run = 0; run < 3; run++)
        for (int whole = 0; whole < 2; whole++)
            for (int native = 0; native < 2; native++) {
                const double t0 = seconds();
                double t;
                for (int i = 0; i < calls; i++) {
                    memcpy(G(first), saved, 4 * count);
                    put32(STACK_TOP + 4, first), put32(STACK_TOP + 8, first + 4 * count), put32(STACK_TOP + 0xC, 0);
                    g_esp = STACK_TOP, g_backedges = 0;
                    native ? polygon_sort() : sub_0052B250();
                    if (!whole) continue;
                    put32(STACK_TOP + 8, first + 64);
                    g_esp = STACK_TOP;
                    native ? polygon_insertion_sort() : sub_0052B340();
                    put32(STACK_TOP + 4, first + 64), put32(STACK_TOP + 8, first + 4 * count);
                    g_esp = STACK_TOP;
                    native ? polygon_unguarded_insertion() : sub_0052B3B0();
                }
                t = (seconds() - t0) / calls;
                if (t < best[whole][native]) best[whole][native] = t;
            }
    printf("benchmark: polygon std::sort (%u pointers, %s keys) quicksort loop lifted %.1f us, native %.1f us (x%.2f); "
           "whole sort lifted %.1f us, native %.1f us (x%.2f)\n",
           count, pattern == 0 ? "distinct" : "8 distinct", best[0][0] * 1e6, best[0][1] * 1e6, best[0][0] / best[0][1],
           best[1][0] * 1e6, best[1][1] * 1e6, best[1][0] / best[1][1]);
}

static void sort_benchmarks(void) {
    static const uint32_t sizes[] = { 200, 1000, 4000 };
    for (unsigned i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        sort_benchmark(sizes[i], 0);
        sort_benchmark(sizes[i], 1);
    }
}
#endif

#ifdef WATER_SPAN_KERNELS
#include "geometry_cases.h"
#include "scene_walk_cases.h"
#endif

static int export_cases(const char* path) {
    const uint32_t header[3] = { 0x4B54504Au, REGION_LO, REGION_HI };
    if (!(g_export = fopen(path, "wb"))) {
        printf("cannot write %s\n", path);
        return 2;
    }
    fwrite(header, 4, 3, g_export);
    shared_tables(1);
    for (unsigned long n = 0; n < 40; n++) rows_case(n, ORDINARY, 0, 40);
    for (unsigned long n = 0; n < 40; n++) rows_case(n, FINITE_EXTREMES, 0, 300);
    for (unsigned long n = 0; n < 40; n++) wave_case(n, ORDINARY, 0, 40);
    for (unsigned long n = 0; n < 40; n++) wave_case(n, FINITE_EXTREMES, 0, 300);
    for (unsigned long n = 0; n < 150; n++) occlusion_case(n, ORDINARY, 0);
    for (unsigned long n = 0; n < 100; n++) occlusion_case(n, FINITE_EXTREMES, 0);
    polygon_submit_lifted = lifted_sub_00559240;
    for (unsigned long n = 0; n < 150; n++) polygon_case(n, ORDINARY, 0, 24);
    for (unsigned long n = 0; n < 60; n++) polygon_case(n, FINITE_EXTREMES, 0, 100);
#ifdef WATER_SPAN_KERNELS
    if (g_selfmod_loaded) {
        span_tables();
        for (int k = 0; k < SPAN_KINDS; k++) {
            span_kernel_set_lifted((span_kind_t)k, k_span_lifted[k]);
            for (unsigned long n = 0; n < 60; n++) span_case(n, (span_kind_t)k, 0, SPAN_EXPORT);
        }
    } else {
        printf("span cases not exported: %s has no SelfMod section to run\n", WATER_GUEST_IMG);
    }
    render_bounds_lifted = lifted_sub_0053A4A0;
    for (unsigned long n = 0; n < 150; n++) bounds_case(n, 0, 0);
    polygon_sort_lifted = sub_0052B250;
    polygon_insertion_sort_lifted = sub_0052B340;
    polygon_unguarded_insertion_lifted = sub_0052B3B0;
    for (int which = 0; which < SORT_KINDS; which++)
        for (unsigned long n = 0; n < 60; n++) sort_case(n, which, (int)(n % 4 == 3), 0);
#endif
#ifdef WATER_SPAN_KERNELS
    lift_regions_set_enabled(1);
    for (unsigned long n = 0; n < 400; n++) fog_case(n, n % FOG_LOOPS, FOG_PLAIN, n & 1 ? FINITE_EXTREMES : ORDINARY, 0);
    for (unsigned long n = 0; n < 150; n++) lit_case(n, LIT_PLAIN, n & 1 ? FINITE_EXTREMES : ORDINARY, 0);
    mesh_points_lifted = lifted_sub_0048F760;
    for (unsigned long n = 0; n < 150; n++) points_case(n, n & 1 ? FINITE_EXTREMES : ORDINARY, POINTS_PLAIN, 0);
    for (unsigned long n = 0; n < 150; n++) terrain_case(n, TERRAIN_PLAIN, n & 1 ? FINITE_EXTREMES : ORDINARY, 0);
#endif
    if (fclose(g_export)) return 2;
    g_export = NULL;
    printf("exported cases: kernels vs lifted: %lu identical, %lu different\n", g_kernel[0].same,
           g_kernel[0].nan_payload + g_kernel[0].different);
    return g_kernel[0].nan_payload || g_kernel[0].different ? 1 : 0;
}

int main(int argc, char** argv) {
    int quick = argc > 1 ? !strcmp(argv[1], "--quick") : WATER_QUICK_DEFAULT, alias, bump, paced, dump, spans = 1;
    unsigned long per_kind = quick ? 300 : 3000;
    test_profile_activate();
    GSUB(0x00626BA0) = sub_00626BA0;
    GSUB(0x0050C9C0) = sub_0050C9C0;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!map_window()) return 2;
#ifdef WATER_SPAN_KERNELS
    g_selfmod_loaded = load_selfmod_bytes(WATER_GUEST_IMG);
#endif
    if (argc > 2 && !strcmp(argv[1], "--export")) return export_cases(argv[2]);
    shared_tables(1);
    water_rows_lifted = rows_fallback;
    for (unsigned long n = 0; n < per_kind; n++) rows_case(n, ORDINARY, 0, 40);
    for (unsigned long n = 0; n < per_kind; n++) rows_case(n, FINITE_EXTREMES, (int)(n & 1), 300);
    const unsigned long finite_rows_lifted = g_rows_fallbacks;
    for (unsigned long n = 0; n < per_kind; n++) rows_case(n, NON_FINITE, (int)(n & 1), 300);
    shared_tables(0);
    for (unsigned long n = 0; n < per_kind / 4; n++) rows_case(n, NON_FINITE, 1, 64);
    water_rows_lifted = NULL;
    printf("water rows cases: %lu with finite inputs and %lu with infinities/NaNs left to the lifted body\n",
           finite_rows_lifted, g_rows_fallbacks - finite_rows_lifted);
    const int rows_guarded = !finite_rows_lifted && g_rows_fallbacks;
    for (unsigned long n = 0; n < per_kind; n++) wave_case(n, ORDINARY, 0, 40);
    for (unsigned long n = 0; n < per_kind; n++) wave_case(n, FINITE_EXTREMES, (int)(n & 1), 300);
    for (unsigned long n = 0; n < per_kind; n++) wave_case(n, NON_FINITE, (int)(n & 1), 300);
    for (unsigned long n = 0; n < per_kind * 2; n++) occlusion_case(n, ORDINARY, (int)(n & 1));
    for (unsigned long n = 0; n < per_kind; n++) occlusion_case(n, FINITE_EXTREMES, (int)(n & 1));
    occlusion_test_lifted = lifted_sub_00630D90; /* as installed */
    for (unsigned long n = 0; n < per_kind; n++) occlusion_case(n, NON_FINITE, (int)(n & 1));
    occlusion_test_lifted = NULL;
    polygon_submit_lifted = lifted_sub_00559240;
    for (unsigned long n = 0; n < per_kind * 2; n++) polygon_case(n, ORDINARY, (int)(n & 1), 24);
    for (unsigned long n = 0; n < per_kind; n++) polygon_case(n, FINITE_EXTREMES, (int)(n & 1), 200);
    for (unsigned long n = 0; n < per_kind; n++) polygon_case(n, NON_FINITE, (int)(n & 1), 24);
    const int shaded_ran = shaded_polygon_cases(per_kind);
#ifdef WATER_SPAN_KERNELS
    spans = span_cases(per_kind);
    render_bounds_lifted = lifted_sub_0053A4A0;
    for (unsigned long n = 0; n < per_kind * 2; n++) bounds_case(n, (int)(n % 4 == 3), (int)(n & 1));
    printf("render bounds cases: %lu rectangles stored, %lu empty rectangles\n", g_bounds_paths[1], g_bounds_paths[0]);
    spans = partition_cases(per_kind) && spans;
    spans = sort_cases(per_kind) && spans;
    spans = spans && g_bounds_paths[0] && g_bounds_paths[1];
    spans = region_cases(per_kind) && spans;
    spans = fog_region_cases(per_kind) && spans;
    spans = lit_region_cases(per_kind) && spans;
    spans = plain_memory_cases() && spans;
    spans = geometry_cases(per_kind) && spans;
    spans = terrain_cases(per_kind) && spans;
    spans = walk_cases(per_kind) && spans;
#endif
    alias = alias_reaches_lifted();
    printf("occlusion cases: %lu occluded, %lu visible\n", g_occluded, g_visible);
    printf("polygon cases by address mode: %lu %lu %lu %lu, other %lu\n", g_polygon_paths[0], g_polygon_paths[1],
           g_polygon_paths[2], g_polygon_paths[3],
           g_polygon_paths[4] + g_polygon_paths[5] + g_polygon_paths[6] + g_polygon_paths[7]);
    printf("finite inputs, kernels vs lifted (%s): %lu identical, %lu different\n", WATER_GEN_OPT, g_kernel[0].same,
           g_kernel[0].nan_payload + g_kernel[0].different);
    printf("finite inputs, lifted %s vs the same lifted C at %s: %lu identical, %lu different\n", WATER_GEN_OPT,
           WATER_ALT_OPT, g_compiler[0].same, g_compiler[0].nan_payload + g_compiler[0].different);
    printf("inputs with infinities/NaNs, where the result depends on which NaN an operation returns, a choice the C "
           "compiler makes:\n");
    printf("  kernels vs lifted %s: %lu identical, %lu differ only in a NaN's payload/sign, %lu differ beyond it\n",
           WATER_GEN_OPT, g_kernel[1].same, g_kernel[1].nan_payload, g_kernel[1].different);
    printf("  lifted %s vs lifted %s: %lu identical, %lu differ only in a NaN's payload/sign, %lu differ beyond it\n",
           WATER_GEN_OPT, WATER_ALT_OPT, g_compiler[1].same, g_compiler[1].nan_payload, g_compiler[1].different);
    shared_tables(1);
    benchmark();
    occlusion_benchmark();
    occlusion_benchmark_visible();
    polygon_benchmark();
#ifdef WATER_SPAN_KERNELS
    span_benchmark_160();
    span_benchmark();
    region_benchmark();
    fog_region_benchmark();
    lit_region_benchmark();
    bounds_benchmark();
    partition_benchmark();
    sort_benchmarks();
    points_benchmark();
    terrain_benchmark();
#endif
    bump = bump_native_cases(quick ? 200 : 2000, 0);
    bump = bump_native_cases(quick ? 200 : 2000, 1) && bump;
    bump = bump_top_row_underflow() && bump;
    paced = wave_cadence_cases();
    dump = water_dump();
    const int failed = g_kernel[0].nan_payload || g_kernel[0].different || !alias || !bump || !paced || !dump || !spans || !shaded_ran ||
                       !rows_guarded;
    printf("water tests: %lu checks, %s\n", g_kernel[0].same + g_kernel[0].nan_payload + g_kernel[0].different,
           failed ? "FAILED" : "passed");
    return failed ? 1 : 0;
}
