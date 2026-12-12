#include "frontend_assets.h"

#include "frontend_art.h"
#include "jpt_l10n.h"
#include "pad_glyphs.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>

#define LF_FACESIZE 32
#define FW_NORMAL 400
#define FW_MEDIUM 500
#define FW_SEMIBOLD 600
#define FW_BOLD 700
typedef int LONG;
#endif
#ifndef JPT_NATIVE32
#include "frontend_text_stb.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TILE 256
#define MAX_OPS 1536
#define GLYPH_CACHE 192
#define FONT_CACHE 48
#define ART_BUDGET ((size_t)96 << 20)
#define MAX_THREADS 8
#define BACKDROP_W 640
#define BACKDROP_H 480
#define BLUR_W 80
#define BLUR_H 60
#define PI 3.14159265358979
#define MAX_GLYPHS 192

typedef struct {
    float r, g, b;
} rgb_t;

typedef struct {
    uint32_t key;
    unsigned stamp;
    int w, h, pad, advance, line_h;
    uint8_t* a;
} glyphs_t;

typedef enum {
    OP_DIM,
    OP_BACKDROP,
    OP_PLANK,
    OP_FOOTER,
    OP_SHADOW,
    OP_PLATE,
    OP_GLOW,
    OP_RIVET,
    OP_TEXT,
    OP_SOCKET,
    OP_STROKE,
    OP_BAR,
    OP_IMAGE,
    OP_ARROW,
    OP_ART,
    OP_WIDE,
    OP_FILL,
    OP_GLYPH
} op_kind_t;

enum { MAT_IRON, MAT_BRASS, MAT_STEEL, MAT_COPPER, MAT_PLAIN };

enum {
    F_RECESSED = 1,
    F_DISABLED = 2,
    F_WEAR = 4,
    F_BLUR = 8,
    F_HOVER = 16,
    F_GRILLE = 32,
    F_DOWN = 64,
    F_GRADIENT = 128,
    F_GRIP = 256,
    F_AO = 512
};

typedef struct {
    uint8_t kind, material;
    uint16_t flags;
    fe_rect_t bounds;
    double x0, y0, x1, y1;
    double radius, width, unit;
    double pts[6];
    rgb_t color, color2;
    float alpha, light;
    uint32_t seed;
    const glyphs_t* glyphs;
    const uint16_t* image;
    const uint32_t* image32;
    int image_w, image_h, image_pitch;
    double src[4]; /* the part of the image drawn into x0..y1 */
    uint16_t key;
    uint8_t keyed, base;
    const fa_bitmap_t* art;  /* OP_ART, OP_WIDE: a scaled picture with its corner at art_x, art_y */
    const fa_bitmap_t* art2; /* OP_WIDE: the same picture very small, for the blurred sides */
    int art_x, art_y;
    const pad_glyph_t* glyph;
} op_t;

#define FACE_CHOICES 6

#ifdef JPT_NATIVE32
typedef struct {
    int role, face, px, weight;
    HFONT font;
    unsigned stamp;
} font_entry_t;
#endif

struct fe_painter {
    float noise[TILE * TILE];
    char faces[FE_FONT_COUNT][FACE_CHOICES][LF_FACESIZE];
    int face_count[FE_FONT_COUNT];
    int boost[FE_FONT_COUNT][FACE_CHOICES];
    glyphs_t glyphs[GLYPH_CACHE];
    unsigned stamp;
#ifdef JPT_NATIVE32
    HDC dc;
    uint32_t chosen_key[FE_FONT_COUNT];
    int chosen_face[FE_FONT_COUNT];
    font_entry_t fonts[FONT_CACHE];
    HBITMAP dib;
    uint32_t* dib_bits;
    int dib_w, dib_h;
#endif
    const uint16_t* backdrop_src;
    uint32_t backdrop_hash;
    uint32_t* up;
    float* blur;
    uint32_t* base; /* the main screen's static layer at the screen size */
    int base_w, base_h, base_valid, marking_base;
    fe_rect_t clip; /* applied to new ops while clipping */
    int clipping;
    uint32_t base_key;
    op_t ops[MAX_OPS];
    int op_count;
    pad_glyph_t pad_glyphs[MAX_GLYPHS];
    int pad_glyph_count;
    fe_view_t view;
    fa_cache_t* art;
};

typedef struct {
    const fe_painter_t* p;
    uint32_t* px;
    long pitch;
    fe_rect_t clip;
} band_t;

static const rgb_t k_black = { 0, 0, 0 };
static const rgb_t k_bone = { 0.93f, 0.90f, 0.83f };
static const rgb_t k_ink = { 0.12f, 0.10f, 0.08f };

static rgb_t rgb(float r, float g, float b) {
    rgb_t c;
    c.r = r;
    c.g = g;
    c.b = b;
    return c;
}

static rgb_t rgb_hex(uint32_t v) {
    return rgb((float)((v >> 16) & 255) / 255.0f, (float)((v >> 8) & 255) / 255.0f, (float)(v & 255) / 255.0f);
}

static rgb_t mix(rgb_t a, rgb_t b, float t) { return rgb(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t); }

static rgb_t scale(rgb_t a, float k) { return rgb(a.r * k, a.g * k, a.b * k); }

static rgb_t add(rgb_t a, float k) { return rgb(a.r + k, a.g + k, a.b + k); }

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static float smooth(float e0, float e1, float x) {
    float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3 - 2 * t);
}

static rgb_t desaturate(rgb_t c, float k) {
    float l = c.r * 0.3f + c.g * 0.59f + c.b * 0.11f;
    return mix(c, rgb(l, l, l), k);
}

static uint32_t hash32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

static void make_noise(float* out) {
    static const int periods[] = { 4, 8, 16, 32, 64 };
    float amp = 1.0f, lo = 1e9f, hi = -1e9f;
    memset(out, 0, sizeof(float) * TILE * TILE);
    for (int o = 0; o < 5; o++, amp *= 0.5f) {
        int n = periods[o], cell = TILE / n;
        for (int y = 0; y < TILE; y++) {
            int cy = y / cell;
            float fy = (float)(y % cell) / cell;
            fy = fy * fy * (3 - 2 * fy);
            for (int x = 0; x < TILE; x++) {
                int cx = x / cell;
                float fx = (float)(x % cell) / cell, v[4];
                fx = fx * fx * (3 - 2 * fx);
                for (int k = 0; k < 4; k++) {
                    int lx = (cx + (k & 1)) % n, ly = (cy + (k >> 1)) % n;
                    v[k] = (float)(hash32((uint32_t)lx * 73856093u ^ (uint32_t)ly * 19349663u ^ (uint32_t)o * 83492791u) &
                                   0xFFFF) / 65535.0f;
                }
                out[y * TILE + x] += amp * ((v[0] + (v[1] - v[0]) * fx) * (1 - fy) + (v[2] + (v[3] - v[2]) * fx) * fy);
            }
        }
    }
    for (int i = 0; i < TILE * TILE; i++) {
        if (out[i] < lo) lo = out[i];
        if (out[i] > hi) hi = out[i];
    }
    for (int i = 0; i < TILE * TILE; i++) out[i] = (out[i] - lo) / (hi - lo);
}

static float noise_at(const fe_painter_t* p, float x, float y) {
    int fx = (int)x, fy = (int)y;
    int ix, iy, jx, jy;
    float tx, ty, a, b;
    const float* n = p->noise;
    if (x < (float)fx) fx--;
    if (y < (float)fy) fy--;
    tx = x - (float)fx;
    ty = y - (float)fy;
    ix = fx & (TILE - 1);
    iy = fy & (TILE - 1);
    jx = (ix + 1) & (TILE - 1);
    jy = (iy + 1) & (TILE - 1);
    a = n[iy * TILE + ix] + (n[iy * TILE + jx] - n[iy * TILE + ix]) * tx;
    b = n[jy * TILE + ix] + (n[jy * TILE + jx] - n[jy * TILE + ix]) * tx;
    return a + (b - a) * ty;
}

static float nz(const fe_painter_t* p, double u, double v, double size, uint32_t seed) {
    float k = (float)(TILE / size);
    return noise_at(p, (float)u * k + (float)(seed & 0xFF) * 13.7f, (float)v * k + (float)((seed >> 8) & 0xFF) * 7.3f);
}

static void put(uint32_t* d, rgb_t c, float a) {
    uint32_t v;
    float ia, r, g, b, al;
    if (a <= 0.0f) return;
    if (a > 1.0f) a = 1.0f;
    v = *d;
    ia = 1.0f - a;
    r = clamp01(c.r) * 255.0f * a + (float)((v >> 16) & 255) * ia;
    g = clamp01(c.g) * 255.0f * a + (float)((v >> 8) & 255) * ia;
    b = clamp01(c.b) * 255.0f * a + (float)(v & 255) * ia;
    al = 255.0f * a + (float)(v >> 24) * ia;
    *d = ((uint32_t)(al + 0.5f) << 24) | ((uint32_t)(r + 0.5f) << 16) | ((uint32_t)(g + 0.5f) << 8) | (uint32_t)(b + 0.5f);
}

/* Rounded rectangle: signed distance (negative inside) and the outward normal. */
static double rrect(const op_t* o, double px, double py, double* nx, double* ny) {
    double r = o->radius, cx = (o->x0 + o->x1) * 0.5, cy = (o->y0 + o->y1) * 0.5;
    double hx = (o->x1 - o->x0) * 0.5 - r, hy = (o->y1 - o->y0) * 0.5 - r;
    double dx = px - cx, dy = py - cy, qx = fabs(dx) - hx, qy = fabs(dy) - hy;
    double ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0, out = sqrt(ox * ox + oy * oy);
    double in = qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0);
    if (out > 0) {
        *nx = ox / out * (dx < 0 ? -1 : 1);
        *ny = oy / out * (dy < 0 ? -1 : 1);
    } else if (qx > qy) {
        *nx = dx < 0 ? -1 : 1;
        *ny = 0;
    } else {
        *nx = 0;
        *ny = dy < 0 ? -1 : 1;
    }
    return out + in - r;
}

static float coverage(double d) { return clamp01((float)(0.5 - d)); }

static float facing(double nx, double ny) { return (float)(-0.55 * nx - 0.83 * ny); }

/* edge: 0 at a plate's border, 1 well inside it (more rust and grime towards the edges). */
static rgb_t material(const fe_painter_t* p, int m, double u, double v, double x, double y, uint32_t seed, float edge) {
    float large = nz(p, u, v, 420, seed), mid = nz(p, u, v, 64, seed + 0x51);
    float fine = noise_at(p, (float)x * 2.1f, (float)y * 2.1f) - 0.5f;
    switch (m) {
    case MAT_IRON: {
        rgb_t c = scale(rgb(0.19f, 0.17f, 0.15f), 0.78f + 0.42f * large + 0.18f * mid);
        float rust = smooth(0.58f, 0.78f, nz(p, u, v, 150, seed + 0x77));
        c = mix(c, scale(rgb(0.36f, 0.17f, 0.07f), 0.7f + 0.6f * mid), rust * 0.65f);
        return add(c, fine * 0.035f);
    }
    case MAT_BRASS: {
        float brush = noise_at(p, (float)u * 0.3f + (float)(seed & 31), (float)v * 21.0f), tarnish, pit;
        rgb_t c = scale(rgb(0.40f, 0.31f, 0.19f), 0.74f + 0.40f * large + 0.10f * mid);
        c = scale(c, 0.95f + 0.09f * brush);
        tarnish = smooth(0.42f, 0.95f, nz(p, u, v, 260, seed + 0x33)) + (1.0f - edge) * 0.35f;
        c = mix(c, scale(rgb(0.19f, 0.18f, 0.13f), 0.8f + 0.4f * mid), clamp01(tarnish) * 0.5f);
        pit = smooth(0.74f, 0.88f, noise_at(p, (float)x * 1.1f + 41, (float)y * 1.1f + 9));
        c = scale(c, 1.0f - pit * 0.18f);
        return add(c, fine * 0.035f);
    }
    case MAT_STEEL: {
        rgb_t c = scale(rgb(0.36f, 0.355f, 0.34f), 0.70f + 0.38f * large + 0.14f * mid);
        float drip = nz(p, u * 3.0, v * 0.25, 64, seed + 0x2F);
        float rust = smooth(0.46f, 0.82f, nz(p, u, v, 90, seed + 0x91) + (1.0f - edge) * 0.30f);
        float speck = smooth(0.64f, 0.78f, noise_at(p, (float)x * 0.8f + 13, (float)y * 0.8f + 57));
        float pit = smooth(0.70f, 0.86f, noise_at(p, (float)x * 1.3f + 91, (float)y * 1.3f + 17));
        c = scale(c, 0.92f + 0.16f * drip);
        c = mix(c, scale(rgb(0.37f, 0.17f, 0.07f), 0.55f + 0.8f * mid), clamp01(rust * 0.75f + speck * 0.30f));
        c = mix(c, rgb(0.10f, 0.09f, 0.08f), (1.0f - edge) * 0.30f);
        c = scale(c, 1.0f - pit * 0.25f);
        return add(c, fine * 0.05f);
    }
    case MAT_COPPER: {
        rgb_t c = scale(rgb(0.66f, 0.45f, 0.27f), 0.72f + 0.38f * large + 0.12f * mid);
        float patina = smooth(0.60f, 0.85f, nz(p, u, v, 200, seed + 0x15));
        c = mix(c, rgb(0.30f, 0.38f, 0.30f), patina * 0.35f);
        return add(c, fine * 0.04f);
    }
    default:
        return rgb(0.5f, 0.5f, 0.5f);
    }
}

