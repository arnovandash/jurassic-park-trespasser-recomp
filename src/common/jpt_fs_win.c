#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include "jpt_fs.h"

#include <string.h>
#include <windows.h>

int jpt_fs_exists(const char* path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }

int jpt_fs_is_dir(const char* path) {
    DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

int jpt_fs_is_link(const char* path) {
    DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

int jpt_fs_mkdir(const char* path) {
    CreateDirectoryA(path, NULL);
    return jpt_fs_is_dir(path);
}

int jpt_fs_replace(const char* from, const char* to) {
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

/* A link to a folder is removed itself, as unlink removes a POSIX link; its target is never touched. */
int jpt_fs_remove(const char* path) {
    DWORD attributes = GetFileAttributesA(path);
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return RemoveDirectoryA(path) != 0;
    return DeleteFileA(path) != 0;
}
int jpt_fs_remove_dir(const char* path) { return RemoveDirectoryA(path) != 0; }
int jpt_fs_copy_new(const char* src, const char* dst) { return CopyFileA(src, dst, TRUE) != 0; }

int jpt_fs_identity(const char* path, uint64_t* size, int64_t* modified) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data) || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    *size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    *modified = ((int64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime;
    return 1;
}

int jpt_fs_from_utf8(const char* utf8, char* out, size_t cap) {
    WCHAR wide[JPT_PATH_MAX];
    BOOL lossy = FALSE;
    int n;
    if (!cap || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, wide, JPT_PATH_MAX)) return 0;
    n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, wide, -1, out, (int)(cap > 0x7FFFFFFF ? 0x7FFFFFFF : cap), NULL, &lossy);
    if (!n || lossy) {
        out[0] = 0;
        return 0;
    }
    return 1;
}

jpt_fs_file_t* jpt_fs_open_read(const char* path, uint64_t* size) {
    LARGE_INTEGER bytes;
    HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileSizeEx(file, &bytes)) {
        CloseHandle(file);
        return NULL;
    }
    *size = (uint64_t)bytes.QuadPart;
    return (jpt_fs_file_t*)file;
}

int jpt_fs_read_at(void* file, uint64_t offset, void* buf, size_t n) {
    OVERLAPPED at;
    DWORD got = 0;
    memset(&at, 0, sizeof at);
    at.Offset = (DWORD)offset;
    at.OffsetHigh = (DWORD)(offset >> 32);
    return ReadFile((HANDLE)file, buf, (DWORD)n, &got, &at) && got == n;
}

void jpt_fs_close(jpt_fs_file_t* file) {
    if (file) CloseHandle((HANDLE)file);
}

int jpt_fs_list(const char* dir, jpt_fs_visit_fn visit, void* user) {
    char pattern[JPT_PATH_MAX];
    WIN32_FIND_DATAA found;
    HANDLE search;
    if (strlen(dir) + 3 > sizeof pattern) return 0;
    strcpy(pattern, dir);
    strcat(pattern, "\\*");
    search = FindFirstFileA(pattern, &found);
    if (search == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(found.cFileName, ".") || !strcmp(found.cFileName, "..")) continue;
        visit(found.cFileName, (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, user);
    } while (FindNextFileA(search, &found));
    FindClose(search);
    return 1;
}
#endif
