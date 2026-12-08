#include "span_kernels.h"

#include <stdlib.h>
#include <string.h>

#include "guest_va.h"

#define TEX_PTR GVA(0x00737E88)
#define CLUT_PTR GVA(0x00737F00)
#define BUMP_PTR GVA(0x00737E98)
#define SCREEN GVA(0x00737EC0)
#define PITCH GVA(0x00737EC4)
#define SKIP_ROWS GVA(0x00737F68)
#define INDEX_MASK GVA(0x006699F8)
#define V_STEP GVA(0x00737EAC)
#define U_STEP GVA(0x00737EA8)
#define INDEX_STEP_CARRY GVA(0x00737EA0)
#define INDEX_STEP GVA(0x00737EA4)
#define FIX_VFRAC GVA(0x00737E40)
#define FIX_VINT GVA(0x00737E44)
#define FIX_UFRAC GVA(0x00737E90)
#define FIX_UINT GVA(0x00737E94)
#define FIX_LIGHT GVA(0x007373EC)
#define LIGHT_STEP GVA(0x00737F04)
#define BUMP_ANGLE GVA(0x00737410)
#define ROW_BASE GVA(0x0073805C)
#define SPILL_FX GVA(0x00738040)
#define SPILL_REM GVA(0x00738134)
#define SPILL_UINT GVA(0x007380BC)
#define SPILL_UFRAC GVA(0x007380B8)
#define SPILL_VINT GVA(0x0073811C)
#define SPILL_VFRAC GVA(0x00738118)

#define STACK_BELOW 24u
#define STACK_ABOVE 12u
#define SCAN_BYTES 0x24u
#define TRI_BYTES 0x14u
#define INC_BYTES 0x20u
#define YIELD_EVERY 0x10000u
#define UNHOOKED_WORK (1u << 24)
#define MAX_KEPT 40

/* walk and its rows inlined into each kind's entry: the kind is a constant there, so no row switches on it. */
#if defined(_MSC_VER) && !defined(__clang__)
#define SPAN_INLINE __forceinline
#else
#define SPAN_INLINE inline __attribute__((always_inline))
#endif

typedef struct {
    uint32_t va, length, guard;
    uint32_t tex_cache, clut_cache, bump_cache;
    uint32_t tex_imm, clut_imm, bump_imm;
    uint32_t spill_tri, spill_scan, spill_light;
} site_t;

typedef struct {
    uint32_t tex, clut, bump, mask, vstep, ustep, step_carry, step, light_step, angle;
} texels_t;

typedef struct {
    uint32_t lo, len;
} range_t;

typedef struct {
    int ready, nkept;
    site_t site;
    uint32_t kept[MAX_KEPT]; /* ascending */
} prepared_t;

static recomp_func_t s_lifted[SPAN_KINDS];
static prepared_t s_prepared[SPAN_KINDS];
static uint32_t s_enabled_va[SPAN_KINDS];
static span_kernel_stats_t s_stats;

/* FNV-1a of each routine without its patched immediates, per lift (jpt_lift_t order). The es-117 and ptbr-117 routines
 * are 1.0.116's instruction for instruction, every address operand the one their guest map gives. */
static const uint32_t k_fingerprint[3][SPAN_KINDS] = {
    { 0x7F4B7BA7u, 0xBD642A54u, 0xB62955C0u, 0x0BEADC75u, 0xF5420D59u },
    { 0xD3946829u, 0x6F442000u, 0xC3FCE374u, 0x8A5A46E2u, 0x9C259BF9u },
    { 0x7364762Cu, 0x8B90E471u, 0xFE8F39A7u, 0x4FF48B7Au, 0x69B26E61u },
};

