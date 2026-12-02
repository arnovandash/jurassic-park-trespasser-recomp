#include "text_layer.h"

#if defined(__x86_64__) || defined(__i386__) || defined(_M_IX86) || defined(_M_X64)
#define JPT_SSE2 1
#include <emmintrin.h>
#else
#define JPT_SSE2 0
#endif
#include <stdlib.h>
#include <string.h>

#define BOXES 64

static struct {
    uint16_t* raw;
    unsigned w, h;
    tl_rect_t dirty;
    tl_rect_t written[BOXES]; /* outside these the layer holds only the marker */
    int written_count;
    unsigned stamp, frame;
    tl_rect_t boxes[BOXES];
    int box_count;
    uint8_t* bits;
    long pitch;
    uint8_t* claimed;
    uint16_t* saved;
    unsigned claim_w, claim_h;
    tl_rect_t claims[BOXES];
    int claim_count;
    unsigned changes, checked, version;
    uint16_t* shown; /* the dirty box of the last version, packed */
    size_t shown_cap;
    tl_rect_t shown_dirty;
    unsigned shown_w, shown_h;
} L;

static int empty(const tl_rect_t* r) { return r->right <= r->left || r->bottom <= r->top; }

static void merge(tl_rect_t* acc, const tl_rect_t* add) {
    if (empty(add)) return;
    if (empty(acc)) {
        *acc = *add;
        return;
    }
    if (add->left < acc->left) acc->left = add->left;
    if (add->top < acc->top) acc->top = add->top;
    if (add->right > acc->right) acc->right = add->right;
    if (add->bottom > acc->bottom) acc->bottom = add->bottom;
}

static void add_box(tl_rect_t* list, int* count, const tl_rect_t* box) {
    if (*count < BOXES) list[(*count)++] = *box;
    else merge(&list[BOXES - 1], box);
}

static void fill_row(uint16_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) p[i] = TL_MARKER;
}

static void fill_marker(tl_rect_t r) {
    for (long y = r.top; y < r.bottom; y++) fill_row(L.raw + (size_t)y * L.w + (size_t)r.left, (size_t)(r.right - r.left));
}

/* The end of the run of markers starting at x, four pixels a step. */
static long marker_run(const uint16_t* p, long x, long n) {
    static const uint64_t four = 0x0001000100010001ull * TL_MARKER;
    while (x + 4 <= n) {
        uint64_t q;
        memcpy(&q, p + x, sizeof q);
        if (q != four) break;
        x += 4;
    }
    while (x < n && p[x] == TL_MARKER) x++;
    return x;
}

static void wrote_box(const tl_rect_t* b) {
    add_box(L.written, &L.written_count, b);
    merge(&L.dirty, b);
    L.changes++;
}

/* The layer for this frame on a w x h surface, empty if it was last written in an earlier frame. */
static int begin(unsigned w, unsigned h) {
    if (!w || !h) return 0;
    if (L.w != w || L.h != h || !L.raw) {
        free(L.raw);
        L.raw = (uint16_t*)malloc((size_t)w * h * sizeof *L.raw);
        L.w = L.raw ? w : 0;
        L.h = L.raw ? h : 0;
        memset(&L.dirty, 0, sizeof L.dirty);
        L.written_count = 0;
        L.changes++;
        if (!L.raw) return 0;
        fill_marker((tl_rect_t){ 0, 0, (long)w, (long)h });
    } else if (L.stamp != L.frame) {
        for (int i = 0; i < L.written_count; i++) fill_marker(L.written[i]);
        if (L.written_count) L.changes++;
        L.written_count = 0;
        memset(&L.dirty, 0, sizeof L.dirty);
    }
    L.stamp = L.frame;
    return 1;
}

/* A box over a quarter of the surface is not a line of text: that draw stays in the picture. */
static int clamp_box(unsigned w, unsigned h, const tl_rect_t* in, tl_rect_t* out) {
    *out = *in;
    if (out->left < 0) out->left = 0;
    if (out->top < 0) out->top = 0;
    if (out->right > (long)w) out->right = (long)w;
    if (out->bottom > (long)h) out->bottom = (long)h;
    if (empty(out)) return 0;
    return (unsigned long long)(out->right - out->left) * (unsigned long long)(out->bottom - out->top) * 4u <=
           (unsigned long long)w * h;
}

