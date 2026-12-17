#ifndef JPT_EARLY_TRANSPARENT_H
#define JPT_EARLY_TRANSPARENT_H

#include <stdint.h>

#include "guest_va.h"

/* The render list's regular transparent polygons (colour key with alpha test, EHWRenderType 7) drawn by the game's own
 * Direct3D polygon draw before the depth sort, far to near, then marked prerasterized as the batch marks the opaque ones:
 * the depth buffer orders them, and the occlusion pass that follows still sends those in front of a software polygon
 * back to the sort. */

#define EARLY_TRANSPARENT_POLYGON_SIZE 0x7Cu
#define EARLY_TRANSPARENT_ACCEPT 0x71u
#define EARLY_TRANSPARENT_PRERASTERIZED 0x73u
#define EARLY_TRANSPARENT_HARDWARE_TYPE 0x74u
#define EARLY_TRANSPARENT_MAX_Z 0x60u
#define EARLY_TRANSPARENT_TYPE 7u
#define EARLY_TRANSPARENT_RENDERER GVA(0x00738290) /* srd3dRenderer */
#define EARLY_TRANSPARENT_DRAW GVA(0x00555BB0)     /* CScreenRenderAuxD3D::bDrawPolygonD3D, thiscall with the polygon */

/* 1 when the polygon was drawn. */
typedef int (*early_transparent_draw_fn)(uint32_t polygon, void* ctx);

typedef struct {
    unsigned long long calls, polygons, eligible, drawn, refused, largest;
    double ms;
} early_transparent_stats_t;

/* m is guest memory and list the render polygon array {count, first}. Returns how many were drawn. */
uint32_t early_transparent_pass(uint8_t* m, uint32_t list, early_transparent_draw_fn draw, void* ctx);

/* Arms the pass before the occlusion pass; NULL disarms it. The game leaves the Direct3D mode its draws set: the frame's
 * BeginFrame and DrawPolygon take the software lock again before any software polygon. */
void early_transparent_install(early_transparent_draw_fn draw);
void early_transparent_stats(early_transparent_stats_t* out);
void early_transparent_reset_stats(void);

#endif