/* The immediates sit at fixed offsets in each routine: the fingerprint holds every lift to the same layout. */
static void site_of(span_kind_t kind, site_t* s) {
    memset(s, 0, sizeof *s);
    switch (kind) {
    case SPAN_PLAIN:
        s->va = GVA(0x0063DC60), s->length = 0x202u;
        s->tex_cache = GVA(0x00738180), s->clut_cache = GVA(0x0073817C);
        s->tex_imm = s->va + 0xF9u, s->clut_imm = s->va + 0x104u;
        s->spill_tri = GVA(0x007380F8), s->spill_scan = GVA(0x00738038);
        break;
    case SPAN_KEYED:
        s->va = GVA(0x0063DA50), s->length = 0x204u;
        s->tex_cache = GVA(0x00738178), s->clut_cache = GVA(0x00738174);
        s->tex_imm = s->va + 0xF3u, s->clut_imm = s->va + 0x113u;
        s->spill_tri = GVA(0x00738104), s->spill_scan = GVA(0x00738078);
        break;
    case SPAN_LIT_KEYED:
        s->va = GVA(0x0063F360), s->length = 0x261u, s->guard = GVA(0x00738098);
        s->tex_cache = GVA(0x00738198), s->clut_cache = GVA(0x00738194);
        s->tex_imm = s->va + 0x132u, s->clut_imm = s->va + 0x156u;
        s->spill_tri = GVA(0x007380C4), s->spill_scan = GVA(0x00738148), s->spill_light = GVA(0x00737FF8);
        break;
    case SPAN_LIT:
        s->va = GVA(0x0063F5E0), s->length = 0x25Du, s->guard = GVA(0x00738000);
        s->tex_cache = GVA(0x007381A0), s->clut_cache = GVA(0x0073819C);
        s->tex_imm = s->va + 0x132u, s->clut_imm = s->va + 0x152u;
        s->spill_tri = GVA(0x00738044), s->spill_scan = GVA(0x007380D4), s->spill_light = GVA(0x0073807C);
        break;
    case SPAN_BUMP:
        s->va = GVA(0x00640FE0), s->length = 0x24Fu;
        s->tex_cache = GVA(0x007381CC), s->clut_cache = GVA(0x007381C8), s->bump_cache = GVA(0x007381D0);
        s->tex_imm = s->va + 0x114u, s->clut_imm = s->va + 0x141u, s->bump_imm = s->va + 0x136u;
        s->spill_tri = GVA(0x007380B0), s->spill_scan = GVA(0x00738018);
        break;
    default:
        break;
    }
}

static inline uint32_t rd8(const uint8_t* m, uint32_t va) { return m[va]; }

static inline uint32_t rd16(const uint8_t* m, uint32_t va) {
    uint16_t v;
    memcpy(&v, m + va, 2);
    return v;
}

static inline uint32_t rd32(const uint8_t* m, uint32_t va) {
    uint32_t v;
    memcpy(&v, m + va, 4);
    return v;
}

static inline void wr16(uint8_t* m, uint32_t va, uint32_t v) {
    uint16_t h = (uint16_t)v;
    memcpy(m + va, &h, 2);
}

static inline void wr32(uint8_t* m, uint32_t va, uint32_t v) { memcpy(m + va, &v, 4); }

static inline int overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) { return a < b + blen && b < a + alen; }

static inline int wraps(range_t r) { return (uint64_t)r.lo + r.len > 0x100000000ull; }

/* Everything the walk reads after its prologue and keeps in registers, or reads per pixel. */
static int kept_globals(const site_t* s, span_kind_t kind, uint32_t* out) {
    const uint32_t common[] = { TEX_PTR, CLUT_PTR, SCREEN, PITCH, SKIP_ROWS, INDEX_MASK, V_STEP, U_STEP, INDEX_STEP_CARRY,
                                INDEX_STEP, FIX_VFRAC, FIX_VINT, FIX_UFRAC, FIX_UINT, ROW_BASE, SPILL_FX, SPILL_REM,
                                SPILL_UINT, SPILL_UFRAC, SPILL_VINT, SPILL_VFRAC, s->tex_cache, s->clut_cache,
                                s->tex_imm, s->clut_imm, s->spill_tri, s->spill_scan };
    int n = 0;
    for (size_t i = 0; i < sizeof common / sizeof common[0]; i++) out[n++] = common[i];
    if (s->guard) out[n++] = s->guard & ~3u;
    if (kind == SPAN_LIT || kind == SPAN_LIT_KEYED) out[n++] = s->spill_light, out[n++] = FIX_LIGHT, out[n++] = LIGHT_STEP;
    if (kind == SPAN_BUMP) out[n++] = BUMP_PTR, out[n++] = s->bump_cache, out[n++] = s->bump_imm, out[n++] = BUMP_ANGLE;
    return n;
}