void tl_note(unsigned w, unsigned h, const tl_rect_t* box) {
    tl_rect_t c;
    if (clamp_box(w, h, box, &c)) add_box(L.boxes, &L.box_count, &c);
}

void tl_scan(const uint8_t* bits, long pitch, unsigned w, unsigned h) {
    if (!L.box_count) return;
    if (!bits || !begin(w, h)) {
        L.box_count = 0;
        return;
    }
    for (int i = 0; i < L.box_count; i++) {
        const tl_rect_t* b = &L.boxes[i];
        int wrote = 0;
        for (long y = b->top; y < b->bottom; y++) {
            const uint16_t* row = (const uint16_t*)(bits + (size_t)y * (size_t)pitch);
            uint16_t* out = L.raw + (size_t)y * L.w;
            for (long x = marker_run(row, b->left, b->right); x < b->right; x = marker_run(row, x + 1, b->right)) {
                out[x] = row[x];
                wrote = 1;
            }
        }
        if (wrote) wrote_box(b);
    }
    L.box_count = 0;
}

static int claim_arrays(unsigned w, unsigned h) {
    if (L.claim_w == w && L.claim_h == h && L.claimed && L.saved) return 1;
    free(L.claimed);
    free(L.saved);
    L.claimed = (uint8_t*)calloc((size_t)w * h, 1);
    L.saved = (uint16_t*)malloc((size_t)w * h * sizeof *L.saved);
    L.claim_w = L.claimed && L.saved ? w : 0;
    L.claim_h = L.claimed && L.saved ? h : 0;
    return L.claim_w != 0;
}

static void settle(void) {
    int keep;
    if (!L.bits) return;
    keep = begin(L.claim_w, L.claim_h);
    for (int i = 0; i < L.claim_count; i++) {
        const tl_rect_t* b = &L.claims[i];
        const size_t n = (size_t)(b->right - b->left);
        int wrote = 0;
        for (long y = b->top; y < b->bottom; y++) {
            const size_t at = (size_t)y * L.claim_w + (size_t)b->left;
            uint8_t* claimed = L.claimed + at;
            uint16_t* row = (uint16_t*)(L.bits + (size_t)y * (size_t)L.pitch) + b->left;
            const uint16_t* saved = L.saved + at;
            size_t x = 0;
            while (x < n) {
                const uint8_t* hit = (const uint8_t*)memchr(claimed + x, 1, n - x);
                size_t end;
                if (!hit) break;
                x = (size_t)(hit - claimed);
                hit = (const uint8_t*)memchr(claimed + x, 0, n - x);
                end = hit ? (size_t)(hit - claimed) : n;
                memset(claimed + x, 0, end - x);
                for (; x + 8 <= end; x += 8) {
#if JPT_SSE2
                    const __m128i px = _mm_loadu_si128((const __m128i*)(const void*)(row + x));
                    if (_mm_movemask_epi8(_mm_cmpeq_epi16(px, _mm_set1_epi16((short)TL_MARKER))) == 0xFFFF) {
                        _mm_storeu_si128((__m128i*)(void*)(row + x), _mm_loadu_si128((const __m128i*)(const void*)(saved + x)));
                        continue;
                    }
#endif
                    for (size_t k = x; k < x + 8; k++) {
                        if (row[k] == TL_MARKER) {
                            row[k] = saved[k];
                        } else if (keep) {
                            L.raw[at + k] = row[k];
                            wrote = 1;
                        }
                    }
                }
                for (; x < end; x++) {
                    if (row[x] == TL_MARKER) {
                        row[x] = saved[x];
                    } else if (keep) {
                        L.raw[at + x] = row[x];
                        wrote = 1;
                    }
                }
            }
        }
        if (wrote) wrote_box(b);
    }
    L.claim_count = 0;
    L.bits = NULL;
}

