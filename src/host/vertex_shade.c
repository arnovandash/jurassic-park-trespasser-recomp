#include "vertex_shade.h"

#include <math.h>
#include <string.h>

#define SLOTS (VERTEX_SHADE_MATERIALS * 2u)

static struct {
    int enabled;
    uint32_t count;
    uint32_t table[VERTEX_SHADE_MATERIALS][4];
    uint16_t slots[SLOTS]; /* index + 1 */
    uint32_t last_a, last_b, last_fog;
    int last;
    unsigned fog_backoff;
    uint32_t tag_va, tag_count;
    vertex_shade_stats_t stats;
} s;

vertex_shade_fog_t vertex_shade_fog = { 0, -1, { { 0, 0, 0, 0 } }, { { 0 } } };

void vertex_shade_enable(int on) {
    s.enabled = on != 0;
    s.tag_count = 0;
}

int vertex_shade_enabled(void) { return s.enabled; }

void vertex_shade_reset(void) {
    const int enabled = s.enabled;
    memset(&s, 0, sizeof s);
    memset(&vertex_shade_fog, 0, sizeof vertex_shade_fog);
    vertex_shade_fog.current = -1;
    s.enabled = enabled;
}

/* One position quantum may move the alpha by a quarter of a step at most, and single precision must hold the factor. Both
 * comparisons are false for NaN. */
static int table_fits(const float* table, const vertex_shade_fog_params_t* params) {
    const float steps = fabsf(params->scale * params->to_byte);
    if (!(params->to_byte > 0.0f && params->to_byte <= 255.0f) || params->saturated > 0x3F800000u) return 0;
    for (uint32_t i = 0; i < VERTEX_SHADE_FOG_ENTRIES; i++) {
        if (!(fabsf(table[i] * params->scale) <= 64.0f)) return 0;
        if (i && !(fabsf(table[i] - table[i - 1]) * steps <= (float)VERTEX_SHADE_FOG_ONE * 0.25f)) return 0;
    }
    return 1;
}

int vertex_shade_fog_select(const float* table, const vertex_shade_fog_params_t* params) {
    vertex_shade_fog_t* f = &vertex_shade_fog;
    uint32_t slot;
    /* A table that changes every frame would otherwise be searched for at every vertex. */
    if (s.fog_backoff) {
        s.fog_backoff--;
        s.stats.fog_refused++;
        return 0;
    }
    for (slot = 0; slot < f->count; slot++)
        if (!memcmp(&f->params[slot], params, sizeof *params) && !memcmp(f->tables[slot], table, sizeof f->tables[slot]))
            return f->current = (int)slot, 1;
    if (slot == VERTEX_SHADE_FOG_TABLES || !table_fits(table, params)) {
        s.fog_backoff = 4096;
        s.stats.fog_refused++;
        return 0;
    }
    memcpy(f->tables[slot], table, sizeof f->tables[slot]);
    f->params[slot] = *params;
    f->count++;
    return f->current = (int)slot, 1;
}

int vertex_shade_material(uint32_t lit_colour, uint32_t ambient_colour) {
    const uint32_t fog = vertex_shade_fog.current < 0 ? 0u : (uint32_t)vertex_shade_fog.current;
    uint32_t at;
    if (s.count && lit_colour == s.last_a && ambient_colour == s.last_b && fog == s.last_fog) return s.last;
    at = (lit_colour * 0x9E3779B1u ^ ambient_colour * 0x85EBCA77u ^ fog * 0xC2B2AE3Du) >> 7;
    for (;; at++) {
        const uint16_t held = s.slots[at % SLOTS];
        if (!held) break;
        if (s.table[held - 1][0] == lit_colour && s.table[held - 1][1] == ambient_colour && s.table[held - 1][2] == fog) {
            s.last_a = lit_colour, s.last_b = ambient_colour, s.last_fog = fog;
            return s.last = held - 1;
        }
    }
    if (s.count == VERTEX_SHADE_MATERIALS) {
        s.stats.table_full++;
        return -1;
    }
    s.table[s.count][0] = lit_colour;
    s.table[s.count][1] = ambient_colour;
    s.table[s.count][2] = fog;
    s.slots[at % SLOTS] = (uint16_t)(s.count + 1);
    s.last_a = lit_colour, s.last_b = ambient_colour, s.last_fog = fog;
    return s.last = (int)s.count++;
}

const uint32_t (*vertex_shade_table(uint32_t* count))[4] {
    *count = s.count;
    return (const uint32_t (*)[4])s.table;
}

void vertex_shade_tag(uint32_t vertices_va, uint32_t count) {
    s.tag_va = vertices_va;
    s.tag_count = count;
}

