#ifndef JPT_CRASH_DUMP_H
#define JPT_CRASH_DUMP_H

#include <stddef.h>
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* From the host's log: the dump goes next to it, and its outcome is a line of it. */
const char* host_log_path(void);
void host_log_raw(const char* text, unsigned len);

int jpt_crash_dump_path(char *out, size_t size, const char *log_path, int attempt);
int jpt_crash_dump_install(void);
int jpt_crash_dump_write(EXCEPTION_POINTERS *info, DWORD thread);

#ifdef __cplusplus
}
#endif
#endif
