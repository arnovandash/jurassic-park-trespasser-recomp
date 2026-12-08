#include <stdlib.h>
#include <string.h>

#include "guest_thunks.h"
#include "host_os.h"

#define MAX_THUNKS ((GM_THUNK_HI - GM_THUNK_LO) / HT_STRIDE)
#define MAX_OBJECTS 65536
#define HANDLE_TAG 0x48000000u /* handles never look like small integers or guest addresses */

typedef struct {
    const char* name;
    ht_fn_t fn;
    void* user;
    int argc, conv, batch_safe;
} thunk_t;

typedef struct {
    void* host;
    uint32_t guest;
} object_t;

static thunk_t* s_thunks;
static int s_nthunks;
static const int* s_batch_pending;
static void (*s_batch_flush)(uint32_t va);
static const char* const* s_safe_names;
static unsigned s_safe_count;

static int name_is_safe(const char* name) {
    for (unsigned i = 0; name && i < s_safe_count; i++)
        if (!strcmp(name, s_safe_names[i])) return 1;
    return 0;
}
static object_t s_objects[MAX_OBJECTS];
static int s_nobjects, s_live;
static hos_rwlock_t s_lock = HOS_RWLOCK_INIT;

int ht_init(void) {
    if (!s_thunks) s_thunks = (thunk_t*)calloc(MAX_THUNKS, sizeof *s_thunks);
    return s_thunks != NULL;
}

void ht_reset(void) {
    hos_wrlock(&s_lock);
    if (s_thunks) memset(s_thunks, 0, MAX_THUNKS * sizeof *s_thunks);
    s_nthunks = 0;
    memset(s_objects, 0, sizeof s_objects);
    s_nobjects = s_live = 0;
    hos_unlock_wr(&s_lock);
}

uint32_t ht_register(const char* name, ht_fn_t fn, int argc, int conv, void* user) {
    uint32_t va = 0;
    if (!fn || argc < 0 || argc > HT_MAX_ARGS || !ht_init()) return 0;
    hos_wrlock(&s_lock);
    if ((uint32_t)s_nthunks < MAX_THUNKS) {
        thunk_t* t = &s_thunks[s_nthunks];
        t->name = name;
        t->fn = fn;
        t->user = user;
        t->argc = argc;
        t->conv = conv;
        t->batch_safe = name_is_safe(name);
        va = GM_THUNK_LO + HT_STRIDE * (uint32_t)s_nthunks++;
    }
    hos_unlock_wr(&s_lock);
    return va;
}

static const thunk_t* lookup(uint32_t va) {
    uint32_t i;
    if (va < GM_THUNK_LO || va >= GM_THUNK_HI || (va - GM_THUNK_LO) % HT_STRIDE) return NULL;
    i = (va - GM_THUNK_LO) / HT_STRIDE;
    return s_thunks && i < (uint32_t)s_nthunks ? &s_thunks[i] : NULL;
}

int ht_is_thunk(uint32_t va) { return lookup(va) != NULL; }

void ht_batch_hook(const int* pending, void (*flush)(uint32_t va)) {
    s_batch_pending = pending;
    s_batch_flush = flush;
}

void ht_batch_flush(void) {
    if (s_batch_pending && *s_batch_pending) s_batch_flush(0);
}

void ht_batch_safe_named(const char* const* names, unsigned count) {
    s_safe_names = names;
    s_safe_count = names ? count : 0;
    for (int i = 0; i < s_nthunks; i++)
        if (name_is_safe(s_thunks[i].name)) s_thunks[i].batch_safe = 1;
}

void ht_batch_safe(uint32_t va) {
    if (lookup(va)) s_thunks[(va - GM_THUNK_LO) / HT_STRIDE].batch_safe = 1;
}

int ht_is_raw(uint32_t va) {
    const thunk_t* t = lookup(va);
    return t && t->conv == HT_RAW;
}

void ht_call_raw(uint32_t va) {
    const thunk_t* t = lookup(va);
    if (t && t->conv == HT_RAW) t->fn(NULL, t->user);
}

const char* ht_name(uint32_t va) {
    const thunk_t* t = lookup(va);
    return t ? t->name : NULL;
}

int ht_count(void) { return s_nthunks; }