int vertex_shade_take(uint32_t vertices_va, uint32_t count) {
    const int hit = count && s.tag_count == count && s.tag_va == vertices_va;
    s.tag_count = 0;
    return hit;
}

/* The original's (float)(byte * scale + 0.5) truncated, for scales in [0, 1]. */
static uint32_t channels(uint32_t rgb, float scale) {
    uint32_t out = 0;
    for (int shift = 0; shift < 24; shift += 8) {
        const float v = (float)((double)((rgb >> shift) & 0xFFu) * (double)scale + 0.5);
        out |= ((uint32_t)v & 0xFFu) << shift;
    }
    return out;
}

static uint32_t add_colours(uint32_t x, uint32_t y) {
    uint32_t out = 0;
    for (int shift = 0; shift < 24; shift += 8) {
        const uint32_t sum = ((x >> shift) & 0xFFu) + ((y >> shift) & 0xFFu);
        out |= (sum > 0xFFu ? 0xFFu : sum) << shift;
    }
    return out;
}

uint8_t vertex_shade_fog_alpha(float depth, uint32_t slot) {
    const float* t;
    const vertex_shade_fog_params_t* p;
    float at, fog, factor;
    uint32_t i, bits;
    if (slot >= vertex_shade_fog.count || !isfinite(depth)) return 255u;
    t = vertex_shade_fog.tables[slot];
    p = &vertex_shade_fog.params[slot];
    at = depth * 1024.0f;
    if (at < 0.0f) at = 0.0f;
    i = (uint32_t)at;
    fog = t[VERTEX_SHADE_FOG_ENTRIES - 1u];
    if (i < VERTEX_SHADE_FOG_ENTRIES - 1u)
        fog = (t[i + 1u] - t[i]) * (at - (float)i) + t[i];
    factor = p->base - fog * p->scale;
    memcpy(&bits, &factor, sizeof bits);
    if (bits & 0x80000000u) return 0;
    if (bits >= p->saturated) return 255u;
    return (uint8_t)(factor * p->to_byte);
}

/* The original's fog alpha at the quantised table position. */
static uint32_t fog_alpha(uint32_t word, uint32_t slot) {
    const uint32_t q = (word >> 24) << 13 | ((word >> 10) & 0x1FFFu), i = q / VERTEX_SHADE_FOG_ONE;
    const float* t = vertex_shade_fog.tables[slot];
    const vertex_shade_fog_params_t* p = &vertex_shade_fog.params[slot];
    double fog;
    float factor;
    uint32_t bits;
    if (i < VERTEX_SHADE_FOG_ENTRIES - 1u)
        fog = ((double)t[i + 1] - (double)t[i]) * ((double)q / VERTEX_SHADE_FOG_ONE - (double)i) + (double)t[i];
    else
        fog = t[VERTEX_SHADE_FOG_ENTRIES - 1u];
    factor = (float)(((double)p->scale * 0.5 + 1.0) - fog * (double)p->scale);
    memcpy(&bits, &factor, sizeof bits);
    if (bits & 0x80000000u) return 0;
    if (bits >= p->saturated) return 0xFF000000u;
    return (uint32_t)(int32_t)((double)factor * (double)p->to_byte) << 24;
}

void vertex_shade_expand(void* vertices, uint32_t count) {
    uint8_t* v = (uint8_t*)vertices;
    for (uint32_t i = 0; i < count; i++, v += VERTEX_SHADE_STRIDE) {
        uint32_t words[2], colour, specular, fog;
        float scale, rest;
        const uint32_t* material;
        memcpy(words, v + 16, sizeof words);
        memcpy(&scale, &words[0], 4);
        material = s.table[words[1] & VERTEX_SHADE_INDEX];
        fog = fog_alpha(words[1], material[2] % VERTEX_SHADE_FOG_TABLES);
        rest = (float)(1.0 - (double)scale);
        if (words[1] & VERTEX_SHADE_ABOVE) {
            colour = channels(material[0], rest);
            specular = channels(material[0], scale);
        } else {
            colour = add_colours(channels(material[1], rest), channels(material[0], scale));
            specular = 0;
        }
        words[0] = colour;
        words[1] = specular | fog;
        memcpy(v + 16, words, sizeof words);
    }
    s.stats.expanded_vertices += count;
}

void vertex_shade_note(uint32_t vertices) {
    s.stats.polygons++;
    s.stats.vertices += vertices;
}

void vertex_shade_note_out_of_range(void) { s.stats.out_of_range++; }

void vertex_shade_stats(vertex_shade_stats_t* out) {
    *out = s.stats;
    out->materials = s.count;
    out->fog_tables = vertex_shade_fog.count;
}