/* kept ascending: only the first word ending past lo can be the lowest one the range reaches. */
static int hits_kept(const uint32_t* kept, int n, uint64_t lo, uint64_t len) {
    int a = 0, b = n;
    while (a < b) {
        const int mid = (a + b) / 2;
        if ((uint64_t)kept[mid] + 4u <= lo) a = mid + 1;
        else b = mid;
    }
    return a < n && kept[a] < lo + len;
}

/* The globals depend on the guest profile, so the table is rebuilt whenever the kernels are installed or rebound. */
static const prepared_t* prepared(span_kind_t kind) {
    prepared_t* p = &s_prepared[kind];
    if (p->ready) return p;
    site_of(kind, &p->site);
    p->nkept = kept_globals(&p->site, kind, p->kept);
    for (int i = 1; i < p->nkept; i++)
        for (int j = i; j > 0 && p->kept[j - 1] > p->kept[j]; j--) {
            const uint32_t v = p->kept[j];
            p->kept[j] = p->kept[j - 1], p->kept[j - 1] = v;
        }
    p->ready = 1;
    return p;
}

/* With a mask of low bits the index may keep its high bits: (a & m) + d and a + d agree under m, so the loop-carried chain is
 * one add and the mask moves off it. */
static inline uint32_t texel_index(const texels_t* t, uint32_t acc, int low_mask) { return low_mask ? acc & t->mask : acc; }

static inline uint32_t advance(const texels_t* t, uint32_t acc, uint32_t* ufrac, uint32_t* vfrac, int low_mask) {
    const uint32_t v = *vfrac + t->vstep, u = *ufrac + t->ustep;
    const uint32_t next = acc + (v < *vfrac ? t->step_carry : t->step) + (uint32_t)(u < *ufrac);
    *vfrac = v, *ufrac = u;
    return low_mask ? next : next & t->mask;
}

/* t by value: the stores into guest memory cannot reach a copy whose address never escapes. */
static SPAN_INLINE void draw_row_with(uint8_t* m, span_kind_t kind, texels_t t, uint32_t dst, uint32_t n, uint32_t acc,
                                      uint32_t ufrac, uint32_t vfrac, uint32_t light, const int low_mask) {
    switch (kind) {
    case SPAN_PLAIN:
        for (; n; n--, dst += 2) {
            const uint32_t texel = rd8(m, t.tex + texel_index(&t, acc, low_mask));
            acc = advance(&t, acc, &ufrac, &vfrac, low_mask);
            wr16(m, dst, rd16(m, t.clut + 2u * texel));
        }
        break;
    case SPAN_KEYED:
        for (; n; n--, dst += 2) {
            const uint32_t texel = rd8(m, t.tex + texel_index(&t, acc, low_mask));
            acc = advance(&t, acc, &ufrac, &vfrac, low_mask);
            const uint32_t drawn = rd16(m, t.clut + 2u * texel), kept = rd16(m, dst);
            wr16(m, dst, texel ? drawn : kept);
        }
        break;
    case SPAN_LIT_KEYED:
        for (; n; n--, dst += 2) {
            const uint32_t texel = rd8(m, t.tex + texel_index(&t, acc, low_mask));
            acc = advance(&t, acc, &ufrac, &vfrac, low_mask);
            const uint32_t drawn = rd16(m, t.clut + ((light >> 7) & 0x1FE00u) + 2u * texel), kept = rd16(m, dst);
            wr16(m, dst, texel ? drawn : kept);
            light += t.light_step;
        }
        break;
    case SPAN_LIT:
        for (; n; n--, dst += 2) {
            const uint32_t texel = rd8(m, t.tex + texel_index(&t, acc, low_mask));
            acc = advance(&t, acc, &ufrac, &vfrac, low_mask);
            wr16(m, dst, rd16(m, t.clut + ((light >> 7) & 0x1FE00u) + 2u * texel));
            light += t.light_step;
        }
        break;
    case SPAN_BUMP:
        for (; n; n--, dst += 2) {
            const uint32_t texel = rd16(m, t.tex + 2u * texel_index(&t, acc, low_mask));
            const uint32_t intensity = rd8(m, t.bump + ((texel - t.angle) & 0x3FFu));
            acc = advance(&t, acc, &ufrac, &vfrac, low_mask);
            wr16(m, dst, rd16(m, t.clut + (intensity << 7) + 2u * (texel >> 10)));
        }
        break;
    default:
        break;
    }
}

