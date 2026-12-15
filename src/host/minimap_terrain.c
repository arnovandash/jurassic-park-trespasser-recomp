#include "minimap_terrain.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "jpt_custom_level.h"
#include "jpt_compat.h"
#include "jpt_fs.h"
#include "jpt_groff.h"
#include "jpt_hash.h"
#include "jpt_level_session.h"
#include "jpt_level_world.h"
#include "jpt_picture.h"

void host_log(const char* tag, const char* fmt, ...);

#define TERRAIN_TEXTURES_MAX 256
#define TERRAIN_TEXTURE_SIDE 128
#define TERRAIN_SWAP_MAX (160u << 20)
#define TERRAIN_PID_MAX (32u << 20)
#define TERRAIN_CACHE_MAX (32u << 20)
#define TERRAIN_CACHE_HEAD 96
#define TERRAIN_CACHE_MAGIC 0x314D4D54u /* "MMT1" */
#define TERRAIN_SAMPLES 2
#define TERRAIN_SUBPIXELS (TERRAIN_SAMPLES * TERRAIN_SAMPLES)
#define TERRAIN_STRIP 16
#define TERRAIN_TRIANGLES_MAX 500000u
#define TERRAIN_EPSILON 1e-7f
#define TERRAIN_GAP_MAX_CELLS 150
#define MM_KIND_NONE 0

typedef struct {
    uint8_t* rgba;
    int width, height;
    unsigned contributor;
} terrain_texture_t;

typedef struct {
    uint64_t key;
    terrain_texture_t texture;
} terrain_cached_texture_t;

typedef struct {
    jpt_groff_surface_t surface;
    char texhw[JPT_PATH_MAX];
} terrain_material_t;

typedef struct {
    unsigned index;
    int height;
    terrain_material_t* materials;
    unsigned material_count;
} terrain_layer_t;

typedef struct {
    terrain_layer_t* layers;
    int layer_count, layer_cap;
    terrain_material_t base;
    int has_base;
} terrain_model_t;

typedef struct {
    terrain_cached_texture_t items[TERRAIN_TEXTURES_MAX];
    int count, materials, missing;
    int native_size;
    size_t decoded_bytes;
    uint32_t palette[256];
    unsigned colours;
} terrain_textures_t;

typedef struct {
    int enabled, review, max_side;
    char cache_dir[JPT_PATH_MAX];
    char level[64];
    minimap_terrain_t terrain;
    unsigned serial;
    char pending_path[JPT_PATH_MAX];
    uint8_t* pending_bytes;
    size_t pending_size;
    unsigned pending_generation;
} terrain_state_t;

static terrain_state_t T;

static float clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static double clamp01d(double v) { return v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v; }

static const char* file_name(const char* path) {
    const char *slash = strrchr(path, '/'), *back = strrchr(path, '\\');
    if (!slash || (back && back > slash)) slash = back;
    return slash ? slash + 1 : path;
}

