/*
 * The engine's fixed heaps: pHeapAlloc reserves one range per heap and pvCommitMem commits it on demand. pvCommitMem
 * ignores VirtualAlloc's result and returns the requested end, and CDArray::bCommit commits before it checks its
 * capacity, so a request past the reservation marks pages committed that are not: the next allocation that fits
 * writes into them. Requests are kept inside the reservation, and the heaps that modern scenes fill grow. In a custom
 * level's session a request that does not fit ends the load before anything is written. A guard follows each heap, so that
 * a full one cannot run into a reservation behind it.
 *
 * The texture pool commits by itself: every commit of it is kept inside the reservation that starts at its base.
 */
#include "guest_abi.h"
#include "engine_mode.h"
#include "continuous_3d.h"
#include "jpt_custom_level.h"
#include "jpt_save.h"
#include "level_abort.h"

#include <string.h>

#define HEAP_RESERVE_VA GVA(0x005F8A20) /* pHeapAlloc(bytes), cdecl: VirtualAlloc reserve */
#define HEAP_COMMIT_VA GVA(0x005F8B10)  /* pvCommitMem(pv, bytes), cdecl: returns pv plus the page-rounded size */
#define POOL_SPLIT_VA GVA(0x005FA530)   /* texture pool, thiscall(bytes): the paged blocks end and the linear part starts */
#define POOL_GROW_VA GVA(0x005FA870)    /* texture pool, thiscall(end): commits the linear part up to end bytes, al 0 on failure */
#define POOL_BASE 0x0000u
#define POOL_BLOCK 0x0014u
#define POOL_LINEAR 0x001Cu
#define POOL_COMMITTED 0x0020u
#define POOL_PAGE 0x017Cu
#define POOL_LEAST_SPLIT 0x80000u
#define POLYGON_HEAP_BYTES 0x0025D780u /* darpolyPolygons */
#define POLYGON_POINTER_HEAP_BYTES 0x13880u /* darppolyPolygons */
#define VERTEX_HEAP_BYTES 0x30D400u    /* darvVertices */
#define PAGE 0x1000u
#define GUARD 0x10000u
#define MAX_RESERVATIONS 256

static recomp_func_t s_reserve_lifted, s_commit_lifted, s_split_lifted, s_grow_lifted;
static int s_enlarged, s_guarded;
typedef struct {
    uint32_t base, end;
    const char* name;
    uint32_t checked_len_va, element; /* of a heap whose users ask for room first and look at the capacity after */
    uint32_t scene_end;
} reservation_t;
static reservation_t s_reservations[MAX_RESERVATIONS];
static unsigned s_reservation_count, s_reservation_next;
static int s_clamp_logged, s_pool_refused;
static uint32_t s_left_out;
#define TERRAIN_THICKNESS_D3D GVA(0x00664D50)
#define TERRAIN_THICKNESS_OWN (-0.05f)

static engine_session_t s_session;
static float s_terrain_cull;

/* A reservation that is in the way of a new one was released. */
static void remember(const reservation_t* r) {
    for (unsigned i = 0; i < s_reservation_count;)
        if (s_reservations[i].base < r->end + GUARD && r->base < s_reservations[i].end + GUARD) s_reservations[i] = s_reservations[--s_reservation_count];
        else i++;
    if (s_reservation_count < MAX_RESERVATIONS) {
        s_reservations[s_reservation_count++] = *r;
        return;
    }
    s_reservations[s_reservation_next] = *r;
    s_reservation_next = (s_reservation_next + 1u) % MAX_RESERVATIONS;
}

static reservation_t* reservation_of(uint32_t pv) {
    for (unsigned i = 0; i < s_reservation_count; i++)
        if (pv >= s_reservations[i].base && pv < s_reservations[i].end) return &s_reservations[i];
    return NULL;
}

/* The heap whose guard the address is in. */
static reservation_t* full_heap(uint32_t pv) {
    if (reservation_of(pv)) return NULL;
    for (unsigned i = 0; i < s_reservation_count; i++)
        if (pv >= s_reservations[i].end && pv - s_reservations[i].end < GUARD) return &s_reservations[i];
    return NULL;
}

