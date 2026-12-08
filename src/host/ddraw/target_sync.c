#include "target_sync.h"

#include <emmintrin.h>
#include <string.h>

void tsync_attach(tsync_t* t) {
    memset(t, 0, sizeof *t);
    t->valid = TSYNC_CPU;
    t->stale_reference = 1;
}

unsigned tsync_cpu_flush(tsync_t* t) {
    unsigned acts = 0;
    if (t->pending && (t->valid & TSYNC_GPU)) {
        acts |= TSYNC_COMPOSITE;
        t->uniform = 0;
    }
    t->pending = 0;
    return acts;
}

unsigned tsync_cpu_access(tsync_t* t, tsync_access_t access) {
    unsigned acts = tsync_cpu_flush(t);
    if (t->valid & TSYNC_CPU) return acts;
    if (t->uniform) {
        acts |= TSYNC_SYNTHESIZE;
    } else if (t->front_mirror) {
        acts |= TSYNC_COPY_FRONT;
    } else if (access == TSYNC_ACCESS_READ) {
        acts |= TSYNC_READBACK;
    } else {
        acts |= t->stale_reference ? TSYNC_CAPTURE_ALL : TSYNC_CAPTURE;
        t->stale_reference = 0;
        t->exact = 0;
        return acts;
    }
    t->valid |= TSYNC_CPU;
    t->stale_reference = 0;
    t->exact = 1;
    return acts;
}

unsigned tsync_lock_deferred(tsync_t* t, tsync_access_t access, tsync_deferred_t* d) {
    unsigned now = tsync_cpu_flush(t);
    d->untouched = *t;
    d->acts = tsync_cpu_access(t, access);
    return now;
}

unsigned tsync_lock_touched(tsync_deferred_t* d) {
    unsigned acts = d->acts;
    d->acts = 0;
    return acts;
}

void tsync_lock_untouched(tsync_t* t, tsync_deferred_t* d) {
    *t = d->untouched;
    d->acts = 0;
}

void tsync_cpu_wrote(tsync_t* t) { t->pending = 1; }

unsigned tsync_gpu_draw(tsync_t* t) {
    unsigned acts = 0;
    if (!(t->valid & TSYNC_GPU)) {
        if (t->valid & TSYNC_CPU) acts |= TSYNC_UPLOAD;
        t->stale_reference = 0;
    } else if (t->pending) {
        acts |= TSYNC_COMPOSITE;
    }
    t->valid = TSYNC_GPU;
    t->pending = 0;
    t->uniform = 0;
    t->exact = 0;
    t->front_mirror = 0;
    return acts;
}

void tsync_gpu_clear(tsync_t* t, uint16_t color) {
    t->valid = TSYNC_GPU;
    t->pending = 0;
    t->uniform = 1;
    t->color = color;
    t->stale_reference = 1;
    t->exact = 0;
    t->front_mirror = 0;
}

unsigned tsync_present(tsync_t* t) {
    unsigned acts = 0;
    if (!(t->valid & TSYNC_GPU)) return 0;
    if (t->pending) {
        acts |= TSYNC_COMPOSITE;
        t->uniform = 0;
    }
    t->pending = 0;
    return acts;
}

int tsync_presents_gpu(const tsync_t* t) { return (t->valid & TSYNC_GPU) != 0; }

void tsync_flipped(tsync_t* t) {
    if (!(t->valid & TSYNC_GPU)) return;
    t->front_mirror = (t->valid & TSYNC_CPU) != 0;
    t->valid = TSYNC_GPU;
    t->stale_reference = 1;
    t->exact = 0;
}

void tsync_front_changed(tsync_t* t) { t->front_mirror = 0; }

unsigned tsync_gpu_release(tsync_t* t) {
    unsigned acts = 0;
    if ((t->valid & TSYNC_GPU) && !(t->valid & TSYNC_CPU)) {
        if (t->pending) acts |= TSYNC_COMPOSITE;
        if (t->uniform) acts |= TSYNC_SYNTHESIZE;
        else if (t->front_mirror) acts |= TSYNC_COPY_FRONT;
        else acts |= TSYNC_READBACK;
    }
    t->valid = TSYNC_CPU;
    t->pending = 0;
    t->uniform = 0;
    t->stale_reference = 1;
    t->exact = 0;
    t->front_mirror = 0;
    return acts;
}