static int same_name(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char x = *a++, y = *b++;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
    }
    return *a == *b;
}

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static float befloat(const uint8_t* p) {
    const uint32_t bits = be32(p);
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static uint64_t fnv64(uint64_t h, const void* data, size_t size) {
    const uint8_t* p = (const uint8_t*)data;
    while (size--) h = (h ^ *p++) * 1099511628211ull;
    return h;
}

static uint64_t fnv64_text(uint64_t h, const char* text) {
    if (!text) return fnv64(h, "\0", 1);
    while (*text) {
        char c = *text++;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        h = fnv64(h, &c, 1);
    }
    return fnv64(h, "\0", 1);
}

static uint8_t* read_file(const char* path, size_t limit, size_t* size) {
    uint64_t length = 0;
    jpt_fs_file_t* f = path ? jpt_fs_open_read(path, &length) : NULL;
    uint8_t* bytes = f && length && length <= limit ? (uint8_t*)malloc((size_t)length) : NULL;
    if (bytes && !jpt_fs_read_at(f, 0, bytes, (size_t)length)) {
        free(bytes);
        bytes = NULL;
    }
    if (f) jpt_fs_close(f);
    *size = bytes ? (size_t)length : 0;
    return bytes;
}

static uint8_t* expand_spz(const uint8_t* data, size_t size, size_t* out_size) {
    const uint32_t want = size >= 4 ? le32(data) : 0;
    uint8_t ring[4096], *out;
    size_t pos = 0, at = 4, r = 4096 - 18;
    uint32_t flags = 0;
    if (!want || want > TERRAIN_SWAP_MAX || !(out = (uint8_t*)malloc(want))) return NULL;
    memset(ring, 0, sizeof ring);
    while (at < size && pos < want) {
        flags >>= 1;
        if ((flags & 0x100u) == 0) {
            if (at >= size) break;
            flags = data[at++] | 0xFF00u;
        }
        if (flags & 1u) {
            uint8_t c;
            if (at >= size) break;
            c = data[at++];
            out[pos++] = c;
            ring[r] = c;
            r = (r + 1) & 4095;
        } else {
            uint32_t source, length;
            if (at + 1 >= size) break;
            source = data[at] | ((uint32_t)data[at + 1] & 0xF0u) << 4;
            length = (data[at + 1] & 0x0Fu) + 3u;
            at += 2;
            for (uint32_t k = 0; k < length && pos < want; k++) {
                const uint8_t c = ring[(source + k) & 4095];
                out[pos++] = c;
                ring[r] = c;
                r = (r + 1) & 4095;
            }
        }
    }
    if (pos != want) {
        free(out);
        return NULL;
    }
    *out_size = pos;
    return out;
}

static int terrain_root(const char* path, minimap_terrain_source_t* source) {
    uint8_t head[0x32];
    jpt_fs_file_t* f;
    uint64_t size = 0;
    int ok = 0;
    f = path ? jpt_fs_open_read(path, &size) : NULL;
    if (f && size >= sizeof head && jpt_fs_read_at(f, 0, head, sizeof head) && head[2] == 0xE9 && head[3] == 0x03) {
        const float x = befloat(head + 0x22), y = befloat(head + 0x26), w = befloat(head + 0x2A), h = befloat(head + 0x2E);
        if (isfinite(x) && isfinite(y) && isfinite(w) && isfinite(h) && w > 0.0f && h > 0.0f && w < 100000.0f && h < 100000.0f) {
            source->has_root = 1;
            source->root_min_x = x;
            source->root_min_y = y;
            source->root_max_x = x + w;
            source->root_max_y = y + h;
            ok = 1;
        }
    }
    if (f) jpt_fs_close(f);
    return ok;
}

static int resolve_data(const char* name, char* out, size_t cap, int* in_package) {
    if (jpt_custom_level_find(name, out, cap)) {
        if (in_package) *in_package = 1;
        return 1;
    }
    if (jpt_custom_level_game_file(name, out, cap)) {
        if (in_package) *in_package = 0;
        return 1;
    }
    return 0;
}

static int resolve_swap(const char* pid_name, char* out, size_t cap) {
    static const char* const extensions[] = { ".spz", ".spp", ".swp" };
    const size_t stem = strlen(pid_name) - 4;
    int overlay = 0;
    for (unsigned i = 0; i < sizeof extensions / sizeof extensions[0]; i++) {
        char name[JPT_CUSTOM_LEVEL_PATH_MAX];
        if ((size_t)snprintf(name, sizeof name, "%.*s%s", (int)stem, pid_name, extensions[i]) >= sizeof name) break;
        if (jpt_custom_level_find(name, out, cap)) {
            overlay = 1;
            if (jpt_fs_exists(out)) return 1;
        }
    }
    for (unsigned i = 0; !overlay && i < sizeof extensions / sizeof extensions[0]; i++) {
        char name[JPT_CUSTOM_LEVEL_PATH_MAX];
        if ((size_t)snprintf(name, sizeof name, "%.*s%s", (int)stem, pid_name, extensions[i]) >= sizeof name) break;
        if (jpt_custom_level_game_file(name, out, cap)) return 1;
    }
    out[0] = 0;
    return 0;
}

static int64_t now_ms(void) {
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

static terrain_texture_t* texture_at(terrain_textures_t* textures, uint64_t key) {
    for (int i = 0; i < textures->count; i++)
        if (textures->items[i].key == key) return &textures->items[i].texture;
    return NULL;
}

static void texture_free(terrain_texture_t* t) {
    free(t->rgba);
    t->rgba = NULL;
    t->width = t->height = 0;
}

static int downsample(const uint8_t* rgba, int width, int height, int alpha, terrain_texture_t* out) {
    const int longest = width > height ? width : height;
    const int scale = longest > TERRAIN_TEXTURE_SIDE ? (longest + TERRAIN_TEXTURE_SIDE - 1) / TERRAIN_TEXTURE_SIDE : 1;
    const int dw = width / scale > 0 ? width / scale : 1;
    const int dh = height / scale > 0 ? height / scale : 1;
    uint8_t* pixels = (uint8_t*)malloc((size_t)dw * (size_t)dh * 4u);
    if (!pixels) return 0;
    for (int y = 0; y < dh; y++) {
        const int y0 = (int)((int64_t)y * height / dh), y1 = (int)((int64_t)(y + 1) * height / dh);
        for (int x = 0; x < dw; x++) {
            const int x0 = (int)((int64_t)x * width / dw), x1 = (int)((int64_t)(x + 1) * width / dw);
            double sum_a = 0.0, sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
            for (int sy = y0; sy < (y1 > y0 ? y1 : y0 + 1); sy++)
                for (int sx = x0; sx < (x1 > x0 ? x1 : x0 + 1); sx++) {
                    const uint8_t* p = rgba + ((size_t)sy * width + sx) * 4u;
                    const double a = alpha ? p[3] / 255.0 : 1.0;
                    sum_a += a;
                    sum_r += p[0] / 255.0 * a;
                    sum_g += p[1] / 255.0 * a;
                    sum_b += p[2] / 255.0 * a;
                }
            {
                uint8_t* q = pixels + ((size_t)y * dw + x) * 4u;
                const double a = sum_a > 0.0 ? sum_a : 0.0;
                q[0] = (uint8_t)(a > 0.0 ? clamp01d(sum_r / a) * 255.0 + 0.5 : 0.0);
                q[1] = (uint8_t)(a > 0.0 ? clamp01d(sum_g / a) * 255.0 + 0.5 : 0.0);
                q[2] = (uint8_t)(a > 0.0 ? clamp01d(sum_b / a) * 255.0 + 0.5 : 0.0);
                q[3] = (uint8_t)(clamp01d(a / (double)((x1 > x0 ? x1 - x0 : 1) * (y1 > y0 ? y1 - y0 : 1))) * 255.0 + 0.5);
            }
        }
    }
    out->rgba = pixels;
    out->width = dw;
    out->height = dh;
    return 1;
}

static int decode_texture(const jpt_texture_set_t* set, const jpt_texture_entry_t* entry, const uint8_t* swp, size_t swp_size,
                          int opaque, int native_size, terrain_texture_t* out) {
    uint32_t palette[256];
    unsigned palette_count = 0, width, height, pitch;
    uint8_t* rgba;
    const int indexed = entry->depth == 8 ||
                        (entry->depth == 16 && entry->bump != 0 && entry->palette != 0xFFFFFFFFu);
    const unsigned bpp = entry->depth == 16 ? 2 : 1;
    if ((!indexed && entry->depth != 16) || !swp ||
        entry->width < 1 || entry->height < 1 || entry->width > 2048 || entry->height > 2048) return 0;
    width = entry->width;
    height = entry->height;
    pitch = entry->pitch;
    if (pitch < width * bpp || (uint64_t)entry->offset + (uint64_t)(height - 1) * pitch + width * bpp > swp_size) return 0;
    if (indexed && (!jpt_texture_set_palette(set, entry->palette, palette, 256, &palette_count) || !palette_count))
        return 0;
    rgba = (uint8_t*)malloc((size_t)width * height * 4u);
    if (!rgba) return 0;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t* row = swp + entry->offset + (size_t)y * pitch;
        for (uint32_t x = 0; x < width; x++) {
            const uint32_t pixel = bpp == 1 ? row[x] : (uint32_t)row[2 * x] | (uint32_t)row[2 * x + 1] << 8;
            uint8_t* p = rgba + ((size_t)y * width + x) * 4u;
            if (indexed) {
                const uint32_t index = bpp == 1 ? pixel : pixel >> 10;
                if (index >= palette_count) {
                    free(rgba);
                    return 0;
                }
                const uint32_t colour = palette[index];
                p[0] = (uint8_t)(colour >> 16);
                p[1] = (uint8_t)(colour >> 8);
                p[2] = (uint8_t)colour;
                p[3] = (!opaque && entry->transparent && index == 0) ? 0 : 255;
            } else {
                p[0] = (uint8_t)(((pixel >> 8) & 15u) * 17);
                p[1] = (uint8_t)(((pixel >> 4) & 15u) * 17);
                p[2] = (uint8_t)((pixel & 15u) * 17);
                p[3] = !opaque && entry->transparent ? (uint8_t)((pixel >> 12) * 17) : 255;
            }
        }
    }
    if (native_size) {
        out->rgba = rgba;
        out->width = (int)width;
        out->height = (int)height;
        return 1;
    }
    if (!downsample(rgba, (int)width, (int)height, opaque ? 0 : entry->transparent != 0, out)) {
        free(rgba);
        return 0;
    }
    free(rgba);
    return 1;
}

static int load_picture_texture(const char* path, int opaque, terrain_texture_t* out) {
    jpt_picture_t picture;
    if (!path || !jpt_picture_load(path, &picture) || !picture.width || !picture.height) return 0;
    for (size_t i = 0, pixels = (size_t)picture.width * picture.height; i < pixels; i++) {
        uint8_t* pixel = picture.bgra + i * 4;
        const uint8_t blue = pixel[0];
        pixel[0] = pixel[2];
        pixel[2] = blue;
    }
    if (!downsample(picture.bgra, (int)picture.width, (int)picture.height, opaque ? 0 : picture.has_alpha, out)) {
        jpt_picture_free(&picture);
        return 0;
    }
    jpt_picture_free(&picture);
    return 1;
}

static terrain_texture_t* texture_get(terrain_textures_t* textures, const jpt_texture_set_t* set, const uint8_t* swp, size_t swp_size,
                                      const terrain_material_t* material, int opaque) {
    const uint64_t key = (uint64_t)material->surface.hash | (opaque ? 1ull << 32 : 0);
    terrain_cached_texture_t* item;
    terrain_texture_t* found = texture_at(textures, key);
    if (found) return found->rgba ? found : NULL;
    if (textures->count == TERRAIN_TEXTURES_MAX) {
        if (textures->native_size) ++textures->missing;
        return NULL;
    }
    item = &textures->items[textures->count++];
    item->key = key;
    memset(&item->texture, 0, sizeof item->texture);
    item->texture.contributor = (unsigned)textures->count;
    {
        jpt_texture_entry_t entry;
        if (set && jpt_texture_set_entry(set, material->surface.hash, &entry) &&
            (!textures->native_size || (uint64_t)entry.width * entry.height * 4u <= TERRAIN_SWAP_MAX - textures->decoded_bytes) &&
            decode_texture(set, &entry, swp, swp_size, opaque, textures->native_size, &item->texture)) {
            if (textures->native_size) textures->decoded_bytes += (size_t)entry.width * entry.height * 4u;
            if (textures->native_size && entry.depth == 8 && textures->colours != 256)
                jpt_texture_set_palette(set, entry.palette, textures->palette, 256, &textures->colours);
            textures->materials++;
            return &item->texture;
        }
    }
    if (material->texhw[0] && load_picture_texture(material->texhw, opaque, &item->texture)) {
        textures->materials++;
        return &item->texture;
    }
    textures->missing++;
    return NULL;
}

static uint32_t sample_texture(const terrain_texture_t* texture, float u, float v, int wrap) {
    if (wrap) {
        u -= floorf(u);
        v -= floorf(v);
    }
    const int x = (int)(u * texture->width);
    const int y = (int)(v * texture->height);
    const uint8_t* p = texture->rgba + ((size_t)(y < texture->height ? y : texture->height - 1) * texture->width +
                                        (x < texture->width ? x : texture->width - 1)) * 4;
    return (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

static void fill_enclosed_gaps(uint8_t* kind, int cols, int rows) {
    const size_t count = (size_t)cols * rows;
    uint8_t* seen = (uint8_t*)calloc(count, 1);
    int* queue = (int*)malloc(count * sizeof *queue);
    if (!seen || !queue) {
        free(seen);
        free(queue);
        return;
    }
    for (size_t start = 0; start < count; start++) {
        size_t head = 0, tail = 0;
        int open = 0;
        if (kind[start] != MM_KIND_NONE || seen[start]) continue;
        seen[start] = 1;
        queue[tail++] = (int)start;
        while (head < tail) {
            const int i = queue[head++], c = i % cols, r = i / cols;
            const int next[4] = { c > 0 ? i - 1 : -1, c < cols - 1 ? i + 1 : -1, r > 0 ? i - cols : -1, r < rows - 1 ? i + cols : -1 };
            if (!c || !r || c == cols - 1 || r == rows - 1) open = 1;
            for (int k = 0; k < 4; k++) {
                if (next[k] < 0) continue;
                if (kind[next[k]] == MM_KIND_WATER) open = 1;
                else if (kind[next[k]] == MM_KIND_NONE && !seen[next[k]]) seen[next[k]] = 1, queue[tail++] = next[k];
            }
        }
        if (!open && tail <= TERRAIN_GAP_MAX_CELLS)
            for (size_t k = 0; k < tail; k++) kind[queue[k]] = MM_KIND_LAND;
    }
    free(seen);
    free(queue);
}

static float* land_field(const minimap_level_map_t* map) {
    const size_t count = (size_t)map->cols * map->rows;
    float* a = (float*)calloc(count, sizeof *a);
    float* b = (float*)calloc(count, sizeof *b);
    uint8_t* kind = (uint8_t*)calloc(count, 1);
    if (!a || !b || !kind) {
        free(a);
        free(b);
        free(kind);
        return NULL;
    }
    for (int i = 0; i < map->count; i++) {
        const minimap_run_t* run = &map->runs[i];
        if (run->row >= map->rows || (run->kind != MM_KIND_LAND && run->kind != MM_KIND_WATER)) continue;
        /* A water surface hides the ground under it on the minimap, so the terrain raster stops at the shoreline. */
        for (int c = run->start; c < run->start + run->len && c < map->cols; c++) kind[(size_t)run->row * map->cols + c] = (uint8_t)run->kind;
    }
    fill_enclosed_gaps(kind, map->cols, map->rows);
    for (size_t i = 0; i < count; i++) a[i] = kind[i] == MM_KIND_LAND ? 1.0f : 0.0f;
    free(kind);
    for (int r = 0; r < map->rows; r++)
        for (int c = 0; c < map->cols; c++) {
            const int i = r * map->cols + c;
            const float before = c > 0 ? a[i - 1] : 0.0f, after = c < map->cols - 1 ? a[i + 1] : 0.0f;
            b[i] = 0.25f * before + 0.5f * a[i] + 0.25f * after;
        }
    for (int r = 0; r < map->rows; r++)
        for (int c = 0; c < map->cols; c++) {
            const int i = r * map->cols + c;
            const float before = r > 0 ? b[i - map->cols] : 0.0f, after = r < map->rows - 1 ? b[i + map->cols] : 0.0f;
            a[i] = 0.25f * before + 0.5f * b[i] + 0.25f * after;
        }
    free(b);
    return a;
}

static float land_alpha(float field) { return clamp01((field - 0.25f) * 2.0f); }

static uint8_t* alpha_grid(const minimap_bounds_t* b, const minimap_level_map_t* map, const float* field, int cols, int rows) {
    uint8_t* alpha = (uint8_t*)calloc((size_t)cols * rows, 1);
    const float span_x = b->max_x - b->min_x, span_y = b->max_y - b->min_y;
    if (!alpha || !(span_x > 0.0f) || !(span_y > 0.0f)) {
        free(alpha);
        return NULL;
    }
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
            const float x = b->min_x + ((float)c + 0.5f) * span_x / (float)cols;
            const float y = b->max_y - ((float)r + 0.5f) * span_y / (float)rows;
            const float gx = (x - b->min_x) / span_x * (float)map->cols - 0.5f;
            const float gy = (b->max_y - y) / span_y * (float)map->rows - 0.5f;
            int x0 = (int)floorf(gx), y0 = (int)floorf(gy);
            const float fx = gx - x0, fy = gy - y0;
            int x1 = x0 + 1, y1 = y0 + 1;
            float f;
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 < 0) x1 = 0;
            if (y1 < 0) y1 = 0;
            if (x0 >= map->cols) x0 = map->cols - 1;
            if (y0 >= map->rows) y0 = map->rows - 1;
            if (x1 >= map->cols) x1 = map->cols - 1;
            if (y1 >= map->rows) y1 = map->rows - 1;
            f = field[(size_t)y0 * map->cols + x0] * (1.0f - fx) * (1.0f - fy) +
                field[(size_t)y0 * map->cols + x1] * fx * (1.0f - fy) +
                field[(size_t)y1 * map->cols + x0] * (1.0f - fx) * fy +
                field[(size_t)y1 * map->cols + x1] * fx * fy;
            alpha[(size_t)r * cols + c] = (uint8_t)(land_alpha(f) * 255.0f + 0.5f);
        }
    return alpha;
}

typedef struct {
    jpt_groff_terrain_triangle_t triangle;
    const terrain_texture_t* texture;
    int c0, c1, r0, r1;
} terrain_draw_t;

typedef struct {
    uint32_t* pixels;
    uint32_t* marks;
    int first_row, end_row;
} terrain_strip_t;

static unsigned quantize(float value) { return (unsigned)(255.0f * value + 0.5f); }

static unsigned composite_under(uint32_t* dst, uint32_t src) {
    const unsigned a = ((src >> 24) * (255u - (*dst >> 24)) + 127u) / 255u;
    if (!a) return 0;
    *dst += (a << 24) | (((a * ((src >> 16) & 255u) + 127u) / 255u) << 16) |
            (((a * ((src >> 8) & 255u) + 127u) / 255u) << 8) | ((a * (src & 255u) + 127u) / 255u);
    return a;
}

static void paint_sample(minimap_terrain_t* out, terrain_strip_t* strip, size_t index, uint32_t colour,
                         unsigned contributor, uint8_t mask) {
    const unsigned weight = composite_under(&strip->pixels[index], colour);
    if (strip->marks && weight) {
        out->contributions[contributor - 1].cells += (double)(weight * mask);
        if (weight > strip->marks[index] >> 16) strip->marks[index] = (weight << 16) | contributor;
    }
}

static int triangle_uv(float px, float py, const jpt_groff_terrain_triangle_t* t, float inv, float* u, float* v) {
    const float l0 = ((t->y[1] - t->y[2]) * (px - t->x[2]) + (t->x[2] - t->x[1]) * (py - t->y[2])) * inv;
    const float l1 = ((t->y[2] - t->y[0]) * (px - t->x[2]) + (t->x[0] - t->x[2]) * (py - t->y[2])) * inv;
    const float l2 = 1.0f - l0 - l1;
    if (l0 < 0.0f || l1 < 0.0f || l2 < 0.0f) return 0;
    // Only one triangle owns a shared edge.
    if (l0 == 0.0f || l1 == 0.0f || l2 == 0.0f) {
        const float weights[] = { l0, l1, l2 };
        for (int k = 0; k < 3; k++) {
            if (weights[k] != 0.0f) continue;
            const int a = (k + (inv > 0.0f ? 1 : 2)) % 3, b = (k + (inv > 0.0f ? 2 : 1)) % 3;
            if (t->y[a] > t->y[b] || (t->y[a] == t->y[b] && t->x[a] > t->x[b])) return 0;
        }
    }
    *u = l0 * t->u[0] + l1 * t->u[1] + l2 * t->u[2];
    *v = l0 * t->v[0] + l1 * t->v[1] + l2 * t->v[2];
    return isfinite(*u) && isfinite(*v);
}

static int finite_triangle(const jpt_groff_terrain_triangle_t* t) {
    for (int i = 0; i < 3; i++)
        if (!isfinite(t->x[i]) || !isfinite(t->y[i]) || !isfinite(t->u[i]) || !isfinite(t->v[i])) return 0;
    return 1;
}

static int draw_bounds(terrain_draw_t* draw, const minimap_terrain_t* out, float cw, float ch) {
    const jpt_groff_terrain_triangle_t* t = &draw->triangle;
    if (!finite_triangle(t)) return 0;
    const float min_x = fminf(fminf(t->x[0], t->x[1]), t->x[2]), max_x = fmaxf(fmaxf(t->x[0], t->x[1]), t->x[2]);
    const float min_y = fminf(fminf(t->y[0], t->y[1]), t->y[2]), max_y = fmaxf(fmaxf(t->y[0], t->y[1]), t->y[2]);
    if (min_x >= out->max_x || max_x <= out->min_x || min_y >= out->max_y || max_y <= out->min_y) return 0;
    draw->c0 = (int)((fmaxf(min_x, out->min_x) - out->min_x) / cw);
    draw->c1 = (int)fminf(ceilf((max_x - out->min_x) / cw), (float)out->cols);
    draw->r0 = (int)((out->max_y - fminf(max_y, out->max_y)) / ch);
    draw->r1 = (int)fminf(ceilf((out->max_y - min_y) / ch), (float)out->rows);
    return draw->c0 < draw->c1 && draw->r0 < draw->r1;
}

static void raster_triangle(minimap_terrain_t* out, const terrain_draw_t* draw, terrain_strip_t* strip,
                            float cw, float ch, const uint8_t* alpha) {
    const jpt_groff_terrain_triangle_t* t = &draw->triangle;
    const float d = (t->y[1] - t->y[2]) * (t->x[0] - t->x[2]) + (t->x[2] - t->x[1]) * (t->y[0] - t->y[2]);
    if (!isfinite(d) || fabsf(d) < TERRAIN_EPSILON) return;
    const float inv = 1.0f / d;
    const int r0 = draw->r0 > strip->first_row ? draw->r0 : strip->first_row;
    const int r1 = draw->r1 < strip->end_row ? draw->r1 : strip->end_row;
    for (int r = r0; r < r1; r++)
        for (int c = draw->c0; c < draw->c1; c++) {
            const uint8_t mask = alpha[(size_t)r * out->cols + c];
            if (!mask) continue;
            const size_t pixel = ((size_t)(r - strip->first_row) * out->cols + c) * TERRAIN_SUBPIXELS;
            for (int sy = 0; sy < TERRAIN_SAMPLES; sy++)
                for (int sx = 0; sx < TERRAIN_SAMPLES; sx++) {
                    const size_t index = pixel + sy * TERRAIN_SAMPLES + sx;
                    if (strip->pixels[index] >> 24 == 255u) continue;
                    const float x = out->min_x + ((float)c + ((float)sx + 0.5f) / TERRAIN_SAMPLES) * cw;
                    const float y = out->max_y - ((float)r + ((float)sy + 0.5f) / TERRAIN_SAMPLES) * ch;
                    float u, v;
                    if (triangle_uv(x, y, t, inv, &u, &v))
                        paint_sample(out, strip, index, sample_texture(draw->texture, u, v, 1), draw->texture->contributor, mask);
                }
        }
}

static int layer_compare(const void* a, const void* b) {
    const terrain_layer_t* x = (const terrain_layer_t*)a, *y = (const terrain_layer_t*)b;
    if (x->height != y->height) return x->height < y->height ? -1 : 1;
    return x->index < y->index ? -1 : x->index > y->index;
}

static void model_free(terrain_model_t* model) {
    for (int i = 0; i < model->layer_count; i++) free(model->layers[i].materials);
    free(model->layers);
    memset(model, 0, sizeof *model);
}

static int material_surfaces(const jpt_groff_t* world, unsigned index, terrain_material_t** out, unsigned* count) {
    jpt_groff_surface_t surfaces[32];
    unsigned n = 0;
    *out = NULL;
    *count = 0;
    if (!jpt_groff_object_surfaces(world, index, surfaces, 32, &n) || !n) return 0;
    *out = (terrain_material_t*)calloc(n, sizeof **out);
    if (!*out) return 0;
    for (unsigned i = 0; i < n; i++) (*out)[i].surface = surfaces[i];
    *count = n;
    return 1;
}

static int model_collect(const jpt_groff_t* world, terrain_model_t* model) {
    const unsigned objects = jpt_groff_object_count(world);
    memset(model, 0, sizeof *model);
    for (unsigned i = 0; i < objects; i++) {
        jpt_groff_object_t object;
        jpt_groff_value_t value;
        terrain_material_t* materials = NULL;
        unsigned count = 0;
        jpt_groff_object(world, i, &object);
        if (!object.type[0]) continue;
        if (!strcmp(object.type, "TerrainPlacement")) {
            if (!model->has_base && material_surfaces(world, i, &materials, &count) && count) {
                model->base = materials[0];
                model->has_base = 1;
                free(materials);
            }
            continue;
        }
        if (strcmp(object.type, "CTerrainObj")) continue;
        if (jpt_groff_value_named(world, object.values, "Visible", &value) &&
            (value.type == JPT_GROFF_VALUE_BOOL || value.type == JPT_GROFF_VALUE_INT || value.type == JPT_GROFF_VALUE_CHAR) && !value.number)
            continue;
        if (!material_surfaces(world, i, &materials, &count)) continue;
        if (model->layer_count == model->layer_cap) {
            const int cap = model->layer_cap ? model->layer_cap * 2 : 64;
            terrain_layer_t* grown = (terrain_layer_t*)realloc(model->layers, (size_t)cap * sizeof *grown);
            if (!grown) {
                free(materials);
                model_free(model);
                return 0;
            }
            model->layers = grown;
            model->layer_cap = cap;
        }
        {
            int height = 0;
            if (jpt_groff_value_named(world, object.values, "Height", &value) && value.type == JPT_GROFF_VALUE_INT)
                height = value.number;
            model->layers[model->layer_count].index = i;
            model->layers[model->layer_count].height = height;
            model->layers[model->layer_count].materials = materials;
            model->layers[model->layer_count].material_count = count;
            model->layer_count++;
        }
    }
    if (model->layer_count > 1) qsort(model->layers, (size_t)model->layer_count, sizeof *model->layers, layer_compare);
    return model->has_base || model->layer_count != 0;
}

static void model_texhw(terrain_model_t* model, minimap_terrain_texhw_fn texhw, void* user) {
    terrain_material_t* seen[TERRAIN_TEXTURES_MAX];
    int seen_count = 0;
    if (!texhw) return;
    if (model->has_base) texhw(user, model->base.surface.name, model->base.texhw, sizeof model->base.texhw);
    for (int i = 0; i < model->layer_count; i++)
        for (unsigned k = 0; k < model->layers[i].material_count; k++) {
            terrain_material_t* material = &model->layers[i].materials[k];
            terrain_material_t* first = NULL;
            for (int s = 0; s < seen_count && !first; s++)
                if (seen[s]->surface.hash == material->surface.hash) first = seen[s];
            if (first) {
                snprintf(material->texhw, sizeof material->texhw, "%s", first->texhw);
                continue;
            }
            if (seen_count < TERRAIN_TEXTURES_MAX) seen[seen_count++] = material;
            texhw(user, material->surface.name, material->texhw, sizeof material->texhw);
        }
}

static int encode_cells(const uint32_t* cells, int count, uint8_t** data, uint32_t* size) {
    uint8_t* out = (uint8_t*)malloc((size_t)count * 6u);
    size_t at = 0;
    int i = 0;
    if (!out) return 0;
    while (i < count) {
        int run = 1;
        while (i + run < count && cells[i + run] == cells[i] && run < 0xFFFF) run++;
        out[at++] = (uint8_t)(run & 0xFF);
        out[at++] = (uint8_t)(run >> 8);
        out[at++] = (uint8_t)(cells[i] & 0xFF);
        out[at++] = (uint8_t)((cells[i] >> 8) & 0xFF);
        out[at++] = (uint8_t)((cells[i] >> 16) & 0xFF);
        out[at++] = (uint8_t)((cells[i] >> 24) & 0xFF);
        i += run;
    }
    *data = out;
    *size = (uint32_t)at;
    return 1;
}

static int decode_cells(const uint8_t* data, uint32_t size, uint32_t* cells, int count) {
    uint32_t at = 0;
    int out = 0;
    while (at + 6 <= size && out < count) {
        const int run = data[at] | data[at + 1] << 8;
        const uint32_t colour = (uint32_t)data[at + 2] | (uint32_t)data[at + 3] << 8 | (uint32_t)data[at + 4] << 16 |
                                (uint32_t)data[at + 5] << 24;
        at += 6;
        if (run < 1 || out + run > count) return 0;
        for (int i = 0; i < run; i++) cells[out++] = colour;
    }
    return out == count && at == size;
}

static int cache_read(const char* path, uint64_t fingerprint, minimap_terrain_t* terrain) {
    size_t size = 0;
    uint8_t* bytes = read_file(path, TERRAIN_CACHE_MAX, &size);
    uint8_t* data;
    int ok = 0;
    if (!bytes || size < TERRAIN_CACHE_HEAD) {
        free(bytes);
        return 0;
    }
    if (le32(bytes) != TERRAIN_CACHE_MAGIC || le32(bytes + 4) != MM_TERRAIN_VERSION || le32(bytes + 8) != TERRAIN_CACHE_HEAD) {
        free(bytes);
        return 0;
    }
    if (le32(bytes + 56) != (uint32_t)fingerprint || le32(bytes + 60) != (uint32_t)(fingerprint >> 32)) {
        free(bytes);
        return 0;
    }
    {
        const int cols = (int)le32(bytes + 12), rows = (int)le32(bytes + 16);
        const uint32_t data_size = le32(bytes + 48), data_crc = le32(bytes + 52);
        float min_x, min_y, max_x, max_y;
        memcpy(&min_x, bytes + 20, 4);
        memcpy(&min_y, bytes + 24, 4);
        memcpy(&max_x, bytes + 28, 4);
        memcpy(&max_y, bytes + 32, 4);
        if (cols < 1 || rows < 1 || cols > MM_TERRAIN_COLS_MAX || rows > MM_TERRAIN_ROWS_MAX || data_size > size - TERRAIN_CACHE_HEAD ||
            jpt_crc32(0, bytes + TERRAIN_CACHE_HEAD, data_size) != data_crc)
            goto done;
        terrain->cells = (uint32_t*)calloc((size_t)cols * rows, sizeof *terrain->cells);
        if (!terrain->cells) goto done;
        data = bytes + TERRAIN_CACHE_HEAD;
        if (!decode_cells(data, data_size, terrain->cells, cols * rows)) {
            free(terrain->cells);
            terrain->cells = NULL;
            goto done;
        }
        terrain->cols = cols;
        terrain->rows = rows;
        terrain->min_x = min_x;
        terrain->min_y = min_y;
        terrain->max_x = max_x;
        terrain->max_y = max_y;
        terrain->materials = (int)le32(bytes + 36);
        terrain->missing = (int)le32(bytes + 40);
        terrain->triangles = (int)le32(bytes + 44);
        terrain->cache = 1;
        terrain->cache_bytes = size;
        ok = 1;
    }
done:
    free(bytes);
    return ok;
}

static int cache_write(const char* path, const minimap_terrain_t* terrain, uint64_t fingerprint) {
    uint8_t head[TERRAIN_CACHE_HEAD], *data = NULL;
    uint32_t data_size = 0;
    FILE* file;
    char temp[JPT_PATH_MAX];
    if (!encode_cells(terrain->cells, terrain->cols * terrain->rows, &data, &data_size) || data_size > TERRAIN_CACHE_MAX - TERRAIN_CACHE_HEAD) {
        free(data);
        return 0;
    }
    memset(head, 0, sizeof head);
    for (int i = 0; i < 4; i++) head[0 + i] = (uint8_t)(TERRAIN_CACHE_MAGIC >> (8 * i));
    for (int i = 0; i < 4; i++) head[4 + i] = (uint8_t)(MM_TERRAIN_VERSION >> (8 * i));
    for (int i = 0; i < 4; i++) head[8 + i] = (uint8_t)(TERRAIN_CACHE_HEAD >> (8 * i));
    for (int i = 0; i < 4; i++) head[12 + i] = (uint8_t)(terrain->cols >> (8 * i));
    for (int i = 0; i < 4; i++) head[16 + i] = (uint8_t)(terrain->rows >> (8 * i));
    memcpy(head + 20, &terrain->min_x, 4);
    memcpy(head + 24, &terrain->min_y, 4);
    memcpy(head + 28, &terrain->max_x, 4);
    memcpy(head + 32, &terrain->max_y, 4);
    for (int i = 0; i < 4; i++) head[36 + i] = (uint8_t)((uint32_t)terrain->materials >> (8 * i));
    for (int i = 0; i < 4; i++) head[40 + i] = (uint8_t)((uint32_t)terrain->missing >> (8 * i));
    for (int i = 0; i < 4; i++) head[44 + i] = (uint8_t)((uint32_t)terrain->triangles >> (8 * i));
    for (int i = 0; i < 4; i++) head[48 + i] = (uint8_t)(data_size >> (8 * i));
    {
        const uint32_t crc = jpt_crc32(0, data, data_size);
        for (int i = 0; i < 4; i++) head[52 + i] = (uint8_t)(crc >> (8 * i));
    }
    for (int i = 0; i < 4; i++) head[56 + i] = (uint8_t)(fingerprint >> (8 * i));
    for (int i = 0; i < 4; i++) head[60 + i] = (uint8_t)((fingerprint >> 32) >> (8 * i));
    if ((size_t)snprintf(temp, sizeof temp, "%s.tmp", path) >= sizeof temp) {
        free(data);
        return 0;
    }
    file = fopen(temp, "wb");
    if (!file) {
        free(data);
        return 0;
    }
    {
        const int ok = fwrite(head, 1, sizeof head, file) == sizeof head && fwrite(data, 1, data_size, file) == data_size && fclose(file) == 0;
        free(data);
        if (!ok) {
            jpt_fs_remove(temp);
            return 0;
        }
    }
    if (!jpt_fs_replace(temp, path)) {
        jpt_fs_remove(temp);
        return 0;
    }
    return 1;
}

static void name_contributor(minimap_terrain_t* out, const terrain_texture_t* texture,
                             const terrain_material_t* material, int base) {
    if (!out->contributions || !texture) return;
    minimap_terrain_contribution_t* entry = &out->contributions[texture->contributor - 1];
    snprintf(entry->name, sizeof entry->name, "%s", material->surface.name);
    entry->base = base;
}

static terrain_draw_t* collect_draws(const jpt_groff_t* world, const terrain_model_t* model, const jpt_texture_set_t* set,
                                    const uint8_t* swp, size_t swp_size, terrain_textures_t* textures, minimap_terrain_t* out,
                                    float cw, float ch) {
    terrain_draw_t* draws = NULL;
    const int catalog = textures->native_size && !jpt_custom_level_active();
    unsigned used = 0, capacity = 0;
    for (int i = model->layer_count; i > 0; i--) {
        const terrain_layer_t* layer = &model->layers[i - 1];
        jpt_groff_terrain_triangle_t* triangles = NULL;
        unsigned count = 0;
        if (!jpt_groff_object_terrain(world, layer->index, &triangles, &count)) continue;
        for (unsigned k = 0; k < count; k++) {
            terrain_draw_t draw;
            draw.triangle = triangles[k];
            if (draw.triangle.surface >= layer->material_count) continue;
            const int visible = draw_bounds(&draw, out, cw, ch);
            if (!visible) {
                /* Custom packages may omit resources outside the playable square. */
                if (!catalog || !finite_triangle(&draw.triangle) || textures->count == TERRAIN_TEXTURES_MAX) continue;
                draw.c0 = draw.c1 = draw.r0 = draw.r1 = 0;
            }
            const terrain_material_t* material = &layer->materials[draw.triangle.surface];
            if (!material->surface.name[0]) continue;
            const int previous = textures->count;
            draw.texture = texture_get(textures, set, swp, swp_size, material, 0);
            if (!draw.texture) {
                if (!visible && textures->count > previous) {
                    textures->count = previous;
                    --textures->missing;
                }
                continue;
            }
            name_contributor(out, draw.texture, material, 0);
            if (used == capacity) {
                capacity = capacity ? capacity * 2 : 256;
                terrain_draw_t* grown = capacity <= TERRAIN_TRIANGLES_MAX ?
                    (terrain_draw_t*)realloc(draws, (size_t)capacity * sizeof *draws) : NULL;
                if (!grown) {
                    free(triangles);
                    free(draws);
                    out->triangles = -1;
                    return NULL;
                }
                draws = grown;
            }
            draws[used++] = draw;
        }
        free(triangles);
    }
    out->triangles = (int)used;
    return draws;
}

struct terrain_materials {
    terrain_textures_t textures;
    const terrain_texture_t* base;
    terrain_draw_t* draws;
    minimap_terrain_t root;
};

const uint32_t* terrain_materials_palette(const terrain_materials_t* m) {
    return m && m->textures.colours == 256 ? m->textures.palette : NULL;
}

void terrain_materials_close(terrain_materials_t* m) {
    if (!m) return;
    for (int i = 0; i < m->textures.count; ++i) texture_free(&m->textures.items[i].texture);
    free(m->draws);
    free(m);
}

static uint8_t* read_swap(const char* path, size_t* size) {
    const char* ext = strrchr(file_name(path), '.');
    uint8_t* bytes = read_file(path, TERRAIN_SWAP_MAX, size);
    if (bytes && (same_name(ext, ".spz") || same_name(ext, ".spp"))) {
        uint8_t* expanded = expand_spz(bytes, *size, size);
        free(bytes);
        return expanded;
    }
    return bytes;
}

terrain_materials_t* terrain_materials_open(const char* path, const jpt_groff_t* world, float x, float y, float w, float h) {
    char name[JPT_CUSTOM_LEVEL_PATH_MAX], pid_path[JPT_PATH_MAX], swap_path[JPT_PATH_MAX];
    size_t pid_size = 0, swp_size = 0;
    terrain_model_t model;
    terrain_materials_t* m = NULL;
    uint8_t *pid, *swp;
    jpt_texture_set_t* set;
    if (!path || !world || !(w > 0 && h > 0) || !isfinite(x + w) || !isfinite(y + h) ||
        !jpt_level_world_set_name(path, name, sizeof name) || !resolve_data(name, pid_path, sizeof pid_path, NULL) ||
        !resolve_swap(name, swap_path, sizeof swap_path) || !model_collect(world, &model)) return NULL;
    pid = read_file(pid_path, TERRAIN_PID_MAX, &pid_size);
    set = pid ? jpt_texture_set_open(pid, pid_size) : NULL;
    swp = set ? read_swap(swap_path, &swp_size) : NULL;
    if (swp && (m = (terrain_materials_t*)calloc(1, sizeof *m)) != NULL) {
        m->textures.native_size = 1;
        m->root.min_x = x;
        m->root.min_y = y;
        m->root.max_x = x + w;
        m->root.max_y = y + h;
        m->root.cols = m->root.rows = 128;
        if (model.has_base) m->base = texture_get(&m->textures, set, swp, swp_size, &model.base, 1);
        m->draws = collect_draws(world, &model, set, swp, swp_size, &m->textures, &m->root, w / m->root.cols, h / m->root.rows);
        if (m->textures.missing || m->root.triangles < 0 || !terrain_materials_palette(m) || (!m->base && !m->draws)) {
            terrain_materials_close(m);
            m = NULL;
        }
    }
    model_free(&model);
    if (set) jpt_texture_set_close(set);
    free(pid);
    free(swp);
    return m;
}

static uint32_t material_index(const terrain_materials_t* m, const terrain_texture_t* texture) {
    if (!texture || !texture->contributor || texture->contributor > (unsigned)m->textures.count) return UINT32_MAX;
    const uint32_t index = texture->contributor - 1u;
    return &m->textures.items[index].texture == texture ? index : UINT32_MAX;
}

int terrain_materials_native(const terrain_materials_t* m, terrain_native_source_t* out, const char** problem) {
    terrain_native_texture_t* textures = NULL;
    terrain_native_triangle_t* triangles = NULL;
    int ok = 0;
    if (!m || !out || !problem) return 0;
    memset(out, 0, sizeof *out);
    *problem = "the level's ground materials have no triangles";
    if (m->root.triangles <= 0 || !m->draws) return 0;
    *problem = "the ground textures are incomplete";
    if (!m->textures.count || m->textures.materials != m->textures.count) return 0;
    *problem = "cannot allocate the ground material tables";
    textures = (terrain_native_texture_t*)calloc((size_t)m->textures.count, sizeof *textures);
    triangles = (terrain_native_triangle_t*)calloc((size_t)m->root.triangles, sizeof *triangles);
    if (!textures || !triangles) goto done;
    *problem = "a ground texture has no pixels";
    for (int i = 0; i < m->textures.count; ++i) {
        const terrain_texture_t* t = &m->textures.items[i].texture;
        if (!t->rgba || t->width <= 0 || t->height <= 0) goto done;
        textures[i].pixels = t->rgba;
        textures[i].width = (unsigned)t->width;
        textures[i].height = (unsigned)t->height;
        for (size_t p = 0, count = (size_t)t->width * (size_t)t->height; !textures[i].transparent && p < count; ++p)
            textures[i].transparent = t->rgba[4u * p + 3u] != 255u;
    }
    *problem = "a ground material references an invalid texture";
    const uint32_t base = material_index(m, m->base);
    if (m->base && base == UINT32_MAX) goto done;
    for (int i = 0; i < m->root.triangles; ++i) {
        const terrain_draw_t* draw = &m->draws[i];
        const uint32_t index = material_index(m, draw->texture);
        if (index == UINT32_MAX) goto done;
        for (int k = 0; k < 3; ++k) {
            triangles[i].x[k] = draw->triangle.x[k];
            triangles[i].y[k] = draw->triangle.y[k];
            triangles[i].u[k] = draw->triangle.u[k];
            triangles[i].v[k] = draw->triangle.v[k];
        }
        triangles[i].texture = (uint32_t)index;
    }
    out->textures = textures;
    out->texture_count = m->textures.count;
    out->triangles = triangles;
    out->triangle_count = (unsigned)m->root.triangles;
    out->base = base;
    *problem = NULL;
    ok = 1;
done:
    if (!ok) {
        free(textures);
        free(triangles);
    }
    return ok;
}

int terrain_materials_render(const terrain_materials_t* m, float x, float y, float w, float h, unsigned side, uint32_t* pixels) {
    minimap_terrain_t tile = {0};
    if (!m || !pixels || !side || side > 512 || !(w > 0 && h > 0) || !isfinite(x + w) || !isfinite(y + h)) return 0;
    const float dx = w / side, dy = h / side;
    tile.min_x = x;
    tile.min_y = y;
    tile.max_x = x + w;
    tile.max_y = y + h;
    tile.cols = tile.rows = (int)side;
    const float sx = m->root.cols / (m->root.max_x - m->root.min_x);
    const float sy = m->root.rows / (m->root.max_y - m->root.min_y);
    const float left = (x - m->root.min_x) * sx, right = (x + w - m->root.min_x) * sx;
    const float top = (m->root.max_y - y - h) * sy, bottom = (m->root.max_y - y) * sy;
    memset(pixels, 0, side * side * sizeof *pixels);
    for (int i = 0; i < m->root.triangles; ++i) {
        const terrain_draw_t* bounds = &m->draws[i];
        if (bounds->c0 >= right || bounds->c1 <= left || bounds->r0 >= bottom || bounds->r1 <= top) continue;
        terrain_draw_t draw = m->draws[i];
        const jpt_groff_terrain_triangle_t* t = &draw.triangle;
        if (!draw_bounds(&draw, &tile, dx, dy)) continue;
        const float d = (t->y[1] - t->y[2]) * (t->x[0] - t->x[2]) + (t->x[2] - t->x[1]) * (t->y[0] - t->y[2]);
        if (!isfinite(d) || fabsf(d) < TERRAIN_EPSILON) continue;
        for (int r = draw.r0; r < draw.r1; ++r) {
            for (int c = draw.c0; c < draw.c1; ++c) {
                uint32_t* p = &pixels[(unsigned)r * side + (unsigned)c];
                float u, v;
                if (*p >> 24 != 255 && triangle_uv(x + (c + 0.5f) * dx, y + h - (r + 0.5f) * dy, t, 1.0f / d, &u, &v))
                    composite_under(p, sample_texture(draw.texture, u, v, 1));
            }
        }
    }
    for (unsigned r = 0; r < side; ++r)
        for (unsigned c = 0; c < side; ++c) {
            uint32_t* p = &pixels[r * side + c];
            if (*p >> 24 == 255) continue;
            if (!m->base) return 0;
            const float u = (x + (c + 0.5f) * dx - m->root.min_x) / (m->root.max_x - m->root.min_x);
            const float v = (y + h - (r + 0.5f) * dy - m->root.min_y) / (m->root.max_y - m->root.min_y);
            composite_under(p, sample_texture(m->base, clamp01(u), clamp01(v), 0));
        }
    return m->textures.materials;
}

static uint16_t sample_contributor(const uint32_t* marks) {
    unsigned best = 0, score = 0;
    for (int i = 0; i < TERRAIN_SUBPIXELS; i++) {
        const unsigned id = marks[i] & 65535u;
        if (!id || id == best) continue;
        unsigned total = 0;
        for (int j = 0; j < TERRAIN_SUBPIXELS; j++)
            if ((marks[j] & 65535u) == id) total += marks[j] >> 16;
        if (total > score) best = id, score = total;
    }
    return (uint16_t)best;
}

static void finish_strip(minimap_terrain_t* out, terrain_strip_t* strip, const terrain_texture_t* base,
                         const minimap_terrain_source_t* source, float cw, float ch, const uint8_t* alpha) {
    static const float land[] = { MM_COLOR_LAND };
    const uint32_t fallback = 0xFF000000u | quantize(land[0]) << 16 | quantize(land[1]) << 8 | quantize(land[2]);
    const float x0 = source->has_root ? source->root_min_x : out->min_x, y0 = source->has_root ? source->root_min_y : out->min_y;
    const float w = (source->has_root ? source->root_max_x : out->max_x) - x0;
    const float h = (source->has_root ? source->root_max_y : out->max_y) - y0;
    for (int r = strip->first_row; r < strip->end_row; r++)
        for (int c = 0; c < out->cols; c++) {
            const size_t cell = (size_t)r * out->cols + c;
            const uint8_t mask = alpha[cell];
            if (!mask) continue;
            const size_t pixel = ((size_t)(r - strip->first_row) * out->cols + c) * TERRAIN_SUBPIXELS;
            unsigned red = 0, green = 0, blue = 0;
            for (int sy = 0; sy < TERRAIN_SAMPLES; sy++)
                for (int sx = 0; sx < TERRAIN_SAMPLES; sx++) {
                    const size_t index = pixel + sy * TERRAIN_SAMPLES + sx;
                    if (strip->pixels[index] >> 24 != 255u) {
                        const float u = (out->min_x + ((float)c + ((float)sx + 0.5f) / TERRAIN_SAMPLES) * cw - x0) / w;
                        const float v = (out->max_y - ((float)r + ((float)sy + 0.5f) / TERRAIN_SAMPLES) * ch - y0) / h;
                        if (base && u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f)
                            paint_sample(out, strip, index, sample_texture(base, u, v, 0), base->contributor, mask);
                        else
                            paint_sample(out, strip, index, fallback, TERRAIN_TEXTURES_MAX + 1, mask);
                    }
                    const uint32_t sample = strip->pixels[index];
                    red += (sample >> 16) & 255u;
                    green += (sample >> 8) & 255u;
                    blue += sample & 255u;
                }
            out->cells[cell] = (uint32_t)mask << 24 | ((red + 2) / TERRAIN_SUBPIXELS) << 16 |
                              ((green + 2) / TERRAIN_SUBPIXELS) << 8 | (blue + 2) / TERRAIN_SUBPIXELS;
            if (strip->marks) out->contributors[cell] = sample_contributor(strip->marks + pixel);
        }
}

static int build_model(const jpt_groff_t* world, const terrain_model_t* model, const uint8_t* pid, size_t pid_size, const uint8_t* swp,
                       size_t swp_size, const minimap_bounds_t* bounds, const minimap_level_map_t* map,
                       const minimap_terrain_source_t* source, minimap_terrain_t* out) {
    terrain_textures_t textures = {0};
    terrain_strip_t strip = {0};
    terrain_draw_t* draws = NULL;
    const float span_x = bounds->max_x - bounds->min_x, span_y = bounds->max_y - bounds->min_y;
    const int max_side = source->max_side > 0 && source->max_side < MM_TERRAIN_COLS_MAX ? source->max_side : MM_TERRAIN_COLS_MAX;
    const float step = fmaxf(MM_TERRAIN_METERS_PER_CELL, fmaxf(span_x, span_y) / (float)max_side);
    const int cols = (int)fmaxf(1.0f, fminf((float)max_side, ceilf(span_x / step)));
    const int rows = (int)fmaxf(1.0f, fminf((float)max_side, ceilf(span_y / step)));
    const float cw = span_x / cols, ch = span_y / rows;
    const size_t cells = (size_t)cols * rows;
    const size_t strip_samples = (size_t)cols * TERRAIN_STRIP * TERRAIN_SUBPIXELS;
    float* field = land_field(map);
    uint8_t* alpha = field ? alpha_grid(bounds, map, field, cols, rows) : NULL;
    jpt_texture_set_t* set = pid && pid_size ? jpt_texture_set_open(pid, pid_size) : NULL;
    const terrain_texture_t* base = NULL;
    int ok = 0;

    free(field);
    out->cols = cols;
    out->rows = rows;
    out->min_x = bounds->min_x;
    out->min_y = bounds->min_y;
    out->max_x = bounds->max_x;
    out->max_y = bounds->max_y;
    out->cells = (uint32_t*)calloc(cells, sizeof *out->cells);
    strip.pixels = (uint32_t*)malloc(strip_samples * sizeof *strip.pixels);
    if (source->review) {
        out->contribution_count = TERRAIN_TEXTURES_MAX + 1;
        out->contributions = (minimap_terrain_contribution_t*)calloc(out->contribution_count, sizeof *out->contributions);
        out->contributors = (uint16_t*)calloc(cells, sizeof *out->contributors);
        strip.marks = (uint32_t*)malloc(strip_samples * sizeof *strip.marks);
    }
    if (!alpha || !out->cells || !strip.pixels || (source->review && (!out->contributions || !out->contributors || !strip.marks))) {
        snprintf(out->note, sizeof out->note, "the terrain raster cannot be allocated");
        goto done;
    }
    if (source->review)
        snprintf(out->contributions[TERRAIN_TEXTURES_MAX].name, sizeof out->contributions[0].name, "Geometric fallback");

    if (model->has_base) {
        base = texture_get(&textures, set, swp, swp_size, &model->base, 1);
        name_contributor(out, base, &model->base, 1);
    }
    draws = collect_draws(world, model, set, swp, swp_size, &textures, out, cw, ch);
    if (out->triangles < 0 || (!out->triangles && !base)) {
        snprintf(out->note, sizeof out->note, "%s",
                 out->triangles < 0 ? "the terrain mesh exceeds the rasterizer limit" : "no terrain texture could be decoded");
        goto done;
    }
    for (int row = 0; row < rows; row += TERRAIN_STRIP) {
        strip.first_row = row;
        strip.end_row = row + TERRAIN_STRIP < rows ? row + TERRAIN_STRIP : rows;
        memset(strip.pixels, 0, strip_samples * sizeof *strip.pixels);
        if (strip.marks) memset(strip.marks, 0, strip_samples * sizeof *strip.marks);
        for (int i = 0; i < out->triangles; i++)
            if (draws[i].r0 < strip.end_row && draws[i].r1 > strip.first_row)
                raster_triangle(out, &draws[i], &strip, cw, ch, alpha);
        finish_strip(out, &strip, base, source, cw, ch, alpha);
    }
    for (unsigned i = 0; i < out->contribution_count; i++)
        out->contributions[i].cells /= 255.0 * 255.0 * TERRAIN_SUBPIXELS;
    ok = 1;

done:
    out->materials = textures.materials;
    out->missing = textures.missing;
    for (int i = 0; i < textures.count; i++) texture_free(&textures.items[i].texture);
    free(draws);
    free(strip.pixels);
    free(strip.marks);
    free(alpha);
    jpt_texture_set_close(set);
    if (!ok) {
        free(out->cells), out->cells = NULL;
        free(out->contributors), out->contributors = NULL;
        free(out->contributions), out->contributions = NULL;
        out->cols = out->rows = 0;
        out->contribution_count = 0;
    }
    return ok;
}

int minimap_terrain_build(const jpt_groff_t* world, const uint8_t* pid, size_t pid_size, const uint8_t* swp, size_t swp_size,
                          const minimap_bounds_t* bounds, const minimap_level_map_t* map, const minimap_terrain_source_t* source,
                          minimap_terrain_texhw_fn texhw, void* user, minimap_terrain_t* out) {
    terrain_model_t model;
    minimap_terrain_source_t empty;
    int ok;
    memset(out, 0, sizeof *out);
    if (!source) memset(&empty, 0, sizeof empty), source = &empty;
    if (!world || !bounds || !map || map->cols < 1 || map->rows < 1 || map->cols > MM_TERRAIN_COLS_MAX ||
        map->rows > MM_TERRAIN_ROWS_MAX || (map->count && !map->runs) || !isfinite(bounds->max_x - bounds->min_x) ||
        !isfinite(bounds->max_y - bounds->min_y) || !(bounds->max_x > bounds->min_x) || !(bounds->max_y > bounds->min_y)) {
        snprintf(out->note, sizeof out->note, "its world, bounds or map grid cannot be read");
        return 0;
    }
    if (!model_collect(world, &model)) {
        snprintf(out->note, sizeof out->note, "its world has no terrain texture object");
        return 0;
    }
    model_texhw(&model, texhw, user);
    ok = build_model(world, &model, pid, pid_size, swp, swp_size, bounds, map, source, out);
    model_free(&model);
    return ok;
}

void minimap_terrain_free(minimap_terrain_t* terrain) {
    if (!terrain) return;
    free(terrain->cells);
    free(terrain->contributors);
    free(terrain->contributions);
    memset(terrain, 0, sizeof *terrain);
}

void minimap_terrain_set_cache_dir(const char* dir) {
    snprintf(T.cache_dir, sizeof T.cache_dir, "%s", dir ? dir : "");
    T.enabled = T.cache_dir[0] != 0;
}

void minimap_terrain_configure(int enabled) { T.enabled = enabled != 0; }
int minimap_terrain_enabled(void) { return T.enabled; }

void minimap_terrain_set_review(int enabled, int max_side) {
    T.review = enabled;
    T.max_side = max_side;
}

static void clear_pending(void) {
    free(T.pending_bytes);
    T.pending_bytes = NULL;
    T.pending_size = 0;
    T.pending_generation = 0;
    T.pending_path[0] = 0;
}

void minimap_terrain_reset(void) {
    minimap_terrain_free(&T.terrain);
    T.level[0] = 0;
    clear_pending();
}

const minimap_terrain_t* minimap_terrain_get(const char* level_id) {
    if (!T.terrain.cells || !level_id || !same_name(level_id, T.level)) return NULL;
    return &T.terrain;
}

int minimap_terrain_cell(const minimap_terrain_t* terrain, float x, float y, uint32_t* argb) {
    int c, r;
    if (!terrain || !terrain->cells || !argb || !(x >= terrain->min_x && x < terrain->max_x) ||
        !(y > terrain->min_y && y <= terrain->max_y)) return 0;
    c = (int)((x - terrain->min_x) / (terrain->max_x - terrain->min_x) * terrain->cols);
    r = (int)((terrain->max_y - y) / (terrain->max_y - terrain->min_y) * terrain->rows);
    if (c < 0 || c >= terrain->cols || r < 0 || r >= terrain->rows) return 0;
    *argb = terrain->cells[r * terrain->cols + c];
    return (*argb >> 24) != 0;
}

int minimap_terrain_polygon(const minimap_frame_t* frame, const minimap_terrain_t* terrain, minimap_point_t out[MM_CLIP_MAX]) {
    static minimap_point_t circle[MM_CLIP_SIDES];
    static int ready;
    if (!(frame->scale > 0.0f) || !(frame->radius > 0.0f)) return 0;
    const float reach = frame->radius / frame->scale;
    if (frame->player_x - reach >= terrain->min_x && frame->player_x + reach <= terrain->max_x &&
        frame->player_y - reach >= terrain->min_y && frame->player_y + reach <= terrain->max_y) {
        if (!ready) {
            for (int i = 0; i < MM_CLIP_SIDES; i++) {
                const double angle = 6.283185307179586 * i / MM_CLIP_SIDES;
                circle[i] = (minimap_point_t){ (float)cos(angle), (float)sin(angle) };
            }
            ready = 1;
        }
        for (int i = 0; i < MM_CLIP_SIDES; i++)
            out[i] = (minimap_point_t){ frame->cx + circle[i].x * frame->radius, frame->cy + circle[i].y * frame->radius };
        return MM_CLIP_SIDES;
    }
    minimap_point_t corners[4];
    minimap_to_screen(frame, terrain->min_x, terrain->max_y, &corners[0].x, &corners[0].y);
    minimap_to_screen(frame, terrain->max_x, terrain->max_y, &corners[1].x, &corners[1].y);
    minimap_to_screen(frame, terrain->max_x, terrain->min_y, &corners[2].x, &corners[2].y);
    minimap_to_screen(frame, terrain->min_x, terrain->min_y, &corners[3].x, &corners[3].y);
    return minimap_clip_polygon(frame, corners, 4, out);
}

static uint64_t identity_hash(uint64_t h, const char* path) {
    uint64_t size = 0;
    int64_t modified = 0;
    if (path && path[0] && jpt_fs_identity(path, &size, &modified))
        h = fnv64(h, &size, sizeof size), h = fnv64(h, &modified, sizeof modified);
    else
        h = fnv64(h, "\0\0\0\0\0\0\0\0", 8);
    return fnv64_text(h, path ? path : "");
}

static uint64_t terrain_fingerprint(const char* level_key, const char* world_key, const uint8_t* world_bytes, size_t world_size,
                                    const uint8_t* pid, size_t pid_size, const char* swap, const char* wtd,
                                    const minimap_terrain_source_t* root, const minimap_bounds_t* bounds, const minimap_level_map_t* map) {
    uint64_t h = 1469598103934665603ull;
    const uint32_t version = MM_TERRAIN_VERSION;
    const uint32_t crc = jpt_crc32(0, world_bytes, world_size);
    const uint32_t pid_crc = jpt_crc32(0, pid, pid_size);
    h = fnv64(h, &version, sizeof version);
    h = fnv64_text(h, level_key);
    h = fnv64_text(h, world_key);
    h = fnv64(h, &crc, sizeof crc);
    h = fnv64(h, &world_size, sizeof world_size);
    h = fnv64(h, &pid_crc, sizeof pid_crc);
    h = fnv64(h, &pid_size, sizeof pid_size);
    h = identity_hash(h, swap);
    h = identity_hash(h, wtd);
    h = fnv64(h, &root->has_root, sizeof root->has_root);
    if (root->has_root) {
        h = fnv64(h, &root->root_min_x, sizeof root->root_min_x);
        h = fnv64(h, &root->root_min_y, sizeof root->root_min_y);
        h = fnv64(h, &root->root_max_x, sizeof root->root_max_x);
        h = fnv64(h, &root->root_max_y, sizeof root->root_max_y);
    }
    h = fnv64(h, &root->max_side, sizeof root->max_side);
    h = fnv64(h, &bounds->min_x, sizeof bounds->min_x);
    h = fnv64(h, &bounds->min_y, sizeof bounds->min_y);
    h = fnv64(h, &bounds->max_x, sizeof bounds->max_x);
    h = fnv64(h, &bounds->max_y, sizeof bounds->max_y);
    h = fnv64(h, &map->cols, sizeof map->cols);
    h = fnv64(h, &map->rows, sizeof map->rows);
    h = fnv64(h, map->runs, (size_t)map->count * sizeof *map->runs);
    return h;
}

static int cache_path(const char* level_key, const char* world_key, const char* world_path, char* out, size_t cap) {
    uint64_t h = 1469598103934665603ull;
    char dir[JPT_PATH_MAX];
    if (!T.cache_dir[0]) return 0;
    h = fnv64_text(h, world_path && world_path[0] ? world_path : world_key);
    h = fnv64_text(h, level_key);
    if ((size_t)snprintf(dir, sizeof dir, "%s/minimap", T.cache_dir) >= sizeof dir) return 0;
    if (!jpt_fs_mkdir(dir) && !jpt_fs_is_dir(dir)) return 0;
    return (size_t)snprintf(out, cap, "%s/%08x%08x-%u.bin", dir, (unsigned)(h >> 32), (unsigned)h, MM_TERRAIN_VERSION) < cap;
}

void minimap_terrain_level(const char* level_key, const char* world_key, const char* world_path, const jpt_groff_t* world,
                           const uint8_t* world_bytes, size_t world_size) {
    const minimap_bounds_t* bounds;
    const minimap_level_map_t* map;
    minimap_terrain_source_t root = {0};
    char set_name[JPT_CUSTOM_LEVEL_PATH_MAX], pid_path[JPT_PATH_MAX], swap_path[JPT_PATH_MAX], wtd_path[JPT_PATH_MAX], terrain_file[64];
    char cache[JPT_PATH_MAX];
    uint8_t *pid = NULL, *swp = NULL;
    size_t pid_size = 0, swp_size = 0;
    uint64_t fingerprint;
    int in_package = 0, from_cache = 0, built = 0;
    const int64_t started = now_ms();
    cache[0] = 0;
    if (!T.enabled || !world || !level_key || !level_key[0] || !world_key || !world_key[0]) return;
    if (jpt_custom_level_active()) jpt_custom_level_on_end(minimap_terrain_reset);
    minimap_terrain_reset();
    snprintf(T.level, sizeof T.level, "%s", level_key);
    minimap_resolve(level_key, &bounds, &map);
    if (!bounds || !map || map->cols < 1 || map->rows < 1) {
        host_log("minimap", "%s: no map bounds for its terrain appearance; the geometric map is used", level_key);
        return;
    }
    root.review = T.review;
    root.max_side = T.max_side;
    pid_path[0] = swap_path[0] = wtd_path[0] = 0;
    if (jpt_level_world_set_name(world_path, set_name, sizeof set_name)) {
        resolve_data(set_name, pid_path, sizeof pid_path, &in_package);
        resolve_swap(set_name, swap_path, sizeof swap_path);
    }
    jpt_groff_terrain_file(world, terrain_file, sizeof terrain_file);
    if (terrain_file[0]) {
        char wtd_name[JPT_CUSTOM_LEVEL_PATH_MAX + 8];
        if ((size_t)snprintf(wtd_name, sizeof wtd_name, "%s.wtd", terrain_file) < sizeof wtd_name)
            resolve_data(wtd_name, wtd_path, sizeof wtd_path, NULL);
        if (wtd_path[0]) terrain_root(wtd_path, &root);
    }
    if (pid_path[0]) pid = read_file(pid_path, TERRAIN_PID_MAX, &pid_size);
    fingerprint = terrain_fingerprint(level_key, world_key, world_bytes, world_size, pid, pid_size, swap_path,
                                      wtd_path, &root, bounds, map);
    if (cache_path(level_key, world_key, world_path, cache, sizeof cache) && cache_read(cache, fingerprint, &T.terrain)) {
        from_cache = 1;
        snprintf(T.terrain.source, sizeof T.terrain.source, "%s", in_package ? "package" : pid_path[0] ? "game" : "the level");
    } else {
        if (swap_path[0]) swp = read_swap(swap_path, &swp_size);
        built = minimap_terrain_build(world, pid, pid_size, swp, swp_size, bounds, map, &root, NULL, NULL, &T.terrain);
        if (built) {
            snprintf(T.terrain.source, sizeof T.terrain.source, "%s", in_package ? "package" : pid_path[0] ? "game" : "the level");
            if (cache[0] && cache_write(cache, &T.terrain, fingerprint)) {
                uint64_t cache_size = 0;
                int64_t cache_time = 0;
                T.terrain.cache = 2;
                T.terrain.cache_bytes = jpt_fs_identity(cache, &cache_size, &cache_time) ? (size_t)cache_size : 0;
            }
        } else {
            host_log("minimap", "%s: %s; the geometric map is used", level_key,
                     T.terrain.note[0] ? T.terrain.note : "its terrain appearance cannot be made");
        }
        free(swp);
    }
    free(pid);
    if (built || from_cache) {
        const int64_t taken = now_ms() - started;
        T.serial++;
        T.terrain.serial = T.serial;
        host_log("minimap", "%s: terrain appearance from %s, %dx%d, %d materials (%d missing), %d triangles, %lld ms, raster %u KiB, cache %s (%u KiB)",
                 level_key, T.terrain.source[0] ? T.terrain.source : "the level", T.terrain.cols, T.terrain.rows,
                 T.terrain.materials, T.terrain.missing, T.terrain.triangles, (long long)taken,
                 (unsigned)((size_t)T.terrain.cols * T.terrain.rows * sizeof *T.terrain.cells / 1024),
                 from_cache ? "reused" : T.terrain.cache_bytes ? "written" : "none", (unsigned)(T.terrain.cache_bytes / 1024));
    }
}

static void world_stem(const char* path, char* out, size_t cap) {
    const char* name = file_name(path);
    const char* dot = name ? strrchr(name, '.') : NULL;
    const size_t n = dot ? (size_t)(dot - name) : (name ? strlen(name) : 0);
    if (n >= cap) {
        out[0] = 0;
        return;
    }
    memcpy(out, name, n);
    out[n] = 0;
}

void minimap_terrain_world_loaded(const char* path, const jpt_groff_t* world, const uint8_t* bytes, size_t size) {
    if (!T.enabled || !jpt_session_level_loading() || !path || !world || !bytes || !size || strlen(path) >= sizeof T.pending_path) return;
    clear_pending();
    if (jpt_custom_level_active()) jpt_custom_level_on_end(minimap_terrain_reset);
    T.pending_bytes = (uint8_t*)malloc(size);
    if (!T.pending_bytes) return;
    memcpy(T.pending_bytes, bytes, size);
    T.pending_size = size;
    T.pending_generation = jpt_session_world_generation();
    snprintf(T.pending_path, sizeof T.pending_path, "%s", path);
}

void minimap_terrain_level_ready(const char* scene, unsigned generation, int ok) {
    char level[64] = "", key[64], path[JPT_PATH_MAX], problem[128];
    uint8_t* bytes = T.pending_bytes;
    const size_t size = T.pending_size;
    const int captured = bytes && T.pending_generation == generation;
    const char* suffix = scene ? strrchr(scene, '.') : NULL;
    if (suffix && !_stricmp(suffix, ".scn")) world_stem(scene, level, sizeof level);
    if (!level[0]) {
        const char* current = jpt_custom_level_current_scene();
        if (current && current[0]) world_stem(current, level, sizeof level);
    }
    if (captured) snprintf(path, sizeof path, "%s", T.pending_path);
    T.pending_bytes = NULL;
    clear_pending();
    if (ok && captured) {
        jpt_groff_t* world = jpt_groff_open(file_name(path), bytes, size, problem, sizeof problem);
        world_stem(path, key, sizeof key);
        if (world) {
            minimap_terrain_level(level[0] ? level : key, key, path, world, bytes, size);
            jpt_groff_close(world);
        } else {
            minimap_terrain_reset();
        }
    } else if (ok && level[0] && !same_name(level, T.level)) {
        minimap_terrain_reset();
    }
    free(bytes);
}
