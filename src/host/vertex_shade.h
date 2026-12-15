#ifndef JPT_VERTEX_SHADE_H
#define JPT_VERTEX_SHADE_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A shaded vertex holds a float scale in its diffuse word, and in its specular word the material index (bits 0-9),
 * VERTEX_SHADE_ABOVE and the position in the fog table in VERTEX_SHADE_FOG_ONE units (bits 10-22 low, 24-31 high), in
 * place of the two colours. The vertex shaders of both renderers read the same encoding. */
#define VERTEX_SHADE_ABOVE 0x00800000u
#define VERTEX_SHADE_INDEX 0x000003FFu
#define VERTEX_SHADE_FOG_ENTRIES 1024u
#define VERTEX_SHADE_FOG_ONE 2048u
#define VERTEX_SHADE_FOG_TABLES 16u
#define VERTEX_SHADE_MATERIALS 1024u
#define VERTEX_SHADE_STRIDE 32u
/* Scales above this (1.0f) or negative are outside what the integer rounding of the shaders covers. */
#define VERTEX_SHADE_MAX_SCALE_BITS 0x3F800000u

typedef struct {
    unsigned long long polygons, vertices, expanded_vertices, out_of_range, table_full, fog_refused;
    uint32_t materials, fog_tables;
} vertex_shade_stats_t;

/* The constants of the fog factor: (scale / 2 + 1) - fog * scale, at or above `saturated` (float bits) fully lit. */
typedef struct {
    float base, scale;
    uint32_t saturated;
    float to_byte;
} vertex_shade_fog_params_t;

/* The terrain shader's fog alpha for a camera-space depth and a selected table. */
uint8_t vertex_shade_fog_alpha(float depth, uint32_t slot);

/* Fog tables in use and their constants; entries below `count` never change. */
typedef struct {
    uint32_t count;
    int current; /* -1: none yet */
    vertex_shade_fog_params_t params[VERTEX_SHADE_FOG_TABLES];
    float tables[VERTEX_SHADE_FOG_TABLES][VERTEX_SHADE_FOG_ENTRIES];
} vertex_shade_fog_t;
extern vertex_shade_fog_t vertex_shade_fog;

/* Makes the table with these contents current, adding it if new; 0 when it cannot be held. */
int vertex_shade_fog_select(const float* table, const vertex_shade_fog_params_t* params);

/* The fog bits of the specular word for the table position `at`, with the two entries the shader will interpolate
 * checked against the current table; 0 when this vertex must be computed on the processor. */
static inline int vertex_shade_fog_word(const float* table, const vertex_shade_fog_params_t* params, float at, uint32_t* word) {
    uint32_t q, i, bits;
    /* The original converts the position by its bits: only positive values below 2^31 truncate (-0.0 does not). */
    memcpy(&bits, &at, sizeof bits);
    if (bits >= 0x4F000000u) return 0;
    q = at >= (float)(VERTEX_SHADE_FOG_ENTRIES - 1u) ? (VERTEX_SHADE_FOG_ENTRIES - 1u) * VERTEX_SHADE_FOG_ONE
                                                    : (uint32_t)(at * (float)VERTEX_SHADE_FOG_ONE);
    i = q / VERTEX_SHADE_FOG_ONE;
    if (i > VERTEX_SHADE_FOG_ENTRIES - 2u) i = VERTEX_SHADE_FOG_ENTRIES - 2u;
    if ((vertex_shade_fog.current < 0 || memcmp(&vertex_shade_fog.params[vertex_shade_fog.current], params, sizeof *params) ||
         memcmp(&vertex_shade_fog.tables[vertex_shade_fog.current][i], table + i, 2 * sizeof *table)) &&
        !vertex_shade_fog_select(table, params))
        return 0;
    *word = (q >> 13) << 24 | (q & 0x1FFFu) << 10;
    return 1;
}

void vertex_shade_enable(int on);
int vertex_shade_enabled(void);

/* The index of the material with these two 0x00RRGGBB colours under the current fog table, or -1 when the table is full.
 * Indices never change. */
int vertex_shade_material(uint32_t lit_colour, uint32_t ambient_colour);
/* Four words a material: lit colour, ambient colour, fog table, 0. Entries below *count never change. */
const uint32_t (*vertex_shade_table(uint32_t* count))[4];

/* Marks the next draw of `count` vertices at `vertices_va` as shaded; count 0 clears the mark. */
void vertex_shade_tag(uint32_t vertices_va, uint32_t count);
/* Whether this draw is the marked one. Every call clears the mark. */
int vertex_shade_take(uint32_t vertices_va, uint32_t count);

/* Replaces the shaded words of `count` 32-byte vertices with the colours the original code computes. */
void vertex_shade_expand(void* vertices, uint32_t count);

void vertex_shade_note(uint32_t vertices);
void vertex_shade_note_out_of_range(void);
void vertex_shade_stats(vertex_shade_stats_t* out);
void vertex_shade_reset(void);

#ifdef __cplusplus
}
#endif
#endif
