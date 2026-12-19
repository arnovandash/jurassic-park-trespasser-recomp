#include "guest_va.h"
#include "occlusion_kernel.h"

#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#define PLANES_AT_ONCE 4u
#endif

#ifdef RECOMP_X87_LOCAL
#error "the kernel reproduces the x87 model the MSVC build lifts with: shifting (fp_push_impl) or the ring"
#endif

#define EPSILON_ON GVA(0x0066CC98)
#define EPSILON_VALUE GVA(0x00651C20)
#define EPSILON_USED GVA(0x00741110)
#define OCCLUDED_COUNT GVA(0x007410F8)
#define VISIBLE_COUNT GVA(0x007410FC)

recomp_func_t occlusion_test_lifted;

static __forceinline uint32_t rd32(uint32_t va) { return *(const uint32_t*)ADDR(va); }
static __forceinline double rdf(uint32_t va) { return *(const float*)ADDR(va); }
static __forceinline void wr32(uint32_t va, uint32_t v) { *(uint32_t*)ADDR(va) = v; }

static void x87_balanced(int depth) {
#ifdef RECOMP_X87_RING
    (void)depth;
#else
    for (int i = 8 - depth; i < 8; i++) {
        g_st[i] = 0.0;
        g_st_i64[i] = 0;
    }
#endif
}

static void yield(uint32_t eax, uint32_t ecx, uint32_t edx, uint32_t ebx, uint32_t esp, uint32_t ebp, uint32_t esi,
                  uint32_t edi) {
    g_backedges = 0;
    g_eax = eax;
    g_ecx = ecx;
    g_edx = edx;
    g_ebx = ebx;
    g_esp = esp;
    g_ebp = ebp;
    g_esi = esi;
    g_edi = edi;
    recomp_yield_hook();
}

/* 1 when the machine was yielded. */
static __forceinline int backedge(uint32_t eax, uint32_t ecx, uint32_t edx, uint32_t ebx, uint32_t esp, uint32_t ebp,
                                  uint32_t esi, uint32_t edi) {
    if (++g_backedges < RECOMP_YIELD_EVERY || !recomp_yield_hook) return 0;
    yield(eax, ecx, edx, ebx, esp, ebp, esi, edi);
    return 1;
}

/* The x87 sequence at 0x00630DFD in its order: two products summed, the third added, then d and the epsilon, each
 * rounding to the double the 53-bit control word gives; stored as a float. */
static __forceinline uint32_t plane_side_bits(uint32_t plane, uint32_t point) {
    double a = rdf(plane + 8) * rdf(point + 8);
    double b = rdf(plane + 4) * rdf(point + 4);
    double s = a + b;
    float f;
    uint32_t bits;
    s = s + rdf(plane) * rdf(point);
    s = s + rdf(plane + 0xC);
    s = s + rdf(EPSILON_USED);
    f = (float)s;
    memcpy(&bits, &f, 4);
    return bits;
}

#ifdef PLANES_AT_ONCE
/* plane_side_bits of the first four planes at once, in the same order of operations: which plane refuses a point is
 * unpredictable, whether one does hardly ever is. The index of the first plane the point is in front of, or -1 when the
 * loop below has to decide (no such plane, or a NaN). */
static __forceinline int first_plane_in_front(uint32_t planes, uint32_t point, uint32_t epsilon_bits, uint32_t* bits) {
    __m128 x = _mm_loadu_ps((const float*)ADDR(planes)), y = _mm_loadu_ps((const float*)ADDR(planes + 0x10));
    __m128 z = _mm_loadu_ps((const float*)ADDR(planes + 0x20)), d = _mm_loadu_ps((const float*)ADDR(planes + 0x30));
    const __m128d px = _mm_set1_pd(rdf(point)), py = _mm_set1_pd(rdf(point + 4)), pz = _mm_set1_pd(rdf(point + 8));
    const __m128d epsilon = _mm_cvtps_pd(_mm_castsi128_ps(_mm_set1_epi32((int)epsilon_bits)));
    __m128 half[2], sides;
    uint32_t all[4];
    unsigned front;
    _MM_TRANSPOSE4_PS(x, y, z, d);
    for (int i = 0; i < 2; i++) {
        __m128d s = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(z), pz), _mm_mul_pd(_mm_cvtps_pd(y), py));
        s = _mm_add_pd(s, _mm_mul_pd(_mm_cvtps_pd(x), px));
        s = _mm_add_pd(s, _mm_cvtps_pd(d));
        half[i] = _mm_cvtpd_ps(_mm_add_pd(s, epsilon));
        x = _mm_movehl_ps(x, x), y = _mm_movehl_ps(y, y), z = _mm_movehl_ps(z, z), d = _mm_movehl_ps(d, d);
    }
    sides = _mm_movelh_ps(half[0], half[1]);
    front = ~(unsigned)_mm_movemask_ps(sides) & 15u;
    if (!front || _mm_movemask_ps(_mm_cmpunord_ps(sides, sides))) return -1;
    _mm_storeu_si128((__m128i*)all, _mm_castps_si128(sides));
    front = (unsigned)__builtin_ctz(front);
    *bits = all[front];
    return (int)front;
}
#endif

/* cdecl bool (const CSet<COccluder*>* occluders, const CArray<CVector3>* points): true when one occluder has every
 * point behind each of its planes (the float's sign bit set). */
