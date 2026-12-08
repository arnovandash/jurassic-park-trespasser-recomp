#ifndef HOST64_HOST_OS_H
#define HOST64_HOST_OS_H

/* The operating-system services the 64-bit guest memory and thunk layers need: one address-space reservation with
 * commit/decommit/protect, a reader/writer lock, an atomic counter and thread-local storage. Implemented for Windows
 * (host_os_win.c) and POSIX (host_os_posix.c). */

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
/* An SRWLOCK, without <windows.h>: the guest HLE defines Win32 names of its own. */
typedef struct {
    void* ptr;
} hos_rwlock_t;
#define HOS_RWLOCK_INIT { 0 }
#define HOS_THREAD_LOCAL __declspec(thread)
#else
#include <pthread.h>
typedef pthread_rwlock_t hos_rwlock_t;
#define HOS_RWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
#define HOS_THREAD_LOCAL _Thread_local
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum { HOS_PROT_NONE = 0, HOS_PROT_R = 1, HOS_PROT_RW = 2 };

#if defined(_WIN32)
#define HOS_IS_WINDOWS 1
#define HOS_PLATFORM "Windows AMD64"
#elif defined(__x86_64__)
#define HOS_PLATFORM "Linux x86_64"
#elif defined(__aarch64__)
#define HOS_PLATFORM "Linux AArch64"
#else
#define HOS_PLATFORM "Linux 64-bit"
#endif
#ifndef HOS_IS_WINDOWS
#define HOS_IS_WINDOWS 0
#endif

void hos_rdlock(hos_rwlock_t* lock);
void hos_wrlock(hos_rwlock_t* lock);
void hos_unlock_rd(hos_rwlock_t* lock);
void hos_unlock_wr(hos_rwlock_t* lock);
void hos_atomic_inc(volatile int32_t* value);

/* Reserve address space, inaccessible until committed. A preferred base (0: none) is tried first; require makes it
 * the only choice. Returns NULL on failure. The size of the reservation is remembered for hos_query. */
uint8_t* hos_reserve(uint64_t preferred_base, size_t size, int require);
void hos_release(uint8_t* base, size_t size);
/* Pages inside a reservation. A committed page reads as zero until written; decommit returns it to zero and
 * inaccessible. Sizes are multiples of the 4 KB page. */
int hos_commit(uint8_t* at, size_t size, int prot);
int hos_decommit(uint8_t* at, size_t size);
int hos_protect(uint8_t* at, size_t size, int prot);
/* Whether every page of [at, at+len) inside the reservation is committed and readable (writable if set). */
int hos_accessible(const uint8_t* at, size_t len, int writable);
/* Takes the current folder out of the DLL search order on Windows, as the x86 program does; nothing on POSIX. */
void hos_harden_dll_search(void);
/* Tells the user why the program cannot start when there is no log to read: a dialog on Windows (the program has no
 * console); nothing on POSIX, where the message already went to stderr. */
void hos_show_startup_error(const char* message);

/* The calling thread's processor time so far: HOS_CPU_NS in nanoseconds (POSIX), HOS_CPU_CYCLES in a cycle count Windows does
 * not tie to a documented frequency, so its rate must be measured; 0 when unavailable. */
enum { HOS_CPU_NONE, HOS_CPU_NS, HOS_CPU_CYCLES };
int hos_thread_cpu(uint64_t* value);

#ifdef __cplusplus
}
#endif

#endif
