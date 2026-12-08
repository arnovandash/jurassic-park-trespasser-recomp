#ifdef _WIN32
#include <string.h>

#include "host_os.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#pragma comment(lib, "user32.lib")

_Static_assert(sizeof(hos_rwlock_t) == sizeof(SRWLOCK), "hos_rwlock_t is an SRWLOCK");

void hos_rdlock(hos_rwlock_t* lock) { AcquireSRWLockShared((PSRWLOCK)lock); }
void hos_wrlock(hos_rwlock_t* lock) { AcquireSRWLockExclusive((PSRWLOCK)lock); }
void hos_unlock_rd(hos_rwlock_t* lock) { ReleaseSRWLockShared((PSRWLOCK)lock); }
void hos_unlock_wr(hos_rwlock_t* lock) { ReleaseSRWLockExclusive((PSRWLOCK)lock); }
void hos_atomic_inc(volatile int32_t* value) { InterlockedIncrement((volatile LONG*)value); }

#define PAGE 0x1000u

/* One byte per 4 KB page of the single reservation, as on POSIX: VirtualQuery is a system call whose cost grows with the
 * committed run around the address, and every guest pointer the host checks went through it. */
static uint8_t* s_base;
static size_t s_size;
static uint8_t* s_state;

static DWORD win_prot(int prot) {
    return prot == HOS_PROT_RW ? PAGE_READWRITE : prot == HOS_PROT_R ? PAGE_READONLY : PAGE_NOACCESS;
}

/* VirtualAlloc, VirtualFree and VirtualProtect act on every page the range touches. */
static void set_state(const uint8_t* at, size_t size, uint8_t value) {
    size_t first, end;
    if (!s_state || at < s_base || (size_t)(at - s_base) >= s_size) return;
    first = (size_t)(at - s_base) / PAGE;
    end = ((size_t)(at - s_base) + (size ? size : 1) + PAGE - 1) / PAGE;
    if (end > s_size / PAGE) end = s_size / PAGE;
    memset(s_state + first, value, end - first);
}

uint8_t* hos_reserve(uint64_t preferred_base, size_t size, int require) {
    uint8_t* p = NULL;
    if (s_base) return NULL;
    if (preferred_base) p = (uint8_t*)VirtualAlloc((void*)(uintptr_t)preferred_base, size, MEM_RESERVE, PAGE_NOACCESS);
    if (!p && !(preferred_base && require)) p = (uint8_t*)VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
    if (!p) return NULL;
    s_state = (uint8_t*)VirtualAlloc(NULL, size / PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!s_state) {
        VirtualFree(p, 0, MEM_RELEASE);
        return NULL;
    }
    s_base = p;
    s_size = size;
    return s_base;
}

void hos_release(uint8_t* base, size_t size) {
    (void)size;
    VirtualFree(base, 0, MEM_RELEASE);
    if (s_state) VirtualFree(s_state, 0, MEM_RELEASE);
    s_state = NULL;
    s_base = NULL;
    s_size = 0;
}

int hos_commit(uint8_t* at, size_t size, int prot) {
    if (!VirtualAlloc(at, size, MEM_COMMIT, win_prot(prot))) return 0;
    set_state(at, size, (uint8_t)prot);
    return 1;
}

int hos_decommit(uint8_t* at, size_t size) {
    if (!VirtualFree(at, size, MEM_DECOMMIT)) return 0;
    set_state(at, size, HOS_PROT_NONE);
    return 1;
}

int hos_protect(uint8_t* at, size_t size, int prot) {
    DWORD old;
    if (!VirtualProtect(at, size, win_prot(prot), &old)) return 0;
    set_state(at, size, (uint8_t)prot);
    return 1;
}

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

void hos_harden_dll_search(void) { SetDllDirectoryA(""); }

void hos_show_startup_error(const char* message) {
    MessageBoxA(NULL, message, "Trespasser", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
}

int hos_thread_cpu(uint64_t* value) {
    ULONG64 cycles;
    if (!QueryThreadCycleTime(GetCurrentThread(), &cycles)) return HOS_CPU_NONE;
    *value = cycles;
    return HOS_CPU_CYCLES;
}
#endif