static void canvas_uv(const fe_painter_t* p, int x, int y, double* u, double* v) {
    *u = (x + 0.5 - p->view.x0) / p->view.sx;
    *v = (y + 0.5 - p->view.y0) / p->view.sy;
}

#define FOR_PIXELS(b, o, r)                                                                                             \
    fe_rect_t r = fe_rect_intersect((b)->clip, (o)->bounds);                                                            \
    for (int y = r.top; y < r.bottom; y++)                                                                              \
        for (int x = r.left; x < r.right; x++)

#define PIXEL(b, x, y) ((b)->px + (long)(y) * (b)->pitch + (x))

static void run_shadow(const band_t* b, const op_t* o) {
    double nx, ny;
    FOR_PIXELS(b, o, r) {
        double d = rrect(o, x + 0.5, y + 0.5, &nx, &ny);
        float a = o->alpha * (1.0f - smooth((float)(-o->width * 0.35), (float)o->width, (float)d));
        put(PIXEL(b, x, y), k_black, a);
    }
}

/* Torn plates (pts[0] bite depth, pts[1] chipped corner leg, pts[2] which corner): the edge only ever moves in, so a
 * plate never covers more than its rectangle. */
static double torn(const fe_painter_t* p, const op_t* o, double px, double py, double u, double v, double d) {
    double bite = o->pts[0], leg = o->pts[1];
    if (bite > 0 && d > -bite * 2.5) d += bite * smooth(0.42f, 0.86f, nz(p, u, v, 26, o->seed + 0x4D));
    if (leg > 0) {
        int corner = (int)o->pts[2] & 3;
        double cx = corner & 1 ? o->x1 : o->x0, cy = corner & 2 ? o->y1 : o->y0;
        double cut = (leg - (fabs(px - cx) + fabs(py - cy))) * 0.7071;
        if (cut > d) d = cut;
    }
    return d;
}

static void run_plate(const band_t* b, const op_t* o) {
    const fe_painter_t* p = b->p;
    double nx, ny, u, v, bevel = o->width;
    FOR_PIXELS(b, o, r) {
        double d, e;
        float cov, shade;
        rgb_t c;
        canvas_uv(p, x, y, &u, &v);
        d = torn(p, o, x + 0.5, y + 0.5, u, v, rrect(o, x + 0.5, y + 0.5, &nx, &ny));
        e = -d;
        cov = coverage(d);
        if (cov <= 0.0f) continue;
        c = material(p, o->material, u, v, x, y, o->seed, smooth(0.0f, (float)(o->unit * 7.0), (float)e));
        shade = e < bevel ? facing(nx, ny) * (float)(1.0 - e / bevel) : 0.0f;
        if (o->flags & F_RECESSED) shade = -shade;
        c = scale(c, (1.0f + 0.55f * shade) * (1.06f - 0.14f * (float)((y + 0.5 - o->y0) / (o->y1 - o->y0))));
        if (o->flags & F_AO) c = scale(c, 0.62f + 0.38f * smooth(0.0f, (float)(o->unit * 14.0), (float)e));
        if (e < 1.2) c = scale(c, 0.55f + 0.45f * (float)(e / 1.2));
        c = scale(c, o->light);
        if (o->flags & F_DISABLED) c = desaturate(scale(c, 0.6f), 0.6f);
        put(PIXEL(b, x, y), c, cov * o->alpha);
    }
}

static void run_rivet(const band_t* b, const op_t* o) {
    const fe_painter_t* p = b->p;
    double cx = o->x0, cy = o->y0, rad = o->radius;
    FOR_PIXELS(b, o, r) {
        double dx = x + 0.5 - cx, dy = y + 0.5 - cy, dist = sqrt(dx * dx + dy * dy);
        double sx = dx - rad * 0.35, sy = dy - rad * 0.45, sd = sqrt(sx * sx + sy * sy);
        float shadow = 1.0f - smooth((float)(rad * 0.7), (float)(rad * 1.35), (float)sd), cov, diffuse, spec, nzc;
        double u, v, n[3], h[3] = { -0.30, -0.40, 0.87 };
        rgb_t c;
        put(PIXEL(b, x, y), k_black, shadow * 0.55f * o->alpha);
        cov = clamp01((float)(rad + 0.5 - dist));
        if (cov <= 0.0f) continue;
        n[0] = dx / rad;
        n[1] = dy / rad;
        nzc = (float)(1.0 - n[0] * n[0] - n[1] * n[1]);
        n[2] = nzc > 0 ? sqrt(nzc) : 0;
        diffuse = (float)clampd(-0.45 * n[0] - 0.55 * n[1] + 0.70 * n[2], 0, 1);
        spec = (float)pow(clampd(n[0] * h[0] + n[1] * h[1] + n[2] * h[2], 0, 1), 24);
        canvas_uv(p, x, y, &u, &v);
        c = material(p, o->material, u * 3.0, v * 3.0, x, y, o->seed, 1.0f);
        c = add(scale(c, 0.35f + 0.95f * diffuse), spec * 0.45f);
        if (dist > rad - 1.2) c = scale(c, 0.6f);
        put(PIXEL(b, x, y), scale(c, o->light), cov * o->alpha);
    }
}

static float glyph_at(const glyphs_t* g, int gx, int gy) {
    if (gx < 0 || gy < 0 || gx >= g->w || gy >= g->h) return 0.0f;
    return g->a[gy * g->w + gx] / 255.0f;
}

static void run_text(const band_t* b, const op_t* o) {
    const fe_painter_t* p = b->p;
    const glyphs_t* g = o->glyphs;
    int ox = (int)floor(o->x0 + 0.5), oy = (int)floor(o->y0 + 0.5);
    FOR_PIXELS(b, o, r) {
        int gx = x - ox, gy = y - oy;
        float a = glyph_at(g, gx, gy);
        if (o->flags & F_BLUR)
            a = (a * 4.0f + glyph_at(g, gx - 1, gy) + glyph_at(g, gx + 1, gy) + glyph_at(g, gx, gy - 1) +
                 glyph_at(g, gx, gy + 1)) / 8.0f;
        if (a <= 0.0f) continue;
        if (o->flags & F_WEAR) {
            double u, v;
            canvas_uv(p, x, y, &u, &v);
            a *= 1.0f - (float)o->width + (float)o->width * smooth(0.18f, 0.55f, nz(p, u, v, o->radius, o->seed));
        }
        put(PIXEL(b, x, y), o->color, a * o->alpha);
    }
}

static double segment_distance(double px, double py, double ax, double ay, double bx, double by) {
    double vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay, t = (wx * vx + wy * vy) / (vx * vx + vy * vy);
    t = clampd(t, 0, 1);
    wx -= vx * t;
    wy -= vy * t;
    return sqrt(wx * wx + wy * wy);
}

static void run_bar(const band_t* b, const op_t* o) {
    double nx, ny, h = o->y1 - o->y0;
    FOR_PIXELS(b, o, r) {
        double d = rrect(o, x + 0.5, y + 0.5, &nx, &ny), e = -d;
        float cov = coverage(d), t = (float)((y + 0.5 - o->y0) / (h > 1 ? h : 1));
        rgb_t c = o->color;
        if (cov <= 0.0f) continue;
        if (o->flags & F_GRADIENT) c = mix(add(o->color, 0.12f), scale(o->color, 0.62f), t);
        if (o->flags & F_RECESSED) {
            float lit = facing(nx, ny);
            if (e < o->width && lit > 0) c = scale(c, 1.0f - 0.65f * lit * (float)(1.0 - e / o->width));
            if (e < 1.2 && lit < 0) c = mix(c, rgb(0.6f, 0.5f, 0.35f), -lit * 0.6f);
        }
        put(PIXEL(b, x, y), c, cov * o->alpha);
    }
}

static void run_fill(const band_t* b, const op_t* o);
static void run_wide(const band_t* b, const op_t* o);
static void run_glyph(const band_t* b, const op_t* o);

static void run_op(const band_t* b, const op_t* o) {
    switch (o->kind) {
    case OP_SHADOW: run_shadow(b, o); break;
    case OP_PLATE: run_plate(b, o); break;
    case OP_RIVET: run_rivet(b, o); break;
    case OP_TEXT: run_text(b, o); break;
    case OP_BAR: run_bar(b, o); break;
    case OP_ART: fa_blit_over(b->px, b->pitch, b->clip, o->art, o->art_x, o->art_y); break;
    case OP_WIDE: run_wide(b, o); break;
    case OP_FILL: run_fill(b, o); break;
    case OP_GLYPH: run_glyph(b, o); break;
    default: break;
    }
}

#ifdef JPT_NATIVE32
/* After the faces of the look come faces with Cyrillic (Impact, Courier New, Georgia, Arial) for the Russian text. */
static const char* const k_faces[FE_FONT_COUNT][FACE_CHOICES] = {
    { "Stencil", "Rockwell Extra Bold", "Impact", "Georgia", "Times New Roman", "Arial" },
    { "Bahnschrift SemiBold", "Bahnschrift", "Franklin Gothic Medium", "Arial", NULL, NULL },
    { "Bahnschrift", "Segoe UI", "Arial", "Tahoma", NULL, NULL },
    { "Arial", "Segoe UI", "Tahoma", "Microsoft Sans Serif", NULL, NULL },
    { "Rockwell", "Rockwell Nova", "Courier New", "Georgia", "Arial", NULL },
};

/* Faces that stand in for a role's own one are drawn heavier. */
static int boost_for(int role, int index) { return role == FE_FONT_PLAQUE && index >= 3 ? 300 : 0; }

