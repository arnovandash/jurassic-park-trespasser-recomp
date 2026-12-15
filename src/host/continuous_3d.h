#ifndef JPT_CONTINUOUS_3D_H
#define JPT_CONTINUOUS_3D_H

#include <stdint.h>

typedef enum {
    GEOMETRY_STATIC, GEOMETRY_OTHER_PARTITION, GEOMETRY_FACING, GEOMETRY_OTHER_MESH,
    GEOMETRY_UNKNOWN_PHYSICS, GEOMETRY_MOVABLE
} geometry_class_t;

geometry_class_t geometry_guest_class(uint32_t partition, uint32_t shape);

static inline int continuous_cutout(uint32_t features) {
    enum { TEXTURED = 4, KEYED = 8, ALPHA_COLOUR = 64 };
    return (features & (TEXTURED | KEYED | ALPHA_COLOUR)) == (TEXTURED | KEYED);
}

/* Only the reduction comparison sees this value. Lighting and mip selection use the real area. */
static inline uint32_t continuous_texture_area(uint32_t features, uint32_t area) {
    return continuous_cutout(features) ? 0x7F7FFFFFu : area;
}

void continuous_configure(int modern, const char* option, int generated_mips);
void continuous_bounds_changed(uint32_t partition);
void continuous_level(void);
int continuous_active(void);
int continuous_refuse(uint32_t partition, uint32_t release);

#endif
