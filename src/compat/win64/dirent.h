#ifndef JPT_WIN64_DIRENT_H
#define JPT_WIN64_DIRENT_H

#include "jpt_posix.h"

#ifdef __cplusplus
extern "C" {
#endif

struct dirent {
    char d_name[260];
};
typedef struct jpt_dir DIR;

DIR* opendir(const char* path);
struct dirent* readdir(DIR* dir);
int closedir(DIR* dir);

#ifdef __cplusplus
}
#endif

#endif
