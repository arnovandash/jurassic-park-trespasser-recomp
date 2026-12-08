#ifndef TRESPASSER_TEXTURE_PARK_H
#define TRESPASSER_TEXTURE_PARK_H

/*
 * GPU textures kept after the game frees their surfaces. The game drops every texture when it releases its Direct3D
 * device (focus loss, menus, level loads) and loads the same pixels into new surfaces right after: a new surface whose
 * content and conversion match a parked texture takes it instead of uploading again. Pure logic: the renderer's ids
 * are opaque and the caller destroys the ones it is handed back.
 */

#include <stddef.h>
#include <stdint.h>

#define TPARK_SLOTS 2048u
#define TPARK_MAX_SECONDS 120.0
#define TPARK_BUDGET_FLOOR ((size_t)96 << 20)
#define TPARK_BUDGET_UNKNOWN ((size_t)256 << 20)
#define TPARK_BUDGET_CEILING ((size_t)512 << 20)

typedef struct {
    uint64_t hash;
    uint32_t w, h, key_low, key_high, palette_sum, levels;
    int format, keyed;
} tpark_key_t;

typedef void (*tpark_destroy_fn)(uint64_t id, void* user);

typedef struct {
    struct {
        tpark_key_t key;
        uint64_t id;
        size_t bytes;
        double at;
    } slot[TPARK_SLOTS];
    unsigned count, generation;
    size_t bytes, budget;
    unsigned long long parked, adopted, evicted, expired;
} tpark_t;

/* A sixteenth of the video memory the driver gives the process, within 96..512 MB; 256 MB when it cannot tell. */
size_t tpark_budget(uint64_t video_budget);
void tpark_init(tpark_t* p, size_t budget, unsigned generation);
/* The renderer was created again: its ids are gone, so they are forgotten, not destroyed. */
void tpark_forget(tpark_t* p, unsigned generation);
/* Parks id, first destroying the oldest entries the slots or the budget need; 0 (id destroyed) when it cannot fit. */
int tpark_put(tpark_t* p, const tpark_key_t* key, uint64_t id, size_t bytes, double now, tpark_destroy_fn destroy, void* user);
/* The parked id for key, no longer parked; 0 when there is none. */
uint64_t tpark_take(tpark_t* p, const tpark_key_t* key);
/* Destroys the entries parked longer than TPARK_MAX_SECONDS. */
void tpark_expire(tpark_t* p, double now, tpark_destroy_fn destroy, void* user);
void tpark_drain(tpark_t* p, tpark_destroy_fn destroy, void* user);

#endif
