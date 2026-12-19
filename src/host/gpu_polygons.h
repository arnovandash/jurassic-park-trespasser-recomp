/* The software perspective-textured, bump and Gouraud-lit primitives drawn by the GPU renderer in place of their spans
 * (1.0.116), for the x86 host (cpu_polygons.c) and the 64-bit host (linux_d3d_guest.c). */
#ifndef TRESPASSER_GPU_POLYGONS_H
#define TRESPASSER_GPU_POLYGONS_H

#include <stdint.h>

#include "gpu_polygon.h"
#include "guest_abi.h"

enum { GPU_POLYGONS_TEXTURE, GPU_POLYGONS_BUMP, GPU_POLYGONS_GOURAUD, GPU_POLYGONS_KINDS };

/* What the host provides. surface is the guest's IDirectDrawSurface4 of the screen raster. */
typedef recomp_func_t (*gpu_polygons_span_fn)(uint32_t va);
/* While set on this thread, every SelfMod entry goes to the function returned instead of the lifted span. */
void gpu_polygons_host_intercept(gpu_polygons_span_fn interceptor);
gpu_polygon_status_t gpu_polygons_host_prepare(uint32_t surface, const gpu_texture_polygon_t* p);
int gpu_polygons_host_draw(uint32_t surface, const gpu_texture_polygon_t* p);

/* JPT_GPU_POLYGONS=0 and JPT_GPU_BUMP=0 keep the kinds on the CPU; the GPU path is enabled for the 1.0.116 lift only. */
void gpu_polygons_init(int lift_116);
/* DrawPolygon of this CScreenRenderDWI begins. */
void gpu_polygons_draw_begin(uint32_t screen_render);
/* The primitive's entry: 1 when the polygon went through the GPU session (drawn, or dropped after its Locks were
 * skipped); 0 when the caller runs the primitive as it is. */
int gpu_polygons_primitive(unsigned kind, recomp_func_t primitive);
/* The screen Lock while a primitive runs: 1 when the Lock is skipped. */
int gpu_polygons_lock(uint32_t raster);
/* Asked for each polygon: whether the host tests software polygons against the scene's depth. NULL, as at the start: never. */
void gpu_polygons_set_depth(int (*tested)(void));
/* The Direct3D depth of vertex `index` of the polygon being rasterised (arvRasterVertices), moved a little towards the eye
 * so a polygon on a surface Direct3D drew is not lost in it; above 1 next to the eye, where each pixel is limited on its
 * own; 0 when the vertex has none. */
float gpu_polygons_vertex_depth(uint32_t index);
void gpu_polygons_summary(void);

/* The wall time of each primitive polygon by how it ended (inside DrawPolygon's own time): the GPU drew it, the CPU drew it after
 * the screen Lock refused the GPU path, it went to a raster in memory (never locked the screen), or the GPU draw was dropped. */
enum { GPU_OUTCOME_GPU, GPU_OUTCOME_CPU_LOCKED, GPU_OUTCOME_MEMORY, GPU_OUTCOME_DROPPED, GPU_OUTCOMES };
typedef struct {
    unsigned long long polygons[GPU_OUTCOMES];
    double ms[GPU_OUTCOMES];
} gpu_polygon_cost_t;
void gpu_polygons_cost(unsigned kind, gpu_polygon_cost_t* out);

#endif