/* A recreated GPU target starts cleared to black. */
void tsync_gpu_gone(tsync_t* t) {
    if (t->valid & TSYNC_CPU) {
        t->valid = TSYNC_CPU;
        t->uniform = 0;
    } else {
        t->valid = TSYNC_GPU;
        t->uniform = 1;
        t->color = 0;
    }
    t->pending = 0;
    t->stale_reference = 1;
    t->exact = 0;
    t->front_mirror = 0;
}

const char* tsync_location_name(unsigned valid) {
    switch (valid & (TSYNC_CPU | TSYNC_GPU)) {
    case TSYNC_CPU: return "CPU";
    case TSYNC_GPU: return "GPU";
    case TSYNC_CPU | TSYNC_GPU: return "CPU+GPU";
    default: return "none";
    }
}

static const uint16_t* copy_row(const uint8_t* copy, long pitch, long y) {
    return (const uint16_t*)(copy + (size_t)y * (size_t)pitch);
}

static void fill16(uint16_t* p, size_t n, uint16_t value) {
    size_t i = 0;
    if (n >= 16) {
        const __m128i v = _mm_set1_epi16((short)value);
        for (; ((uintptr_t)(p + i) & 15u) && i < n; i++) p[i] = value;
        for (; i + 16 <= n; i += 16) {
            _mm_store_si128((__m128i*)(p + i), v);
            _mm_store_si128((__m128i*)(p + i + 8), v);
        }
    }
    for (; i < n; i++) p[i] = value;
}

void tsync_fill(uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* r, uint16_t value) {
    size_t n = r->right > r->left ? (size_t)(r->right - r->left) : 0;
    if (!n) return;
    for (long y = r->top; y < r->bottom; y++) {
        fill16((uint16_t*)(copy + (size_t)y * (size_t)pitch) + r->left, n, value);
        fill16(reference + (size_t)y * width + r->left, n, value);
    }
}

int tsync_changed_box(const uint8_t* copy, long pitch, const uint16_t* reference, unsigned width,
                      const d3dt_rect_t* region, d3dt_rect_t* box) {
    d3dt_rect_t found = { 0, 0, 0, 0 };
    unsigned span = (unsigned)(region->right - region->left);
    for (long y = region->top; y < region->bottom; y++) {
        unsigned first, end;
        d3dt_rect_t row;
        if (!d3dt_row_span(copy_row(copy, pitch, y) + region->left, reference + (size_t)y * width + region->left, span,
                           &first, &end))
            continue;
        row.left = region->left + (long)first;
        row.right = region->left + (long)end;
        row.top = y;
        row.bottom = y + 1;
        d3dt_rect_union(&found, &row);
    }
    *box = found;
    return !d3dt_rect_empty(&found);
}

void tsync_overlay_box(const uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* box,
                       uint32_t* out, tsync_counts_t* counts) {
    unsigned bw = (unsigned)(box->right - box->left);
    for (long y = box->top; y < box->bottom; y++) {
        const uint16_t* row = copy_row(copy, pitch, y) + box->left;
        uint16_t* keep = reference + (size_t)y * width + box->left;
        counts->changed += d3dt_overlay_row_sync(row, keep, bw, out + (size_t)(y - box->top) * bw, &counts->black);
    }
}

void tsync_fill_unwritten(uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* r,
                          const uint16_t* gpu, size_t gpu_pitch_pixels) {
    for (long y = r->top; y < r->bottom; y++) {
        uint16_t* row = (uint16_t*)(copy + (size_t)y * (size_t)pitch);
        uint16_t* keep = reference + (size_t)y * width;
        const uint16_t* in = gpu + (size_t)(y - r->top) * gpu_pitch_pixels - r->left;
        for (long x = r->left; x < r->right; x++)
            if (row[x] == keep[x]) row[x] = keep[x] = in[x];
    }
}

