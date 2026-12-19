#include "lift_regions.h"
#include "stable_terrain.h"
#include "terrain_shadows.h"
#include "terrain_material_fixture.h"
#include "vertex_shade.h"

void (*lift_region_terrain_transform_hook)(void);
void (*lift_region_terrain_vertices_hook)(void);

#define ST_BASE 0x00600000u
#define ST_SIZE 0x00300000u
#define ST_HEAP 0x00800000u
#define ST_DEVICE 0x0000D3D0u
#define ST_TL_FAN 6u
#define ST_TL_FVF 0x1C4u
#define ST_MOST_POLYGONS 4096u
#define ST_MOST_CALLS 16u

static uint8_t* st_arena;
static uint32_t st_top, st_stack, st_frame;
static uint32_t st_texture_return;
static jpt_wtd_mesh_t st_mesh;
static float st_m[12];
static const double st_proj[5] = { 320.0, 320.0, -320.0, 240.0, 1.0 };

typedef struct {
    unsigned guest, skipped;
} st_result_t;

typedef struct {
    int32_t node;
    uint32_t texture;
    float uv[4];
} st_region_t;

static st_region_t st_region(int32_t node, uint32_t texture, float u_offset, float v_offset) {
    st_region_t r;
    r.node = node;
    r.texture = texture;
    r.uv[0] = 1.0f;
    r.uv[1] = u_offset;
    r.uv[2] = 1.0f;
    r.uv[3] = v_offset;
    return r;
}

static void st_texture_lifted(void) { g_eax = st_texture_return; }

static uint32_t st_alloc(uint32_t bytes) {
    const uint32_t at = st_top;
    st_top += (bytes + 15u) & ~15u;
    CHECK(st_top <= ST_BASE + ST_SIZE);
    if (st_top > ST_BASE + ST_SIZE) abort();
    memset(st_arena + (at - ST_BASE), 0, bytes);
    return at;
}

static void st_putf(uint32_t va, float f) { memcpy((void*)ADDR(va), &f, 4); }
static void st_put16(uint32_t va, uint16_t v) { memcpy((void*)ADDR(va), &v, 2); }
static float st_getf(uint32_t va) {
    float f;
    memcpy(&f, (const void*)ADDR(va), 4);
    return f;
}
static int st_global(uint32_t va) { return va >= ST_BASE && va + 8u <= ST_HEAP; }

static int st_globals(void) {
    const uint32_t globals[] = { GVA(0x00732874), GVA(0x00732878), GVA(0x0064E734), GVA(0x0064E730), GVA(0x006474D4),
                                 GVA(0x00645C34), GVA(0x0064DBCC), GVA(0x0064E72C), GVA(0x007382B8), GVA(0x006D0E9C),
                                 GVA(0x0073F444), GVA(0x00738340), GVA(0x006D210C) };
    for (unsigned i = 0; i < sizeof globals / sizeof globals[0]; ++i)
        if (!st_global(globals[i])) return 0;
    const uint32_t table = st_alloc(VERTEX_SHADE_FOG_ENTRIES * 4u), holder = st_alloc(0x20), camera = st_alloc(0x140);
    for (uint32_t i = 0; i < VERTEX_SHADE_FOG_ENTRIES; ++i) st_putf(table + 4u * i, (float)i / (VERTEX_SHADE_FOG_ENTRIES - 1u));
    MEM32(GVA(0x00732874)) = VERTEX_SHADE_FOG_ENTRIES;
    MEM32(GVA(0x00732878)) = table;
    st_putf(GVA(0x0064E734), 1.25f);
    st_putf(GVA(0x006474D4), 0.5f);
    st_putf(GVA(0x00645C34), 1.0f);
    MEM32(GVA(0x0064E730)) = 0x3F800000u;
    st_putf(GVA(0x0064DBCC), 255.0f);
    st_putf(GVA(0x0064E72C), 0.99f);
    st_putf(GVA(0x007382B8), 0.5f);
    st_putf(GVA(0x007382B8) + 4u, 0.25f);
    MEM32(GVA(0x006D0E9C)) = ST_DEVICE;
    MEM32(GVA(0x0073F444)) = holder;
    MEM32(holder + 0x14u) = camera;
    for (unsigned k = 0; k < 4; ++k) st_putf(camera + 0x104u + 4u * k, (float)st_proj[k]);
    st_putf(camera + 0x120u, (float)st_proj[4]);
    st_stack = st_alloc(0x80);
    st_frame = st_alloc(0x20) + 0x10u;
    return 1;
}