static int face_exists(HDC dc, const char* face) {
    char got[LF_FACESIZE];
    HFONT f = CreateFontA(-32, 0, 0, 0, FW_NORMAL, 0, 0, 0, ANSI_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    HGDIOBJ old;
    int same;
    if (!f) return 0;
    old = SelectObject(dc, f);
    got[0] = 0;
    GetTextFaceA(dc, sizeof got, got);
    SelectObject(dc, old);
    DeleteObject(f);
    same = !_stricmp(got, face);
    return same;
}

static HFONT font_for(fe_painter_t* p, int role, int face, int px, int weight) {
    font_entry_t* slot = NULL;
    int boosted = weight + p->boost[role][face];
    for (int i = 0; i < FONT_CACHE; i++) {
        font_entry_t* f = &p->fonts[i];
        if (f->font && f->role == role && f->face == face && f->px == px && f->weight == weight) {
            f->stamp = ++p->stamp;
            return f->font;
        }
        if (!slot || !f->font || (slot->font && f->stamp < slot->stamp)) slot = f;
    }
    if (slot->font) DeleteObject(slot->font);
    slot->font = CreateFontA(-px, 0, 0, 0, boosted > 900 ? 900 : boosted, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                             CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, p->faces[role][face]);
    slot->role = role;
    slot->face = face;
    slot->px = px;
    slot->weight = weight;
    slot->stamp = ++p->stamp;
    return slot->font;
}

/* The display code page's text as UTF-16; returns the length. */
static int widen(const char* text, int len, WCHAR* out, int cap) {
    int cp = jpt_l10n_display_codepage() ? jpt_l10n_display_codepage() : 1252;
    int n = len > 0 ? MultiByteToWideChar((UINT)cp, 0, text, len, out, cap) : 0;
    return n > 0 ? n : 0;
}

static int face_covers(fe_painter_t* p, int role, int face, const WCHAR* w, int n) {
    WORD index[512];
    HGDIOBJ old;
    int ok;
    if (n > 512) n = 512;
    old = SelectObject(p->dc, font_for(p, role, face, 32, FW_NORMAL));
    ok = GetGlyphIndicesW(p->dc, w, n, index, GGI_MARK_NONEXISTING_GLYPHS) == (DWORD)n;
    for (int i = 0; ok && i < n; i++) ok = w[i] <= L' ' || index[i] != 0xFFFF;
    SelectObject(p->dc, old);
    return ok;
}

/* The first face of the role that has every character of the text, -1 when none has. */
static int face_for(fe_painter_t* p, int role, const WCHAR* w, int n) {
    uint32_t key = fe_hash(0x9E37u, w, sizeof(WCHAR) * (size_t)n);
    if (p->chosen_key[role] == key && p->chosen_face[role] >= -1) return p->chosen_face[role];
    p->chosen_key[role] = key;
    p->chosen_face[role] = -1;
    for (int f = 0; f < p->face_count[role]; f++)
        if (face_covers(p, role, f, w, n)) {
            p->chosen_face[role] = f;
            break;
        }
    return p->chosen_face[role];
}

const char* fe_painter_face_for(fe_painter_t* p, int role, const char* text) {
    WCHAR w[512];
    int n = widen(text, (int)strlen(text), w, 512), face;
    if (role < 0 || role >= FE_FONT_COUNT) return "";
    face = face_for(p, role, w, n);
    return face >= 0 ? p->faces[role][face] : "";
}

static HFONT text_font(fe_painter_t* p, int role, int px, int weight, const WCHAR* w, int n) {
    int face = face_for(p, role, w, n);
    return font_for(p, role, face < 0 ? 0 : face, px, weight);
}

static int ensure_dib(fe_painter_t* p, int w, int h) {
    BITMAPINFO bi;
    void* bits = NULL;
    if (p->dib && w <= p->dib_w && h <= p->dib_h) return 1;
    if (w < p->dib_w) w = p->dib_w;
    if (h < p->dib_h) h = p->dib_h;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    if (p->dib) DeleteObject(p->dib);
    p->dib = CreateDIBSection(p->dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!p->dib) {
        p->dib_w = p->dib_h = 0;
        return 0;
    }
    SelectObject(p->dc, p->dib);
    p->dib_bits = (uint32_t*)bits;
    p->dib_w = w;
    p->dib_h = h;
    return 1;
}

static int text_extent(fe_painter_t* p, int role, int px, int weight, int spacing, const char* text, int len, SIZE* size) {
    WCHAR w[1024];
    int n = widen(text, len, w, 1024), ok;
    HGDIOBJ old = SelectObject(p->dc, text_font(p, role, px, weight, w, n));
    SetTextCharacterExtra(p->dc, spacing);
    ok = GetTextExtentPoint32W(p->dc, w, n, size);
    SelectObject(p->dc, old);
    return ok;
}

static const glyphs_t* glyphs(fe_painter_t* p, int role, int px, int weight, int spacing, const char* text, int len) {
    uint32_t key = fe_hash(0, text, (size_t)len);
    int params[4];
    glyphs_t* slot = NULL;
    TEXTMETRICA tm;
    SIZE size;
    HGDIOBJ old;
    HFONT font;
    WCHAR wide[1024];
    int w, h, pad, wn;
    params[0] = role;
    params[1] = px;
    params[2] = weight;
    params[3] = spacing;
    key = fe_hash(key, params, sizeof params);
    for (int i = 0; i < GLYPH_CACHE; i++) {
        glyphs_t* g = &p->glyphs[i];
        if (g->a && g->key == key) {
            g->stamp = ++p->stamp;
            return g;
        }
        if (!slot || !g->a || (slot->a && g->stamp < slot->stamp)) slot = g;
    }
    if (px < 4 || len <= 0) return NULL;
    wn = widen(text, len, wide, 1024);
    font = text_font(p, role, px, weight, wide, wn);
    old = SelectObject(p->dc, font);
    SetTextCharacterExtra(p->dc, spacing);
    if (!GetTextExtentPoint32W(p->dc, wide, wn, &size) || !GetTextMetricsA(p->dc, &tm)) {
        SelectObject(p->dc, old);
        return NULL;
    }
    pad = px / 4 + 2;
    w = size.cx + 2 * pad;
    h = tm.tmHeight + 2 * pad;
    if (w > 8192 || h > 2048 || !ensure_dib(p, w, h)) {
        SelectObject(p->dc, old);
        return NULL;
    }
    SelectObject(p->dc, font);
    for (int y = 0; y < h; y++) memset(p->dib_bits + (long)y * p->dib_w, 0, (size_t)w * 4);
    SetBkMode(p->dc, TRANSPARENT);
    SetTextColor(p->dc, RGB(255, 255, 255));
    SetTextAlign(p->dc, TA_TOP | TA_LEFT | TA_NOUPDATECP);
    TextOutW(p->dc, pad, pad, wide, wn);
    GdiFlush();
    SelectObject(p->dc, old);
    free(slot->a);
    slot->a = (uint8_t*)malloc((size_t)w * h);
    if (!slot->a) return NULL;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) slot->a[y * w + x] = (uint8_t)((p->dib_bits[(long)y * p->dib_w + x] >> 8) & 255);
    slot->key = key;
    slot->stamp = ++p->stamp;
    slot->w = w;
    slot->h = h;
    slot->pad = pad;
    slot->advance = size.cx;
    slot->line_h = tm.tmHeight;
    return slot;
}

#else

/* The embedded face stands in for every role: its metrics, the display code page's text. */
static const char k_linux_face[] = "DroidSans";

const char* fe_painter_face_for(fe_painter_t* p, int role, const char* text) {
    (void)p, (void)text;
    return role < 0 || role >= FE_FONT_COUNT ? "" : k_linux_face;
}

static const glyphs_t* glyphs(fe_painter_t* p, int role, int px, int weight, int spacing, const char* text, int len) {
    uint32_t key = fe_hash(0, text, (size_t)len);
    int params[5], w, h, pad, advance, line_h;
    glyphs_t* slot = NULL;
    uint8_t* cell;
    params[0] = role;
    params[1] = px;
    params[2] = weight;
    params[3] = spacing;
    params[4] = jpt_l10n_display_codepage();
    key = fe_hash(key, params, sizeof params);
    for (int i = 0; i < GLYPH_CACHE; i++) {
        glyphs_t* g = &p->glyphs[i];
        if (g->a && g->key == key) {
            g->stamp = ++p->stamp;
            return g;
        }
        if (!slot || !g->a || (slot->a && g->stamp < slot->stamp)) slot = g;
    }
    if (px < 4 || len <= 0) return NULL;
    pad = px / 4 + 2;
    if (!fe_stb_measure(px, weight, spacing, text, len, &advance, &line_h)) return NULL;
    cell = fe_stb_render(px, weight, spacing, text, len, pad, &w, &h);
    if (!cell) return NULL;
    free(slot->a);
    slot->a = cell;
    slot->key = key;
    slot->stamp = ++p->stamp;
    slot->w = w;
    slot->h = h;
    slot->pad = pad;
    slot->advance = advance;
    slot->line_h = line_h;
    return slot;
}
#endif

const char* fe_painter_face(const fe_painter_t* p, int role) { return role >= 0 && role < FE_FONT_COUNT ? p->faces[role][0] : ""; }

#ifndef JPT_NATIVE32
fe_painter_t* fe_painter_create(void) {
    fe_painter_t* p = (fe_painter_t*)calloc(1, sizeof *p);
    if (!p) return NULL;
    for (int role = 0; role < FE_FONT_COUNT; role++) {
        strncpy(p->faces[role][0], k_linux_face, LF_FACESIZE - 1);
        p->face_count[role] = 1;
    }
    make_noise(p->noise);
    p->art = fa_cache_create(ART_BUDGET);
    if (!p->art) {
        fe_painter_destroy(p);
        return NULL;
    }
    return p;
}

void fe_painter_destroy(fe_painter_t* p) {
    if (!p) return;
    for (int i = 0; i < GLYPH_CACHE; i++) free(p->glyphs[i].a);
    free(p->up);
    free(p->blur);
    free(p->base);
    fa_cache_destroy(p->art);
    free(p);
}
#else
fe_painter_t* fe_painter_create(void) {
    fe_painter_t* p = (fe_painter_t*)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->dc = CreateCompatibleDC(NULL);
    if (!p->dc) {
        free(p);
        return NULL;
    }
    for (int role = 0; role < FE_FONT_COUNT; role++) {
        int n = 0;
        for (int i = 0; i < FACE_CHOICES && k_faces[role][i]; i++)
            if (face_exists(p->dc, k_faces[role][i])) {
                strncpy(p->faces[role][n], k_faces[role][i], LF_FACESIZE - 1);
                p->boost[role][n++] = boost_for(role, i);
            }
        if (!n) {
            strncpy(p->faces[role][n], "Arial", LF_FACESIZE - 1);
            p->boost[role][n++] = boost_for(role, FACE_CHOICES);
        }
        p->face_count[role] = n;
        p->chosen_face[role] = -2;
    }
    make_noise(p->noise);
    p->art = fa_cache_create(ART_BUDGET);
    if (!p->art || !ensure_dib(p, 512, 128)) {
        fe_painter_destroy(p);
        return NULL;
    }
    return p;
}

void fe_painter_destroy(fe_painter_t* p) {
    if (!p) return;
    for (int i = 0; i < FONT_CACHE; i++)
        if (p->fonts[i].font) DeleteObject(p->fonts[i].font);
    for (int i = 0; i < GLYPH_CACHE; i++) free(p->glyphs[i].a);
    if (p->dc) DeleteDC(p->dc);
    if (p->dib) DeleteObject(p->dib);
    free(p->up);
    free(p->blur);
    free(p->base);
    fa_cache_destroy(p->art);
    free(p);
}
#endif

static fe_rect_t bounds_of(double x0, double y0, double x1, double y1, double margin) {
    return fe_rect((int)floor(x0 - margin), (int)floor(y0 - margin), (int)ceil(x1 + margin), (int)ceil(y1 + margin));
}

static op_t* op(fe_painter_t* p, int kind, double x0, double y0, double x1, double y1, double margin) {
    op_t* o;
    if (p->op_count >= MAX_OPS) return NULL;
    o = &p->ops[p->op_count++];
    memset(o, 0, sizeof *o);
    o->kind = (uint8_t)kind;
    o->x0 = x0;
    o->y0 = y0;
    o->x1 = x1;
    o->y1 = y1;
    o->alpha = 1.0f;
    o->light = 1.0f;
    o->unit = p->view.sy;
    o->base = (uint8_t)p->marking_base;
    o->bounds = fe_rect_intersect(bounds_of(x0, y0, x1, y1, margin), fe_rect(0, 0, p->view.screen_w, p->view.screen_h));
    if (p->clipping) o->bounds = fe_rect_intersect(o->bounds, p->clip);
    return o;
}