int tsync_tile_claimed(const tsync_tiles_t* m, unsigned tx, unsigned ty) {
    unsigned i = ty * TSYNC_MAX_TILES_X + tx;
    return (m->claimed[i / 8] >> (i % 8)) & 1;
}

#define tile_claimed tsync_tile_claimed

static void claim_tile(tsync_tiles_t* m, unsigned tx, unsigned ty) {
    unsigned i = ty * TSYNC_MAX_TILES_X + tx;
    m->claimed[i / 8] |= (uint8_t)(1u << (i % 8));
}

int tsync_tiles_reset(tsync_tiles_t* m, unsigned width, unsigned height) {
    unsigned tx = (width + TSYNC_TILE - 1) / TSYNC_TILE, ty = (height + TSYNC_TILE - 1) / TSYNC_TILE;
    memset(m->claimed, 0, sizeof m->claimed);
    memset(&m->bounds, 0, sizeof m->bounds);
    m->width = width;
    m->height = height;
    m->tiles_x = tx;
    m->tiles_y = ty;
    return tx <= TSYNC_MAX_TILES_X && ty <= TSYNC_MAX_TILES_Y;
}

void tsync_tiles_claim_all(tsync_tiles_t* m) {
    memset(m->claimed, 0xFF, sizeof m->claimed);
    m->bounds.left = m->bounds.top = 0;
    m->bounds.right = (long)m->width;
    m->bounds.bottom = (long)m->height;
}

d3dt_rect_t tsync_tiles_clip(const tsync_tiles_t* m, const d3dt_rect_t* region) {
    d3dt_rect_t r = *region;
    if (r.left < m->bounds.left) r.left = m->bounds.left;
    if (r.top < m->bounds.top) r.top = m->bounds.top;
    if (r.right > m->bounds.right) r.right = m->bounds.right;
    if (r.bottom > m->bounds.bottom) r.bottom = m->bounds.bottom;
    if (r.right < r.left) r.right = r.left;
    if (r.bottom < r.top) r.bottom = r.top;
    return r;
}

void tsync_tiles_claim(tsync_tiles_t* m, const d3dt_rect_t* box, tsync_rect_fn fn, void* context) {
    long left = box->left < 0 ? 0 : box->left, top = box->top < 0 ? 0 : box->top;
    long right = box->right > (long)m->width ? (long)m->width : box->right;
    long bottom = box->bottom > (long)m->height ? (long)m->height : box->bottom;
    unsigned tx0, tx1, ty0, ty1;
    if (left >= right || top >= bottom) return;
    tx0 = (unsigned)left / TSYNC_TILE;
    tx1 = (unsigned)(right - 1) / TSYNC_TILE;
    ty0 = (unsigned)top / TSYNC_TILE;
    ty1 = (unsigned)(bottom - 1) / TSYNC_TILE;
    {
        d3dt_rect_t tiles = { (long)(tx0 * TSYNC_TILE), (long)(ty0 * TSYNC_TILE), (long)((tx1 + 1) * TSYNC_TILE),
                              (long)((ty1 + 1) * TSYNC_TILE) };
        if (tiles.right > (long)m->width) tiles.right = (long)m->width;
        if (tiles.bottom > (long)m->height) tiles.bottom = (long)m->height;
        d3dt_rect_union(&m->bounds, &tiles);
    }
    for (unsigned ty = ty0; ty <= ty1; ty++) {
        unsigned tx = tx0;
        while (tx <= tx1) {
            unsigned end;
            d3dt_rect_t r;
            if (tile_claimed(m, tx, ty)) {
                tx++;
                continue;
            }
            for (end = tx; end <= tx1 && !tile_claimed(m, end, ty); end++) claim_tile(m, end, ty);
            r.left = (long)(tx * TSYNC_TILE);
            r.top = (long)(ty * TSYNC_TILE);
            r.right = (long)(end * TSYNC_TILE);
            r.bottom = (long)((ty + 1) * TSYNC_TILE);
            if (r.right > (long)m->width) r.right = (long)m->width;
            if (r.bottom > (long)m->height) r.bottom = (long)m->height;
            fn(context, &r);
            tx = end;
        }
    }
}

