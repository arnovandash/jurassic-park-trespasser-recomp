#include "guest_kernels.h"

#include <stddef.h>

#include "geometry_kernels.h"
#include "guest_abi.h"
#include "occlusion_kernel.h"
#include "polygon_partition.h"
#include "polygon_sort.h"
#include "polygon_submit.h"
#include "render_bounds.h"
#include "scene_walk.h"
#include "water_kernels.h"

void guest_kernels_install(void) {
    const struct {
        uint32_t va;
        recomp_func_t kernel;
        recomp_func_t* lifted;
    } k[] = {
        { WATER_ROWS_VA, water_rows, &water_rows_lifted },
#if !defined(JPT_LIFTED_X87_LOCAL)
        /* Lifted with the x87 values in locals the wave step runs faster than this kernel, byte for byte the same
         * (water_tests); the rows kernel stays for the GPU refraction's texel observer. */
        { WATER_WAVE_STEP_VA, water_wave_step, &water_wave_step_lifted },
#endif
        { OCCLUSION_TEST_VA, occlusion_test, &occlusion_test_lifted },
        { SCENE_WALK_VA, scene_walk, &scene_walk_lifted },
        { POLYGON_SUBMIT_VA, polygon_submit, &polygon_submit_lifted },
        { RENDER_BOUNDS_VA, render_bounds, &render_bounds_lifted },
        { POLYGON_PARTITION_VA, polygon_partition, &polygon_partition_lifted },
        { MESH_POINTS_VA, mesh_points, &mesh_points_lifted },
        { POLYGON_SORT_VA, polygon_sort, &polygon_sort_lifted },
        { POLYGON_INSERTION_SORT_VA, polygon_insertion_sort, &polygon_insertion_sort_lifted },
        { POLYGON_UNGUARDED_INSERTION_VA, polygon_unguarded_insertion, &polygon_unguarded_insertion_lifted },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) guest_override_install(k[i].va, k[i].kernel, k[i].lifted);
}
