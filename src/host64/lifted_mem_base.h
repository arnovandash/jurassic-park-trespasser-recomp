/* Forced into the lifted C only (cmake/JptLinux.cmake): ADDR adds this base (RECOMP_MEM_BASE=g_recomp_mem_base). The
 * spine sets it once before any lifted code runs and it never changes after, so the lifted code may see it as const: as a
 * constant object no guest store can alias it, and a function keeps it in a register instead of reloading it after each
 * store. The spine's own definition is not const (linux_spine.c). */
#ifndef JPT_LIFTED_MEM_BASE_H
#define JPT_LIFTED_MEM_BASE_H

#include <stdint.h>

extern const uintptr_t g_recomp_mem_base;

#endif
