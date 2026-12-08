/* One small triangle per pixel with its own material, scale and fog depth, as shaded words and as the original's colours.
 * A renderer that draws both must produce the same pixels, fog alpha within one step. */
#ifndef JPT_TESTS_VERTEX_SHADE_CASES_H
#define JPT_TESTS_VERTEX_SHADE_CASES_H

#include <math.h>
#include <string.h>

#include "jpt_render_seam.h"
#include "vertex_shade.h"

#define SHADE_CASE_MATERIALS 256u

static uint32_t shade_case_rnd(uint32_t* state) {
    *state = *state * 1664525u + 1013904223u;
    return (*state >> 16) | (*state << 16);
}

/* Scales on both sides of every rounding step of a colour byte, the ends of the range and tiny values. */
static float shade_case_scale(uint32_t* state, uint32_t colour) {
    const uint32_t byte = (colour >> (8u * (shade_case_rnd(state) % 3u))) & 0xFFu;
    float s;
    switch (shade_case_rnd(state) % 8u) {
    case 0: return 0.0f;
    case 1: return 1.0f;
    case 2: return ldexpf(1.0f, -(int)(shade_case_rnd(state) % 40u));
    case 3:
    case 4:
    case 5:
        if (!byte) break;
        s = ((float)(shade_case_rnd(state) % byte) + 0.5f) / (float)byte;
        for (int k = (int)(shade_case_rnd(state) % 5u) - 2; k; k += k < 0 ? 1 : -1) s = nextafterf(s, k < 0 ? 0.0f : 1.0f);
        return s > 1.0f ? 1.0f : s;
    default: break;
    }
    return (float)(shade_case_rnd(state) % 16777217u) / 16777216.0f;
}

#define SHADE_CASE_FOGS 2u

/* The original's fog alpha, from the table position itself. */
static uint32_t shade_case_fog_alpha(const float* t, const vertex_shade_fog_params_t* p, float at) {
    const uint32_t i = (uint32_t)at, last = VERTEX_SHADE_FOG_ENTRIES - 1u;
    const double fog = i < last ? ((double)t[i + 1] - (double)t[i]) * ((double)at - (double)i) + (double)t[i] : t[last];
    const float factor = (float)(((double)p->scale * 0.5 + 1.0) - fog * (double)p->scale);
    uint32_t bits;
    memcpy(&bits, &factor, sizeof bits);
    if (bits & 0x80000000u) return 0;
    if (bits >= p->saturated) return 255;
    return (uint32_t)(int32_t)((double)factor * (double)p->to_byte);
}

/* The game's fog constants over a table that crosses both ends of the factor, and a steep random one. */
static void shade_case_fog(float tables[SHADE_CASE_FOGS][VERTEX_SHADE_FOG_ENTRIES], vertex_shade_fog_params_t params[SHADE_CASE_FOGS],
                           uint32_t* state) {
    const float scales[SHADE_CASE_FOGS] = { 0.15384616f, 1.0f };
    for (uint32_t f = 0; f < SHADE_CASE_FOGS; f++) {
        params[f].scale = scales[f];
        params[f].base = (float)((double)scales[f] * 0.5 + 1.0);
        params[f].saturated = 0x3F800000u;
        params[f].to_byte = 255.0f;
    }
    for (uint32_t i = 0; i < VERTEX_SHADE_FOG_ENTRIES; i++) {
        tables[0][i] = 7.0f * (float)i / (float)(VERTEX_SHADE_FOG_ENTRIES - 1u);
        tables[1][i] = (float)(shade_case_rnd(state) % 16777217u) / 16777216.0f * 1.9f - 0.2f;
    }
}

/* Fills w * h * 3 vertices of a triangle list into each array; returns how many of the w * h fog alphas the quantised
 * table position moves, or UINT32_MAX when one moves by more than one step. */
static uint32_t shade_cases(jpt_render_vertex_t* shaded, jpt_render_vertex_t* exact, uint32_t w, uint32_t h) {
    static float tables[SHADE_CASE_FOGS][VERTEX_SHADE_FOG_ENTRIES];
    vertex_shade_fog_params_t params[SHADE_CASE_FOGS];
    uint32_t state = 0x5EED1234u, colours[SHADE_CASE_MATERIALS], ambients[SHADE_CASE_MATERIALS], moved = 0;
    int index[SHADE_CASE_FOGS][SHADE_CASE_MATERIALS];
    shade_case_fog(tables, params, &state);
    for (uint32_t m = 0; m < SHADE_CASE_MATERIALS; m++) {
        colours[m] = m == 0 ? 0x00FFFFFFu : m == 1 ? 0u : shade_case_rnd(&state) & 0x00FFFFFFu;
        ambients[m] = m < 4 ? 0x00FFFFFFu : shade_case_rnd(&state) & 0x00FFFFFFu;
    }
    for (uint32_t f = 0; f < SHADE_CASE_FOGS; f++) {
        if (!vertex_shade_fog_select(tables[f], &params[f])) return UINT32_MAX;
        for (uint32_t m = 0; m < SHADE_CASE_MATERIALS; m++) index[f][m] = vertex_shade_material(colours[m], ambients[m]);
    }
    for (uint32_t i = 0; i < w * h; i++) {
        const uint32_t m = shade_case_rnd(&state) % SHADE_CASE_MATERIALS;
        const float scale = shade_case_scale(&state, colours[m]);
        const uint32_t f = shade_case_rnd(&state) % SHADE_CASE_FOGS, kind = shade_case_rnd(&state) % 8u;
        float at = (float)(shade_case_rnd(&state) % (1030u * 65536u)) / 65536.0f;
        uint32_t word = 0, original;
        int off;
        jpt_render_vertex_t* v = &shaded[i * 3u];
        if (kind == 0) at = (float)(uint32_t)at;
        if (kind == 1) at = nextafterf((float)(uint32_t)at + 1.0f, 0.0f);
        if (!vertex_shade_fog_word(tables[f], &params[f], at, &word)) return UINT32_MAX;
        memset(v, 0, 3u * sizeof *v);
        v[0].sx = (float)(i % w) - 0.4f;
        v[0].sy = (float)(i / w) - 0.4f;
        v[0].sz = 0.5f;
        v[0].rhw = 1.0f;
        memcpy(&v[0].diffuse, &scale, sizeof scale);
        v[0].specular = word | (shade_case_rnd(&state) & VERTEX_SHADE_ABOVE) | (uint32_t)index[f][m];
        v[1] = v[2] = v[0];
        v[1].sx += 1.2f;
        v[2].sy += 1.2f;
        memcpy(&exact[i * 3u], v, 3u * sizeof *v);
        vertex_shade_expand(&exact[i * 3u], 3u);
        original = shade_case_fog_alpha(tables[f], &params[f], at);
        off = (int)(exact[i * 3u].specular >> 24) - (int)original;
        if (off < -1 || off > 1) return UINT32_MAX;
        moved += off != 0;
        for (int k = 0; k < 3; k++) exact[i * 3u + k].specular = (exact[i * 3u + k].specular & 0x00FFFFFFu) | original << 24;
    }
    return moved;
}

#endif
