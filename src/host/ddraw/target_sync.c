#include "target_sync.h"

#if defined(__x86_64__) || defined(__i386__) || defined(_M_IX86) || defined(_M_X64)
#define JPT_SSE2 1
#include <emmintrin.h>
#else
#define JPT_SSE2 0
#endif
#include <math.h>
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
#if JPT_SSE2
    if (n >= 16) {
        const __m128i v = _mm_set1_epi16((short)value);
        for (; ((uintptr_t)(p + i) & 15u) && i < n; i++) p[i] = value;
        for (; i + 16 <= n; i += 16) {
            _mm_store_si128((__m128i*)(p + i), v);
            _mm_store_si128((__m128i*)(p + i + 8), v);
        }
    }
#endif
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

#define DEPTH_CODE_BASE 0x2F800000
#define DEPTH_CODE_SHIFT 12
#define DEPTH_CODE_LOW (0x1p-32f * (1.0f + 0x1p-11f)) /* code 1 */
#define DEPTH_CODE_HIGH (1.0f - 0x1p-11f)             /* code 0xFFFE */

uint16_t tsync_depth_code(float depth) {
    int32_t bits;
    if (!(depth > DEPTH_CODE_LOW)) depth = DEPTH_CODE_LOW;
    if (depth > DEPTH_CODE_HIGH) depth = DEPTH_CODE_HIGH;
    memcpy(&bits, &depth, sizeof bits);
    return (uint16_t)((bits - DEPTH_CODE_BASE + (1 << DEPTH_CODE_SHIFT) - 1) >> DEPTH_CODE_SHIFT);
}

float tsync_depth_decode(uint16_t code) {
    const uint32_t bits = ((uint32_t)code << DEPTH_CODE_SHIFT) + DEPTH_CODE_BASE;
    float depth;
    if (code == TSYNC_DEPTH_PASS) return 1.0f;
    memcpy(&depth, &bits, sizeof depth);
    return depth;
}

int tsync_shape_make(tsync_shape_t* s, const d3dt_rect_t* box, const float* x, const float* y, const float* depth, unsigned count) {
    double best = 0.0;
    unsigned a = 0, b = 0;
    memset(s, 0, sizeof *s);
    s->box = *box;
    if (count < 3 || count > TSYNC_SHAPE_VERTICES) return 0;
    for (unsigned i = 0; i < count; i++) {
        if (!(depth[i] > 0.0f && depth[i] < 1e30f)) return 0;
        s->x[i] = x[i], s->y[i] = y[i];
        if (!i || depth[i] < s->low) s->low = depth[i];
        if (!i || depth[i] > s->high) s->high = depth[i];
    }
    for (unsigned i = 1; i < count; i++)
        for (unsigned j = i + 1; j < count; j++) {
            const double area = ((double)x[i] - x[0]) * ((double)y[j] - y[0]) - ((double)x[j] - x[0]) * ((double)y[i] - y[0]);
            if (fabs(area) > fabs(best)) best = area, a = i, b = j;
        }
    s->plane[0] = s->high;
    if (fabs(best) > 1e-3) {
        const double ax = (double)x[a] - x[0], ay = (double)y[a] - y[0], ad = (double)depth[a] - depth[0];
        const double bx = (double)x[b] - x[0], by = (double)y[b] - y[0], bd = (double)depth[b] - depth[0];
        const double dx = (ad * by - bd * ay) / best, dy = (bd * ax - ad * bx) / best;
        s->plane[0] = (float)(depth[0] - dx * x[0] - dy * y[0]);
        s->plane[1] = (float)dx;
        s->plane[2] = (float)dy;
    }
    s->count = count;
    return 1;
}

/* The columns a row of the outline may have written: the outline within a pixel of the row, one column wider. */
static int shape_row(const tsync_shape_t* s, long y, long* left, long* right) {
    const double top = (double)y - 1.0, bottom = (double)y + 1.0;
    double lo = 1e30, hi = -1e30;
    for (unsigned i = 0; i < s->count; i++) {
        const unsigned j = i + 1u < s->count ? i + 1u : 0u;
        double x0 = s->x[i], y0 = s->y[i], x1 = s->x[j], y1 = s->y[j];
        if (y0 > y1) {
            const double sx = x0, sy = y0;
            x0 = x1, y0 = y1, x1 = sx, y1 = sy;
        }
        if (y1 < top || y0 > bottom) continue;
        if (y1 > y0) {
            const double step = (x1 - x0) / (y1 - y0), from = y0 < top ? top : y0, to = y1 > bottom ? bottom : y1;
            x1 = x0 + step * (to - y0);
            x0 += step * (from - y0);
        }
        lo = fmin(lo, fmin(x0, x1));
        hi = fmax(hi, fmax(x0, x1));
    }
    if (lo > hi) return 0;
    *left = lo < (double)s->box.left ? s->box.left : (long)floor(lo) - 1;
    *right = hi > (double)s->box.right ? s->box.right : (long)ceil(hi) + 1;
    return 1;
}