/* The next run along a row from x on: [x, *end) all in claimed tiles (1) or all in unclaimed ones (0). */
static int tile_run(const tsync_tiles_t* m, long y, long x, long right, long* end) {
    unsigned ty = (unsigned)y / TSYNC_TILE;
    int claimed = tile_claimed(m, (unsigned)x / TSYNC_TILE, ty);
    long next = (x / TSYNC_TILE + 1) * TSYNC_TILE;
    while (next < right && tile_claimed(m, (unsigned)next / TSYNC_TILE, ty) == claimed) next += TSYNC_TILE;
    *end = next < right ? next : right;
    return claimed;
}

int tsync_changed_box_in(const uint8_t* copy, long pitch, const uint16_t* reference, unsigned width,
                         const d3dt_rect_t* region, const tsync_tiles_t* fresh, d3dt_rect_t* box) {
    d3dt_rect_t found = { 0, 0, 0, 0 };
    if (!fresh) return tsync_changed_box(copy, pitch, reference, width, region, box);
    for (long y = region->top; y < region->bottom; y++) {
        const uint16_t* row = copy_row(copy, pitch, y);
        const uint16_t* keep = reference + (size_t)y * width;
        for (long x = region->left, end; x < region->right; x = end) {
            unsigned first, stop;
            d3dt_rect_t span;
            if (!tile_run(fresh, y, x, region->right, &end)) continue;
            if (!d3dt_row_span(row + x, keep + x, (unsigned)(end - x), &first, &stop)) continue;
            span.left = x + (long)first;
            span.right = x + (long)stop;
            span.top = y;
            span.bottom = y + 1;
            d3dt_rect_union(&found, &span);
        }
    }
    *box = found;
    return !d3dt_rect_empty(&found);
}

void tsync_overlay_box_in(const uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* box,
                          const tsync_tiles_t* fresh, uint32_t* out, tsync_counts_t* counts) {
    unsigned bw = (unsigned)(box->right - box->left);
    if (!fresh) {
        tsync_overlay_box(copy, pitch, reference, width, box, out, counts);
        return;
    }
    for (long y = box->top; y < box->bottom; y++) {
        const uint16_t* row = copy_row(copy, pitch, y);
        uint16_t* keep = reference + (size_t)y * width;
        uint32_t* texels = out + (size_t)(y - box->top) * bw - box->left;
        for (long x = box->left, end; x < box->right; x = end) {
            unsigned n;
            if (!tile_run(fresh, y, x, box->right, &end)) {
                memset(texels + x, 0, (size_t)(end - x) * sizeof *texels);
                continue;
            }
            n = (unsigned)(end - x);
            counts->changed += d3dt_overlay_row_sync(row + x, keep + x, n, texels + x, &counts->black);
        }
    }
}

void tsync_marks_reset(tsync_marks_t* m, unsigned width, unsigned height) {
    m->width = width;
    m->height = height;
    m->tiles_x = (width + TSYNC_TILE - 1) / TSYNC_TILE;
    m->tiles_y = (height + TSYNC_TILE - 1) / TSYNC_TILE;
    m->usable = m->tiles_x <= TSYNC_MAX_TILES_X && m->tiles_y <= TSYNC_MAX_TILES_Y;
    memset(m->marked, 0, sizeof m->marked);
}

int tsync_marked(const tsync_marks_t* m, unsigned tx, unsigned ty) {
    unsigned i = ty * TSYNC_MAX_TILES_X + tx;
    return m->usable && tx < m->tiles_x && ty < m->tiles_y && ((m->marked[i / 8] >> (i % 8)) & 1);
}

static void set_mark(tsync_marks_t* m, unsigned tx, unsigned ty, int on) {
    unsigned i = ty * TSYNC_MAX_TILES_X + tx;
    if (on) m->marked[i / 8] |= (uint8_t)(1u << (i % 8));
    else m->marked[i / 8] &= (uint8_t)~(1u << (i % 8));
}