uint32_t engine_heaps_region_bytes(uint32_t bytes) {
    const uint32_t wanted = s_session.texture_pool_mb << 20;
    if (!s_session.custom_level || bytes != ENGINE_TEXTURE_POOL_BYTES || wanted <= bytes) return bytes;
    if (guest_reservation_fits(wanted)) return wanted;
    host_log("custom-level", "warning: no address space for a texture pool of %u bytes, %u reserved instead", wanted, bytes);
    return bytes;
}

/* A scene's sections pass through one buffer, read and written without looking at its end. */
uint32_t engine_heaps_buffer_bytes(uint32_t bytes) { return s_session.custom_level && bytes == JPT_SAVE_SECTION_BYTES ? JPT_SAVE_SECTION_BYTES_MAX : bytes; }

int engine_heaps_guard(uint32_t va) { return full_heap(va) != NULL; }

/* Every array and heap of the engine counts its elements, asks for their pages and only then writes them. Two of the scene's
 * arrays are asked for room that a shape may need: what they count is in use, and a shape without room is left out. */
static void refuse_overflow(const reservation_t* r, uint32_t pv, uint32_t bytes) {
    const uint32_t capacity = r->end - r->base, used = pv - r->base < capacity ? pv - r->base : capacity;
    if (!engine_heap_overflow(pv, bytes, r->end)) return;
    if (r->checked_len_va && MEM32(r->checked_len_va) <= capacity / r->element) {
        if (!s_left_out++) host_log("custom-level", "ENGINE_LIMIT_EXCEEDED: %s hold %u bytes; a shape without room is left out of the frame (later ones are not logged)", r->name, capacity);
        return;
    }
    level_limit_exceeded(r->name, r->base, used, bytes, capacity);
}

static uint32_t with_guard(uint32_t bytes) { return bytes > UINT32_MAX - GUARD ? UINT32_MAX : bytes + GUARD; }

/* The constructor stores the capacity, then reserves capacity x size: both grow together, never one alone. */
static void heap_reserve(void) {
    uint32_t bytes = GUEST_ARG(0), usual;
    unsigned scale = 1;
    engine_heap_t heap;
    reservation_t made = { 0, 0, engine_heap_name(GUEST_ARG(0)), 0, 0, 0 };
    if (g_alias_entry) {
        s_reserve_lifted();
        return;
    }
    heap = engine_heap_for(bytes);
    if (heap.scale > 1u && !engine_limits_original()) {
        if (!heap.capacity_va) {
            scale = heap.scale;
        } else if (MEM32(heap.capacity_va) == heap.capacity && !MEM32(heap.capacity_va - 4u)) {
            MEM32(heap.capacity_va) = heap.capacity * heap.scale;
            scale = heap.scale;
        }
    }
    usual = bytes * scale;
    bytes = engine_session_heap_bytes(&s_session, bytes, scale);
    if (s_session.custom_level && !guest_reservation_fits(with_guard(bytes))) {
        if (bytes == usual || !guest_reservation_fits(with_guard(usual))) level_allocation_failed(made.name, 0, bytes);
        host_log("custom-level", "warning: no address space for %u bytes, %u reserved instead", bytes, usual);
        bytes = usual;
    }
    GUEST_ARG(0) = with_guard(bytes);
    s_reserve_lifted();
    if (!g_eax) return;
    made.base = g_eax;
    made.end = g_eax + ((bytes + PAGE - 1u) & ~(PAGE - 1u));
    if (continuous_active() && heap.capacity_va) made.scene_end = made.base + bytes;
    if (heap.bytes == POLYGON_HEAP_BYTES || heap.bytes == POLYGON_POINTER_HEAP_BYTES) {
        made.checked_len_va = heap.capacity_va - 8u;
        made.element = heap.bytes / heap.capacity;
    }
    remember(&made);
}

