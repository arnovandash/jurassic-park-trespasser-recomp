#ifndef TRESPASSER_RENDER_BOUNDS_H
#define TRESPASSER_RENDER_BOUNDS_H

#include "guest_va.h"
#include "recomp_types.h"

#define RENDER_BOUNDS_VA GVA(0x0053A4A0)

/* Host equivalent of the render polygon's screen rectangle and depth range (0x0053A4A0, thiscall, one byte argument):
 * the vertices' x/y/z bounds compared as float bits, the 0.5-pixel border, the rounded rectangle and the depth range,
 * with the frame, registers, flags and backedges the lifted body leaves. Hands the call to that body when the walk
 * would cross a yield or the vertices overlap the frame. water_tests holds it byte for byte to the lifted body. */
void render_bounds(void);

extern recomp_func_t render_bounds_lifted;

#endif
