#ifndef JPT_COMPAT_H
#define JPT_COMPAT_H

/* The MSVC string functions the shared sources use, under their names on POSIX. */
#ifndef _WIN32
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define _stricmp strcasecmp
#define _strnicmp strncasecmp
#define _strdup strdup
#define _snprintf snprintf
#ifndef __forceinline
#define __forceinline inline __attribute__((always_inline))
#endif
#elif defined(JPT_HOST64)
/* The POSIX functions of the 64-bit host, on Windows AMD64 (src/compat/win64). */
#include "jpt_posix.h"
#endif

#endif
