#include "texture_park.h"

#include <string.h>

size_t tpark_budget(uint64_t video_budget) {
    const uint64_t share = video_budget / 16u;
    if (!video_budget) return TPARK_BUDGET_UNKNOWN;
    return share < TPARK_BUDGET_FLOOR ? TPARK_BUDGET_FLOOR : share > TPARK_BUDGET_CEILING ? TPARK_BUDGET_CEILING : (size_t)share;
}

void tpark_init(tpark_t* p, size_t budget, unsigned generation) {
    memset(p, 0, sizeof *p);
    p->budget = budget;
    p->generation = generation;
}

void tpark_forget(tpark_t* p, unsigned generation) {
    p->count = 0;
    p->bytes = 0;
    p->generation = generation;
}

static void drop(tpark_t* p, unsigned i, tpark_destroy_fn destroy, void* user) {
    if (destroy) destroy(p->slot[i].id, user);
    p->bytes -= p->slot[i].bytes;
    p->slot[i] = p->slot[--p->count];
}

static void drop_oldest(tpark_t* p, tpark_destroy_fn destroy, void* user) {
    unsigned oldest = 0;
    for (unsigned i = 1; i < p->count; i++)
        if (p->slot[i].at < p->slot[oldest].at) oldest = i;
    drop(p, oldest, destroy, user);
    p->evicted++;
}

static int same(const tpark_key_t* a, const tpark_key_t* b) {
    return a->hash == b->hash && a->w == b->w && a->h == b->h && a->format == b->format && a->levels == b->levels &&
           a->palette_sum == b->palette_sum && a->keyed == b->keyed &&
           (!a->keyed || (a->key_low == b->key_low && a->key_high == b->key_high));
}

int tpark_put(tpark_t* p, const tpark_key_t* key, uint64_t id, size_t bytes, double now, tpark_destroy_fn destroy, void* user) {
    if (!id) return 0;
    if (bytes > p->budget) {
        if (destroy) destroy(id, user);
        return 0;
    }
    while (p->count && (p->count == TPARK_SLOTS || p->bytes + bytes > p->budget)) drop_oldest(p, destroy, user);
    p->slot[p->count].key = *key;
    p->slot[p->count].id = id;
    p->slot[p->count].bytes = bytes;
    p->slot[p->count].at = now;
    p->count++;
    p->bytes += bytes;
    p->parked++;
    return 1;
}

uint64_t tpark_take(tpark_t* p, const tpark_key_t* key) {
    for (unsigned i = 0; i < p->count; i++)
        if (same(&p->slot[i].key, key)) {
            const uint64_t id = p->slot[i].id;
            drop(p, i, NULL, NULL);
            p->adopted++;
            return id;
        }
    return 0;
}

void tpark_expire(tpark_t* p, double now, tpark_destroy_fn destroy, void* user) {
    for (unsigned i = 0; i < p->count;)
        if (now - p->slot[i].at > TPARK_MAX_SECONDS) {
            drop(p, i, destroy, user);
            p->expired++;
        } else {
            i++;
        }
}

void tpark_drain(tpark_t* p, tpark_destroy_fn destroy, void* user) {
    while (p->count) drop(p, p->count - 1, destroy, user);
}