typedef struct {
    double x0, y0, x1, y1;
} box_t;

static box_t box_of(const fe_painter_t* p, double l, double t, double r, double b) {
    box_t x;
    x.x0 = fe_view_x(&p->view, l);
    x.y0 = fe_view_y(&p->view, t);
    x.x1 = fe_view_x(&p->view, r);
    x.y1 = fe_view_y(&p->view, b);
    return x;
}

static box_t box_rect(const fe_painter_t* p, fe_rect_t r) { return box_of(p, r.left, r.top, r.right, r.bottom); }

static void add_text_line(fe_painter_t* p, int role, double px_h, int weight, double spacing_em, const char* text, int len,
                          double x, double y, rgb_t color, float alpha, int flags, uint32_t seed, double wear,
                          double wear_size) {
    int px = (int)floor(px_h + 0.5), spacing = (int)floor(spacing_em * px + 0.5);
    const glyphs_t* g = glyphs(p, role, px, weight, spacing, text, len);
    op_t* o;
    if (!g) return;
    o = op(p, OP_TEXT, x - g->pad, y - g->pad, x - g->pad + g->w, y - g->pad + g->h, 2);
    if (!o) return;
    o->glyphs = g;
    o->color = color;
    o->alpha = alpha;
    o->flags = (uint16_t)flags;
    o->seed = seed;
    o->width = wear;
    o->radius = wear_size;
}

typedef struct {
    int role, weight;
    double px, spacing;
    rgb_t color;
    int flags;     /* FE_TEXT_* */
    double wear, wear_size;
    double shadow; /* pixels; 0 none */
    double emboss; /* pixels of the light lower lip of stamped letters; 0 none */
    int fit;       /* one line made smaller to fit its box, and clipped to it */
    uint32_t seed;
    int exact;             /* the game's own text: clipped to its box, its shadow an offset copy */
    double shadow_dx;      /* pixels */
    rgb_t shadow_color;
} text_style_t;

#ifdef JPT_NATIVE32
static int measure(fe_painter_t* p, const text_style_t* st, const char* text, int len) {
    int px = (int)floor(st->px + 0.5);
    SIZE size;
    if (len <= 0) return 0;
    if (!text_extent(p, st->role, px, st->weight, (int)floor(st->spacing * px + 0.5), text, len, &size)) return 0;
    return size.cx;
}

static int line_height(fe_painter_t* p, const text_style_t* st) {
    int px = (int)floor(st->px + 0.5);
    TEXTMETRICA tm;
    HGDIOBJ old = SelectObject(p->dc, font_for(p, st->role, 0, px, st->weight));
    int h = GetTextMetricsA(p->dc, &tm) ? tm.tmHeight : px;
    SelectObject(p->dc, old);
    return h;
}
#else
static int measure(fe_painter_t* p, const text_style_t* st, const char* text, int len) {
    int px = (int)floor(st->px + 0.5), advance, line_h;
    (void)p;
    if (len <= 0 || !fe_stb_measure(px, st->weight, (int)floor(st->spacing * px + 0.5), text, len, &advance, &line_h)) return 0;
    return advance;
}

static int line_height(fe_painter_t* p, const text_style_t* st) {
    const char probe[] = "Hg";
    int px = (int)floor(st->px + 0.5), advance, line_h;
    (void)p;
    return fe_stb_measure(px, st->weight, 0, probe, 2, &advance, &line_h) ? line_h : px;
}
#endif

static void emit_line(fe_painter_t* p, const text_style_t* st, const char* text, int len, double x, double y) {
    if (st->exact) {
        if (st->shadow_dx > 0)
            add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x + st->shadow_dx, y + st->shadow_dx,
                          st->shadow_color, 1.0f, 0, st->seed, 0, 0);
        add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x, y, st->color, 1.0f, 0, st->seed, 0, 0);
        return;
    }
    if (st->shadow > 0) {
        add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x + st->shadow, y + st->shadow, k_black,
                      0.85f, F_BLUR, st->seed, 0, 0);
        add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x + st->shadow * 0.5,
                      y + st->shadow * 0.5, k_black, 0.6f, 0, st->seed, 0, 0);
    }
    if (st->emboss > 0)
        add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x + st->emboss * 0.6, y + st->emboss,
                      rgb(1, 0.96f, 0.88f), 0.30f, F_BLUR, st->seed, 0, 0);
    add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x, y, st->color, 1.0f,
                  st->wear > 0 ? F_WEAR : 0, st->seed, st->wear, st->wear_size);
}

static int split_lines(fe_painter_t* p, const text_style_t* st, const char* text, double width, int* starts, int* lens,
                       int max_lines) {
    int n = 0, at = 0, total = (int)strlen(text);
    while (at <= total && n < max_lines) {
        int end = at, best = -1;
        while (end < total && text[end] != '\n' && text[end] != '\r') end++;
        if ((st->flags & FE_TEXT_WRAP) && measure(p, st, text + at, end - at) > width) {
            for (int k = at; k < end; k++)
                if (text[k] == ' ' && measure(p, st, text + at, k - at) <= width) best = k;
            if (best > at) end = best;
        }
        starts[n] = at;
        lens[n] = end - at;
        n++;
        at = end;
        if (at < total && text[at] == '\r') at++;
        if (at < total && (text[at] == '\n' || text[at] == ' ')) at++;
        if (at >= total) break;
    }
    return n;
}

#define FIT_MIN 0.7

static void add_text(fe_painter_t* p, const text_style_t* style, const char* text, box_t b) {
    int starts[32], lens[32], n, lh;
    double y;
    text_style_t fitted = *style;
    const text_style_t* st = &fitted;
    if (!text || !*text) return;
    n = split_lines(p, st, text, b.x1 - b.x0, starts, lens, 32);
    if (st->fit && n == 1) {
        double width = measure(p, st, text, lens[0]), room = b.x1 - b.x0;
        if (width > room && width > 0) fitted.px *= room / width > FIT_MIN ? room / width : FIT_MIN;
        p->clip = fe_rect((int)floor(b.x0), (int)floor(b.y0 - st->shadow), (int)ceil(b.x1 + st->shadow + 1),
                          (int)ceil(b.y1 + st->shadow + 1));
        p->clipping = 1;
    }
    if (st->exact) {
        p->clip = fe_rect((int)floor(b.x0), (int)floor(b.y0), (int)ceil(b.x1 + st->shadow_dx), (int)ceil(b.y1 + st->shadow_dx));
        p->clipping = 1;
    }
    lh = line_height(p, st);
    if (st->flags & FE_TEXT_VCENTER) y = (b.y0 + b.y1 - (double)lh * n) * 0.5;
    else if (st->flags & FE_TEXT_BOTTOM) y = b.y1 - (double)lh * n;
    else y = b.y0;
    for (int i = 0; i < n; i++, y += lh) {
        double w = measure(p, st, text + starts[i], lens[i]), x = b.x0;
        if (st->flags & FE_TEXT_CENTER) x = (b.x0 + b.x1 - w) * 0.5;
        else if (st->flags & FE_TEXT_RIGHT) x = b.x1 - w;
        emit_line(p, st, text + starts[i], lens[i], floor(x + 0.5), floor(y + 0.5));
    }
    p->clipping = 0;
}

static void add_rivet(fe_painter_t* p, double cx, double cy, double radius, int mat, uint32_t seed, float light) {
    op_t* o = op(p, OP_RIVET, cx - radius, cy - radius, cx + radius, cy + radius, radius * 0.9 + 2);
    if (!o) return;
    o->radius = radius;
    o->material = (uint8_t)mat;
    o->seed = seed;
    o->light = light;
}

static op_t* add_plate(fe_painter_t* p, box_t b, double radius, double bevel, int mat, int flags, uint32_t seed) {
    op_t* o = op(p, OP_PLATE, b.x0, b.y0, b.x1, b.y1, 1);
    if (!o) return NULL;
    o->radius = radius;
    o->width = bevel;
    o->material = (uint8_t)mat;
    o->flags = (uint16_t)flags;
    o->seed = seed;
    return o;
}

static void add_shadow(fe_painter_t* p, box_t b, double dx, double dy, double blur, double radius, float alpha) {
    op_t* o = op(p, OP_SHADOW, b.x0 + dx, b.y0 + dy, b.x1 + dx, b.y1 + dy, blur + 1);
    if (!o) return;
    o->width = blur;
    o->radius = radius;
    o->alpha = alpha;
}

static void make_torn(op_t* o, double bite, double leg, uint32_t seed) {
    if (!o) return;
    o->pts[0] = bite;
    o->pts[1] = leg;
    o->pts[2] = (double)((seed >> 9) & 3);
}


/* ---- The menus drawn from the game's own pictures ---------------------------------------------------------------
 * Every picture is the game's bitmap for that control and state, scaled with the canvas by the art cache and placed
 * where the game draws it; the text is real text at the screen's resolution, in the face the game uses. */

/* A bilinear sample (0..1 per channel) of an opaque picture at picture pixel (x, y), edges clamped. */
static void sample_bitmap(const fa_bitmap_t* bm, double x, double y, float* c) {
    double fx = clampd(x - 0.5, 0, bm->w - 1.001), fy = clampd(y - 0.5, 0, bm->h - 1.001);
    int ix = (int)fx, iy = (int)fy;
    float tx = (float)(fx - ix), ty = (float)(fy - iy);
    const uint32_t* r0 = bm->px + (size_t)iy * bm->w + ix;
    const uint32_t* r1 = r0 + bm->w;
    for (int k = 0; k < 3; k++) {
        int sh = 16 - 8 * k;
        float a = (float)((r0[0] >> sh) & 255) + ((float)((r0[1] >> sh) & 255) - (float)((r0[0] >> sh) & 255)) * tx;
        float d = (float)((r1[0] >> sh) & 255) + ((float)((r1[1] >> sh) & 255) - (float)((r1[0] >> sh) & 255)) * tx;
        c[k] = (a + (d - a) * ty) / 255.0f;
    }
}

/* The main screen: the original art at its own 4:3 place, untouched; on a wider screen the jungle of the art carried
 * past both edges, mirrored, blurred and darker the further it goes. The title plank is never repeated. */
#define WIDE_JUNGLE_LEFT 178.0
#define WIDE_KEEP_BOTTOM 438.0

static void run_wide(const band_t* b, const op_t* o) {
    const fe_painter_t* p = b->p;
    const fa_bitmap_t* art = o->art;
    fe_rect_t r = fe_rect_intersect(b->clip, o->bounds);
    for (int y = r.top; y < r.bottom; y++) {
        double v = clampd((y + 0.5 - p->view.y0) / p->view.sy, 0, BACKDROP_H);
        for (int x = r.left; x < r.right; x++) {
            uint32_t* d = PIXEL(b, x, y);
            double u = (x + 0.5 - p->view.x0) / p->view.sx, mu = u, mv = v, outside = 0;
            float sharp[3], soft[3], k, dark;
            if (x >= o->art_x && x < o->art_x + art->w && y >= o->art_y && y < o->art_y + art->h) {
                *d = art->px[(size_t)(y - o->art_y) * art->w + (size_t)(x - o->art_x)];
                continue;
            }
            if (u < 0) {
                outside = -u;
                mu = WIDE_JUNGLE_LEFT + fmod(outside, BACKDROP_W - WIDE_JUNGLE_LEFT);
            } else if (u > BACKDROP_W) {
                outside = u - BACKDROP_W;
                mu = BACKDROP_W - fmod(outside, BACKDROP_W - WIDE_JUNGLE_LEFT);
            }
            if (outside > 0 && mv > WIDE_KEEP_BOTTOM) mv = WIDE_KEEP_BOTTOM;
            sample_bitmap(art, mu * p->view.sx, mv * p->view.sy, sharp);
            sample_bitmap(o->art2, mu / BACKDROP_W * o->art2->w, mv / BACKDROP_H * o->art2->h, soft);
            k = smooth(0.0f, 45.0f, (float)outside);
            dark = 1.0f - 0.6f * smooth(0.0f, 320.0f, (float)outside);
            *d = 0xFF000000u | ((uint32_t)(clamp01((sharp[0] + (soft[0] - sharp[0]) * k) * dark) * 255.0f + 0.5f) << 16) |
                 ((uint32_t)(clamp01((sharp[1] + (soft[1] - sharp[1]) * k) * dark) * 255.0f + 0.5f) << 8) |
                 (uint32_t)(clamp01((sharp[2] + (soft[2] - sharp[2]) * k) * dark) * 255.0f + 0.5f);
        }
    }
}