/* r clipped to the surface; 0 when nothing of it is left. */
static int clip_to(const tsync_marks_t* m, const d3dt_rect_t* r, d3dt_rect_t* out) {
    out->left = r->left < 0 ? 0 : r->left;
    out->top = r->top < 0 ? 0 : r->top;
    out->right = r->right > (long)m->width ? (long)m->width : r->right;
    out->bottom = r->bottom > (long)m->height ? (long)m->height : r->bottom;
    return out->left < out->right && out->top < out->bottom;
}

static d3dt_rect_t tile_rect(const tsync_marks_t* m, unsigned tx, unsigned ty) {
    d3dt_rect_t t = { (long)(tx * TSYNC_TILE), (long)(ty * TSYNC_TILE), (long)((tx + 1) * TSYNC_TILE), (long)((ty + 1) * TSYNC_TILE) };
    if (t.right > (long)m->width) t.right = (long)m->width;
    if (t.bottom > (long)m->height) t.bottom = (long)m->height;
    return t;
}

static int covers(const d3dt_rect_t* r, const d3dt_rect_t* t) {
    return r->left <= t->left && r->top <= t->top && r->right >= t->right && r->bottom >= t->bottom;
}

static int touches(const d3dt_rect_t* r, const d3dt_rect_t* t) {
    return r->left < t->right && t->left < r->right && r->top < t->bottom && t->top < r->bottom;
}

void tsync_marks_forget(tsync_marks_t* m, const d3dt_rect_t* r) {
    d3dt_rect_t c;
    if (!r) {
        memset(m->marked, 0, sizeof m->marked);
        return;
    }
    if (!m->usable || !clip_to(m, r, &c)) return;
    for (unsigned ty = (unsigned)c.top / TSYNC_TILE; ty <= (unsigned)(c.bottom - 1) / TSYNC_TILE; ty++)
        for (unsigned tx = (unsigned)c.left / TSYNC_TILE; tx <= (unsigned)(c.right - 1) / TSYNC_TILE; tx++) set_mark(m, tx, ty, 0);
}

