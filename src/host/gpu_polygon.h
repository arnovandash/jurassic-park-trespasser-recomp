/* A perspective-textured or bump polygon the game rasterises itself, handed to the GPU renderer (gpu_polygons.c). Host
 * memory only: the texel, CLUT and bump table pointers are host views of guest memory, valid for the call. */
#ifndef TRESPASSER_GPU_POLYGON_H
#define TRESPASSER_GPU_POLYGON_H

#include <stdint.h>

/* In the surface's pixels; 0 when the target cannot take it (the caller then draws it on the CPU). */
typedef struct {
    float x[64], y[64]; /* the raster's view pixels: origin_bytes from the surface's first pixel */
    unsigned count;
    uint32_t origin_bytes;
    float plane[4][3]; /* u/z, v/z, 1/z: value at origin, per pixel x, per row; plane[3] = origin x, y */
    int clamped;
    float umin, umax, vmax;
    uint32_t line, umask, tile_mask;
    const uint8_t* texels;
    uint32_t texel_bytes;
    const uint16_t* clut;
    uint32_t clut_entries;
    uint32_t kind; /* GPU_POLYGON_TEXTURE: 8-bit texels in the CLUT; GPU_POLYGON_BUMP: 16-bit texels, bump table */
    const uint8_t* bump_table;
    uint32_t light_theta;
} gpu_texture_polygon_t;
#define GPU_POLYGON_TEXTURE 0u
#define GPU_POLYGON_BUMP 1u
typedef enum { GPU_POLYGON_READY, GPU_POLYGON_NO_TARGET, GPU_POLYGON_BUSY, GPU_POLYGON_NO_RESOURCES } gpu_polygon_status_t;

#endif