#define CAPTION_POINTS 12.0
#define TRACK_GREY 107
#define THUMB_GREY 148

static rgb_t grey(int v) { return rgb(v / 255.0f, v / 255.0f, v / 255.0f); }

static void run_fill(const band_t* b, const op_t* o) {
    FOR_PIXELS(b, o, r) put(PIXEL(b, x, y), o->color, o->alpha);
}

/* A solid rectangle at the pixels a canvas rectangle covers. */
static void add_fill(fe_painter_t* p, fe_rect_t canvas, rgb_t color, float alpha) {
    fe_rect_t d = fe_view_rect(&p->view, canvas);
    op_t* o;
    if (fe_rect_empty(d)) return;
    o = op(p, OP_FILL, d.left, d.top, d.right, d.bottom, 0);
    if (!o) return;
    o->color = color;
    o->alpha = alpha;
}

static void picture_source(const fe_widget_t* w, fa_source_t* s) {
    memset(s, 0, sizeof *s);
    s->bits = w->image;
    s->w = w->image_w;
    s->h = w->image_h;
    s->pitch = w->image_pitch;
    s->keyed = w->image_keyed;
    s->key = w->image_key;
    s->hash = w->image_hash;
}

static op_t* add_bitmap(fe_painter_t* p, const fa_bitmap_t* bm, fe_rect_t dest) {
    op_t* o;
    if (!bm) return NULL;
    o = op(p, OP_ART, dest.left, dest.top, dest.right, dest.bottom, 0);
    if (!o) return NULL;
    o->art = bm;
    o->art_x = dest.left;
    o->art_y = dest.top;
    return o;
}

/* The widget's picture with its corner at (x, y) of the canvas, at the game's size. */
static void add_picture(fe_painter_t* p, const fe_widget_t* w, int x, int y) {
    fa_source_t src;
    fe_rect_t d;
    unsigned flags = FA_DEDITHER | (w->image_keyed ? FA_CRISP_EDGE : 0);
    double zoom = w->image_zoom > 0 ? w->image_zoom : 1.0;
    if (!w->image || w->image_w <= 0 || w->image_h <= 0) return;
    picture_source(w, &src);
    if (w->normal_image && (w->state & FE_ST_HOVER) && !(w->state & (FE_ST_PRESSED | FE_ST_DISABLED))) {
        src.normal = w->normal_image;
        src.normal_pitch = w->normal_pitch;
        flags |= FA_HOVER_LIFT;
    }
    d = fe_view_rect(&p->view, fe_rect(x, y, x + (int)floor(w->image_w * zoom + 0.5), y + (int)floor(w->image_h * zoom + 0.5)));
    add_bitmap(p, fa_cache_get16(p->art, &src, NULL, d.right - d.left, d.bottom - d.top, flags), d);
}

static void game_text_style(const fe_painter_t* p, const fe_widget_t* w, text_style_t* st) {
    double u = p->view.sy;
    memset(st, 0, sizeof *st);
    st->role = FE_FONT_UI;
    st->weight = w->weight >= 100 && w->weight <= 900 ? w->weight : FW_MEDIUM;
    st->px = w->text_h * u;
    st->color = rgb_hex(w->color);
    st->flags = w->text_flags;
    st->exact = 1;
    if (w->shadow_offset) {
        st->shadow_dx = w->shadow_offset * u;
        st->shadow_color = rgb_hex(w->shadow_color);
    }
}

#define FIT_INSET 2.5

static void add_label(fe_painter_t* p, const fe_scene_t* s, const fe_widget_t* w) {
    text_style_t st;
    box_t b = box_rect(p, w->rect);
    if (w->filled) add_fill(p, w->rect, rgb_hex(w->fill_color), 1.0f);
    game_text_style(p, w, &st);
    if (w->text_flags & FE_TEXT_FIT) {
        double inset = FIT_INSET * (w->image_zoom > 0 ? w->image_zoom : 1.0) * p->view.sx;
        st.fit = 1;
        b.x0 += inset;
        b.x1 -= inset;
    }
    add_text(p, &st, fe_scene_str(s, w->text), b);
}

/* DrawEdge(EDGE_SUNKEN) around a field: dark outside top and left, light bottom and right, a second softer ring inside. */
static void add_sunken_edge(fe_painter_t* p, fe_rect_t r) {
    for (int ring = 0; ring < 2; ring++) {
        rgb_t dark = ring ? grey(64) : grey(128), light = ring ? grey(212) : grey(255);
        fe_rect_t q = fe_rect_inflate(r, -ring, -ring);
        add_fill(p, fe_rect(q.left, q.top, q.right, q.top + 1), dark, 1.0f);
        add_fill(p, fe_rect(q.left, q.top + 1, q.left + 1, q.bottom), dark, 1.0f);
        add_fill(p, fe_rect(q.right - 1, q.top + 1, q.right, q.bottom), light, 1.0f);
        add_fill(p, fe_rect(q.left + 1, q.bottom - 1, q.right - 1, q.bottom), light, 1.0f);
    }
}

static void run_glyph(const band_t* b, const op_t* o) {
    const pad_glyph_t* g = o->glyph;
    double h = o->y1 - o->y0;
    float aa = (float)(1.0 / h);
    FOR_PIXELS(b, o, r) {
        float u = (float)((x + 0.5 - o->x0) / h), v = (float)((y + 0.5 - o->y0) / h);
        for (int layer = 0; layer < PAD_LAYER_COUNT; layer++) {
            float c = pad_glyph_coverage(g, layer, u, v, aa);
            if (c > 0.0f) put(PIXEL(b, x, y), rgb_hex(g->color[layer]), c * o->alpha);
        }
    }
}

static int prompt_glyph(const fe_prompt_t* prompt, pad_glyph_t* g) {
    char buf[24];
    if (prompt->kind == FE_PROMPT_PAD)
        return pad_glyph_control((jpt_pad_family_t)prompt->family, prompt->control, prompt->dir, prompt->tilt, g);
    if (prompt->kind == FE_PROMPT_KEY) return pad_glyph_key(prompt->vk, jpt_key_label(prompt->vk, buf, sizeof buf), g);
    return 0;
}

/* Text on a glyph, centred on its text point; keys and pills grow to hold it. */
static double glyph_text(fe_painter_t* p, pad_glyph_t* g, double x0, double y0, double h, int emit) {
    int px = (int)floor(g->text_size * h + 0.5), len = (int)strlen(g->text);
    const glyphs_t* t;
    if (!len || px < 4 || !(t = glyphs(p, FE_FONT_UI, px, FW_BOLD, 0, g->text, len))) return g->width;
    if (!emit && (g->shape == PAD_GLYPH_KEY || g->shape == PAD_GLYPH_PILL)) {
        double need = t->advance / h + (g->shape == PAD_GLYPH_KEY ? 0.5 : 0.6), least = g->shape == PAD_GLYPH_KEY ? 1.0 : 1.2;
        g->width = (float)(need > least ? need : least);
        g->text_x = g->width * 0.5f;
    }
    if (emit)
        add_text_line(p, FE_FONT_UI, px, FW_BOLD, 0, g->text, len, floor(x0 + g->text_x * h - t->advance * 0.5 + 0.5),
                      floor(y0 + g->text_y * h - t->line_h * 0.5 + 0.5), rgb_hex(g->text_color), 1.0f, 0, 0, 0, 0);
    return g->width;
}

/* A prompt glyph of height h (pixels) with its corner at x0, y0; returns its width, 0 when there is none. */
static double add_glyph(fe_painter_t* p, const fe_prompt_t* prompt, double x0, double y0, double h) {
    pad_glyph_t* g;
    op_t* o;
    if (p->pad_glyph_count >= MAX_GLYPHS || h < 6) return 0;
    g = &p->pad_glyphs[p->pad_glyph_count];
    if (!prompt_glyph(prompt, g)) return 0;
    glyph_text(p, g, x0, y0, h, 0);
    o = op(p, OP_GLYPH, x0, y0, x0 + g->width * h, y0 + h, 1);
    if (!o) return 0;
    p->pad_glyph_count++;
    o->glyph = g;
    glyph_text(p, g, x0, y0, h, 1);
    return g->width * h;
}

static void add_field(fe_painter_t* p, const fe_scene_t* s, const fe_widget_t* w) {
    if (w->prompt.kind) {
        box_t b = box_rect(p, w->rect);
        double h = (b.y1 - b.y0) * 0.86;
        add_glyph(p, &w->prompt, floor(b.x0 + (b.y1 - b.y0 - h) * 0.5 + p->view.sy * 2.0 + 0.5),
                  floor((b.y0 + b.y1 - h) * 0.5 + 0.5), floor(h + 0.5));
    } else {
        add_label(p, s, w);
    }
    if (w->border) add_sunken_edge(p, w->rect);
}

/* The buttons that work in a menu, in the lower right corner of the screen, laid out from the right. */
static void add_legend(fe_painter_t* p, const fe_scene_t* s) {
    double h = floor(p->view.screen_h * 0.034 + 0.5), margin = h * 0.9, x, y, gap = h * 0.3, space = h * 0.9;
    int px;
    if (s->legend_count <= 0) return;
    if (h < 18) h = 18;
    px = (int)floor(h * 0.56 + 0.5);
    x = p->view.screen_w - margin;
    y = p->view.screen_h - margin - h;
    for (int i = s->legend_count - 1; i >= 0; i--) {
        const char* text = fe_scene_str(s, s->legend_text[i]);
        int len = (int)strlen(text);
        const glyphs_t* t = len ? glyphs(p, FE_FONT_UI, px, FW_BOLD, 0, text, len) : NULL;
        pad_glyph_t probe;
        double label_w = t ? t->advance : 0, glyph_w, ty;
        if (!prompt_glyph(&s->legend[i], &probe)) continue;
        glyph_w = glyph_text(p, &probe, 0, 0, h, 0) * h;
        ty = floor(y + h * 0.5 - (t ? t->line_h : 0) * 0.5 + 0.5);
        x -= label_w;
        if (t) {
            add_text_line(p, FE_FONT_UI, px, FW_BOLD, 0, text, len, floor(x + 0.5) + 2, ty + 2, k_black, 0.75f, F_BLUR, 0, 0, 0);
            add_text_line(p, FE_FONT_UI, px, FW_BOLD, 0, text, len, floor(x + 0.5), ty, rgb(1, 1, 1), 1.0f, 0, 0, 0, 0);
        }
        x -= gap + glyph_w;
        add_glyph(p, &s->legend[i], floor(x + 0.5), floor(y + 0.5), h);
        x -= space;
    }
}

/* CUIEditBox: the text, then a caret one canvas unit wide at its end. */
static void add_edit(fe_painter_t* p, const fe_scene_t* s, const fe_widget_t* w) {
    text_style_t st;
    const char* text = fe_scene_str(s, w->text);
    int len = (int)strlen(text);
    box_t b = box_rect(p, w->rect);
    game_text_style(p, w, &st);
    st.flags |= FE_TEXT_VCENTER;
    add_text(p, &st, text, b);
    if (w->state & FE_ST_CARET) {
        double lh = line_height(p, &st), cx = floor(b.x0 + measure(p, &st, text, len) + 0.5), cw = p->view.sy < 1.0 ? 1.0 : p->view.sy;
        op_t* c = op(p, OP_FILL, cx, (b.y0 + b.y1 - lh) * 0.5, cx + cw, (b.y0 + b.y1 + lh) * 0.5, 0);
        if (c) c->color = rgb_hex(w->color);
    }
}