int ht_invoke_ex(uint32_t va, uint32_t* esp, uint32_t ecx, uint32_t* eax, uint32_t* edx) {
    const thunk_t* t = lookup(va);
    uint32_t args[HT_ARGS_CAPACITY];
    uint32_t* stack_args = args;
    uint64_t r;
    if (!t) return 0;
    if (s_batch_pending && *s_batch_pending && !t->batch_safe) s_batch_flush(va);
    if (t->conv == HT_THISCALL) {
        args[0] = ecx;
        stack_args = args + 1;
    }
    if (t->argc && !gp_copy_in(stack_args, *esp + 4, 4u * (uint32_t)t->argc)) return 0;
    r = t->fn(args, t->user);
    *eax = (uint32_t)r;
    if (edx) *edx = (uint32_t)(r >> 32);
    *esp += 4u + (t->conv == HT_CDECL ? 0u : 4u * (uint32_t)t->argc);
    return 1;
}

int ht_invoke(uint32_t va, uint32_t* esp, uint32_t* eax, uint32_t* edx) { return ht_invoke_ex(va, esp, 0, eax, edx); }

uint32_t ht_vtable(const ht_method_t* methods, int n, void* user) {
    uint32_t vt = gm_heap_alloc(4u * (uint32_t)n, 1);
    int i;
    if (!vt) return 0;
    for (i = 0; i < n; i++) {
        uint32_t va = ht_register(methods[i].name, methods[i].fn, methods[i].argc, HT_STDCALL, user);
        if (!va) {
            gm_heap_free(vt);
            return 0;
        }
        gp_write_u32(vt + 4u * (uint32_t)i, va);
    }
    return vt;
}

uint32_t ht_object_new(uint32_t vtable, uint32_t guest_size, void* host_obj) {
    uint32_t obj, slot = 0;
    int i;
    if (guest_size < 8 || !host_obj) return 0;
    obj = gm_heap_alloc(guest_size, 1);
    if (!obj) return 0;
    hos_wrlock(&s_lock);
    for (i = 0; i < s_nobjects; i++)
        if (!s_objects[i].host) break;
    if (i == s_nobjects && s_nobjects < MAX_OBJECTS) s_nobjects++;
    if (i < s_nobjects) {
        s_objects[i].host = host_obj;
        s_objects[i].guest = obj;
        s_live++;
        slot = HANDLE_TAG | (uint32_t)i;
    }
    hos_unlock_wr(&s_lock);
    if (!slot) {
        gm_heap_free(obj);
        return 0;
    }
    gp_write_u32(obj, vtable);
    gp_write_u32(obj + 4, slot);
    return obj;
}

static int slot_of(uint32_t guest_obj) {
    uint32_t h;
    if (!gp_read_u32(guest_obj + 4, &h) || !gm_ptr_checked(guest_obj, 8, 0)) return -1;
    if ((h & 0xFF000000u) != HANDLE_TAG || (h & 0x00FFFFFFu) >= (uint32_t)s_nobjects) return -1;
    return (int)(h & 0x00FFFFFFu);
}

void* ht_object_host(uint32_t guest_obj) {
    void* host = NULL;
    int i;
    hos_rdlock(&s_lock);
    i = slot_of(guest_obj);
    if (i >= 0 && s_objects[i].guest == guest_obj) host = s_objects[i].host;
    hos_unlock_rd(&s_lock);
    return host;
}

uint32_t ht_object_of(const void* host_obj) {
    uint32_t g = 0;
    hos_rdlock(&s_lock);
    for (int i = 0; i < s_nobjects; i++)
        if (s_objects[i].host == host_obj) {
            g = s_objects[i].guest;
            break;
        }
    hos_unlock_rd(&s_lock);
    return g;
}

int ht_object_free(uint32_t guest_obj) {
    int i, ok = 0;
    hos_wrlock(&s_lock);
    i = slot_of(guest_obj);
    if (i >= 0 && s_objects[i].guest == guest_obj) {
        s_objects[i].host = NULL;
        s_objects[i].guest = 0;
        s_live--;
        ok = 1;
    }
    hos_unlock_wr(&s_lock);
    if (ok) {
        gp_write_u32(guest_obj + 4, 0);
        gm_heap_free(guest_obj);
    }
    return ok;
}

int ht_object_count(void) { return s_live; }
