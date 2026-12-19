/* A perspective-textured, bump or Gouraud-lit polygon the game rasterises itself, handed to the GPU renderer (gpu_polygons.c). Host
 * memory only: the texel, CLUT and bump table pointers are host views of guest memory, valid for the call. */
#ifndef TRESPASSER_GPU_POLYGON_H
#define TRESPASSER_GPU_POLYGON_H

#include <stdint.h>

/* The Gouraud span lights each pixel by a CLUT row, linear across each trapezoid the walk draws. */
#define GPU_POLYGON_SHADES 24u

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
    uint32_t kind; /* GPU_POLYGON_TEXTURE: 8-bit texels in the CLUT; GPU_POLYGON_BUMP: 16-bit texels, bump table;
                    * GPU_POLYGON_GOURAUD: 8-bit texels in the CLUT row the shade gives */
    const uint8_t* bump_table;
    uint32_t light_theta;
    /* Gouraud, in pixels from plane[3]'s origin: per trapezoid its first and last rows, left x on them, right x (past
     * the last pixel) on them, and the CLUT row at the origin, per pixel x and per row; clut_entries / 256 rows. */
    float shade[GPU_POLYGON_SHADES][3][4];
    uint32_t shades;
    /* depth_test: the pixel is drawn only where the scene's depth is not nearer than the plane of the vertices' depths
     * (gpu_polygons_vertex_depth); no depth is written. */
    float depth[64];
    int depth_test;
} gpu_texture_polygon_t;
#define GPU_POLYGON_TEXTURE 0u
#define GPU_POLYGON_BUMP 1u
#define GPU_POLYGON_GOURAUD 2u
typedef enum { GPU_POLYGON_READY, GPU_POLYGON_NO_TARGET, GPU_POLYGON_BUSY, GPU_POLYGON_NO_RESOURCES } gpu_polygon_status_t;

#endif
