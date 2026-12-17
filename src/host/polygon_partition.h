#ifndef TRESPASSER_POLYGON_PARTITION_H
#define TRESPASSER_POLYGON_PARTITION_H

#include "guest_va.h"
#include "recomp_types.h"

#define POLYGON_PARTITION_VA GVA(0x0055DD20)

/* Host equivalent of the render polygon list's occlusion pass (0x0055DD20, cdecl, one argument: the polygon array).
 * Polygons flagged +0x71 with +0x73 set are candidates, those flagged with +0x73 and +0x74 clear are occluders; a
 * candidate whose screen rectangle overlaps an occluder that reaches past its near depth is flagged again and gets its
 * projected area. Only whether such an occluder exists matters, so the host scans them (SSE2, or AVX2 when the CPU and
 * OS have it); with many candidates and occluders it sorts the occluders by depth first and scans only the prefix
 * deeper than each candidate. Eax, ecx, edx and the flags are dead at the call site; the backedge count leaves out the
 * lifted sort's. Hands the call to the lifted body when the frame or the vertices would overlap the arrays. */
void polygon_partition(void);

extern recomp_func_t polygon_partition_lifted;
/* Runs on the polygon array before the pass (early_transparent.c); NULL: none. */
extern void (*polygon_partition_prepass)(uint32_t list);
/* Runs first, before the prepass (mesh_draw.c); NULL: none. */
extern void (*polygon_partition_meshes)(uint32_t list);
/* Called with 1 before the meshes and the prepass and with 0 after them; NULL: none. */
extern void (*polygon_partition_early)(int on);

enum { POLYGON_PARTITION_SCALAR, POLYGON_PARTITION_SSE2, POLYGON_PARTITION_AVX2 };
enum { POLYGON_PARTITION_AUTO, POLYGON_PARTITION_SCAN, POLYGON_PARTITION_SORTED };
enum {
    POLYGON_PARTITION_FALLBACK_ALIAS, POLYGON_PARTITION_FALLBACK_CAPACITY, POLYGON_PARTITION_FALLBACK_LAYOUT,
    POLYGON_PARTITION_FALLBACK_YIELD, POLYGON_PARTITION_FALLBACK_AREA, POLYGON_PARTITION_FALLBACKS
};

typedef struct {
    unsigned long long calls, native, sorted_calls, polygons, candidates, occluders, compares, hits, largest;
    unsigned long long fallbacks[POLYGON_PARTITION_FALLBACKS];
} polygon_partition_stats_t;

int polygon_partition_best_level(void);
void polygon_partition_set_level(int level);
int polygon_partition_level(void);
/* AUTO picks the sorted pass by the candidate and occluder counts; SCAN and SORTED force one (tests). */
void polygon_partition_set_strategy(int strategy);
void polygon_partition_stats(polygon_partition_stats_t* out);
void polygon_partition_reset_stats(void);

#endif
