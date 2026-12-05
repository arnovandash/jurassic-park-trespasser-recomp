#ifndef JPT_WIN64_STATVFS_H
#define JPT_WIN64_STATVFS_H

#include "../jpt_posix.h"

#ifdef __cplusplus
extern "C" {
#endif

struct statvfs {
    unsigned long f_bsize, f_frsize;
    unsigned long long f_blocks, f_bfree, f_bavail;
};

int statvfs(const char* path, struct statvfs* out);

#ifdef __cplusplus
}
#endif

#endif
