#ifndef JPT_LINUX_MSVCRT_H
#define JPT_LINUX_MSVCRT_H

#include <stddef.h>
#include <stdint.h>

#include "linux_hle.h"

/* The msvcrt.dll imports the guest has reached, over the host's C library, with Win32 32-bit layouts at the boundary. */
const hle_entry_t* hle_msvcrt_table(size_t* count);
void hle_msvcrt_init(const char* command_line);
/* Guest address of an msvcrt data export (`_acmdln`, `_adjust_fdiv`), or 0. */
uint32_t hle_msvcrt_data(const char* name);
/* 1 when the guest ended through exit() or _exit(), with the lifted function that called it. */
int hle_msvcrt_exit_caller(uint32_t* caller);

/* msvcrt's _ftol on the lifted x87 stack: st0 chopped to 64 bits, popped. */
int64_t hle_msvcrt_ftol(void);
/* 1 when the guest code at va is `jmp [slot]` with msvcrt's _ftol in the slot, bound or still the import's name. */
int hle_msvcrt_is_ftol_thunk(uint32_t va);
/* That thunk run as host code, the import's result without its dispatch; installed only when va is such a thunk. */
void hle_msvcrt_ftol_thunk(void);
int hle_msvcrt_install_ftol(uint32_t va);

/* The file, descriptor and formatting functions (linux_msvcrt_io.c) and the _iob, __pioinfo and __badioinfo data. */
const hle_entry_t* hle_msvcrt_io_table(size_t* count);
void hle_msvcrt_io_init(void);
uint32_t hle_msvcrt_io_data(const char* name);

#endif
