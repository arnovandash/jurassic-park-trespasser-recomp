#include "guest_va.h"
#include "planar_gradient.h"

#include "guest_abi.h"
#include "host_policy.h"

#include <string.h>

#define SCREEN_RENDER_RASTER 0x04u
#define RASTER_HEIGHT 0x0Cu
#define GRADIENT_LIMIT GVA(0x0064E6C4)

static int s_active;

int planar_gradient_install(void) {
    uint32_t bits;
    float now;
    s_active = 0;
    if (!guest_read32(GRADIENT_LIMIT, &bits)) return 0;
    memcpy(&now, &bits, sizeof now);
    s_active = now == PLANAR_GRADIENT_LIMIT_1998 && guest_unprotect_image(GRADIENT_LIMIT, 4);
    return s_active;
}

void planar_gradient_follow(uint32_t screen_render) {
    uint32_t raster;
    float limit;
    if (!s_active || !(raster = MEM32(screen_render + SCREEN_RENDER_RASTER))) return;
    limit = planar_gradient_limit((long)MEM32(raster + RASTER_HEIGHT));
    if (*(volatile float*)ADDR(GRADIENT_LIMIT) != limit) *(volatile float*)ADDR(GRADIENT_LIMIT) = limit;
}