/* The unmarked tiles of one band of tile rows, in runs, filled over c. */
static uint64_t fill_unmarked(uint16_t* base, size_t row_pixels, const tsync_marks_t* m, const d3dt_rect_t* c, unsigned ty) {
    const long y0 = c->top > (long)(ty * TSYNC_TILE) ? c->top : (long)(ty * TSYNC_TILE);
    const long y1 = c->bottom < (long)((ty + 1) * TSYNC_TILE) ? c->bottom : (long)((ty + 1) * TSYNC_TILE);
    const unsigned tx1 = (unsigned)(c->right - 1) / TSYNC_TILE;
    uint64_t set = 0;
    for (unsigned tx = (unsigned)c->left / TSYNC_TILE; tx <= tx1;) {
        unsigned end = tx;
        long x0, x1;
        if (tsync_marked(m, tx, ty)) {
            tx++;
            continue;
        }
        while (end <= tx1 && !tsync_marked(m, end, ty)) end++;
        x0 = c->left > (long)(tx * TSYNC_TILE) ? c->left : (long)(tx * TSYNC_TILE);
        x1 = c->right < (long)(end * TSYNC_TILE) ? c->right : (long)(end * TSYNC_TILE);
        for (long y = y0; y < y1; y++) fill16(base + (size_t)y * row_pixels + x0, (size_t)(x1 - x0), TSYNC_UNWRITTEN);
        set += (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
        tx = end;
    }
    return set;
}

void tsync_capture_fill(uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* r,
                        tsync_marks_t* copy_marks, tsync_marks_t* reference_marks, uint64_t written[2]) {
    d3dt_rect_t c;
    written[0] = written[1] = 0;
    if (!clip_to(copy_marks, r, &c)) return;
    if (!copy_marks->usable || !reference_marks->usable || (pitch & 1) || reference_marks->width != copy_marks->width ||
        reference_marks->height != copy_marks->height) {
        tsync_fill(copy, pitch, reference, width, &c, TSYNC_UNWRITTEN);
        written[0] = written[1] = (uint64_t)(c.right - c.left) * (uint64_t)(c.bottom - c.top);
        tsync_marks_forget(copy_marks, &c);
        tsync_marks_forget(reference_marks, &c);
        return;
    }
    for (unsigned ty = (unsigned)c.top / TSYNC_TILE; ty <= (unsigned)(c.bottom - 1) / TSYNC_TILE; ty++) {
        written[0] += fill_unmarked((uint16_t*)(void*)copy, (size_t)pitch / 2u, copy_marks, &c, ty);
        written[1] += fill_unmarked(reference, width, reference_marks, &c, ty);
        for (unsigned tx = (unsigned)c.left / TSYNC_TILE; tx <= (unsigned)(c.right - 1) / TSYNC_TILE; tx++) {
            const d3dt_rect_t t = tile_rect(copy_marks, tx, ty);
            if (!covers(&c, &t)) continue;
            set_mark(copy_marks, tx, ty, 1);
            set_mark(reference_marks, tx, ty, 1);
        }
    }
}

unsigned tsync_tile_bands(const d3dt_rect_t* r, unsigned n, d3dt_rect_t* bands) {
    const long height = r->bottom - r->top;
    long step, first, top = r->top;
    unsigned count = 0;
    if (!n || r->top < 0 || height <= 0 || r->right <= r->left) return 0;
    first = r->top - r->top % TSYNC_TILE;
    step = ((height + (long)n - 1) / (long)n + TSYNC_TILE - 1) / TSYNC_TILE * TSYNC_TILE;
    while (top < r->bottom && count < n) {
        long bottom = first + (long)(count + 1) * step;
        if (bottom > r->bottom || count + 1 == n) bottom = r->bottom;
        bands[count] = *r;
        bands[count].top = top;
        bands[count].bottom = bottom;
        top = bottom;
        count++;
    }
    return count;
}

/* The first and last pixel of a row that differ from value; 0 when none does. */
static int value_span(const uint16_t* row, unsigned count, uint16_t value, unsigned* first, unsigned* end) {
    const __m128i v = _mm_set1_epi16((short)value);
    unsigned a = 0, b = count;
#define SAME8(p) _mm_cmpeq_epi16(_mm_loadu_si128((const __m128i*)(const void*)(p)), v)
    while (a + 32 <= count &&
           _mm_movemask_epi8(_mm_and_si128(_mm_and_si128(SAME8(row + a), SAME8(row + a + 8)),
                                           _mm_and_si128(SAME8(row + a + 16), SAME8(row + a + 24)))) == 0xFFFF)
        a += 32;
    while (a + 8 <= count && _mm_movemask_epi8(SAME8(row + a)) == 0xFFFF) a += 8;
    while (a < count && row[a] == value) a++;
    if (a == count) return 0;
    while (b >= a + 8 && _mm_movemask_epi8(SAME8(row + b - 8)) == 0xFFFF) b -= 8;
#undef SAME8
    while (b > a && row[b - 1] == value) b--;
    *first = a;
    *end = b;
    return 1;
}

/* The next run along a row from x on whose tiles are alike: 0 not compared (outside fresh), 1 compared with the
 * reference, 2 compared with TSYNC_UNWRITTEN. */
static int compare_run(const tsync_tiles_t* fresh, const tsync_marks_t* m, long y, long x, long right, long* end) {
    const unsigned ty = (unsigned)y / TSYNC_TILE;
    unsigned tx = (unsigned)x / TSYNC_TILE;
    const int kind = fresh && !tile_claimed(fresh, tx, ty) ? 0 : tsync_marked(m, tx, ty) ? 2 : 1;
    long next = (long)(tx + 1) * TSYNC_TILE;
    while (next < right) {
        tx = (unsigned)next / TSYNC_TILE;
        if ((fresh && !tile_claimed(fresh, tx, ty) ? 0 : tsync_marked(m, tx, ty) ? 2 : 1) != kind) break;
        next += TSYNC_TILE;
    }
    *end = next < right ? next : right;
    return kind;
}

int tsync_changed_box_marked(const uint8_t* copy, long pitch, const uint16_t* reference, unsigned width,
                             const d3dt_rect_t* region, const tsync_tiles_t* fresh, const tsync_marks_t* reference_marks,
                             d3dt_rect_t* box) {
    d3dt_rect_t found = { 0, 0, 0, 0 };
    struct {
        long x, end;
        int kind;
    } runs[TSYNC_MAX_TILES_X + 2];
    unsigned nruns = 0;
    long runs_row = -1;
    if (!reference_marks || !reference_marks->usable || reference_marks->width != width)
        return tsync_changed_box_in(copy, pitch, reference, width, region, fresh, box);
    for (long y = region->top; y < region->bottom; y++) {
        const uint16_t* row = copy_row(copy, pitch, y);
        const uint16_t* keep = reference + (size_t)y * width;
        if (y < 0 || runs_row < 0 || (unsigned)y / TSYNC_TILE != (unsigned)runs_row / TSYNC_TILE) {
            nruns = 0;
            for (long x = region->left, end; x < region->right && nruns < sizeof runs / sizeof runs[0]; x = end) {
                runs[nruns].kind = compare_run(fresh, reference_marks, y, x, region->right, &end);
                runs[nruns].x = x;
                runs[nruns].end = end;
                nruns++;
            }
            runs_row = y;
        }
        for (unsigned i = 0; i < nruns; i++) {
            const long x = runs[i].x, end = runs[i].end;
            unsigned first, stop;
            d3dt_rect_t span;
            if (!runs[i].kind) continue;
            if (runs[i].kind == 2 ? !value_span(row + x, (unsigned)(end - x), TSYNC_UNWRITTEN, &first, &stop)
                                  : !d3dt_row_span(row + x, keep + x, (unsigned)(end - x), &first, &stop))
                continue;
            span.left = x + (long)first;
            span.right = x + (long)stop;
            span.top = y;
            span.bottom = y + 1;
            d3dt_rect_union(&found, &span);
        }
    }
    *box = found;
    return !d3dt_rect_empty(&found);
}

void tsync_marks_compared(tsync_marks_t* copy_marks, tsync_marks_t* reference_marks, const d3dt_rect_t* region,
                          const tsync_tiles_t* fresh, const d3dt_rect_t* apron) {
    d3dt_rect_t c, a = { 0, 0, 0, 0 };
    const int synced = apron && clip_to(copy_marks, apron, &a);
    d3dt_rect_t span;
    if (!copy_marks->usable || !reference_marks->usable || reference_marks->width != copy_marks->width ||
        reference_marks->height != copy_marks->height)
        return;
    if (!clip_to(copy_marks, region, &c)) {
        if (!synced) return;
        c = a;
    }
    span = c;
    if (synced) d3dt_rect_union(&span, &a);
    for (unsigned ty = (unsigned)span.top / TSYNC_TILE; ty <= (unsigned)(span.bottom - 1) / TSYNC_TILE; ty++)
        for (unsigned tx = (unsigned)span.left / TSYNC_TILE; tx <= (unsigned)(span.right - 1) / TSYNC_TILE; tx++) {
            const d3dt_rect_t t = tile_rect(copy_marks, tx, ty);
            const int k = tsync_marked(copy_marks, tx, ty), r = tsync_marked(reference_marks, tx, ty);
            const int whole = covers(&c, &t) && !d3dt_rect_empty(&c);
            if (fresh && !tile_claimed(fresh, tx, ty)) continue;
            if (synced && touches(&a, &t)) {
                /* The reference took the copy's pixels over the apron, the compared rest already matched. */
                set_mark(reference_marks, tx, ty, whole ? k : r && k);
            } else if (whole) {
                set_mark(copy_marks, tx, ty, k || r);
                set_mark(reference_marks, tx, ty, k || r);
            }
        }
}
