/*
 * Host code the guest can call, and host objects the guest can hold, without a host pointer
 * ever entering guest memory.
 *
 * A thunk is a guest VA in [GM_THUNK_LO, GM_THUNK_HI) that is never committed: an import slot,
 * a COM vtable slot or a callback the host hands out holds one, and the dispatcher maps it to
 * a host function through a table. A host COM object is a guest block [vtable VA][handle][...]
 * whose handle indexes a host table; the guest copy of the handle is checked against the
 * object's own VA, so a forged or stale object resolves to nothing.
 */
#ifndef HOST64_GUEST_THUNKS_H
#define HOST64_GUEST_THUNKS_H

#include <stdint.h>

#include "guest_ptr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* HT_THISCALL: x86 MSVC thiscall, `this` in ecx and the callee pops the stack arguments; args[0] is `this`. */
/* HT_RAW: the host function works on the guest register file itself (a CRT helper with its own register convention such as _EH_prolog)
 * and leaves esp and eax as it wants; the spine calls it with no arguments and pops nothing. */
enum { HT_STDCALL = 0, HT_CDECL = 1, HT_THISCALL = 2, HT_RAW = 3 };

/* The arguments as the guest pushed them (args[0] is the first, `this` for a COM method).
 * The low 32 bits of the result go to eax, the high 32 to edx. */
typedef uint64_t (*ht_fn_t)(const uint32_t* args, void* user);

#define HT_MAX_ARGS 16
#define HT_ARGS_CAPACITY (HT_MAX_ARGS + 1)
#define HT_STRIDE 16u

int ht_init(void);
void ht_reset(void);

uint32_t ht_register(const char* name, ht_fn_t fn, int argc, int conv, void* user);
int ht_is_thunk(uint32_t va);
int ht_is_raw(uint32_t va);
/* Runs a HT_RAW thunk. */
void ht_call_raw(uint32_t va);
const char* ht_name(uint32_t va);

/* While *pending is set, every thunk call not marked batch-safe first runs flush with the thunk's VA. */
void ht_batch_hook(const int* pending, void (*flush)(uint32_t va));
/* Runs the flush (va 0) when something is pending: the machine is about to go to another guest thread. */
void ht_batch_flush(void);
void ht_batch_safe(uint32_t va);
/* Thunks with these names (now and registered later) do not flush either: they touch nothing a recorded draw depends on. */
void ht_batch_safe_named(const char* const* names, unsigned count);
int ht_count(void);

/* Run the thunk at va as the guest's call instruction left it: [*esp] is the return address,
 * the arguments follow. Sets eax/edx and pops like the original convention (stdcall: return
 * address and arguments; cdecl: the return address only). 0 if va is not a thunk or the
 * stack is not readable. */
int ht_invoke(uint32_t va, uint32_t* esp, uint32_t* eax, uint32_t* edx);
/* The same with the guest's ecx, which a thiscall thunk receives as `this`. */
int ht_invoke_ex(uint32_t va, uint32_t* esp, uint32_t ecx, uint32_t* eax, uint32_t* edx);

/* A vtable in guest memory whose slots are thunks; returns its VA. */
typedef struct {
    const char* name;
    ht_fn_t fn;
    int argc;
} ht_method_t;
uint32_t ht_vtable(const ht_method_t* methods, int n, void* user);

/* Host objects behind guest COM pointers. guest_size covers the vtable pointer and the
 * handle (8 bytes) plus any fields the guest is allowed to read. */
uint32_t ht_object_new(uint32_t vtable, uint32_t guest_size, void* host_obj);
void* ht_object_host(uint32_t guest_obj);
uint32_t ht_object_of(const void* host_obj);
int ht_object_free(uint32_t guest_obj);
int ht_object_count(void);

#ifdef __cplusplus
}
#endif

#endif
