/* The terrain's cast shadows keep the contrast of the game's default brightness (Gamma 5) at any brighter one: the Direct3D
 * terrain ramp keeps its first row for them and ShadowLighting draws with it. */
#ifndef JPT_TERRAIN_SHADOWS_H
#define JPT_TERRAIN_SHADOWS_H

#include <stdint.h>

typedef struct {
    uint32_t material, start_ramp, end_ramp, end_depth, reflection, rows, depths;
    float shade_scale, shade_offset, hilite_scale, hilite_offset;
    uint32_t shaded_rows;
    float start, most;
    uint32_t table, translated_table, pixel_bytes, ramp_shift, depth_shift, entries, terrain, unused, palette, format_vtable,
        format_palette;
    uint8_t bits, channels[6], pad;
} guest_clut_t;

void terrain_shadows_configure(int shadows);
/* Before the terrain's frame: the game builds its ramp again with every level and terrain texture pool. */
void terrain_shadows_frame(void);
/* A camera being given its properties: ShadowLighting builds its own, then reads its light level. */
void terrain_shadows_camera(uint32_t camera, uint32_t props);

#endif