/* CUIListbox (0x00404470): rows of left-aligned text from the top of the control, the selected row a band of the text
 * colour with the background colour for its text, a scroll column of two greys between the arrow buttons. */
static void add_list(fe_painter_t* p, const fe_scene_t* s, const fe_widget_t* w) {
    int arrow = w->arrow_w > 0 ? w->arrow_w : 16, width = (w->rect.right - w->rect.left) - arrow;
    text_style_t st;
    game_text_style(p, w, &st);
    st.flags = 0;
    for (int r = 0; r < w->rows && r < fe_list_shown(w); r++) {
        int index = w->top + r, top = w->rect.top + r * w->row_h;
        fe_rect_t row = fe_rect(w->rect.left, top, w->rect.left + width, top + w->row_h);
        box_t tb = box_of(p, row.left + 5.0, row.top, row.right - 5.0, row.bottom);
        const char* text = w->first_item + r < s->item_count ? fe_scene_str(s, s->items[w->first_item + r]) : "";
        text_style_t line = st;
        if (index == w->selected) {
            add_fill(p, row, rgb_hex(w->color), 1.0f);
            line.color = rgb_hex(w->selected_color);
            line.shadow_dx = 0;
        }
        add_text(p, &line, text, tb);
    }
    if (!fe_rect_empty(w->track) && w->item_count > w->rows) {
        fe_rect_t column = w->track, groove = fe_rect(column.left, column.top + arrow, column.right, column.bottom - arrow);
        fe_rect_t thumb = fe_list_thumb(column, arrow, w->top, w->rows, w->item_count);
        add_fill(p, groove, grey(TRACK_GREY), 1.0f);
        if (!fe_rect_empty(thumb)) {
            add_fill(p, thumb, grey(THUMB_GREY), 1.0f);
            add_fill(p, fe_rect(thumb.left, thumb.top, thumb.right, thumb.top + 1), grey(255), 1.0f);
            add_fill(p, fe_rect(thumb.left, thumb.top, thumb.left + 1, thumb.bottom), grey(255), 1.0f);
            add_fill(p, fe_rect(thumb.right - 1, thumb.top, thumb.right, thumb.bottom), grey(0), 1.0f);
            add_fill(p, fe_rect(thumb.left, thumb.bottom - 1, thumb.right, thumb.bottom), grey(0), 1.0f);
        }
    }
}

/* A picture of its own (a save's, a level's) fitted into its frame, only its edges cropped. */
static void add_photo(fe_painter_t* p, const fe_scene_t* s, const fe_widget_t* w, int boxed) {
    double src[4], dst[4], fw = w->rect.right - w->rect.left, fh = w->rect.bottom - w->rect.top;
    fe_rect_t d, frame = fe_view_rect(&p->view, w->rect);
    int dw, dh;
    if (boxed) {
        add_fill(p, fe_rect_inflate(w->rect, 4, 4), rgb(0, 0, 0), 0.62f);
        add_fill(p, fe_rect_inflate(w->rect, 1, 1), rgb(0.78f, 0.72f, 0.60f), 0.85f);
    }
    if (!w->image && !w->image32) return;
    fe_photo_fit(w->image_w, w->image_h, fw, fh, src, dst);
    d = fe_view_rect(&p->view, fe_rect((int)floor(w->rect.left + dst[0]), (int)floor(w->rect.top + dst[1]),
                                       (int)ceil(w->rect.left + dst[2]), (int)ceil(w->rect.top + dst[3])));
    dw = d.right - d.left;
    dh = d.bottom - d.top;
    if (dw <= 0 || dh <= 0) return;
    (void)frame;
    if (w->image32) {
        add_bitmap(p, fa_cache_get32(p->art, w->image_hash, w->image32, w->image_w, w->image_h, w->image_pitch, src, dw, dh), d);
    } else {
        fa_source_t source;
        picture_source(w, &source);
        add_bitmap(p, fa_cache_get16(p->art, &source, src, dw, dh, FA_DEDITHER), d);
    }
    if (boxed && w->text > 0) {
        text_style_t st;
        fe_widget_t caption;
        memset(&caption, 0, sizeof caption);
        caption.text_h = (float)CAPTION_POINTS;
        caption.color = 0xFFFFFF;
        caption.text_flags = FE_TEXT_CENTER | FE_TEXT_EXACT;
        caption.shadow_offset = 1;
        caption.shadow_color = 0;
        caption.weight = 500;
        game_text_style(p, &caption, &st);
        add_text(p, &st, fe_scene_str(s, w->text), box_of(p, w->rect.left, w->rect.bottom + 5.0, w->rect.right, w->rect.bottom + 22.0));
    }
}

/* ---- translated labels over the game's pictures */

#define LABEL_SHRINK 0.68     /* one line is made smaller down to this before two lines are tried */
#define LABEL_TWO_LINES 0.62  /* two lines down to this */
#define LABEL_FLOOR 0.55      /* the last resort, never clipped */
#define LABEL_TIGHT 0.03      /* letter spacing (em) a long label falls back to */

typedef struct {
    double scale, spacing;
    int lines;
    int split; /* the byte where the second line starts */
} label_fit_t;

/* The rows of a capital letter's ink in a role's face at px: its top and bottom below the glyph box's top. */
static void cap_rows(fe_painter_t* p, int role, int px, int weight, const char* text, double* top, double* bottom) {
    char sample[2] = { 'H', 0 };
    const glyphs_t* g;
    int first = -1, last = -1;
    for (const unsigned char* c = (const unsigned char*)text; *c; c++)
        if ((*c >= 'A' && *c <= 'Z') || (jpt_l10n_display_codepage() == 1251 && *c >= 0xC0 && *c <= 0xDF)) {
            sample[0] = (char)*c;
            break;
        }
    g = glyphs(p, role, px, weight, 0, sample, 1);
    for (int y = 0; g && y < g->h; y++)
        for (int x = 0; x < g->w; x++)
            if (g->a[y * g->w + x] >= 128) {
                if (first < 0) first = y;
                last = y;
                break;
            }
    if (first < 0) {
        *top = px * 0.25;
        *bottom = px * 0.95;
        return;
    }
    *top = first;
    *bottom = last + 1;
}

static int line_width(fe_painter_t* p, const text_style_t* st, const char* text, int len) { return measure(p, st, text, len); }

/* The space nearest the middle of the text (by width), -1 for none. */
static int middle_space(fe_painter_t* p, const text_style_t* st, const char* text) {
    int len = (int)strlen(text), best = -1, best_w = 0;
    for (int i = 1; i < len - 1; i++) {
        int a, b, w;
        if (text[i] != ' ') continue;
        a = line_width(p, st, text, i);
        b = line_width(p, st, text + i + 1, len - i - 1);
        w = a > b ? a : b;
        if (best < 0 || w < best_w) best = i, best_w = w;
    }
    return best;
}

static label_fit_t fit_spaced(fe_painter_t* p, const text_style_t* st, const char* text, double room_w, double room_h,
                              double cap);

/* How a label fits its room: one line made smaller, else two lines, else smaller still; wide letter spacing is given
 * up before the size. */
static label_fit_t fit_label(fe_painter_t* p, const text_style_t* st, const char* text, double room_w, double room_h,
                             double cap) {
    label_fit_t f = fit_spaced(p, st, text, room_w, room_h, cap);
    if (f.scale < LABEL_SHRINK && st->spacing > LABEL_TIGHT) {
        text_style_t tight = *st;
        label_fit_t g;
        tight.spacing = LABEL_TIGHT;
        g = fit_spaced(p, &tight, text, room_w, room_h, cap);
        if (g.scale > f.scale) f = g;
    }
    return f;
}

static label_fit_t fit_spaced(fe_painter_t* p, const text_style_t* st, const char* text, double room_w, double room_h,
                              double cap) {
    label_fit_t f;
    int len = (int)strlen(text), split = middle_space(p, st, text);
    double one = line_width(p, st, text, len), s1 = one > room_w ? room_w / one : 1.0;
    f.scale = s1;
    f.spacing = st->spacing;
    f.lines = 1;
    f.split = -1;
    if (s1 >= LABEL_SHRINK || split < 0) {
        if (f.scale < LABEL_FLOOR) f.scale = LABEL_FLOOR;
        return f;
    }
    {
        double a = line_width(p, st, text, split), b = line_width(p, st, text + split + 1, len - split - 1);
        double wide = a > b ? a : b, s2 = wide > room_w ? room_w / wide : 1.0, tall = cap * 2.45;
        if (tall * s2 > room_h) s2 = room_h / tall;
        if (s2 >= LABEL_TWO_LINES && s2 > s1) {
            f.scale = s2;
            f.lines = 2;
            f.split = split + 1;
            return f;
        }
    }
    f.scale = s1 < LABEL_FLOOR ? LABEL_FLOOR : s1;
    return f;
}

static void label_line(fe_painter_t* p, const text_style_t* st, const char* text, int len, double cx, double cap_mid,
                       double cap_top, double cap_bottom, int label, int state, rgb_t ink) {
    int px = (int)floor(st->px + 0.5), spacing = (int)floor(st->spacing * px + 0.5);
    const glyphs_t* g = glyphs(p, st->role, px, st->weight, spacing, text, len);
    double x, y, k = (cap_bottom - cap_top) / 10.0;
    if (!g) return;
    x = floor(cx - g->advance * 0.5 + 0.5);
    y = floor(cap_mid - (cap_top + cap_bottom) * 0.5 + g->pad + 0.5);
    if (label == FE_LABEL_ENGRAVED) {
        add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x + k * 0.4, y + k * 0.6,
                      rgb(1.0f, 0.93f, 0.80f), 0.45f, F_BLUR, st->seed, 0, 0);
        add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x - k * 0.3, y - k * 0.3, k_black, 0.35f,
                      F_BLUR, st->seed, 0, 0);
        add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x, y, ink, 0.92f, F_WEAR, st->seed, 0.25,
                      cap_bottom - cap_top);
        return;
    }
    if (state & FE_ST_PRESSED) {
        for (int i = 0; i < 8; i++) {
            double a = i * PI / 4.0;
            add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x + cos(a) * k * 1.4, y + sin(a) * k * 1.4,
                          rgb(1.0f, 0.62f, 0.18f), 0.16f, F_BLUR, st->seed, 0, 0);
        }
    } else {
        add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x, y + k * 0.35, k_black, 0.25f, F_BLUR,
                      st->seed, 0, 0);
    }
    add_text_line(p, st->role, st->px, st->weight, st->spacing, text, len, x, y, ink, 0.95f, F_WEAR, st->seed, 0.22,
                  cap_bottom - cap_top);
}

static rgb_t label_ink(const fe_widget_t* w) {
    if (w->label == FE_LABEL_ENGRAVED) return rgb_hex(w->color);
    if (w->state & FE_ST_DISABLED) return rgb(0.11f, 0.11f, 0.10f);
    if (w->state & FE_ST_PRESSED) return rgb(1.0f, 0.86f, 0.50f);
    if (w->state & FE_ST_HOVER) return rgb(0.86f, 0.15f, 0.08f);
    return rgb(0.05f, 0.05f, 0.045f);
}

double fe_painter_text_width(fe_painter_t* p, int role, int weight, double px, const char* text) {
    text_style_t st;
    if (!p || !text || !*text) return 0.0;
    memset(&st, 0, sizeof st);
    st.role = role;
    st.weight = weight;
    st.px = px;
    return measure(p, &st, text, (int)strlen(text));
}

static void label_style(fe_painter_t* p, int label, const char* text, double cap, text_style_t* st) {
    double top, bottom;
    memset(st, 0, sizeof *st);
    st->role = label == FE_LABEL_ENGRAVED ? FE_FONT_TITLE : FE_FONT_PLAQUE;
    st->weight = label == FE_LABEL_ENGRAVED ? FW_BOLD : FW_NORMAL;
    st->spacing = label == FE_LABEL_ENGRAVED ? 0.14 : 0.05;
    cap_rows(p, st->role, 100, st->weight, text, &top, &bottom);
    st->px = cap * 100.0 / (bottom - top > 1 ? bottom - top : 1);
}

