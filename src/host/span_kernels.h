#ifndef TRESPASSER_SPAN_KERNELS_H
#define TRESPASSER_SPAN_KERNELS_H

#include <stdint.h>

#include "recomp_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Host equivalents of the SelfMod affine span walkers (cdecl DrawSubtriangle(pscan, pdtri)): 0x0063DC60 (CLUT),
 * 0x0063DA50 (transparent CLUT), 0x0063F360 (transparent Gouraud CLUT), 0x0063F5E0 (Gouraud CLUT) and 0x00640FE0
 * (bump). Each leaves memory, registers, flags, the backedge count and g_cur_func as the lifted body does, and hands
 * the call to that body when the walk would cross a yield, when its rows would write over the state it keeps in
 * registers, or before the routine's first call. */

typedef enum { SPAN_PLAIN, SPAN_KEYED, SPAN_LIT_KEYED, SPAN_LIT, SPAN_BUMP, SPAN_KINDS } span_kind_t;

typedef enum {
    SPAN_NATIVE,
    SPAN_FALLBACK_GUARD,
    SPAN_FALLBACK_YIELD,
    SPAN_FALLBACK_ALIAS,
    SPAN_FALLBACK_SIZE,
    SPAN_OUTCOMES
} span_outcome_t;

typedef struct {
    uint64_t calls[SPAN_KINDS][SPAN_OUTCOMES];
    uint64_t pixels[SPAN_KINDS];
} span_kernel_stats_t;

/* Checks each routine's bytes in lift (jpt_lift_t) against its fingerprint and enables those that match; lookup gives
 * the lifted body each kernel falls back to. Returns a bit per kind enabled. JPT_SPAN_KERNELS=0 leaves them all off. */
unsigned span_kernels_install(int lift, recomp_func_t (*lookup)(uint32_t va));
void span_kernels_uninstall(void);

/* The kernel standing for a SelfMod address, or NULL. */
recomp_func_t span_kernels_find(uint32_t va);

/* One routine by kind, whatever the fingerprint says (water_tests drives each against its lifted copy). */
recomp_func_t span_kernel_entry(span_kind_t kind);
void span_kernel_set_lifted(span_kind_t kind, recomp_func_t lifted);
uint32_t span_kernel_va(span_kind_t kind);
/* The globals a walk keeps in registers (at most cap, unordered), and whether a byte range reaches one of them. */
int span_kernel_kept(span_kind_t kind, uint32_t* out, int cap);
int span_kernel_hits_kept(span_kind_t kind, uint64_t lo, uint64_t len);

void span_kernels_stats(span_kernel_stats_t* out);
/* FNV-1a of the routine's bytes without its patched immediates, as span_kernels_install compares it. */
uint32_t span_kernel_fingerprint(span_kind_t kind);

#ifdef __cplusplus
}
#endif

#endif