/* A camera over the node square at depth one metre per hundred height units, so every vertex is in front. */
static void st_camera_for(const jpt_wtd_mesh_node_t* n) {
    int32_t lowest = INT32_MAX;
    for (uint32_t i = 0; i < st_mesh.index_count; ++i) {
        const int32_t h = -8 * st_mesh.quad[st_mesh.indices[i]].s;
        if (h < lowest) lowest = h;
    }
    memset(st_m, 0, sizeof st_m);
    st_m[0] = 1.0f / 1024.0f;
    st_m[5] = 1.0f / 1024.0f;
    st_m[7] = 1.0f / 128.0f;
    st_m[9] = -(float)(n->x0 + n->size / 2) / 1024.0f;
    st_m[10] = 2.0f - (float)lowest / 128.0f;
    st_m[11] = -(float)(n->y0 + n->size / 2) / 1024.0f;
}

static void st_transform(int usable) {
    const uint32_t list = st_alloc(0x20), clip = st_alloc(0x28);
    MEM32(list + 0x14u) = 0x00812340u;
    MEM32(st_stack + 0x10u) = list;
    MEM32(st_stack + 0x14u) = clip;
    for (unsigned k = 0; k < 12; ++k) st_putf(st_stack + 0x28u + 4u * k, usable ? st_m[k] : NAN);
    st_putf(clip + 0x18u, 0.05f);
    st_putf(clip + 0x20u, 4096.0f);
    g_esp = st_stack;
    g_edx = 0x00812340u;
    lift_region_terrain_transform_hook();
    g_edx = 0x00812344u;
    lift_region_terrain_transform_hook();
}

static uint32_t st_declare_texture(const st_region_t* r, int fallback) {
    const jpt_wtd_mesh_node_t* n = &st_mesh.nodes[r->node];
    const uint32_t iterator = st_alloc(0x28), triangle = st_alloc(0x24), node = st_alloc(0x30), v0 = st_alloc(4),
                   v1 = st_alloc(4), info = st_alloc(0x40);
    MEM32(iterator + 0x24u) = triangle;
    MEM32(triangle + 0x20u) = node;
    MEM32(node + 0x10u) = v0;
    MEM32(node + 0x14u) = v1;
    MEM32(node + 0x2Cu) = info;
    st_put16(v0, (uint16_t)n->x0);
    st_put16(v0 + 2u, (uint16_t)n->y0);
    st_put16(v1, (uint16_t)(n->x0 + n->size));
    MEM32(info + 0x10u) = node;
    MEM8(info + 2) = (uint8_t)fallback;
    MEM32(info + 0x14u) = r->texture;
    for (unsigned k = 0; k < 4; ++k) st_putf(info + 0x18u + 4u * k, r->uv[k]);
    g_ecx = iterator;
    g_alias_entry = 0;
    st_texture_return = r->texture;
    s_terrain_texture();
    return info;
}

static void st_declare(const st_region_t* r) { st_declare_texture(r, 0); }

/* The TL fan the vertex region writes for a polygon. */
static void st_submitted(uint32_t polygon, jpt_render_vertex_t* out) {
    const uint32_t n = MEM32(polygon);
    for (unsigned k = 0; k < n; ++k) {
        const uint32_t v = MEM32(MEM32(polygon + 4u) + 4u * k);
        const float rhw = st_getf(v + 20);
        const jpt_render_vertex_t tl = { st_getf(v + 12) + .5f, st_getf(v + 16) + .25f,
            fminf(.99f, rhw), rhw, 0xFFFFFFFFu, (100u + k) << 24, st_getf(v + 28), st_getf(v + 32) };
        out[k] = tl;
    }
}

/* sub_0055D8B0: the vertex region of each polygon, then its one DrawPrimitive through the skip filter. The loop's
 * cursor and count live in its frame, where the region may move them past polygons the mesh already covers. */
