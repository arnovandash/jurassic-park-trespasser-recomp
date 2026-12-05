#include "guest_kernels.h"

#include <stddef.h>

#include "guest_abi.h"
#include "occlusion_kernel.h"
#include "polygon_submit.h"
#include "water_kernels.h"

/* DEBUG_SAULO: the kernel and the lifted code round to nearest; report a caller that set another x87 rounding. */
static void water_wave_step_checked(void) {
    static int s_reported;
    if (!s_reported && (g_fpu_cw & 0x0C00u)) {
        s_reported = 1;
        host_log("water", "DEBUG_SAULO wave step called with x87 control word %04X", (unsigned)g_fpu_cw);
    }
    water_wave_step();
}

void guest_kernels_install(void) {
    const struct {
        uint32_t va;
        recomp_func_t kernel;
        recomp_func_t* lifted;
    } k[] = {
        { WATER_ROWS_VA, water_rows, &water_rows_lifted },
        { WATER_WAVE_STEP_VA, water_wave_step_checked, &water_wave_step_lifted }, /* DEBUG_SAULO */
        { OCCLUSION_TEST_VA, occlusion_test, &occlusion_test_lifted },
        { POLYGON_SUBMIT_VA, polygon_submit, &polygon_submit_lifted },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) guest_override_install(k[i].va, k[i].kernel, k[i].lifted);
}