static void depth_row(uint16_t* out, size_t n, float start, float step, float low, float high) {
    size_t i = 0;
#if JPT_SSE2
    const __m128 lo = _mm_set1_ps(low), hi = _mm_set1_ps(high), d0 = _mm_set1_ps(start), dx = _mm_set1_ps(step);
    const __m128i up = _mm_set1_epi32((1 << DEPTH_CODE_SHIFT) - 1 - DEPTH_CODE_BASE), half = _mm_set1_epi32(32768);
    const __m128i flip = _mm_set1_epi16((short)-32768);
    for (; i + 4 <= n; i += 4) {
        const __m128 at = _mm_cvtepi32_ps(_mm_setr_epi32((int)i, (int)i + 1, (int)i + 2, (int)i + 3));
        const __m128 d = _mm_min_ps(_mm_max_ps(_mm_add_ps(d0, _mm_mul_ps(dx, at)), lo), hi);
        const __m128i code = _mm_sub_epi32(_mm_srai_epi32(_mm_add_epi32(_mm_castps_si128(d), up), DEPTH_CODE_SHIFT), half);
        _mm_storel_epi64((__m128i*)(void*)(out + i), _mm_xor_si128(_mm_packs_epi32(code, code), flip));
    }
#endif
    for (; i < n; i++) {
        float d = start + step * (float)i;
        if (!(d > low)) d = low;
        if (d > high) d = high;
        out[i] = tsync_depth_code(d);
    }
}

void tsync_shape_codes(uint16_t* codes, const d3dt_rect_t* box, const tsync_shape_t* shapes, unsigned count) {
    const size_t width = (size_t)(box->right - box->left);
    fill16(codes, width * (size_t)(box->bottom - box->top), TSYNC_DEPTH_PASS);
    for (unsigned k = 0; k < count; k++) {
        const tsync_shape_t* s = &shapes[k];
        const long top = s->box.top > box->top ? s->box.top : box->top;
        const long bottom = s->box.bottom < box->bottom ? s->box.bottom : box->bottom;
        const float low = s->low > DEPTH_CODE_LOW ? s->low : DEPTH_CODE_LOW, high = s->high < DEPTH_CODE_HIGH ? s->high : DEPTH_CODE_HIGH;
        for (long y = top; y < bottom; y++) {
            uint16_t* row = codes + (size_t)(y - box->top) * width;
            long left = s->box.left, right = s->box.right;
            if (s->count && !shape_row(s, y, &left, &right)) continue;
            if (left < s->box.left) left = s->box.left;
            if (left < box->left) left = box->left;
            if (right > s->box.right) right = s->box.right;
            if (right > box->right) right = box->right;
            if (left >= right) continue;
            if (!s->count) {
                fill16(row + (left - box->left), (size_t)(right - left), TSYNC_DEPTH_PASS);
                continue;
            }
            depth_row(row + (left - box->left), (size_t)(right - left),
                      s->plane[0] + s->plane[1] * ((float)left + 0.5f) + s->plane[2] * ((float)y + 0.5f), s->plane[1],
                      low < high ? low : high, high);
        }
    }
}

void tsync_depth_pack(uint32_t* texels, const uint16_t* codes, size_t count) {
    for (size_t i = 0; i < count; i++)
        texels[i] = texels[i] >> 31 ? (uint32_t)codes[i] << 16 | d3dt_bgra_to_rgb565(texels[i]) : 0u;
}

void tsync_depth_unpack(uint32_t* texels, size_t count) {
    for (size_t i = 0; i < count; i++) texels[i] = texels[i] >> 16 ? d3dt_rgb565_to_bgra((uint16_t)texels[i]) : 0u;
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
    unsigned a = 0, b = count;
#if JPT_SSE2
    const __m128i v = _mm_set1_epi16((short)value);
#define SAME8(p) _mm_cmpeq_epi16(_mm_loadu_si128((const __m128i*)(const void*)(p)), v)
    while (a + 32 <= count &&
           _mm_movemask_epi8(_mm_and_si128(_mm_and_si128(SAME8(row + a), SAME8(row + a + 8)),
                                           _mm_and_si128(SAME8(row + a + 16), SAME8(row + a + 24)))) == 0xFFFF)
        a += 32;
    while (a + 8 <= count && _mm_movemask_epi8(SAME8(row + a)) == 0xFFFF) a += 8;
#endif
    while (a < count && row[a] == value) a++;
    if (a == count) return 0;
#if JPT_SSE2
    while (b >= a + 8 && _mm_movemask_epi8(SAME8(row + b - 8)) == 0xFFFF) b -= 8;
#undef SAME8
#endif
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
