#include "planar_gradient.h"

#include "active_profile.h"
#include "guest_abi.h"
#include "host_policy.h"

#include <string.h>

#define SCREEN_RENDER_RASTER 0x04u
#define RASTER_HEIGHT 0x0Cu
#define GRADIENT_LIMIT_LIFT116 0x0064E6C4u /* only the 1.0.116 lift's address is known */

static int s_active;

int planar_gradient_install(void) {
    uint32_t bits;
    float now;
    s_active = 0;
    if (jpt_active_lift() != JPT_LIFT_116 || !guest_read32(GRADIENT_LIMIT_LIFT116, &bits)) return 0;
    memcpy(&now, &bits, sizeof now);
    s_active = now == PLANAR_GRADIENT_LIMIT_1998 && guest_unprotect_image(GRADIENT_LIMIT_LIFT116, 4);
    return s_active;
}

void planar_gradient_follow(uint32_t screen_render) {
    uint32_t raster;
    float limit;
    if (!s_active || !(raster = MEM32(screen_render + SCREEN_RENDER_RASTER))) return;
    limit = planar_gradient_limit((long)MEM32(raster + RASTER_HEIGHT));
    if (*(volatile float*)ADDR(GRADIENT_LIMIT_LIFT116) != limit) *(volatile float*)ADDR(GRADIENT_LIMIT_LIFT116) = limit;
}
