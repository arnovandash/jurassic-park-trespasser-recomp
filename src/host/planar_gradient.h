/* The software rasterizer's smallest trapezoid-gradient triple, scaled with the raster's lines. */
#ifndef JPT_PLANAR_GRADIENT_H
#define JPT_PLANAR_GRADIENT_H

#include <stdint.h>

/* 1 when the game's limit became the host's; 0 leaves the game's. */
int planar_gradient_install(void);
/* Before DrawPolygon, with its CScreenRenderDWI. */
void planar_gradient_follow(uint32_t screen_render);

#endif