double fe_painter_label_fit(fe_painter_t* p, int label, const char* text, double cap, double room_w, double room_h,
                            int* lines) {
    text_style_t st;
    label_fit_t f;
    if (!p || !text || !*text || cap < 3) return 0.0;
    label_style(p, label, text, cap, &st);
    f = fit_label(p, &st, text, room_w, room_h, cap);
    if (lines) *lines = f.lines;
    return f.scale;
}

/* The label in the face and size of the lettering it replaces, centred where that was and kept inside the room. */
static void add_picture_label(fe_painter_t* p, const fe_scene_t* s, const fe_widget_t* w) {
    const char* text = fe_scene_str(s, w->text);
    box_t letters = box_rect(p, w->label_box), room = box_rect(p, w->label_room);
    text_style_t st;
    label_fit_t f;
    double cap = letters.y1 - letters.y0, top, bottom, cx, cy, half, block;
    if (!*text || cap < 3) return;
    label_style(p, w->label, text, cap, &st);
    st.seed = (uint32_t)w->id * 2654435761u;
    f = fit_label(p, &st, text, room.x1 - room.x0, room.y1 - room.y0, cap);
    st.px *= f.scale;
    st.spacing = f.spacing;
    cap_rows(p, st.role, (int)floor(st.px + 0.5), st.weight, text, &top, &bottom);
    cx = (letters.x0 + letters.x1) * 0.5;
    cy = (letters.y0 + letters.y1) * 0.5;
    block = f.lines == 2 ? (bottom - top) * 2.35 : bottom - top;
    half = block * 0.5;
    if (cy - half < room.y0) cy = room.y0 + half;
    if (cy + half > room.y1) cy = room.y1 - half;
    for (int i = 0; i < f.lines; i++) {
        const char* line = f.lines == 2 && i ? text + f.split : text;
        int len = f.lines == 2 && !i ? f.split - 1 : (int)strlen(line);
        double width = line_width(p, &st, line, len), x = cx, mid = f.lines == 2 ? cy - half + (bottom - top) * (0.5 + 1.35 * i) : cy;
        if (x - width * 0.5 < room.x0) x = room.x0 + width * 0.5;
        if (x + width * 0.5 > room.x1) x = room.x1 - width * 0.5;
        label_line(p, &st, line, len, x, mid, top, bottom, w->label, w->state, label_ink(w));
    }
}

/* The main screen's legal lines, set again in the game's own menu face over the backdrop they were taken out of. */
static void add_footer(fe_painter_t* p, const fe_scene_t* s) {
    const char* text = fe_scene_str(s, s->footer_text);
    box_t b = box_rect(p, s->footer_box);
    const char* nl = strchr(text, '\n');
    text_style_t st;
    double line_h = (b.y1 - b.y0) / 2.0, room_w = b.x1 - b.x0;
    if (!*text || !nl) return;
    memset(&st, 0, sizeof st);
    st.role = FE_FONT_UI;
    st.weight = FW_SEMIBOLD;
    st.px = line_h * 0.82;
    for (int i = 0; i < 2; i++) {
        const char* line = i ? nl + 1 : text;
        int len = i ? (int)strlen(line) : (int)(nl - text);
        text_style_t one = st;
        double width = measure(p, &one, line, len), x, y;
        if (width > room_w && width > 0) one.px *= room_w / width;
        width = measure(p, &one, line, len);
        x = floor((b.x0 + b.x1 - width) * 0.5 + 0.5);
        y = floor(b.y0 + line_h * i + (line_h - line_height(p, &one)) * 0.5 + 0.5);
        add_text_line(p, one.role, one.px, one.weight, 0, line, len, x + p->view.sy * 0.6, y + p->view.sy * 0.6, k_black,
                      0.8f, F_BLUR, 0, 0, 0);
        add_text_line(p, one.role, one.px, one.weight, 0, line, len, x, y, rgb(0.92f, 0.92f, 0.90f), 1.0f, 0, 0, 0, 0);
    }
}

static void add_widget(fe_painter_t* p, const fe_scene_t* s, const fe_window_t* win, const fe_widget_t* w) {
    switch (w->kind) {
    case FE_W_BUTTON:
    case FE_W_CHECK:
    case FE_W_IMAGE:
        if (w->kind == FE_W_IMAGE && w->style == FE_IMAGE_PHOTO) add_photo(p, s, w, win->kind == FE_WND_DIRECT_LOAD);
        else add_picture(p, w, w->rect.left, w->rect.top);
        if (w->label) add_picture_label(p, s, w);
        break;
    case FE_W_SLIDER: add_picture(p, w, w->value - w->image_w / 2, w->rect.top); break;
    case FE_W_LABEL: add_label(p, s, w); break;
    case FE_W_FIELD: add_field(p, s, w); break;
    case FE_W_EDIT: add_edit(p, s, w); break;
    case FE_W_LIST: add_list(p, s, w); break;
    default: break;
    }
}

static int add_main_backdrop(fe_painter_t* p, const fe_scene_t* s, int package) {
    fa_source_t src;
    fe_rect_t d = fe_view_rect(&p->view, fe_rect(0, 0, BACKDROP_W, BACKDROP_H));
    const fa_bitmap_t *art, *soft;
    op_t* o;
    memset(&src, 0, sizeof src);
    src.bits = s->backdrop;
    src.w = BACKDROP_W;
    src.h = BACKDROP_H;
    src.pitch = s->backdrop_pitch;
    src.hash = s->backdrop_hash;
    art = fa_cache_get16(p->art, &src, NULL, d.right - d.left, d.bottom - d.top, FA_DEDITHER);
    if (package) return add_bitmap(p, art, d) != NULL;
    soft = fa_cache_get16(p->art, &src, NULL, BLUR_W, BLUR_H, 0);
    if (!art || !soft) return 0;
    o = op(p, OP_WIDE, 0, 0, p->view.screen_w, p->view.screen_h, 0);
    if (!o) return 0;
    o->art = art;
    o->art2 = soft;
    o->art_x = d.left;
    o->art_y = d.top;
    add_footer(p, s);
    return 1;
}

static int build(fe_painter_t* p, const fe_scene_t* s) {
    int top = s->window_count - 1;
    p->op_count = 0;
    p->pad_glyph_count = 0;
    for (int i = 0; i <= top; i++) {
        const fe_window_t* w = &s->windows[i];
        if (w->kind == FE_WND_MAIN && s->backdrop) {
            p->marking_base = 1;
            if (!add_main_backdrop(p, s, w->package)) return 0;
            p->marking_base = 0;
        }
        if ((i != top && !w->package) || w->kind == FE_WND_GAME) continue;
        if (!w->package && w->kind == FE_WND_DIRECT_LOAD) add_fill(p, fe_rect_inflate(w->rect, 4, 4), rgb(0, 0, 0), 0.62f);
        for (int k = w->first; k < w->first + w->count; k++) add_widget(p, s, w, &s->widgets[k]);
    }
    add_legend(p, s);
    return 1;
}

typedef struct {
    const fe_painter_t* p;
    uint32_t* px;
    long pitch;
    fe_rect_t clip;
    int mode;
#ifdef _WIN32
    volatile LONG* next_row;
#else
    int* next_row;
    pthread_mutex_t* lock;
#endif
} job_t;

enum { RUN_ALL, RUN_BASE, RUN_OVER_BASE };

#define BAND 32

static void run_band(const fe_painter_t* p, uint32_t* px, long pitch, fe_rect_t clip, int mode) {
    band_t b;
    size_t row_bytes = (size_t)(clip.right - clip.left) * 4;
    b.p = p;
    b.px = px;
    b.pitch = pitch;
    b.clip = clip;
    for (int y = clip.top; y < clip.bottom; y++) {
        if (mode == RUN_OVER_BASE) memcpy(px + (long)y * pitch + clip.left, p->base + (long)y * p->base_w + clip.left, row_bytes);
        else memset(px + (long)y * pitch + clip.left, 0, row_bytes);
    }
    for (int i = 0; i < p->op_count; i++) {
        const op_t* o = &p->ops[i];
        if ((mode == RUN_BASE && !o->base) || (mode == RUN_OVER_BASE && o->base)) continue;
        if (!fe_rect_empty(fe_rect_intersect(clip, o->bounds))) run_op(&b, o);
    }
}

#ifdef _WIN32
static DWORD WINAPI worker(LPVOID arg) {
    job_t* j = (job_t*)arg;
    for (;;) {
        LONG top = InterlockedExchangeAdd(j->next_row, BAND);
        fe_rect_t band;
        if (top >= j->clip.bottom) break;
        band = fe_rect(j->clip.left, top, j->clip.right, top + BAND < j->clip.bottom ? top + BAND : j->clip.bottom);
        run_band(j->p, j->px, j->pitch, band, j->mode);
    }
    return 0;
}
#else
static void* worker(void* arg) {
    job_t* j = (job_t*)arg;
    for (;;) {
        int top;
        fe_rect_t band;
        pthread_mutex_lock(j->lock);
        top = *j->next_row;
        *j->next_row += BAND;
        pthread_mutex_unlock(j->lock);
        if (top >= j->clip.bottom) break;
        band = fe_rect(j->clip.left, top, j->clip.right, top + BAND < j->clip.bottom ? top + BAND : j->clip.bottom);
        run_band(j->p, j->px, j->pitch, band, j->mode);
    }
    return NULL;
}
#endif

#ifndef _WIN32
static void execute(const fe_painter_t* p, uint32_t* px, long pitch, fe_rect_t clip, int mode, int threads) {
    pthread_t handles[MAX_THREADS];
    pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    int next = clip.top, started = 0;
    job_t job;
    job.p = p;
    job.px = px;
    job.pitch = pitch;
    job.clip = clip;
    job.mode = mode;
    job.next_row = &next;
    job.lock = &lock;
    if (threads > MAX_THREADS) threads = MAX_THREADS;
    for (int i = 1; i < threads; i++)
        if (pthread_create(&handles[started], NULL, worker, &job) == 0) started++;
    worker(&job);
    for (int i = 0; i < started; i++) pthread_join(handles[i], NULL);
    pthread_mutex_destroy(&lock);
}
#else
static void execute(const fe_painter_t* p, uint32_t* px, long pitch, fe_rect_t clip, int mode, int threads) {
    HANDLE handles[MAX_THREADS];
    volatile LONG next = clip.top;
    job_t job;
    int started = 0;
    job.p = p;
    job.px = px;
    job.pitch = pitch;
    job.clip = clip;
    job.mode = mode;
    job.next_row = &next;
    if (threads > MAX_THREADS) threads = MAX_THREADS;
    for (int i = 1; i < threads; i++) {
        handles[started] = CreateThread(NULL, 64 * 1024, worker, &job, 0, NULL);
        if (handles[started]) started++;
    }
    worker(&job);
    if (started) WaitForMultipleObjects((DWORD)started, handles, TRUE, INFINITE);
    for (int i = 0; i < started; i++) CloseHandle(handles[i]);
}
#endif

static int has_base_ops(const fe_painter_t* p) {
    for (int i = 0; i < p->op_count; i++)
        if (p->ops[i].base) return 1;
    return 0;
}

/* The main screen's art, plank and lettering never change for a screen size: painted once, then copied. */
static int ensure_base(fe_painter_t* p, const fe_scene_t* s, int threads) {
    uint32_t key = fe_hash(0, &s->backdrop_hash, sizeof s->backdrop_hash);
    key = fe_hash(key, &s->backdrop, sizeof s->backdrop);
    key = fe_hash(key, &s->guest_w, 2 * sizeof s->guest_w);
    if (p->base && p->base_valid && p->base_w == s->screen_w && p->base_h == s->screen_h && p->base_key == key) return 1;
    if (!p->base || p->base_w != s->screen_w || p->base_h != s->screen_h) {
        free(p->base);
        p->base = (uint32_t*)malloc(sizeof(uint32_t) * (size_t)s->screen_w * s->screen_h);
        p->base_w = s->screen_w;
        p->base_h = s->screen_h;
    }
    p->base_valid = 0;
    if (!p->base) return 0;
    execute(p, p->base, s->screen_w, fe_rect(0, 0, s->screen_w, s->screen_h), RUN_BASE, threads);
    p->base_key = key;
    p->base_valid = 1;
    return 1;
}