static SPAN_INLINE void draw_row(uint8_t* m, span_kind_t kind, texels_t t, uint32_t dst, uint32_t n, uint32_t index,
                                 uint32_t ufrac, uint32_t vfrac, uint32_t light) {
    if ((t.mask & (t.mask + 1u)) == 0)
        draw_row_with(m, kind, t, dst, n, index, ufrac, vfrac, light, 1);
    else
        draw_row_with(m, kind, t, dst, n, index, ufrac, vfrac, light, 0);
}

static void fall_back(span_kind_t kind, span_outcome_t why) {
    s_stats.calls[kind][why]++;
    s_lifted[kind]();
}

static SPAN_INLINE void walk(span_kind_t kind) {
    uint8_t* const m = (uint8_t*)ADDR(0);
    const int lit = kind == SPAN_LIT || kind == SPAN_LIT_KEYED;
    const uint32_t S = g_esp;
    const prepared_t* const p = prepared(kind);
    const site_t st = p->site;
    const uint32_t* const kept = p->kept;
    if (st.guard && !(rd8(m, st.guard) & 1u)) {
        fall_back(kind, SPAN_FALLBACK_GUARD);
        return;
    }
    const int nkept = p->nkept;
    const uint32_t pscan = rd32(m, S + 4), pdtri = rd32(m, S + 8);
    const range_t stack = { S - STACK_BELOW, STACK_BELOW + STACK_ABOVE }, scan = { pscan, SCAN_BYTES },
                  tri = { pdtri, TRI_BYTES }, inc_at = { pdtri + 0x58u, 4 };
    if (wraps(stack) || wraps(scan) || wraps(tri) || wraps(inc_at) || overlaps(inc_at.lo, 4, stack.lo, stack.len)) {
        fall_back(kind, SPAN_FALLBACK_ALIAS);
        return;
    }
    const uint32_t inc = rd32(m, pdtri + 0x58u) + 0x38u;
    const range_t incr = { inc, INC_BYTES };
    if (wraps(incr) || overlaps(scan.lo, scan.len, tri.lo, tri.len) || overlaps(scan.lo, scan.len, stack.lo, stack.len) ||
        overlaps(tri.lo, tri.len, stack.lo, stack.len) || overlaps(incr.lo, incr.len, stack.lo, stack.len) ||
        hits_kept(kept, nkept, stack.lo, stack.len) || hits_kept(kept, nkept, scan.lo, scan.len) ||
        hits_kept(kept, nkept, tri.lo, tri.len) || hits_kept(kept, nkept, incr.lo, incr.len)) {
        fall_back(kind, SPAN_FALLBACK_ALIAS);
        return;
    }

    const uint32_t y0 = rd32(m, pdtri), y_end = rd32(m, pdtri + 4), line0 = rd32(m, pdtri + 8);
    const uint32_t len0 = rd32(m, pdtri + 0xC), dlen = rd32(m, pdtri + 0x10);
    const uint32_t fx0 = rd32(m, pscan), fx_step = rd32(m, inc), pitch = rd32(m, PITCH), screen = rd32(m, SCREEN);
    const uint32_t skip = rd32(m, SKIP_ROWS);
    const int hooked = recomp_yield_hook != NULL;
    if (hooked && g_backedges >= YIELD_EVERY) {
        fall_back(kind, SPAN_FALLBACK_YIELD);
        return;
    }
    const uint64_t budget = hooked ? YIELD_EVERY - g_backedges : UNHOOKED_WORK;
    uint64_t work = 0, lo = UINT64_MAX, hi = 0;
    {
        uint32_t y = y0, fx = fx0, len = len0, line = line0;
        do {
            if (!(y & skip)) {
                const int32_t xr = (int32_t)(fx + len) >> 16, xl = (int32_t)fx >> 16;
                if (xl < xr) {
                    const uint32_t n = (uint32_t)(xr - xl), end = screen + 2u * (line + (uint32_t)xr);
                    if (end < 2u * n) {
                        fall_back(kind, SPAN_FALLBACK_ALIAS);
                        return;
                    }
                    if (end - 2u * n < lo) lo = end - 2u * n;
                    if (end > hi) hi = end;
                    work += n;
                }
            }
            if (++work >= budget) {
                fall_back(kind, hooked ? SPAN_FALLBACK_YIELD : SPAN_FALLBACK_SIZE);
                return;
            }
            fx += fx_step, len += dlen, line += pitch, y++;
        } while ((int32_t)y < (int32_t)y_end);
    }
    if (lo < hi && (hits_kept(kept, nkept, lo, hi - lo) || overlaps(lo, hi - lo, stack.lo, stack.len) ||
                    overlaps(lo, hi - lo, scan.lo, scan.len) || overlaps(lo, hi - lo, tri.lo, tri.len))) {
        fall_back(kind, SPAN_FALLBACK_ALIAS);
        return;
    }

    wr32(m, S - 4, g_ebp);
    wr32(m, S - 8, inc);
    wr32(m, S - 12, g_ebx);
    wr32(m, S - 16, g_esi);
    wr32(m, S - 20, g_edi);
    wr32(m, S - 24, S - 4);
    texels_t t;
    t.tex = rd32(m, TEX_PTR), t.clut = rd32(m, CLUT_PTR), t.bump = kind == SPAN_BUMP ? rd32(m, BUMP_PTR) : 0;
    if (rd32(m, st.tex_cache) != t.tex || rd32(m, st.clut_cache) != t.clut ||
        (kind == SPAN_BUMP && rd32(m, st.bump_cache) != t.bump)) {
        wr32(m, st.tex_cache, t.tex), wr32(m, st.clut_cache, t.clut);
        wr32(m, st.tex_imm, t.tex), wr32(m, st.clut_imm, t.clut);
        if (kind == SPAN_BUMP) wr32(m, st.bump_cache, t.bump), wr32(m, st.bump_imm, t.bump);
    }
    t.tex = rd32(m, st.tex_imm), t.clut = rd32(m, st.clut_imm), t.bump = kind == SPAN_BUMP ? rd32(m, st.bump_imm) : 0;
    const uint32_t s_rem = rd32(m, inc + 4), s_light = rd32(m, inc + 0xC), s_ufrac = rd32(m, inc + 0x10);
    const uint32_t s_uint = rd32(m, inc + 0x14), s_vfrac = rd32(m, inc + 0x18), s_vint = rd32(m, inc + 0x1C);
    wr32(m, SPILL_FX, fx_step), wr32(m, SPILL_REM, s_rem), wr32(m, SPILL_UINT, s_uint), wr32(m, SPILL_UFRAC, s_ufrac);
    wr32(m, SPILL_VINT, s_vint), wr32(m, SPILL_VFRAC, s_vfrac), wr32(m, st.spill_tri, pdtri), wr32(m, st.spill_scan, pscan);
    if (lit) wr32(m, st.spill_light, s_light);
    t.mask = rd32(m, INDEX_MASK), t.vstep = rd32(m, V_STEP), t.ustep = rd32(m, U_STEP);
    t.step_carry = rd32(m, INDEX_STEP_CARRY), t.step = rd32(m, INDEX_STEP);
    t.light_step = lit ? rd32(m, LIGHT_STEP) : 0, t.angle = kind == SPAN_BUMP ? rd32(m, BUMP_ANGLE) : 0;
    const uint32_t f_vfrac = rd32(m, FIX_VFRAC), f_vint = rd32(m, FIX_VINT), f_ufrac = rd32(m, FIX_UFRAC);
    const uint32_t f_uint = rd32(m, FIX_UINT), f_light = lit ? rd32(m, FIX_LIGHT) : 0;

    uint32_t fx = fx0, rem = rd32(m, pscan + 4), light = rd32(m, pscan + 0xC), ufrac = rd32(m, pscan + 0x10);
    uint32_t uint_ = rd32(m, pscan + 0x14), vfrac = rd32(m, pscan + 0x18), vint = rd32(m, pscan + 0x1C);
    const uint32_t vcarry = rd32(m, pscan + 0x20);
    uint32_t y = y0, len = len0, line = line0;
    uint64_t pixels = 0;
    do {
        if (!(y & skip)) {
            const int32_t xr = (int32_t)(fx + len) >> 16, xl = (int32_t)fx >> 16;
            if (xl < xr) {
                const uint32_t n = (uint32_t)(xr - xl), end = screen + 2u * (line + (uint32_t)xr);
                wr32(m, ROW_BASE, end);
                draw_row(m, kind, t, end - 2u * n, n, (vint + uint_) & t.mask, ufrac, vfrac, light);
                pixels += n;
            }
        }
        uint32_t c;
        vint += s_vint;
        c = ufrac + s_ufrac < ufrac, ufrac += s_ufrac, uint_ += s_uint + c;
        c = vfrac + s_vfrac < vfrac, vfrac += s_vfrac;
        if (c) vint += vcarry;
        if (lit) light += s_light;
        const int64_t sum = (int64_t)(int32_t)rem + (int32_t)s_rem;
        rem += s_rem;
        if (sum < 0 || (int32_t)rem >= 0x10000) {
            rem += sum < 0 ? 0x10000u : 0u - 0x10000u;
            vint += f_vint;
            c = ufrac + f_ufrac < ufrac, ufrac += f_ufrac, uint_ += f_uint + c;
            if (lit) light += f_light;
            c = vfrac + f_vfrac < vfrac, vfrac += f_vfrac;
            if (c) vint += vcarry;
        }
        len += dlen, line += pitch, fx += fx_step, y++;
    } while ((int32_t)y < (int32_t)y_end);

    wr32(m, pscan, fx), wr32(m, pscan + 4, rem), wr32(m, pscan + 0x10, ufrac), wr32(m, pscan + 0x14, uint_);
    wr32(m, pscan + 0x18, vfrac), wr32(m, pscan + 0x1C, vint);
    if (lit) wr32(m, pscan + 0xC, light);
    wr32(m, pdtri, y), wr32(m, pdtri + 8, line), wr32(m, pdtri + 0xC, len);
    g_backedges += (uint32_t)work;
    g_cur_func = st.va;
    g_eax = pscan, g_ecx = fx, g_edx = y, g_esp = S + 4;
    g_flag_k = FK_CMP, g_flag_a = y, g_flag_b = y_end, g_flag_cf = CMP_B(y, y_end);
    s_stats.calls[kind][SPAN_NATIVE]++;
    s_stats.pixels[kind] += pixels;
}