void occlusion_test(void) {
    uint32_t esp0, sp, eax, ebx, ecx, edx, esi, edi, ebp, entry_ebx, entry_ebp, entry_esi, entry_edi;
    int planes_run = 0, yielded = 0;
    if (g_alias_entry && occlusion_test_lifted) {
        occlusion_test_lifted();
        return;
    }
    const uint32_t entry_eax = g_eax, entry_ecx = g_ecx, entry_edx = g_edx, points = rd32(g_esp + 8);
    const __typeof__(g_backedges) entry_backedges = g_backedges;
    g_cur_func = OCCLUSION_TEST_VA;
    esp0 = g_esp;
    sp = esp0 - 0x1C;
    entry_ebx = ebx = g_ebx;
    entry_ebp = ebp = g_ebp;
    entry_esi = esi = g_esi;
    entry_edi = edi = g_edi;
    ecx = rd32(esp0 + 4);
    edx = rd32(ecx);
    wr32(esp0 - 0x10, entry_ebx);
    wr32(esp0 - 0x14, entry_ebp);
    wr32(esp0 - 0x18, entry_esi);
    wr32(esp0 - 0x1C, entry_edi);
    eax = 0;
    wr32(esp0 - 0xC, 0);
    if (!edx) goto visible;
    ebp = rd32(esp0 + 8);
    for (;;) {
        ecx = rd32(ecx + 4);
        eax = rd32(ecx + eax * 4);
        ecx = rd32(ebp);
        edx = 0;
        wr32(esp0 - 4, eax);
        wr32(esp0 + 8, 0);
        if (!ecx) goto occluded;
#ifdef PLANES_AT_ONCE
        edi = rd32(eax + 0x28);
        if (edi >= PLANES_AT_ONCE && (!recomp_yield_hook || g_backedges + PLANES_AT_ONCE < RECOMP_YIELD_EVERY)) {
            const uint32_t epsilon = *(const uint8_t*)ADDR(EPSILON_ON) ? rd32(EPSILON_VALUE) : 0;
            uint32_t bits;
            const int front = first_plane_in_front(rd32(eax + 0x2C), rd32(ebp + 4), epsilon, &bits);
            wr32(EPSILON_USED, epsilon);
            if (front >= 0) {
                planes_run = 1;
                wr32(esp0 - 8, bits);
                ebx = 0;
                esi = (uint32_t)front;
                g_backedges += (uint32_t)front;
                goto fails;
            }
        }
#endif
        for (;;) {
            ecx = rd32(ebp + 4) + edx;
            ebx = (ebx & 0xFFFFFF00u) | *(const uint8_t*)ADDR(EPSILON_ON);
            if (ebx & 0xFF) {
                esi = rd32(EPSILON_VALUE);
                wr32(EPSILON_USED, esi);
            } else {
                wr32(EPSILON_USED, 0);
            }
            edi = rd32(eax + 0x28);
            esi = 0;
            if (edi) {
                eax = rd32(eax + 0x2C);
                for (;;) {
                    uint32_t bits = plane_side_bits(eax, ecx);
                    if ((bits & 0x7FFFFFFFu) > 0x7F800000u && !yielded && occlusion_test_lifted) goto nan_side;
                    planes_run = 1;
                    wr32(esp0 - 8, bits);
                    ebx = bits >> 31;
                    if (!ebx) goto fails;
                    esi++;
                    eax += 0x10;
                    yielded |= backedge(eax, ecx, edx, ebx, sp, ebp, esi, edi);
                    if (esi >= edi) break;
                }
                eax = rd32(esp0 - 4);
            }
            ecx = rd32(esp0 + 8) + 1;
            esi = rd32(ebp);
            edx += 0xC;
            wr32(esp0 + 8, ecx);
            if (ecx >= esi) goto occluded;
            yielded |= backedge(eax, ecx, edx, ebx, sp, ebp, esi, edi);
        }
    fails:
        eax = rd32(esp0 - 0xC) + 1;
        ecx = rd32(esp0 + 4);
        edx = rd32(ecx);
        wr32(esp0 - 0xC, eax);
        if (eax >= edx) goto visible;
        yielded |= backedge(eax, ecx, edx, ebx, sp, ebp, esi, edi);
    }

occluded:
    eax = rd32(OCCLUDED_COUNT) + 1;
    wr32(OCCLUDED_COUNT, eax);
    eax = (eax & 0xFFFFFF00u) | 1u;
    goto done;
visible:
    eax = rd32(VISIBLE_COUNT) + 1;
    wr32(VISIBLE_COUNT, eax);
    eax &= 0xFFFFFF00u;
done:
    if (planes_run) x87_balanced(2);
    g_eax = eax;
    g_ecx = ecx;
    g_edx = edx;
    g_ebx = entry_ebx;
    g_ebp = entry_ebp;
    g_esi = entry_esi;
    g_edi = entry_edi;
    g_flag_k = FK_ADD;
    g_flag_a = esp0 - 0xC;
    g_flag_b = 0xC;
    g_flag_cf = (esp0 - 0xC) + 0xC < esp0 - 0xC;
    g_esp = esp0 + 4;
    return;

    /* A NaN's sign decides the answer and follows the operand order a compiler picked: the lifted body starts over, from the
     * entry state. Only while nothing was yielded: until then nothing outside this frame has seen the call. */
nan_side:
    wr32(esp0 + 8, points);
    g_eax = entry_eax;
    g_ecx = entry_ecx;
    g_edx = entry_edx;
    g_ebx = entry_ebx;
    g_ebp = entry_ebp;
    g_esi = entry_esi;
    g_edi = entry_edi;
    g_esp = esp0;
    g_backedges = entry_backedges;
    occlusion_test_lifted();
}
