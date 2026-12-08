#include "render_bounds.h"

#include <string.h>

#define BORDER GVA(0x00732A68)
#define YIELD_EVERY 0x10000u
#define UNHOOKED_VERTICES (1u << 24)
#define FRAME_BELOW 0x34u
#define FRAME_ABOVE 8u

recomp_func_t render_bounds_lifted;

static inline uint32_t rd32(const uint8_t* m, uint32_t va) {
    uint32_t v;
    memcpy(&v, m + va, 4);
    return v;
}

static inline void wr32(uint8_t* m, uint32_t va, uint32_t v) { memcpy(m + va, &v, 4); }

static inline float as_float(uint32_t bits) {
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static inline uint32_t as_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* The engine's float-to-integer by exponent (0x0053A54D and its three copies). */
static inline uint32_t float_to_int(uint32_t bits) {
    const uint32_t shift = 0x7Eu - (bits >> 23);
    return (((bits | 0x800000u) << 8) & shift) >> (shift & 31u);
}

/* fld dword, then fistp dword under the guest's rounding mode, as the lifted x87 model does. */
static inline uint32_t fistp(uint32_t bits) { return (uint32_t)(int32_t)fp_round_cw((double)as_float(bits), g_fpu_cw); }

static inline int overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) { return a < b + blen && b < a + alen; }

void render_bounds(void) {
    uint8_t* const m = (uint8_t*)ADDR(0);
    const uint32_t S = g_esp, self = g_ecx, count = rd32(m, self), verts = rd32(m, self + 4);
    const uint32_t frame = S - FRAME_BELOW, frame_len = FRAME_BELOW + FRAME_ABOVE;
    const uint32_t loops = count > 1 ? count - 1 : 0;
    const int hooked = recomp_yield_hook != NULL;
    if ((hooked && (g_backedges >= YIELD_EVERY || loops >= YIELD_EVERY - g_backedges)) || loops >= UNHOOKED_VERTICES ||
        (uint64_t)frame + frame_len > 0x100000000ull || (uint64_t)verts + 4ull * (loops + 1) > 0x100000000ull ||
        overlaps(self, 0x78, frame, frame_len) || overlaps(verts, 4ull * (loops + 1), frame, frame_len)) {
        render_bounds_lifted();
        return;
    }
    /* Nothing is written before the walk ends: a vertex in the frame hands the whole call over untouched. */
    const uint32_t v0 = rd32(m, verts), arg = rd32(m, S + 4);
    if (overlaps(v0 + 4ull, 0x10, frame, frame_len)) {
        render_bounds_lifted();
        return;
    }
    uint32_t zmax = as_bits((float)(double)as_float(rd32(m, v0 + 4))), zmin = zmax;
    uint32_t xmin = rd32(m, v0 + 0xC), xmax = xmin, ymin = rd32(m, v0 + 0x10), ymax = ymin;
    uint32_t x = 0, y = 0, z = 0;
    for (uint32_t i = 1; i <= loops; i++) {
        const uint32_t v = rd32(m, verts + 4 * i);
        if (overlaps(v + 4ull, 0x10, frame, frame_len)) {
            render_bounds_lifted();
            return;
        }
        x = rd32(m, v + 0xC), y = rd32(m, v + 0x10), z = rd32(m, v + 4);
        xmin = x < xmin ? x : xmin, xmax = x > xmax ? x : xmax;
        ymin = y < ymin ? y : ymin, ymax = y > ymax ? y : ymax;
        zmin = z < zmin ? z : zmin, zmax = z > zmax ? z : zmax;
    }
    wr32(m, S - 4, g_ebp);
    wr32(m, S - 0x2C, g_ebx);
    wr32(m, S - 0x30, g_esi);
    if (loops) {
        wr32(m, S - 0x34, g_edi);
        wr32(m, S - 0x1C, x), wr32(m, S - 0x20, y), wr32(m, S - 0x24, z);
        g_backedges += loops;
    }
    wr32(m, S - 0x28, zmin), wr32(m, S - 0x18, zmax);

    if ((arg & 0xFFu) && rd32(m, self + 0x74) != 1) {
        const uint32_t ix_max = float_to_int(xmax), ix_min = float_to_int(xmin);
        wr32(m, S - 0x24, ix_max);
        wr32(m, S - 0x20, ix_min);
        uint32_t back = 0, eax = 0, ecx = 0;
        if (ix_max == ix_min) {
            wr32(m, S + 4, xmin);
            eax = ix_min, ecx = ix_max, back = 1;
        } else {
            const uint32_t iy_max = float_to_int(ymax), iy_min = float_to_int(ymin);
            wr32(m, S - 0x24, iy_max);
            wr32(m, S - 0x20, iy_min);
            wr32(m, S + 4, ymin);
            if (iy_max == iy_min) eax = iy_max, ecx = 0x7Eu - (ymin >> 23), back = 1;
        }
        if (back) {
            wr32(m, S - 8, xmax), wr32(m, S - 0xC, ymax), wr32(m, S - 0x10, xmin), wr32(m, S - 0x14, ymin);
            g_eax = eax & ~0xFFu, g_ecx = ecx, g_edx = self, g_esp = S + 8;
            g_flag_k = FK_NARROW(FK_TEST, 24), g_flag_a = 0, g_flag_b = 0, g_flag_cf = 0;
            g_cur_func = RENDER_BOUNDS_VA;
            return;
        }
    }

    const uint32_t border = rd32(m, BORDER);
    const double b = (double)as_float(border);
    const uint32_t left = as_bits((float)(b + (double)as_float(xmin)));
    const uint32_t top = as_bits((float)(b + (double)as_float(ymin)));
    const uint32_t right = xmax < border ? xmax : as_bits((float)((double)as_float(xmax) - b));
    const uint32_t bottom = ymax < border ? ymax : as_bits((float)((double)as_float(ymax) - b));
    wr32(m, S - 0x10, left), wr32(m, S - 0x14, top), wr32(m, S - 8, right), wr32(m, S - 0xC, bottom);
    const uint32_t il = fistp(left), it = fistp(top), ir = fistp(right), ib = fistp(bottom);
    wr32(m, S + 4, ib);
    wr32(m, self + 0x4C, il), wr32(m, self + 0x50, it), wr32(m, self + 0x54, ir), wr32(m, self + 0x58, ib);
    wr32(m, self + 0x5C, zmin), wr32(m, self + 0x64, zmax), wr32(m, self + 0x60, zmax);
    m[self + 0x70] = 0;
    g_eax = (zmax & ~0xFFu) | 1u, g_ecx = zmax, g_edx = self, g_esp = S + 8;
    g_flag_k = FK_CMP, g_flag_a = ymax, g_flag_b = border, g_flag_cf = CMP_B(ymax, border);
    g_cur_func = RENDER_BOUNDS_VA;
}
