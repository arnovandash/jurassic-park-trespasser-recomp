#include "file_readahead.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#endif

#include "jpt_sync.h"

#define FILES 64
#define CHUNK (256u * 1024u)
#define PRESSURE_EVERY 64u /* chunks */

static struct {
    char* path[FILES];
    jpt_cs_t* cs;
    jpt_waitable_t* work;
    jpt_thread_t* thread;
    int stop;
    readahead_stats_t stats; /* queued and done are the queue's two ends */
    readahead_log_fn log;
    int (*pressed)(void);
} R;

void readahead_set_log(readahead_log_fn log) { R.log = log; }

void readahead_set_pressure(int (*pressed)(void)) { R.pressed = pressed; }

/* The game's own reads come first at the drive. */
static void yield_drive_priority(void) {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
#elif defined(__linux__) && defined(SYS_ioprio_set)
    /* Lowest best-effort level: the idle class could starve a read that shutdown is waiting for. */
    syscall(SYS_ioprio_set, 1 /* this thread */, 0, (2 << 13) | 7);
#endif
}

static void count(unsigned* counter) {
    jpt_cs_enter(R.cs);
    (*counter)++;
    jpt_cs_leave(R.cs);
}

static int same_extension(const char* a, const char* b) {
    for (; *a && *b; a++, b++)
        if ((*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) != *b) return 0;
    return !*a && !*b;
}

int readahead_wanted(const char* path) {
    static const char* const k_extensions[] = { ".tpa", ".spz", ".grf", ".pid" };
    const char* dot = path ? strrchr(path, '.') : NULL;
    for (size_t i = 0; dot && i < sizeof k_extensions / sizeof k_extensions[0]; i++)
        if (same_extension(dot, k_extensions[i])) return 1;
    return 0;
}

static int stopping(void) { return __atomic_load_n(&R.stop, __ATOMIC_ACQUIRE); }

static void say(const char* path, uint64_t bytes, uint32_t ms) {
    char line[600];
    if (!R.log) return;
    snprintf(line, sizeof line, "read ahead into the file cache: %llu KB in %u ms: %s", (unsigned long long)(bytes >> 10), ms, path);
    R.log(line);
}

static void read_whole(const char* path, uint8_t* buffer) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    const uint32_t began = jpt_time_ms();
    uint64_t total = 0, before;
    uint32_t chunks = 0;
    if (fd < 0) {
        count(&R.stats.failed);
        return;
    }
    jpt_cs_enter(R.cs);
    before = R.stats.bytes;
    jpt_cs_leave(R.cs);
    while (!stopping()) {
        long got;
        if (before + total >= READAHEAD_BUDGET) {
            count(&R.stats.over_budget);
            break;
        }
        if (R.pressed && chunks++ % PRESSURE_EVERY == 0 && R.pressed()) {
            count(&R.stats.under_pressure);
            break;
        }
        got = (long)read(fd, buffer, CHUNK);
        if (got < 0) count(&R.stats.failed);
        if (got <= 0) break;
        total += (uint64_t)got;
    }
    close(fd);
    jpt_cs_enter(R.cs);
    R.stats.bytes += total;
    jpt_cs_leave(R.cs);
    say(path, total, jpt_time_ms() - began);
}

static uint32_t reader(void* unused) {
    uint8_t* buffer = (uint8_t*)malloc(CHUNK);
    (void)unused;
    yield_drive_priority();
    while (!stopping()) {
        const char* path;
        jpt_cs_enter(R.cs);
        path = R.stats.done < R.stats.queued ? R.path[R.stats.done] : NULL;
        jpt_cs_leave(R.cs);
        if (!path) {
            jpt_wait(R.work, JPT_INFINITE);
            continue;
        }
        if (buffer) read_whole(path, buffer);
        jpt_cs_enter(R.cs);
        R.stats.done++;
        jpt_cs_leave(R.cs);
    }
    free(buffer);
    return 0;
}

static int started(void) {
    if (R.thread) return 1;
    if (!R.cs) R.cs = jpt_cs_new();
    if (!R.work) R.work = jpt_event_new(0, 0);
    if (!R.cs || !R.work) return 0;
    R.thread = jpt_thread_create(reader, NULL);
    return R.thread != NULL;
}

void readahead_note(const char* host_path) {
    size_t n;
    char* copy;
    if (!readahead_wanted(host_path) || !started()) return;
    jpt_cs_enter(R.cs);
    for (unsigned i = 0; i < R.stats.queued; i++)
        if (!strcmp(R.path[i], host_path)) {
            jpt_cs_leave(R.cs);
            return;
        }
    n = strlen(host_path) + 1;
    copy = R.stats.queued < FILES ? (char*)malloc(n) : NULL;
    if (copy) {
        memcpy(copy, host_path, n);
        R.path[R.stats.queued++] = copy;
    }
    jpt_cs_leave(R.cs);
    if (copy) jpt_event_set(R.work);
}

void readahead_stats(readahead_stats_t* out) {
    memset(out, 0, sizeof *out);
    if (!R.cs) return;
    jpt_cs_enter(R.cs);
    *out = R.stats;
    jpt_cs_leave(R.cs);
}

int readahead_drain(uint32_t timeout_ms) {
    const uint32_t began = jpt_time_ms();
    for (;;) {
        readahead_stats_t s;
        readahead_stats(&s);
        if (s.done == s.queued) return 1;
        if (jpt_time_ms() - began >= timeout_ms) return 0;
        jpt_sleep_ms(1);
    }
}

void readahead_stop(void) {
    if (R.thread) {
        __atomic_store_n(&R.stop, 1, __ATOMIC_RELEASE);
        jpt_event_set(R.work);
        jpt_thread_destroy(R.thread);
        R.thread = NULL;
    }
    for (unsigned i = 0; i < FILES; i++) {
        free(R.path[i]);
        R.path[i] = NULL;
    }
    if (R.cs) jpt_cs_free(R.cs);
    if (R.work) jpt_waitable_free(R.work);
    R.cs = NULL;
    R.work = NULL;
    R.stop = 0;
    memset(&R.stats, 0, sizeof R.stats);
}
