#ifndef JPT_GUEST_KERNELS_H
#define JPT_GUEST_KERNELS_H

#include "guest_va.h"

/* The game's `jmp [_ftol]` import thunk; the 64-bit host runs it as host code (linux_msvcrt.c). */
#define FTOL_THUNK_VA GVA(0x00626B92)

/* Installs the host equivalents of the water, occlusion, polygon-submission and render-bounds functions (not with
 * --lifted-water). */
void guest_kernels_install(void);

#endif
