/* The POSIX names the 64-bit host (src/linux) uses, on Windows AMD64. Only that build puts src/compat/win64 on the include
 * path. No <windows.h> here: this header is force-included into every source of the host. */
#ifndef JPT_WIN64_POSIX_H
#define JPT_WIN64_POSIX_H

#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <limits.h>
#include <process.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _SSIZE_T_DEFINED
#define _SSIZE_T_DEFINED
typedef intptr_t ssize_t;
#endif
typedef int clockid_t;
#ifndef _MODE_T_DEFINED
#define _MODE_T_DEFINED
typedef unsigned short mode_t;
#endif

/* Every host open() asks for O_CLOEXEC; binary mode is the process default (binmode.obj is linked). */
#define O_CLOEXEC _O_NOINHERIT
#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define F_OK 0
#define W_OK 2
#define R_OK 4
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
/* The CRT's chmod knows only its owner's write bit. */
#define S_IRUSR _S_IREAD
#define S_IWUSR _S_IWRITE
#define S_IWGRP 0
#define S_IWOTH 0
#define UTIME_NOW ((1L << 30) - 1L)
#define UTIME_OMIT ((1L << 30) - 2L)
#define _SC_NPROCESSORS_ONLN 84
#define _SC_PHYS_PAGES 85
#define _SC_AVPHYS_PAGES 86
#define _SC_PAGESIZE 30

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define strcasecmp _stricmp
#define strncasecmp _strnicmp

int clock_gettime(clockid_t clock, struct timespec* out);
int nanosleep(const struct timespec* duration, struct timespec* remaining);
int usleep(unsigned microseconds);
int setenv(const char* name, const char* value, int overwrite);
int unsetenv(const char* name);
long sysconf(int name);
/* The executable's own path (what readlink("/proc/self/exe") gives on Linux); -1 when it does not fit. */
ssize_t jpt_self_exe(char* out, size_t cap);
/* Only "/proc/self/exe": the executable's path with '/' separators (Win32 takes them), not NUL-terminated. */
ssize_t readlink(const char* path, char* out, size_t cap);
/* Reads at an offset and puts the descriptor's position back, as POSIX pread leaves it. */
ssize_t pread(int fd, void* out, size_t bytes, int64_t offset);
int futimens(int fd, const struct timespec times[2]);
/* A symbolic link when Windows allows one, else a hard link (file) or a junction (folder). */
int symlink(const char* target, const char* link);
/* POSIX mkdir takes a mode; the CRT's has none. */
#define mkdir(path, mode) _mkdir(path)

static inline struct tm* localtime_r(const time_t* t, struct tm* out) { return localtime_s(out, t) ? NULL : out; }
static inline struct tm* gmtime_r(const time_t* t, struct tm* out) { return gmtime_s(out, t) ? NULL : out; }

#ifdef __cplusplus
}
#endif

#endif