void fe_painter_trim(fe_painter_t* p) {
    if (!p) return;
    fa_cache_clear(p->art);
    free(p->base);
    free(p->up);
    free(p->blur);
    p->base = NULL;
    p->up = NULL;
    p->blur = NULL;
    p->base_valid = 0;
    p->backdrop_src = NULL;
    for (int i = 0; i < GLYPH_CACHE; i++) {
        free(p->glyphs[i].a);
        p->glyphs[i].a = NULL;
    }
}

int fe_paint(fe_painter_t* p, const fe_scene_t* s, uint32_t* pixels, long pitch, fe_rect_t clip, int threads) {
    int mode = RUN_ALL;
    clip = fe_rect_intersect(clip, fe_rect(0, 0, s->screen_w, s->screen_h));
    if (!p || !pixels || s->screen_w <= 0 || s->screen_h <= 0) return 0;
    if (fe_rect_empty(clip)) return 1;
    p->view = fe_view_make_for(s->guest_w, s->guest_h, s->screen_w, s->screen_h);
    fa_cache_begin(p->art);
    if (!build(p, s)) return 0;
    if (has_base_ops(p) && ensure_base(p, s, threads)) mode = RUN_OVER_BASE;
    execute(p, pixels, pitch, clip, mode, threads);
    return 1;
}

static int add_loading_art(fe_painter_t* p, const ld_scene_t* s, const ld_layout_t* l) {
    double src[4], dst[4], w = l->art.right - l->art.left, h = l->art.bottom - l->art.top;
    fe_rect_t d;
    const fa_bitmap_t* bm;
    if (s->fullscreen && s->art32 && s->art_w > 0 && s->art_h > 0) {
        fe_photo_cover(s->art_w, s->art_h, s->screen_w, s->screen_h, src);
        bm = fa_cache_get32(p->art, s->art_key, s->art32, s->art_w, s->art_h, s->art_w, src, s->screen_w, s->screen_h);
        return add_bitmap(p, bm, fe_rect(0, 0, s->screen_w, s->screen_h)) != NULL;
    }
    {
        op_t* o = op(p, OP_FILL, 0, 0, p->view.screen_w, p->view.screen_h, 0);
        if (!o) return 0;
        o->color = k_black;
    }
    if (s->art32) {
        fe_photo_fit(s->art_w, s->art_h, w, h, src, dst);
        d = fe_view_rect(&p->view, fe_rect((int)floor(l->art.left + dst[0]), (int)floor(l->art.top + dst[1]),
                                           (int)ceil(l->art.left + dst[2]), (int)ceil(l->art.top + dst[3])));
        if (d.right <= d.left || d.bottom <= d.top) return 0;
        bm = fa_cache_get32(p->art, s->art_key, s->art32, s->art_w, s->art_h, s->art_w, src, d.right - d.left, d.bottom - d.top);
    } else if (s->art565 && s->art_pitch >= s->art_w) {
        fa_source_t source;
        memset(&source, 0, sizeof source);
        source.bits = s->art565;
        source.w = s->art_w;
        source.h = s->art_h;
        source.pitch = s->art_pitch;
        source.hash = s->art_key;
        d = fe_view_rect(&p->view, l->art);
        if (d.right <= d.left || d.bottom <= d.top) return 0;
        bm = fa_cache_get16(p->art, &source, NULL, d.right - d.left, d.bottom - d.top, FA_DEDITHER);
    } else {
        return s->fullscreen;
    }
    return add_bitmap(p, bm, d) != NULL;
}

static void add_loading_text(fe_painter_t* p, const ld_text_t* t, uint32_t color, const char* text) {
    fe_widget_t w;
    text_style_t st;
    memset(&w, 0, sizeof w);
    w.text_h = (float)t->points;
    w.weight = (uint16_t)t->weight;
    w.color = color;
    w.text_flags = (uint16_t)(t->flags | FE_TEXT_EXACT);
    w.shadow_offset = t->shadow_offset;
    w.shadow_color = t->shadow_color;
    game_text_style(p, &w, &st);
    add_text(p, &st, text, box_rect(p, t->rect));
}

static void add_loading_picture(fe_painter_t* p, fe_rect_t at, const fa_source_t* source) {
    fe_rect_t d = fe_view_rect(&p->view, fe_rect(at.left, at.top, at.left + source->w, at.top + source->h));
    add_bitmap(p, fa_cache_get16(p->art, source, NULL, d.right - d.left, d.bottom - d.top,
                                 FA_DEDITHER | (source->keyed ? FA_CRISP_EDGE : 0)), d);
}

static void add_loading_gauge(fe_painter_t* p, const ld_gauge_t* g, const ld_layout_t* l) {
    fe_rect_t bar = fe_view_rect(&p->view, g->bar);
    int right = ld_fill_right(l, g, g->fraction);
    op_t* o;
    add_loading_text(p, &g->text, g->text_color, g->caption);
    if (g->frame_bits && g->frame_w > 0 && g->frame_h > 0) {
        fa_source_t source;
        memset(&source, 0, sizeof source);
        source.bits = g->frame_bits;
        source.w = g->frame_w;
        source.h = g->frame_h;
        source.pitch = g->frame_pitch;
        source.keyed = g->frame_keyed;
        source.key = g->frame_key;
        source.hash = g->frame_hash;
        add_loading_picture(p, g->frame, &source);
    }
    o = right > bar.left ? op(p, OP_FILL, bar.left, bar.top, right, bar.bottom, 0) : NULL;
    if (o) o->color = rgb_hex(g->color);
}

/* A message the game writes over the screen, on a plaque as the menus' own. */
static void add_message(fe_painter_t* p, const ld_scene_t* s, const ld_layout_t* l) {
    double u = p->view.sy, cx = (l->message.left + l->message.right) * 0.5, w, h = l->message.bottom - l->message.top;
    uint32_t seed = 0x3E55;
    text_style_t st;
    op_t* plate;
    box_t b;
    memset(&st, 0, sizeof st);
    st.role = FE_FONT_PLAQUE;
    st.weight = FW_NORMAL;
    st.px = h * 0.40 * u;
    st.spacing = 0.04;
    st.color = k_ink;
    st.flags = FE_TEXT_CENTER | FE_TEXT_VCENTER;
    st.wear = 0.22;
    st.wear_size = 40.0;
    st.emboss = u * 0.5;
    st.seed = seed;
    st.fit = 1;
    w = measure(p, &st, s->message, (int)strlen(s->message)) / u + 64.0;
    w = clampd(w, 200.0, FE_CANVAS_W - 40.0);
    b = box_of(p, cx - w * 0.5, l->message.top, cx + w * 0.5, l->message.bottom);
    add_shadow(p, b, u * 1.5, u * 3.0, u * 8.0, u * 3.0, 0.7f);
    plate = add_plate(p, b, u * 2.5, u * 3.6, MAT_STEEL, 0, seed);
    make_torn(plate, u * 2.0, u * 8.0, seed);
    for (int corner = 0; corner < 4; corner++)
        if (corner != 2)
            add_rivet(p, corner & 1 ? b.x1 - u * 7.5 : b.x0 + u * 7.5, corner & 2 ? b.y1 - u * 7.5 : b.y0 + u * 7.5, u * 2.4,
                      MAT_STEEL, seed + 1 + (uint32_t)corner, 1.0f);
    add_text(p, &st, s->message, box_of(p, cx - w * 0.5 + 18.0, l->message.top, cx + w * 0.5 - 18.0, l->message.bottom));
}

int fe_paint_loading(fe_painter_t* p, const ld_scene_t* s, uint32_t* pixels, long pitch, fe_rect_t clip, int threads) {
    ld_layout_t l;
    if (!p || !s || !pixels || s->screen_w <= 0 || s->screen_h <= 0 || s->kind == LD_SCENE_NONE) return 0;
    clip = fe_rect_intersect(clip, fe_rect(0, 0, s->screen_w, s->screen_h));
    if (fe_rect_empty(clip)) return 1;
    ld_layout_scene(&l, s);
    p->view = l.view;
    p->op_count = 0;
    p->marking_base = 0;
    p->clipping = 0;
    fa_cache_begin(p->art);
    if (s->kind == LD_SCENE_LOADER) {
        if (!add_loading_art(p, s, &l)) return 0;
        for (int i = 0; i < s->picture_count; i++) {
            const ld_picture_t* art = &s->pictures[i];
            fa_source_t source = {0};
            source.bits = art->bits;
            source.w = art->w;
            source.h = art->h;
            source.pitch = art->pitch;
            source.hash = art->hash;
            source.keyed = art->keyed;
            source.key = art->bits[0];
            add_loading_picture(p, art->rect, &source);
        }
        for (int i = 0; i < s->gauge_count; i++) add_loading_gauge(p, &s->gauges[i], &l);
        for (int i = 0; i < s->note_count; i++) add_loading_text(p, &s->note_text[i], s->note_colors[i], s->notes[i]);
    } else if (s->message[0]) {
        add_message(p, s, &l);
    }
    execute(p, pixels, pitch, clip, RUN_ALL, threads);
    return 1;
}

static const double k_arrow[][2] = { { 0, 0 }, { 0, 15.5 }, { 3.7, 12.1 }, { 6.3, 18.0 }, { 8.7, 16.9 }, { 6.1, 11.3 }, { 10.9, 11.3 } };
#define ARROW_POINTS (int)(sizeof k_arrow / sizeof k_arrow[0])
#define CURSOR_SHARE 0.62

int fe_cursor_size(double scale) { return (int)ceil(21.0 * scale * CURSOR_SHARE) + 6; }

static double arrow_distance(double x, double y, double k, int* inside) {
    double best = 1e9;
    int crossings = 0;
    for (int i = 0, j = ARROW_POINTS - 1; i < ARROW_POINTS; j = i++) {
        double ax = k_arrow[j][0] * k, ay = k_arrow[j][1] * k, bx = k_arrow[i][0] * k, by = k_arrow[i][1] * k;
        double d = segment_distance(x, y, ax, ay, bx, by);
        if (d < best) best = d;
        if ((ay > y) != (by > y) && x < (bx - ax) * (y - ay) / (by - ay) + ax) crossings++;
    }
    *inside = crossings & 1;
    return best;
}

void fe_paint_cursor(double scale_, uint32_t* pixels, int size, int* hot_x, int* hot_y) {
    double k = scale_ * CURSOR_SHARE, outline = k * 0.16 > 1.2 ? k * 0.16 : 1.2, ox = 2.0 + outline, oy = 2.0 + outline;
    memset(pixels, 0, sizeof(uint32_t) * (size_t)size * size);
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int inside, sin_;
            double px = x + 0.5 - ox, py = y + 0.5 - oy;
            double d = arrow_distance(px, py, k, &inside), sd = arrow_distance(px - k * 0.9, py - k * 1.2, k, &sin_);
            float shadow = sin_ ? 1.0f : 1.0f - smooth(0.0f, (float)(k * 1.2), (float)sd);
            float fill = inside ? clamp01((float)(d - outline + 0.5)) : 0.0f;
            float body = inside ? 1.0f : clamp01((float)(outline + 0.5 - d));
            rgb_t c = mix(k_bone, rgb(0.72f, 0.66f, 0.56f), clamp01((float)(py / (18.0 * k))));
            uint32_t* d32 = pixels + (long)y * size + x;
            put(d32, k_black, shadow * 0.4f);
            put(d32, rgb(0.07f, 0.05f, 0.03f), body);
            put(d32, c, fill);
        }
    *hot_x = (int)floor(ox);
    *hot_y = (int)floor(oy);
}
