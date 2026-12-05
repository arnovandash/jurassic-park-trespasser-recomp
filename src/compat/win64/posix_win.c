#include "jpt_posix.h"

#include <errno.h>
#include <stdio.h>
#include <wchar.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>

#include "dirent.h"
#include "sys/statvfs.h"

#define PAGE_BYTES 4096

int clock_gettime(clockid_t clock, struct timespec* out) {
    if (!out) return -1;
    if (clock == CLOCK_MONOTONIC) {
        static LARGE_INTEGER frequency;
        LARGE_INTEGER now;
        if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&now);
        out->tv_sec = (time_t)(now.QuadPart / frequency.QuadPart);
        out->tv_nsec = (long)((now.QuadPart % frequency.QuadPart) * 1000000000LL / frequency.QuadPart);
        return 0;
    }
    return timespec_get(out, TIME_UTC) == TIME_UTC ? 0 : -1;
}

/* A high-resolution waitable timer: Sleep() rounds up to the scheduler tick. */
int nanosleep(const struct timespec* duration, struct timespec* remaining) {
    static __declspec(thread) HANDLE timer;
    LARGE_INTEGER due;
    if (!duration || duration->tv_nsec < 0 || duration->tv_nsec >= 1000000000L || duration->tv_sec < 0) return -1;
    if (remaining) remaining->tv_sec = 0, remaining->tv_nsec = 0;
    due.QuadPart = -((LONGLONG)duration->tv_sec * 10000000LL + duration->tv_nsec / 100);
    if (!due.QuadPart) due.QuadPart = -1;
    if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer || !SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
        Sleep((DWORD)(duration->tv_sec * 1000 + (duration->tv_nsec + 999999) / 1000000));
        return 0;
    }
    WaitForSingleObject(timer, INFINITE);
    return 0;
}

int usleep(unsigned microseconds) {
    struct timespec t;
    t.tv_sec = (time_t)(microseconds / 1000000u);
    t.tv_nsec = (long)(microseconds % 1000000u) * 1000L;
    return nanosleep(&t, NULL);
}

int setenv(const char* name, const char* value, int overwrite) {
    if (!name || !*name || strchr(name, '=') || !value) return -1;
    if (!overwrite && getenv(name)) return 0;
    return _putenv_s(name, value) == 0 ? 0 : -1;
}

int unsetenv(const char* name) { return name && *name && _putenv_s(name, "") == 0 ? 0 : -1; }

long sysconf(int name) {
    MEMORYSTATUSEX m;
    SYSTEM_INFO si;
    switch (name) {
    case _SC_NPROCESSORS_ONLN:
        GetSystemInfo(&si);
        return (long)si.dwNumberOfProcessors;
    case _SC_PAGESIZE: return PAGE_BYTES;
    case _SC_PHYS_PAGES:
    case _SC_AVPHYS_PAGES:
        m.dwLength = sizeof m;
        if (!GlobalMemoryStatusEx(&m)) return -1;
        return (long)((name == _SC_PHYS_PAGES ? m.ullTotalPhys : m.ullAvailPhys) / PAGE_BYTES);
    default: return -1;
    }
}

ssize_t jpt_self_exe(char* out, size_t cap) {
    DWORD n;
    if (!out || cap < 2) return -1;
    n = GetModuleFileNameA(NULL, out, (DWORD)(cap > 0x7FFFFFFF ? 0x7FFFFFFF : cap));
    if (!n || n >= cap) return -1;
    return (ssize_t)n;
}

ssize_t readlink(const char* path, char* out, size_t cap) {
    char exe[MAX_PATH * 2];
    ssize_t n;
    if (!path || strcmp(path, "/proc/self/exe") != 0 || !out) return -1;
    n = jpt_self_exe(exe, sizeof exe);
    if (n < 0 || (size_t)n > cap) return -1;
    for (ssize_t i = 0; i < n; i++) out[i] = exe[i] == '\\' ? '/' : exe[i];
    return n;
}

ssize_t pread(int fd, void* out, size_t bytes, int64_t offset) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED at;
    DWORD got = 0;
    BOOL ok;
    int64_t position;
    if (h == INVALID_HANDLE_VALUE || offset < 0 || (position = _lseeki64(fd, 0, SEEK_CUR)) < 0) return -1;
    memset(&at, 0, sizeof at);
    at.Offset = (DWORD)offset;
    at.OffsetHigh = (DWORD)((uint64_t)offset >> 32);
    ok = ReadFile(h, out, bytes > 0x7FFFFFFF ? 0x7FFFFFFF : (DWORD)bytes, &got, &at);
    _lseeki64(fd, position, SEEK_SET);
    if (!ok) return GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
    return (ssize_t)got;
}