static void heap_commit(void) {
    uint32_t pv, bytes, allowed;
    const reservation_t* r;
    if (g_alias_entry) {
        s_commit_lifted();
        return;
    }
    pv = GUEST_ARG(0);
    bytes = GUEST_ARG(1);
    r = reservation_of(pv);
    if (!r) r = full_heap(pv);
    if (r && r->scene_end && engine_heap_overflow(pv, bytes, r->scene_end)) {
        if (!r->checked_len_va || MEM32(r->checked_len_va) > (r->scene_end - r->base) / r->element) {
            host_log("graphics", "Continuous 3D ENGINE_LIMIT_EXCEEDED: %s used=%u request=%u capacity=%u",
                     r->name, pv - r->base, bytes, r->scene_end - r->base);
            host_stop_level("Continuous 3D scene buffer full");
            return;
        }
        if (!s_left_out++)
            host_log("graphics", "Continuous 3D ENGINE_LIMIT_EXCEEDED: %s, shape refused by the engine", r->name);
    }
    if (r && s_session.custom_level) refuse_overflow(r, pv, bytes);
    if (r) {
        allowed = engine_heap_commit_bytes(pv, bytes, r->end, PAGE);
        if (allowed != bytes) {
            GUEST_ARG(1) = allowed;
            if (engine_heap_overflow(pv, bytes, r->end) && !s_clamp_logged++)
                host_log("graphics", "warning: an engine heap is full: %u bytes asked for at 0x%08X, %u left of its %u (later ones "
                         "are not logged)", bytes, pv, pv < r->end ? r->end - pv : 0u, r->end - r->base);
        }
        if (!GUEST_ARG(1)) {
            g_eax = pv;
            GUEST_RETURN_STDCALL(0);
            return;
        }
    }
    s_commit_lifted();
}

static int power_of_two(uint32_t v) { return v && !(v & (v - 1u)); }

/* The reservation, not the pool's size field: a custom level's reservation is larger. And the one that starts at the pool's
 * base, not whichever holds the address: another may follow it. */
static int split_fits(uint32_t pool, uint32_t bytes) {
    const uint32_t base = MEM32(pool + POOL_BASE), block = MEM32(pool + POOL_BLOCK);
    if (bytes < POOL_LEAST_SPLIT) bytes = POOL_LEAST_SPLIT;
    if (!power_of_two(block) || bytes > UINT32_MAX - (block - 1u)) return 0;
    return guest_reservation_holds(base, base, (bytes + block - 1u) & ~(block - 1u));
}

/* end is past what is committed. */
static int growth_fits(uint32_t pool, uint32_t end) {
    const uint32_t base = MEM32(pool + POOL_BASE), linear = MEM32(pool + POOL_LINEAR);
    const uint32_t committed = MEM32(pool + POOL_COMMITTED), page = MEM32(pool + POOL_PAGE);
    if (!power_of_two(page) || (committed & (page - 1u)) || end - committed > UINT32_MAX - (page - 1u)) return 0;
    if (linear < base || committed > UINT32_MAX - linear) return 0;
    return guest_reservation_holds(base, linear + committed, (end - committed + page - 1u) & ~(page - 1u));
}

static void pool_refused(uint32_t pool, uint32_t used, uint32_t asked) {
    if (s_session.custom_level) level_limit_exceeded("the texture pool", MEM32(pool + POOL_BASE), used, asked, 0);
    if (!s_pool_refused++)
        host_log("graphics", "ENGINE_LIMIT_EXCEEDED: the texture pool at 0x%08X, %u bytes in use and %u more asked for; "
                 "nothing was committed (later ones are not logged)", MEM32(pool + POOL_BASE), used, asked);
}

static void pool_split(void) {
    uint32_t pool, bytes;
    if (g_alias_entry) {
        s_split_lifted();
        return;
    }
    pool = g_ecx;
    bytes = GUEST_ARG(0);
    if (split_fits(pool, bytes)) {
        s_split_lifted();
        return;
    }
    pool_refused(pool, 0, bytes);
    host_stop_level("The level's textures do not fit the texture pool");
}