static void walk_plain(void) { walk(SPAN_PLAIN); }
static void walk_keyed(void) { walk(SPAN_KEYED); }
static void walk_lit_keyed(void) { walk(SPAN_LIT_KEYED); }
static void walk_lit(void) { walk(SPAN_LIT); }
static void walk_bump(void) { walk(SPAN_BUMP); }

static const recomp_func_t k_entry[SPAN_KINDS] = { walk_plain, walk_keyed, walk_lit_keyed, walk_lit, walk_bump };

recomp_func_t span_kernel_entry(span_kind_t kind) { return (unsigned)kind < SPAN_KINDS ? k_entry[kind] : NULL; }

void span_kernel_set_lifted(span_kind_t kind, recomp_func_t lifted) {
    if ((unsigned)kind < SPAN_KINDS) s_lifted[kind] = lifted, s_prepared[kind].ready = 0;
}

uint32_t span_kernel_va(span_kind_t kind) {
    site_t s;
    site_of(kind, &s);
    return s.va;
}

int span_kernel_kept(span_kind_t kind, uint32_t* out, int cap) {
    uint32_t all[MAX_KEPT];
    site_t s;
    int n;
    if ((unsigned)kind >= SPAN_KINDS || cap < 0) return 0;
    site_of(kind, &s);
    n = kept_globals(&s, kind, all);
    if (n > cap) n = cap;
    memcpy(out, all, (size_t)n * sizeof *out);
    return n;
}

