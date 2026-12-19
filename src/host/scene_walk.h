#ifndef TRESPASSER_SCENE_WALK_H
#define TRESPASSER_SCENE_WALK_H

#include "guest_va.h"
#include "recomp_types.h"

#define SCENE_WALK_VA GVA(0x00519B20)

/* The renderer's walk over one partition and its parts (thiscall, six arguments): its range, camera and occluder tests for the
 * partition kinds most of a level is made of, with the lifted body's own arithmetic. A partition that passes them goes on inside
 * the lifted body right after the tests; every other kind runs there from the start. */
void scene_walk(void);
extern recomp_func_t scene_walk_lifted;

typedef struct {
    unsigned long long calls, retail, hidden, out_of_range, empty, out_of_sight, accepted;
} scene_walk_stats_t;

void scene_walk_stats(scene_walk_stats_t* out);
void scene_walk_reset_stats(void);

#endif
