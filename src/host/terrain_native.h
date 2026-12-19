/* The level's ground as original materials over the terrain's own square (TERRAIN-NATIVE-MATERIALS): a fixed grid of
 * material triangle ids, the triangles' affine texture maps, the materials' original pixels with their mip chains, and
 * the game's light apart from the pixels. */
#ifndef JPT_TERRAIN_NATIVE_H
#define JPT_TERRAIN_NATIVE_H

#include <stddef.h>
#include <stdint.h>

#include "jpt_render_seam.h"
#include "jpt_wtd.h"
#include "minimap_terrain.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct terrain_native terrain_native_t;

/* The level's materials over the terrain mesh's square; NULL when the materials cannot cover it. */
terrain_native_t* terrain_native_open(const terrain_native_source_t* source, const jpt_wtd_info_t* mapping, uint32_t serial);
void terrain_native_close(terrain_native_t* n);
/* What the drawers read; NULL until open. */
const jpt_terrain_materials_t* terrain_native_view(terrain_native_t* n);
/* The brightness of each of the clut's light rows, off its brightest row. */
void terrain_native_light_rows(terrain_native_t* n, const uint32_t* clut, unsigned rows);
int terrain_native_static(terrain_native_t* n, const jpt_wtd_mesh_t* mesh, const float* levels, int reserved);
/* Only the dirty rectangle still holds palette indices and light before ClutConvert. */
void terrain_native_light(terrain_native_t* n, int x0, int y0, int size, const uint8_t* pixels, unsigned w, unsigned h,
                          unsigned pitch, const uint32_t* rect, int frozen);
/* Whether a moving shadow may still darken the ground of this square: 0 only when none does. */
int terrain_native_moving(const terrain_native_t* n, int x0, int y0, int size);
/* Freeze the static channel. Without mesh lighting, extend the available raster samples. */
void terrain_native_freeze(terrain_native_t* n);
/* The light of the first raster the game rendered, for the texels it never lights. */
void terrain_native_default_light(terrain_native_t* n, unsigned light);
/* For the summary: the grid's side, the triangles, the materials and how many texels the base texture covers alone. */
typedef struct {
    unsigned side, triangles, materials, base_texels, light_texels;
    float texels_per_metre;
    unsigned long long light_updates;
} terrain_native_stats_t;
void terrain_native_stats(const terrain_native_t* n, terrain_native_stats_t* out);

#ifdef __cplusplus
}
#endif

#endif