static st_result_t st_batch(const uint32_t* polygons, uint32_t total) {
    st_result_t result = { 0, 0 };
    const uint32_t array = st_alloc(4u * total);
    for (uint32_t i = 0; i < total; ++i) MEM32(array + 4u * i) = polygons[i];
    MEM32(st_frame - 8u) = array;
    for (uint32_t i = 0, next; i < total; i = next) {
        MEM32(st_frame - 4u) = array + 4u * i;
        MEM32(st_frame - 0x10u) = total - i;
        g_ebp = st_frame;
        g_edi = polygons[i];
        lift_region_terrain_vertices_hook();
        next = (MEM32(st_frame - 4u) - array) / 4u + 1u;
        CHECK(next > i && next <= total && MEM32(st_frame - 0x10u) == total - next + 1u && g_edi == polygons[i]);
        if (next <= i || next > total) return result;
        result.skipped += next - i - 1u;
        MEM32(st_frame - 8u) = (37u * i + 1u) % VERTEX_SHADE_FOG_ENTRIES;
        jpt_render_vertex_t submitted[4];
        const uint32_t n = MEM32(polygons[i]);
        if (s_terrain_memory) {
            if (n > 4) abort();
            st_submitted(g_edi, submitted);
            memcpy((void*)ADDR(GVA(0x00738340)), submitted, n * sizeof *submitted);
        }
        if (stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, GVA(0x00738340), MEM32(polygons[i]))) ++result.skipped;
        else ++result.guest;
        if (s_terrain_memory) {
            const uint32_t bound = MEM32(GVA(0x006D210C));
            CHECK(!memcmp((const void*)ADDR(GVA(0x00738340)), submitted, n * sizeof *submitted));
            MEM32(GVA(0x006D210C)) = 0;
            CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, GVA(0x00738340), n));
            MEM32(GVA(0x006D210C)) = bound;
        }
    }
    return result;
}

static int st_read(const char* path, uint8_t** bytes, size_t* length) {
    uint64_t size = 0;
    jpt_fs_file_t* file = jpt_fs_open_read(path, &size);
    *bytes = NULL;
    *length = 0;
    if (!file) return 0;
    uint8_t* data = size && size < 64u * 1024u * 1024u ? (uint8_t*)malloc((size_t)size) : NULL;
    const int loaded = data && jpt_fs_read_at(file, 0, data, (size_t)size);
    jpt_fs_close(file);
    if (!loaded) {
        free(data);
        return 0;
    }
    *bytes = data;
    *length = (size_t)size;
    return 1;
}

static int st_mesh_of(const uint8_t* bytes, size_t length) {
    char problem[128];
    jpt_wtd_t* wtd = jpt_wtd_open(bytes, length, problem, sizeof problem);
    const int ok = wtd && jpt_wtd_mesh(wtd, &st_mesh);
    jpt_wtd_close(wtd);
    return ok;
}

static void st_setenv(const char* value) {
#ifdef _WIN32
    char text[40];
    snprintf(text, sizeof text, "JPT_STABLE_TERRAIN=%s", value);
    _putenv(text);
#else
    setenv("JPT_STABLE_TERRAIN", value, 1);
#endif
}

static int32_t st_lowest_height(void) {
    int32_t lowest = INT32_MAX;
    for (uint32_t i = 0; i < st_mesh.index_count; ++i) {
        const int32_t h = -8 * st_mesh.quad[st_mesh.indices[i]].s;
        if (h < lowest) lowest = h;
    }
    return lowest;
}

static inline uint32_t st_triangle(const uint32_t ids[3], const st_region_t* r, float lift, const double projection[5]) {
    const uint32_t polygon = st_alloc(0x10), ring = st_alloc(12);
    MEM32(polygon) = 3;
    MEM32(polygon + 4u) = ring;
    MEM32(polygon + 0xCu) = r->texture;
    for (unsigned k = 0; k < 3; ++k) {
        const jpt_wtd_quad_t* q = &st_mesh.quad[ids[k]];
        const double p[3] = { q->x, q->y, -8.0 * q->s + lift };
        const uint32_t v = st_alloc(0x24);
        float cam[3];
        for (unsigned i = 0; i < 3; ++i) cam[i] = (float)(st_m[i] * p[0] + st_m[3 + i] * p[1] + st_m[6 + i] * p[2] + st_m[9 + i]);
        for (unsigned i = 0; i < 3; ++i) st_putf(v + 4u * i, cam[i]);
        st_putf(v + 0xCu, (float)((double)cam[0] / cam[1] * projection[0] + projection[1]));
        st_putf(v + 0x10u, (float)((double)cam[2] / cam[1] * projection[2] + projection[3]));
        st_putf(v + 0x14u, (float)(projection[4] / cam[1]));
        st_putf(v + 0x1Cu, (float)(r->uv[0] * p[0] + r->uv[1]));
        st_putf(v + 0x20u, (float)(r->uv[2] * p[1] + r->uv[3]));
        MEM32(ring + 4u * k) = v;
    }
    return polygon;
}

