#ifndef _WIN32
#define _GNU_SOURCE
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "host_os.h"

#define PAGE 0x1000u

/* One byte per 4 KB page of the single reservation: what the guest was given, since POSIX has no VirtualQuery. */
static uint8_t* s_base;
static size_t s_size;
static uint8_t* s_state;

void hos_rdlock(hos_rwlock_t* lock) { pthread_rwlock_rdlock(lock); }
void hos_wrlock(hos_rwlock_t* lock) { pthread_rwlock_wrlock(lock); }
void hos_unlock_rd(hos_rwlock_t* lock) { pthread_rwlock_unlock(lock); }
void hos_unlock_wr(hos_rwlock_t* lock) { pthread_rwlock_unlock(lock); }
void hos_atomic_inc(volatile int32_t* value) { __atomic_add_fetch(value, 1, __ATOMIC_SEQ_CST); }

static int posix_prot(int prot) {
    return prot == HOS_PROT_RW ? (PROT_READ | PROT_WRITE) : prot == HOS_PROT_R ? PROT_READ : PROT_NONE;
}

static void set_state(const uint8_t* at, size_t size, uint8_t value) {
    size_t first = (size_t)(at - s_base) / PAGE, count = (size + PAGE - 1) / PAGE;
    if (s_state) memset(s_state + first, value, count);
}

#define GRANULARITY 0x10000u

/* A reservation on a 64 KB boundary, like VirtualAlloc's: the kernel only promises page alignment. */
static void* map_aligned(size_t size, int flags) {
    uint8_t* raw = (uint8_t*)mmap(NULL, size + GRANULARITY, PROT_NONE, flags, -1, 0);
    uintptr_t aligned;
    if (raw == MAP_FAILED) return MAP_FAILED;
    aligned = ((uintptr_t)raw + GRANULARITY - 1) & ~(uintptr_t)(GRANULARITY - 1);
    if (aligned > (uintptr_t)raw) munmap(raw, aligned - (uintptr_t)raw);
    if ((uintptr_t)raw + GRANULARITY > aligned) munmap((void*)(aligned + size), (uintptr_t)raw + GRANULARITY - aligned);
    return (void*)aligned;
}

static size_t host_page_size(void) {
    static size_t s_hp;
    if (!s_hp) {
        long p = sysconf(_SC_PAGESIZE);
        s_hp = (p > (long)PAGE) ? (size_t)p : PAGE;
    }
    return s_hp;
}

static void host_page_bounds(const uint8_t* at, size_t size, size_t* out_lo, size_t* out_hi) {
    size_t hp = host_page_size();
    size_t off = (size_t)(at - s_base);
    size_t lo = off & ~(hp - 1);
    size_t hi = (off + size + hp - 1) & ~(hp - 1);
    if (hi > s_size) hi = s_size;
    *out_lo = lo;
    *out_hi = hi;
}

static int sync_host_prot(const uint8_t* at, size_t size) {
    size_t hp = host_page_size();
    size_t lo, hi;
    if (!s_base || !s_state || !size) return 1;
    host_page_bounds(at, size, &lo, &hi);
    for (size_t pos = lo; pos < hi; pos += hp) {
        size_t end = pos + hp;
        if (end > s_size) end = s_size;
        size_t first = pos / PAGE;
        size_t last = (end - 1) / PAGE;
        int max_prot = HOS_PROT_NONE;
        for (size_t p = first; p <= last; p++) {
            if (s_state[p] > max_prot) max_prot = s_state[p];
        }
        if (mprotect(s_base + pos, end - pos, posix_prot(max_prot)) != 0) return 0;
    }
    return 1;
}

uint8_t* hos_reserve(uint64_t preferred_base, size_t size, int require) {
    void* p = MAP_FAILED;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    if (s_base) return NULL;
    if (preferred_base) {
#ifdef MAP_FIXED_NOREPLACE
        p = mmap((void*)(uintptr_t)preferred_base, size, PROT_NONE, flags | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != MAP_FAILED && (uint64_t)(uintptr_t)p != preferred_base) {
            munmap(p, size);
            p = MAP_FAILED;
        }
#endif
    }
    if (p == MAP_FAILED && !(preferred_base && require)) p = map_aligned(size, flags);
    if (p == MAP_FAILED) return NULL;
    s_state = (uint8_t*)mmap(NULL, size / PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (s_state == (uint8_t*)MAP_FAILED) {
        s_state = NULL;
        munmap(p, size);
        return NULL;
    }
    s_base = (uint8_t*)p;
    s_size = size;
    return s_base;
}

void hos_release(uint8_t* base, size_t size) {
    munmap(base, size);
    if (s_state) munmap(s_state, s_size / PAGE);
    s_state = NULL;
    s_base = NULL;
    s_size = 0;
}

int hos_commit(uint8_t* at, size_t size, int prot) {
    if (!size) return 1;
    if (host_page_size() == PAGE) {
        if (mprotect(at, size, posix_prot(prot)) != 0) return 0;
        set_state(at, size, (uint8_t)prot);
        return 1;
    }
    set_state(at, size, (uint8_t)prot);
    return sync_host_prot(at, size);
}

int hos_decommit(uint8_t* at, size_t size) {
    size_t hp = host_page_size();
    if (!size) return 1;
#ifndef __APPLE__
    if (hp == PAGE) {
        if (madvise(at, size, MADV_DONTNEED) != 0) return 0;
        if (mprotect(at, size, PROT_NONE) != 0) return 0;
        set_state(at, size, HOS_PROT_NONE);
        return 1;
    }
#endif
    {
        size_t lo, hi;
        host_page_bounds(at, size, &lo, &hi);
        if (mprotect(s_base + lo, hi - lo, PROT_READ | PROT_WRITE) != 0) return 0;
        memset(at, 0, size);
        set_state(at, size, HOS_PROT_NONE);
        if (!sync_host_prot(at, size)) return 0;
        for (size_t pos = lo; pos < hi; pos += hp) {
            size_t end = pos + hp;
            if (end > s_size) end = s_size;
            size_t first = pos / PAGE;
            size_t last = (end - 1) / PAGE;
            int any = 0;
            for (size_t p = first; p <= last; p++) {
                if (s_state[p] != HOS_PROT_NONE) { any = 1; break; }
            }
            if (!any) madvise(s_base + pos, end - pos, MADV_DONTNEED);
        }
        return 1;
    }
}

int hos_protect(uint8_t* at, size_t size, int prot) { return hos_commit(at, size, prot); }

int hos_accessible(const uint8_t* at, size_t len, int writable) {
    const uint8_t need = (uint8_t)(writable ? HOS_PROT_RW : HOS_PROT_R);
    size_t first, last;
    uint8_t low = 0xFF;
    if (!s_base || at < s_base || (size_t)(at - s_base) + (len ? len : 1) > s_size) return 0;
    first = (size_t)(at - s_base) / PAGE;
    last = ((size_t)(at - s_base) + (len ? len : 1) - 1) / PAGE;
    if (first == last) return s_state[first] >= need;
    /* No early exit, so the minimum is taken a vector of pages at a time. */
    for (size_t i = first; i <= last; i++) low = s_state[i] < low ? s_state[i] : low;
    return low >= need;
}

void hos_harden_dll_search(void) {}

void hos_show_startup_error(const char* message) { (void)message; }

int hos_thread_cpu(uint64_t* value) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return HOS_CPU_NONE;
    *value = (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
    return HOS_CPU_NS;
}
#endif
