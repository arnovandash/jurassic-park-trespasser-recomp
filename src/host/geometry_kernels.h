#ifndef TRESPASSER_GEOMETRY_KERNELS_H
#define TRESPASSER_GEOMETRY_KERNELS_H

#include <stdint.h>

#include "guest_va.h"
#include "recomp_types.h"

#define MESH_POINTS_VA GVA(0x0048F760)
#define PERSPECTIVE_OUTCODE_VA GVA(0x00633720)

enum { GEOMETRY_SCALAR, GEOMETRY_SSE2, GEOMETRY_AVX };

/* Host equivalent of the mesh point transform (0x0048F760, thiscall, five arguments), with the frame, registers, flags
 * and backedges the lifted body leaves. It runs the perspective camera's outcode (0x00633720) itself. */
void mesh_points(void);
extern recomp_func_t mesh_points_lifted;

typedef struct {
    unsigned long long calls, native, lifted, points;
    unsigned long long terrain_native, terrain_lifted, terrain_vertices;
} geometry_stats_t;

void geometry_kernels_stats(geometry_stats_t* out);
void geometry_kernels_reset_stats(void);
int geometry_kernels_best_level(void);
void geometry_kernels_set_level(int level);

#endif