int tl_claim(uint8_t* bits, long pitch, unsigned w, unsigned h, const tl_rect_t* box) {
    tl_rect_t c;
    size_t n;
    if (!bits || !clamp_box(w, h, box, &c)) return 0;
    if (L.bits && L.bits != bits) settle();
    if (!claim_arrays(w, h)) return 0;
    L.bits = bits;
    L.pitch = pitch;
    n = (size_t)(c.right - c.left);
    for (long y = c.top; y < c.bottom; y++) {
        const size_t at = (size_t)y * w + (size_t)c.left;
        uint16_t* row = (uint16_t*)(bits + (size_t)y * (size_t)pitch) + c.left;
        uint8_t* claimed = L.claimed + at;
        uint16_t* saved = L.saved + at;
        if (!memchr(claimed, 1, n)) {
            memcpy(saved, row, n * sizeof *row);
            memset(claimed, 1, n);
            fill_row(row, n);
            continue;
        }
        for (size_t x = 0; x < n; x++) {
            if (claimed[x]) continue;
            claimed[x] = 1;
            saved[x] = row[x];
            row[x] = TL_MARKER;
        }
    }
    add_box(L.claims, &L.claim_count, &c);
    return 1;
}

void tl_settle(const uint8_t* bits) {
    if (L.bits && L.bits == bits) settle();
}

void tl_frame_end(void) {
    settle();
    L.frame++;
}

static int same_as_shown(void) {
    const size_t n = (size_t)(L.dirty.right - L.dirty.left);
    const uint16_t* shown = L.shown;
    if (!L.shown || L.shown_w != L.w || L.shown_h != L.h || memcmp(&L.shown_dirty, &L.dirty, sizeof L.dirty)) return 0;
    for (long y = L.dirty.top; y < L.dirty.bottom; y++, shown += n)
        if (memcmp(shown, L.raw + (size_t)y * L.w + (size_t)L.dirty.left, n * sizeof *shown)) return 0;
    return 1;
}

static void keep_shown(void) {
    const size_t n = (size_t)(L.dirty.right - L.dirty.left), pixels = n * (size_t)(L.dirty.bottom - L.dirty.top);
    uint16_t* shown;
    if (pixels > L.shown_cap) {
        free(L.shown);
        L.shown = (uint16_t*)malloc(pixels * sizeof *L.shown);
        L.shown_cap = L.shown ? pixels : 0;
    }
    memset(&L.shown_dirty, 0, sizeof L.shown_dirty);
    if (!L.shown) return;
    shown = L.shown;
    for (long y = L.dirty.top; y < L.dirty.bottom; y++, shown += n)
        memcpy(shown, L.raw + (size_t)y * L.w + (size_t)L.dirty.left, n * sizeof *shown);
    L.shown_dirty = L.dirty;
    L.shown_w = L.w;
    L.shown_h = L.h;
}

int tl_current(tl_view_t* out) {
    if (!L.raw || L.stamp != L.frame || empty(&L.dirty)) return 0;
    if (L.checked != L.changes || !L.version) {
        if (!L.version || !same_as_shown()) {
            if (++L.version == 0) L.version = 1;
            keep_shown();
        }
        L.checked = L.changes;
    }
    out->w = L.w;
    out->h = L.h;
    out->dirty = L.dirty;
    out->version = L.version;
    return 1;
}

void tl_expand(const tl_rect_t* region, const uint32_t* table, uint32_t* out, size_t out_pitch_pixels) {
    const long n = region->right - region->left;
    for (long y = region->top; y < region->bottom; y++) {
        const uint16_t* in = L.raw + (size_t)y * L.w + region->left;
        uint32_t* row = out + (size_t)(y - region->top) * out_pitch_pixels;
        long x = 0;
        while (x < n) {
            const long end = marker_run(in, x, n);
            if (end > x) {
                memset(row + x, 0, (size_t)(end - x) * sizeof *row);
                x = end;
                continue;
            }
            row[x] = table[in[x]] | 0xFF000000u;
            x++;
        }
    }
}