static int filetime_of(const struct timespec* t, FILETIME* out) {
    ULARGE_INTEGER ticks;
    if (t->tv_nsec == UTIME_OMIT) return 0;
    if (t->tv_nsec == UTIME_NOW) {
        GetSystemTimeAsFileTime(out);
        return 1;
    }
    ticks.QuadPart = ((uint64_t)t->tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t)t->tv_nsec / 100;
    out->dwLowDateTime = ticks.LowPart;
    out->dwHighDateTime = ticks.HighPart;
    return 1;
}

int futimens(int fd, const struct timespec times[2]) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    FILETIME access, write;
    int has_access, has_write;
    if (h == INVALID_HANDLE_VALUE || !times) return -1;
    has_access = filetime_of(&times[0], &access);
    has_write = filetime_of(&times[1], &write);
    return SetFileTime(h, NULL, has_access ? &access : NULL, has_write ? &write : NULL) ? 0 : -1;
}

/* The mount-point reparse data (ntifs.h is kernel-mode only). */
typedef struct {
    DWORD tag;
    USHORT data_length, reserved;
    USHORT substitute_offset, substitute_length, print_offset, print_length;
    WCHAR paths[2 * MAX_PATH + 8];
} junction_data_t;

/* A directory junction: unlike a directory symbolic link, any user may make one. */
static int make_junction(const char* target, const char* link) {
    WCHAR wide[MAX_PATH], full[MAX_PATH];
    junction_data_t data;
    size_t n;
    DWORD returned = 0;
    HANDLE h;
    int ok;
    if (!MultiByteToWideChar(CP_ACP, 0, target, -1, wide, MAX_PATH) || !GetFullPathNameW(wide, MAX_PATH, full, NULL)) return 0;
    n = wcslen(full);
    memset(&data, 0, sizeof data);
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    memcpy(data.paths, L"\\??\\", 4 * sizeof(WCHAR));
    memcpy(data.paths + 4, full, n * sizeof(WCHAR));
    data.substitute_length = (USHORT)((n + 4) * sizeof(WCHAR));
    data.print_offset = (USHORT)(data.substitute_length + sizeof(WCHAR));
    memcpy(data.paths + n + 5, full, n * sizeof(WCHAR));
    data.print_length = (USHORT)(n * sizeof(WCHAR));
    data.data_length = (USHORT)(4 * sizeof(USHORT) + data.print_offset + data.print_length + sizeof(WCHAR));
    if (!CreateDirectoryA(link, NULL)) return 0;
    h = CreateFileA(link, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    ok = h != INVALID_HANDLE_VALUE &&
         DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, &data, (DWORD)(8 + data.data_length), NULL, 0, &returned, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok) RemoveDirectoryA(link);
    return ok;
}

int symlink(const char* target, const char* link) {
    DWORD attributes = target && link ? GetFileAttributesA(target) : INVALID_FILE_ATTRIBUTES;
    int is_dir = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        errno = ENOENT;
        return -1;
    }
    if (CreateSymbolicLinkA(link, target, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE | (is_dir ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0)))
        return 0;
    if (is_dir ? make_junction(target, link) : CreateHardLinkA(link, target, NULL) != 0) return 0;
    errno = EPERM;
    return -1;
}

struct jpt_dir {
    HANDLE find;
    WIN32_FIND_DATAA data;
    int pending;
    struct dirent entry;
};

DIR* opendir(const char* path) {
    char pattern[MAX_PATH + 3];
    DIR* d;
    size_t n = path ? strlen(path) : 0;
    if (!n || n > MAX_PATH) return NULL;
    snprintf(pattern, sizeof pattern, "%s%s*", path, path[n - 1] == '\\' || path[n - 1] == '/' ? "" : "\\");
    d = (DIR*)calloc(1, sizeof *d);
    if (!d) return NULL;
    d->find = FindFirstFileA(pattern, &d->data);
    if (d->find == INVALID_HANDLE_VALUE) {
        free(d);
        return NULL;
    }
    d->pending = 1;
    return d;
}

struct dirent* readdir(DIR* d) {
    if (!d) return NULL;
    if (!d->pending && !FindNextFileA(d->find, &d->data)) return NULL;
    d->pending = 0;
    snprintf(d->entry.d_name, sizeof d->entry.d_name, "%s", d->data.cFileName);
    return &d->entry;
}

int closedir(DIR* d) {
    if (!d) return -1;
    FindClose(d->find);
    free(d);
    return 0;
}

int statvfs(const char* path, struct statvfs* out) {
    ULARGE_INTEGER available, total, free_bytes;
    if (!out || !GetDiskFreeSpaceExA(path, &available, &total, &free_bytes)) return -1;
    out->f_bsize = out->f_frsize = PAGE_BYTES;
    out->f_blocks = total.QuadPart / PAGE_BYTES;
    out->f_bfree = free_bytes.QuadPart / PAGE_BYTES;
    out->f_bavail = available.QuadPart / PAGE_BYTES;
    return 0;
}
