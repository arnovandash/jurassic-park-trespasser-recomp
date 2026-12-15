#ifndef TRESPASSER_LIFT_REGIONS_H
#define TRESPASSER_LIFT_REGIONS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Host replacements for stretches inside lifted functions (src/host/lift_region_list.h, tools/lift_hooks.py). Each
 * lift_region_<va> returns 1 after leaving the guest registers, flags, x87 stack and memory as the lifted stretch
 * would, or 0, having changed nothing, to let the lifted instructions run. JPT_LIFT_REGIONS=0 returns 0 always.
 * lift_region_0049FD3E (geometry_kernels.c) is a loop: it may also return 0 after whole triangles, leaving edx and its
 * stack slot at the one the lifted loop resumes from. */

typedef enum {
    LIFT_REGION_POLYGON_AREA, LIFT_REGION_FOG_VERTICES, LIFT_REGION_LIT_VERTICES, LIFT_REGION_KINDS
} lift_region_kind_t;

typedef struct {
    uint64_t native[LIFT_REGION_KINDS];
    uint64_t lifted[LIFT_REGION_KINDS];
    uint64_t work[LIFT_REGION_KINDS];
} lift_region_stats_t;

/* Optional observers called as the terrain transform loop and the terrain batch's vertex loop start, before the region
 * decides anything; they read the guest state and change none of it. */
extern void (*lift_region_terrain_transform_hook)(void);
extern void (*lift_region_terrain_vertices_hook)(void);

void lift_regions_set_enabled(int on);
int lift_regions_enabled(void);
void lift_regions_stats(lift_region_stats_t* out);
void lift_regions_reset_stats(void);

int lift_region_0049FD3E(void);
int lift_region_0053A6C9(void);
int lift_region_0055904E(void);
int lift_region_0055B931(void);
int lift_region_0055C933(void);
int lift_region_0055CAC4(void);
int lift_region_0055DB7A(void);

#ifdef __cplusplus
}
#endif

#endif