static void pool_grow(void) {
    uint32_t pool, end, committed;
    if (g_alias_entry) {
        s_grow_lifted();
        return;
    }
    pool = g_ecx;
    end = GUEST_ARG(0);
    committed = MEM32(pool + POOL_COMMITTED);
    if (end <= committed || growth_fits(pool, end)) {
        s_grow_lifted();
        return;
    }
    pool_refused(pool, committed, end - committed);
    g_eax &= ~0xFFu;
    GUEST_RETURN_STDCALL(1);
}

/* How far behind a terrain polygon the eye must be for it to be left out, with Direct3D. */
static void terrain_cull(float more) {
    float* thickness = (float*)ADDR(TERRAIN_THICKNESS_D3D);
    if (more > 0.0f ? *thickness != TERRAIN_THICKNESS_OWN : s_terrain_cull == 0.0f) return;
    *thickness = TERRAIN_THICKNESS_OWN - more;
    s_terrain_cull = more;
}

static void session_ended(void) {
    terrain_cull(0.0f);
    memset(&s_session, 0, sizeof s_session);
    jpt_save_set_buffer(JPT_SAVE_SECTION_BYTES);
    s_left_out = 0;
    s_clamp_logged = 0;
    s_pool_refused = 0;
}

void engine_heaps_install(void) {
    s_enlarged = guest_override_install(HEAP_RESERVE_VA, heap_reserve, &s_reserve_lifted);
    s_guarded = s_enlarged && guest_override_install(HEAP_COMMIT_VA, heap_commit, &s_commit_lifted);
    guest_override_install(POOL_SPLIT_VA, pool_split, &s_split_lifted);
    guest_override_install(POOL_GROW_VA, pool_grow, &s_grow_lifted);
    session_ended();
    s_reservation_count = s_reservation_next = 0;
    jpt_custom_level_on_end(session_ended);
    s_session.custom_level = jpt_custom_level_active();
    if (s_session.custom_level) jpt_save_set_buffer(JPT_SAVE_SECTION_BYTES_MAX);
    s_session.mesh_faces = jpt_custom_level_limit("mesh_faces");
    s_session.mesh_heap_mb = jpt_custom_level_limit("mesh_heap_mb");
    s_session.extra_terrain_nodes = jpt_custom_level_limit("terrain_nodes");
    s_session.texture_pool_mb = jpt_custom_level_limit("texture_pool_mb");
    if (jpt_custom_level_requires(JPT_LEVEL_CAP_TERRAIN_CULL)) terrain_cull((float)jpt_custom_level_limit("terrain_cull_mm") / 1000.0f);
    if (!s_session.custom_level || !s_enlarged) return;
    host_log("custom-level", "engine limits for this session: %u polygons a mesh (1998: %u), %u MB for loaded meshes, %u more terrain nodes, %u MB for textures",
             s_session.mesh_faces ? s_session.mesh_faces : ENGINE_MESH_FACES, ENGINE_MESH_FACES,
             s_session.mesh_heap_mb ? s_session.mesh_heap_mb : ENGINE_MESH_HEAP_BYTES >> 20,
             s_session.extra_terrain_nodes * 1000u, s_session.texture_pool_mb ? s_session.texture_pool_mb : ENGINE_TEXTURE_POOL_BYTES >> 20);
}

int engine_heaps_enlarged(void) { return s_enlarged && !engine_limits_original(); }

void engine_heaps_log(void) {
    engine_heap_t polygons = engine_heap_for(POLYGON_HEAP_BYTES), vertices = engine_heap_for(VERTEX_HEAP_BYTES);
    if (!s_guarded) return;
    host_log("graphics", "  scene heaps: capacity %u polygons and %u vertices per scene (1998: %u and %u), commits "
             "kept inside each heap's reservation", polygons.capacity * polygons.scale,
             vertices.capacity * vertices.scale, polygons.capacity, vertices.capacity);
}