int span_kernel_hits_kept(span_kind_t kind, uint64_t lo, uint64_t len) {
    const prepared_t* p;
    if ((unsigned)kind >= SPAN_KINDS) return 0;
    p = prepared(kind);
    return hits_kept(p->kept, p->nkept, lo, len);
}

uint32_t span_kernel_fingerprint(span_kind_t kind) {
    const uint8_t* m = (const uint8_t*)ADDR(0);
    site_t s;
    uint32_t h = 2166136261u;
    site_of(kind, &s);
    if (!s.va) return 0;
    for (uint32_t va = s.va; va < s.va + s.length; va++) {
        if ((va >= s.tex_imm && va < s.tex_imm + 4) || (va >= s.clut_imm && va < s.clut_imm + 4) ||
            (s.bump_imm && va >= s.bump_imm && va < s.bump_imm + 4))
            continue;
        h = (h ^ m[va]) * 16777619u;
    }
    return h;
}

unsigned span_kernels_install(int lift, recomp_func_t (*lookup)(uint32_t va)) {
    const char* flag = getenv("JPT_SPAN_KERNELS");
    unsigned enabled = 0;
    span_kernels_uninstall();
    if ((flag && flag[0] == '0') || lift < 0 || lift >= 3 || !lookup) return 0;
    for (int k = 0; k < SPAN_KINDS; k++) {
        const uint32_t va = span_kernel_va((span_kind_t)k);
        const recomp_func_t lifted = va ? lookup(va) : NULL;
        if (!lifted || !k_fingerprint[lift][k] || span_kernel_fingerprint((span_kind_t)k) != k_fingerprint[lift][k])
            continue;
        s_lifted[k] = lifted;
        s_enabled_va[k] = va;
        enabled |= 1u << k;
    }
    return enabled;
}

void span_kernels_uninstall(void) {
    memset(s_enabled_va, 0, sizeof s_enabled_va);
    memset(s_prepared, 0, sizeof s_prepared);
    memset(&s_stats, 0, sizeof s_stats);
}

recomp_func_t span_kernels_find(uint32_t va) {
    for (int k = 0; k < SPAN_KINDS; k++)
        if (s_enabled_va[k] == va) return va ? k_entry[k] : NULL;
    return NULL;
}

void span_kernels_stats(span_kernel_stats_t* out) { *out = s_stats; }