static uint32_t st_polygon_at(const float q[][2], unsigned count, unsigned first, const st_region_t* r) {
    const uint32_t polygon = st_alloc(0x10), ring = st_alloc(4u * count);
    const int32_t height = st_lowest_height();
    MEM32(polygon) = count;
    MEM32(polygon + 4u) = ring;
    MEM32(polygon + 0xCu) = r->texture;
    for (unsigned k = 0; k < count; ++k) {
        const unsigned corner = (k + first) % count;
        const double p[3] = { q[corner][0], q[corner][1], (double)height };
        const uint32_t v = st_alloc(0x24);
        float cam[3];
        for (unsigned i = 0; i < 3; ++i) cam[i] = (float)(st_m[i] * p[0] + st_m[3 + i] * p[1] + st_m[6 + i] * p[2] + st_m[9 + i]);
        for (unsigned i = 0; i < 3; ++i) st_putf(v + 4u * i, cam[i]);
        st_putf(v + 0xCu, (float)((double)cam[0] / cam[1] * st_proj[0] + st_proj[1]));
        st_putf(v + 0x10u, (float)((double)cam[2] / cam[1] * st_proj[2] + st_proj[3]));
        st_putf(v + 0x14u, (float)(st_proj[4] / cam[1]));
        st_putf(v + 0x1Cu, (float)(r->uv[0] * p[0] + r->uv[1]));
        st_putf(v + 0x20u, (float)(r->uv[2] * p[1] + r->uv[3]));
        MEM32(ring + 4u * k) = v;
    }
    return polygon;
}

static void st_light_node(int32_t id, uint32_t tex, unsigned side, unsigned light, int partial) {
    const jpt_wtd_mesh_node_t* n = &st_mesh.nodes[id];
    const uint32_t iterator = st_alloc(0x28), triangle = st_alloc(0x24), node = st_alloc(0x30), v0 = st_alloc(4),
                   v1 = st_alloc(4), info = st_alloc(0x40), rect = partial ? st_alloc(16) : 0;
    const uint32_t raster = st_alloc(0x20), pitch = side + 4, pixels = st_alloc(2u * pitch * side);
    MEM32(iterator + 0x24u) = triangle;
    MEM32(triangle + 0x20u) = node;
    MEM32(node + 0x10u) = v0;
    MEM32(node + 0x14u) = v1;
    MEM32(node + 0x2Cu) = info;
    st_put16(v0, (uint16_t)n->x0);
    st_put16(v0 + 2u, (uint16_t)n->y0);
    st_put16(v1, (uint16_t)(n->x0 + n->size));
    MEM32(info + 0x10u) = node;
    MEM32(info + 0x14u) = tex;
    MEM32(info + 0x38u) = side;
    MEM32(info + 0x3Cu) = side;
    MEM32(raster + 8) = side;
    MEM32(raster + 12) = side;
    MEM32(raster + 0x10) = 16;
    MEM32(raster + 0x14) = pitch;
    MEM32(raster + 0x18) = pixels;
    for (uint32_t i = 0; i < pitch * side; ++i) st_put16(pixels + i * 2, (uint16_t)(light << 8 | (i & 255u)));
    if (rect) {
        MEM32(rect) = MEM32(rect + 4) = partial == 1 ? side / 4 : 0;
        MEM32(rect + 8) = MEM32(rect + 12) = partial == 1 ? side / 2 : side;
    }
    g_esp = st_stack;
    g_esi = info;
    MEM32(st_stack + 0x30) = raster;
    MEM32(st_stack + 0x34) = rect;
    GHOOK(0x00495292)();
}

static uint32_t st_light_texture(int linear) {
    const uint32_t tex = st_alloc(0x30), holder = st_alloc(12), address = st_alloc(sizeof(guest_clut_t));
    guest_clut_t* clut = (guest_clut_t*)ADDR(address);
    MEM32(tex + 0x2C) = holder;
    MEM32(holder + 8) = address;
    clut->rows = 32;
    clut->entries = 256;
    clut->depths = 1;
    clut->pixel_bytes = 2;
    clut->table = st_alloc(16384);
    const uint8_t channels[] = { 11, 3, 5, 2, 0, 3 };
    memcpy(clut->channels, channels, sizeof channels);
    for (unsigned i = 0; i < 8192; ++i)
        st_put16(clut->table + 2 * i, (uint16_t)((i >> 8) << 11 | (linear ? 0u : i & 255u)));
    return tex;
}
