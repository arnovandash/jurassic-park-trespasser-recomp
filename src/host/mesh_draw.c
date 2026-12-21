#include "mesh_draw.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "guest_abi.h"
#include "jpt_texhw.h"
#include "perf_sections.h"
#include "recomp_types.h"
#include "stable_terrain.h"
#include "vertex_shade.h"

#define DEVICE GVA(0x006D0E9C) /* IDirect3DDevice3* */
#define STATE GVA(0x006D2100)  /* CDirect3DRenderState d3dstState */
#define TRANSPARENT_ALPHA GVA(0x006D1460) /* d3dDriver.bUseTransparentAlpha() */
#define NULL_RASTER GVA(0x00669B90)
#define FOG_ENTRIES GVA(0x00732874)
#define FOG_TABLE GVA(0x00732878)
#define OFFSET_X GVA(0x007382B8)
#define OFFSET_Y GVA(0x007382BC)
#define K_ZERO GVA(0x006474D0)
#define K_HALF GVA(0x006474D4)
#define K_ONE GVA(0x00645C34)
#define K_BELOW_ONE GVA(0x0064C49C)
#define K_ONE_DOUBLE GVA(0x00646570)
#define FOG_SATURATED GVA(0x0064E70C)
#define FOG_SCALE GVA(0x0064E710)
#define K_255 GVA(0x0064DBCC)
#define Z_LIMIT GVA(0x0064E708)
#define MIP_THRESHOLD GVA(0x00668EE8) /* CTexture::fMipmapThreshold */
#define MIP_USE GVA(0x00732B14)       /* CTexture::emuMipUse */
#define MIP_SMALLEST_AREA GVA(0x0064E33C)
#define MIP_MAX_DIM GVA(0x006D0F1C) /* d3dDriver.iRecommendedMaxDim */

enum { STATE_ALPHA = 0, STATE_FOG = 1, STATE_TRANSPARENT = 2, STATE_SHADED = 3, STATE_SPECULAR = 4,
       STATE_WRAP_U = 8, STATE_WRAP_V = 9, STATE_FILTERING = 0xA, STATE_TEXTURE = 0xC };
enum { RS_SHADEMODE = 9, RS_ALPHATEST = 0xF, RS_ALPHABLEND = 0x1B, RS_FOG = 0x1C, RS_SPECULAR = 0x1D };
enum { TSS_ADDRESS = 0xC, TSS_ADDRESSU = 0xD, TSS_ADDRESSV = 0xE, TSS_MAGFILTER = 0x10, TSS_MINFILTER = 0x11 };
enum { GET_RENDER_STATE = 0x54, SET_RENDER_STATE = 0x58, DRAW_PRIMITIVE = 0x70, SET_TEXTURE = 0x98, SET_STAGE_STATE = 0xA0 };
enum { RS_ALPHAREF = 0x18, RS_ALPHAFUNC = 0x19, CMP_GREATER = 5, CMP_GREATEREQUAL = 7, CMP_ALWAYS = 8, CUTOUT_REF = 0x80 };
enum { TEXTURE_MIPS = 0x08, TEXTURE_MIP_COUNT = 0x20, TEXTURE_CLUT = 0x2C, CLUT_MATERIAL = 0x08, MATERIAL_TABLE = 0x54 };
enum { RASTER_WIDTH = 0x08, RASTER_HEIGHT = 0x0C, RASTER_FWIDTH = 0x1C, RASTER_FHEIGHT = 0x20, RASTER_LINKED = 0x48,
       RASTER_D3D_TEXTURE = 0x5C };

#define MIPS_MOST 6u
#define BATCH_VERTICES 3072u
#define TL_BYTES 32u
#define TRIANGLE_LIST 4u
#define TL_FVF 0x1C4u
#define DRAW_FLAGS 0x1Cu
/* A software polygon behind an instance paints over it, so the game sorts it for this many frames; last frame's
 * software polygons, grown by the margin for motion, predict this frame's. */
#define OVERLAP_FRAMES 30u
#define OVERLAP_MARGIN 24
#define LIST_MOST 0x40000u
/* The GPU store's bounds, and how often a mesh may be laid out again as its instances reveal its polygons' states. */
#define STORE_VERTICES_MOST 0x200000u
#define STORE_INDICES_MOST 0x1000000u
#define STORE_REBUILDS 8u
#define GPU_FAILS_MOST 8u
enum { POLYGON_SIZE = 0x7C, POLYGON_ACCEPT = 0x71, POLYGON_PRERASTERIZED = 0x73, POLYGON_HARDWARE = 0x74,
       POLYGON_SCREEN = 0x4C, POLYGON_MIN_Z = 0x5C, POLYGON_MAX_Z = 0x60 };

typedef struct {
    uint32_t texture, iface, material, raster, linked, mip, count, want;
    uint32_t rasters[MIPS_MOST], linkeds[MIPS_MOST], ifaces[MIPS_MOST], dims[MIPS_MOST];
    float texels[MIPS_MOST]; /* each level's width x height */
    uint8_t resident[MIPS_MOST]; /* a Direct3D picture of the level's own size */
    uint8_t resolved, valid;
} surface_t;

typedef struct {
    const jpt_mesh_t* mesh;
    jpt_mesh_lighting_t* lighting;
    jpt_mesh_rect_t rect, wait; /* wait: what jpt_mesh_late_count_off judges it by while it waits */
    jpt_mesh_camera_t camera;
    const float* light;
    const uint32_t* features;
    const uint8_t* address;
    float m[12], eye[3];
    uint32_t polys, poly_count, screens, surfaces;
    uint32_t store; /* its mesh's store entry + 1 when the GPU draws it, else 0 */
    uint32_t instance; /* the lighting record's key, with mesh->mesh */
} instance_t;

typedef struct {
    uint64_t key;
    float depth;
    uint32_t instance, polygon;
    uint8_t transparent;
} item_t;

static struct {
    instance_t* instances;
    uint32_t* polys;
    jpt_mesh_screen_t* screens;
    surface_t* surfaces;
    item_t* items;
    uint32_t instance_count, poly_count, screen_count, surface_count;
    uint32_t instance_cap, poly_cap, screen_cap, surface_cap, item_cap;
    uint32_t frame, from;
    unsigned world;
    int first_done;
} Q;

static struct {
    jpt_mesh_rect_t* rects;
    uint32_t* index; /* each rectangle's polygon in the render list */
    uint32_t count, cap, index_cap, frame, base;
    unsigned world;
} SW;

/* Instances whose software polygons all lie wholly behind them: Q.instances[first, first + count) wait for those
 * polygons, then are drawn in the depth sort's place for them. pending[k] counts what instance first + k waits for. */
static struct {
    uint32_t first, count, waiting;
    uint32_t *pending, *ready;
    jpt_mesh_rect_t* rects;
    uint32_t cap, ready_cap, rect_cap;
} L;
static int s_late_on;
static int (*s_depth_tested)(void);
static struct {
    jpt_mesh_rect_t* rects;
    uint32_t cap;
} PR; /* the visible polygons' rectangles of the instance being judged */

/* Every mesh the host has drawn this world, in the mesh's own space: one vertex per corner and, per group of polygons
 * sharing a texture, address mode and transparency, a triangle list; instances add only their transforms and colours. */
enum { MODE_ADDRESS = 7u, MODE_TRANSPARENT = 8u, MODE_KNOWN = 0x80u };
#define NO_GROUP 0xFFFFu

typedef struct {
    const jpt_mesh_t* mesh;
    uint32_t id;
    uint8_t* mode;      /* per polygon: its address mode and transparency once an instance has lit it */
    uint16_t* group_of; /* per polygon, its group in [group_first, group_first + group_count) */
    uint32_t group_first, group_count;
    uint8_t built, dirty, broken, rebuilds, fails;
} store_mesh_t;

typedef struct {
    uint32_t first_index, index_count, surface;
    uint8_t mode;
} store_group_t;

static struct {
    jpt_mesh_gpu_vertex_t* vertices;
    uint32_t* indices;
    store_group_t* groups;
    store_mesh_t* meshes;
    uint32_t* table; /* by mesh address: entry + 1 */
    uint32_t vertex_count, index_count, group_count, mesh_count;
    uint32_t vertex_cap, index_cap, group_cap, mesh_cap, table_cap;
    uint32_t serial, batch;
    unsigned world_seen;
    jpt_mesh_gpu_instance_t* instances;
    uint32_t* colours;
    uint32_t* order;
    uint32_t instance_cap, colour_cap, order_cap;
    uint32_t* needed; /* per group of the run's mesh: 1 + the first instance showing it */
    uint32_t needed_cap;
    uint8_t* guess;
    uint32_t guess_cap;
} G;

static void store_reset(void);
static void drop_late(void);
static mesh_draw_gpu_t s_gpu;
static mesh_draw_light_t s_lighter;
static int s_gpu_ok; /* -1 until the renderer is asked */
static int s_on;
static int s_restore_pending, s_restored;
static uint32_t s_restored_at;
static uint32_t s_buffer;
static mesh_draw_stats_t s_stats;
static jpt_mesh_pictures_t s_pictures;
static void (*s_cutout)(int on);

static int reserve(void** data, uint32_t* cap, uint32_t need, size_t size) {
    void* grown;
    uint32_t next;
    if (need <= *cap) return 1;
    next = *cap ? *cap : 256u;
    while (next < need) next *= 2u;
    grown = realloc(*data, (size_t)next * size);
    if (!grown) return 0;
    *data = grown;
    *cap = next;
    return 1;
}

static void reset_queue(uint32_t frame, unsigned world) {
    Q.instance_count = Q.poly_count = Q.screen_count = Q.surface_count = 0;
    L.count = L.waiting = 0;
    Q.frame = frame;
    Q.world = world;
    Q.first_done = 0;
}

static void drop_queue(void) {
    s_stats.undrawn += L.count ? L.waiting : Q.instance_count;
    reset_queue(Q.frame, Q.world);
}

static void begin_frame(uint32_t frame, unsigned world) {
    if (frame == Q.frame && world == Q.world) return;
    if (Q.instance_count) {
        s_stats.queues_unflushed++;
        drop_queue();
    }
    reset_queue(frame, world);
}

static uint32_t rd32(uint32_t va) { return *(const uint32_t*)ADDR(va); }
static uint8_t rd8(uint32_t va) { return *(const uint8_t*)ADDR(va); }
static double rdf(uint32_t va) { return *(const float*)ADDR(va); }

static uint32_t bits_of(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* The Direct3D picture of a texture's level, 0 when the card holds none of the level's own size. */
static uint32_t level_picture(uint32_t texture, uint32_t m, uint32_t* raster_out, uint32_t* linked_out) {
    uint32_t raster = 0, linked = 0, iface = 0, w0, h0, w1, h1;
    if (!guest_read32(texture + TEXTURE_MIPS + 4u * m, &raster) || !raster || raster == NULL_RASTER ||
        !guest_read32(raster + RASTER_LINKED, &linked) || !linked || linked == NULL_RASTER ||
        !guest_read32(linked + RASTER_D3D_TEXTURE, &iface) || !iface)
        return 0;
    /* A picture padded to powers of two maps the polygon's UVs elsewhere. */
    if (!guest_read32(raster + RASTER_WIDTH, &w0) || !guest_read32(raster + RASTER_HEIGHT, &h0) ||
        !guest_read32(linked + RASTER_WIDTH, &w1) || !guest_read32(linked + RASTER_HEIGHT, &h1) || w0 != w1 || h0 != h1)
        return 0;
    if (raster_out) *raster_out = raster;
    if (linked_out) *linked_out = linked;
    return iface;
}

/* The texture's levels, which of them have a Direct3D picture, and the colour table its lighting goes through. */
static int resolve_surface(uint32_t texture, surface_t* s) {
    uint32_t count, clut, material, table;
    int any = 0;
    s->resolved = 1;
    s->valid = 0;
    s->texture = texture;
    s->want = JPT_MESH_MIP_NONE;
    if (!guest_read32(texture + TEXTURE_MIP_COUNT, &count) || !count || count > MIPS_MOST) return 0;
    s->count = count;
    for (uint32_t m = 0; m < count; ++m) {
        uint32_t raster = 0, w0 = 0, h0 = 0, fw, fh;
        float x, y;
        s->texels[m] = INFINITY;
        s->rasters[m] = s->linkeds[m] = s->ifaces[m] = s->dims[m] = 0;
        s->resident[m] = 0;
        if (!guest_read32(texture + TEXTURE_MIPS + 4u * m, &raster) || !raster) continue;
        if (guest_read32(raster + RASTER_FWIDTH, &fw) && guest_read32(raster + RASTER_FHEIGHT, &fh)) {
            memcpy(&x, &fw, 4);
            memcpy(&y, &fh, 4);
            s->texels[m] = x * y;
        }
        if (guest_read32(raster + RASTER_WIDTH, &w0) && guest_read32(raster + RASTER_HEIGHT, &h0))
            s->dims[m] = (int32_t)w0 >= (int32_t)h0 ? w0 : h0;
        if (!(s->ifaces[m] = level_picture(texture, m, &s->rasters[m], &s->linkeds[m]))) continue;
        s->resident[m] = 1;
        if (m) jpt_mesh_pictures_note(&s_pictures, s->ifaces[m], texture, m);
        any = 1;
    }
    if (!any || !guest_read32(texture + TEXTURE_CLUT, &clut) || !guest_read32(clut + CLUT_MATERIAL, &material) || !material ||
        !guest_read32(material + MATERIAL_TABLE, &table) || !table)
        return 0;
    s->material = material;
    s->valid = 1;
    return 1;
}

/* Binds the finest level the card holds, the GPU's own mipmaps filtering it; 1 when it is as fine as the game's choice. */
static int bind_surface(surface_t* s) {
    int held;
    const uint32_t m = jpt_mesh_mip_bound(s->resident, s->count, 0u, &held);
    if (m == JPT_MESH_MIP_NONE) {
        s->valid = 0;
        return 1;
    }
    s->mip = m;
    s->iface = s->ifaces[m];
    s->raster = s->rasters[m];
    s->linked = s->linkeds[m];
    return s->want == JPT_MESH_MIP_NONE || m <= s->want;
}

/* The picture the queue bound is still the texture's: an upload since may have evicted it. */
static int still_linked(const surface_t* s) {
    uint32_t raster, linked, iface;
    return guest_read32(s->texture + TEXTURE_MIPS + 4u * s->mip, &raster) && raster == s->raster &&
           guest_read32(raster + RASTER_LINKED, &linked) && linked == s->linked &&
           guest_read32(linked + RASTER_D3D_TEXTURE, &iface) && iface == s->iface;
}

static int read_camera(uint32_t context, jpt_mesh_camera_t* c) {
    uint32_t camera;
    uint8_t perspective;
    float p[8];
    if (!guest_read32(context + 8u, &camera) || !guest_readable(camera + 0xA8u, 1) || !guest_readable(camera + 0x104u, sizeof p))
        return 0;
    perspective = rd8(camera + 0xA8u);
    memcpy(p, (const void*)ADDR(camera + 0x104u), sizeof p);
    c->scale[0] = p[0];
    c->origin[0] = p[1];
    c->scale[1] = p[2];
    c->origin[1] = p[3];
    c->near_clip = p[4];
    c->far_clip = p[5];
    c->inv_z = p[7];
    return perspective == 1 && c->near_clip > 0.0f && c->near_clip < c->far_clip && c->inv_z > 0.0f;
}

/* The level CRenderPolygon::SetMipLevel draws each visible polygon from, folded per surface into its finest. */
static void want_levels(const jpt_mesh_t* mesh, const uint32_t* polys, uint32_t n, surface_t* surfaces,
                        const jpt_mesh_screen_t* screens, float near_clip) {
    jpt_mesh_mip_rule_t rule;
    const uint32_t max_dim = rd32(MIP_MAX_DIM);
    rule.threshold = (float)rdf(MIP_THRESHOLD);
    rule.smallest_area = (float)rdf(MIP_SMALLEST_AREA);
    rule.use = rd32(MIP_USE);
    for (uint32_t i = 0; i < n; ++i) {
        surface_t* e = &surfaces[mesh->polygons[polys[i]].surface];
        float screen, uv;
        uint32_t level = 0;
        if (e->want == 0u) continue;
        if (e->count > 1u) {
            jpt_mesh_polygon_areas(mesh, polys[i], screens, near_clip, &screen, &uv);
            level = jpt_mesh_mip_level(&rule, e->texels, e->count, screen, uv);
            level = jpt_mesh_mip_capped(level, e->count, e->resident[level], e->dims[level], max_dim);
        }
        if (level < e->want) e->want = level;
    }
}

static int software_recent(uint32_t frame, unsigned world) { return SW.world == world && frame - SW.frame <= 2u; }

/* The software polygons against the instance, refined to its visible polygons where its whole rectangle meets a crossing. */
static jpt_mesh_software_t software_relation(const jpt_mesh_t* mesh, const jpt_mesh_rect_t* rect, const uint32_t* polys, uint32_t n,
                                             const jpt_mesh_screen_t* screens, float near_clip, int32_t margin,
                                             jpt_mesh_rect_t* wait, int* kept) {
    const jpt_mesh_software_t whole = jpt_mesh_rects_relation(SW.rects, SW.count, rect, margin, NULL);
    if (whole != JPT_MESH_SOFTWARE_CROSSING || !reserve((void**)&PR.rects, &PR.cap, n ? n : 1u, sizeof *PR.rects)) {
        if (wait) *wait = *rect;
        return whole;
    }
    for (uint32_t i = 0; i < n; ++i) jpt_mesh_polygon_rect(mesh, polys[i], screens, near_clip, &PR.rects[i]);
    const jpt_mesh_software_t refined = jpt_mesh_polygons_relation(SW.rects, SW.count, rect, PR.rects, n, margin, wait);
    if (kept && refined != JPT_MESH_SOFTWARE_CROSSING) *kept = 1;
    return refined;
}

static mesh_draw_outcome_t queue_instance(const jpt_mesh_t* mesh, jpt_mesh_lighting_t* lighting, uint32_t context,
                                          uint32_t shape, const float m[12], const float* pose, uint32_t frame) {
    jpt_mesh_camera_t camera;
    jpt_mesh_rect_t rect;
    float eye[3];
    uint32_t unlit, n, missing;
    int moved;
    instance_t* in;
    if (!jpt_mesh_eye(m, eye) || !read_camera(context, &camera)) return MESH_DRAW_CAMERA;
    if (!reserve((void**)&Q.polys, &Q.poly_cap, Q.poly_count + mesh->polygon_count, sizeof *Q.polys) ||
        !reserve((void**)&Q.surfaces, &Q.surface_cap, Q.surface_count + mesh->surface_count + 1u, sizeof *Q.surfaces) ||
        !reserve((void**)&Q.screens, &Q.screen_cap, Q.screen_count + mesh->point_count, sizeof *Q.screens) ||
        !reserve((void**)&Q.instances, &Q.instance_cap, Q.instance_count + 1u, sizeof *Q.instances))
        return MESH_DRAW_MEMORY;
    if (!jpt_mesh_project(mesh, m, &camera, Q.screens + Q.screen_count)) return MESH_DRAW_DEPTH;
    jpt_mesh_screen_rect(Q.screens + Q.screen_count, mesh->point_count, camera.near_clip, &rect);
    moved = jpt_mesh_lighting_moved(lighting, pose);
    if ((mesh->always_face || moved) && jpt_mesh_lighting_varies(lighting, mesh)) {
        if (!s_lighter || !s_lighter(context, shape, mesh, lighting, 1)) return MESH_DRAW_TURNING;
        if (mesh->always_face) s_stats.host_relit++;
        else s_stats.host_moved++;
    }
    if (moved || (pose && !lighting->posed)) jpt_mesh_lighting_set_pose(lighting, pose);
    n = jpt_mesh_visible(mesh, lighting, eye, Q.screens + Q.screen_count, &camera, Q.polys + Q.poly_count, &unlit);
    if (unlit && s_lighter && s_lighter(context, shape, mesh, lighting, 0)) {
        s_stats.host_lit++;
        n = jpt_mesh_visible(mesh, lighting, eye, Q.screens + Q.screen_count, &camera, Q.polys + Q.poly_count, &unlit);
    }
    if (unlit) return MESH_DRAW_UNLIT;
    if (software_recent(frame, Q.world)) {
        int kept = 0;
        const jpt_mesh_software_t r = software_relation(mesh, &rect, Q.polys + Q.poly_count, n, Q.screens + Q.screen_count,
                                                        camera.near_clip, OVERLAP_MARGIN, NULL, &kept);
        s_stats.overlap_kept += (unsigned long long)kept;
        if (r == JPT_MESH_SOFTWARE_CROSSING || (r == JPT_MESH_SOFTWARE_BEHIND && !s_late_on)) {
            lighting->game_until = frame + OVERLAP_FRAMES;
            return MESH_DRAW_OVERLAP;
        }
    }
    memset(Q.surfaces + Q.surface_count, 0, (size_t)mesh->surface_count * sizeof *Q.surfaces);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t s = mesh->polygons[Q.polys[Q.poly_count + i]].surface;
        surface_t* e = &Q.surfaces[Q.surface_count + s];
        if (!e->resolved) resolve_surface(mesh->surfaces[s].texture, e);
        if (!e->valid) return MESH_DRAW_TEXTURE;
    }
    want_levels(mesh, Q.polys + Q.poly_count, n, Q.surfaces + Q.surface_count, Q.screens + Q.screen_count, camera.near_clip);
    missing = JPT_MESH_MIP_NONE;
    for (uint32_t s = 0; s < mesh->surface_count; ++s) {
        surface_t* e = &Q.surfaces[Q.surface_count + s];
        if (!e->resolved) continue;
        if (!bind_surface(e) && e->want < missing) missing = e->want;
        if (!e->valid) return MESH_DRAW_TEXTURE;
    }
    if (jpt_mesh_mip_ask(lighting, missing, frame)) return MESH_DRAW_FINER;
    in = &Q.instances[Q.instance_count++];
    in->mesh = mesh;
    in->lighting = lighting;
    in->instance = lighting->instance;
    in->rect = in->wait = rect;
    in->camera = camera;
    in->light = lighting->light;
    in->features = lighting->features;
    in->address = lighting->address;
    memcpy(in->m, m, sizeof in->m);
    memcpy(in->eye, eye, sizeof in->eye);
    in->store = 0;
    in->polys = Q.poly_count;
    in->poly_count = n;
    in->screens = Q.screen_count;
    in->surfaces = Q.surface_count;
    Q.poly_count += n;
    Q.screen_count += mesh->point_count;
    Q.surface_count += mesh->surface_count;
    return MESH_DRAW_QUEUED;
}

int mesh_draw_before_restore(uint32_t game_frame, uint32_t restored_at) { return (int32_t)(game_frame - restored_at) < 0; }

mesh_draw_outcome_t mesh_draw_offer(const jpt_mesh_t* mesh, jpt_mesh_lighting_t* lighting, uint32_t context, uint32_t shape,
                                    const float m[12], const float* pose, unsigned world, uint32_t frame) {
    const int64_t begin = perf_section_begin();
    mesh_draw_outcome_t out;
    s_stats.offers++;
    if (L.count) drop_late();
    begin_frame(frame, world);
    if (s_restore_pending) {
        s_restored_at = frame;
        s_restore_pending = 0;
        s_restored = 1;
    }
    if (!s_on || !mesh || !lighting || jpt_texhw_active()) out = MESH_DRAW_OFF;
    else if (!lighting->game_frame || (s_restored && mesh_draw_before_restore(lighting->game_frame, s_restored_at)))
        out = MESH_DRAW_REFRESH;
    else if ((int32_t)(lighting->game_until - frame) >= 0) out = MESH_DRAW_OVERLAP;
    else if (!Q.first_done) out = MESH_DRAW_FIRST;
    else out = queue_instance(mesh, lighting, context, shape, m, pose, frame);
    s_stats.outcomes[out]++;
    if (mesh) s_stats.outcome_polygons[out] += mesh->polygon_count;
    s_stats.offer_ms += perf_section_ms(begin, perf_section_begin());
    return out;
}

void mesh_draw_game_drew(unsigned world, uint32_t frame) {
    if (!s_on) return;
    if (L.count) drop_late();
    begin_frame(frame, world);
    Q.first_done = 1;
}

void mesh_draw_invalidate(void) {
    if (Q.instance_count) drop_queue();
}

void mesh_draw_lightings_moved(const jpt_mesh_lightings_t* table) {
    if (!Q.instance_count) return;
    for (uint32_t i = 0; i < Q.instance_count; ++i) {
        instance_t* in = &Q.instances[i];
        jpt_mesh_lighting_t* l = jpt_mesh_lighting_find(table, in->instance, in->mesh->mesh);
        if (!l || l->light != in->light || l->features != in->features || l->address != in->address) {
            drop_queue();
            return;
        }
        in->lighting = l;
    }
    s_stats.queues_followed++;
}

void mesh_draw_meshes_freed(void) {
    mesh_draw_invalidate();
    jpt_mesh_pictures_clear(&s_pictures);
    store_reset();
}

void mesh_draw_device_restored(void) {
    mesh_draw_invalidate();
    jpt_mesh_pictures_clear(&s_pictures);
    s_restore_pending = 1;
}

uint32_t mesh_draw_finest_picture(uint32_t picture) {
    const jpt_mesh_picture_t* p = jpt_mesh_pictures_find(&s_pictures, picture);
    if (!p) return picture;
    if (level_picture(p->texture, p->level, NULL, NULL) != picture) {
        jpt_mesh_pictures_forget(&s_pictures, picture);
        return picture;
    }
    for (uint32_t k = 0; k < p->level; ++k) {
        const uint32_t finer = level_picture(p->texture, k, NULL, NULL);
        if (finer) {
            s_stats.pictures_finer++;
            return finer;
        }
    }
    return picture;
}

void mesh_draw_set_lighter(mesh_draw_light_t light) { s_lighter = light; }

void mesh_draw_set_gpu(mesh_draw_gpu_t gpu) {
    s_gpu = gpu;
    s_gpu_ok = gpu ? -1 : 0;
}

/* A COM method of the game's Direct3D objects, called as the lifted code calls it (stdcall, this first). */
static int com_call(uint32_t iface, uint32_t slot, const uint32_t* args, int count) {
    uint32_t vtable, va;
    const uint32_t esp = g_esp;
    recomp_func_t fn;
    guest_regs_t regs;
    if (!guest_read32(iface, &vtable) || !guest_read32(vtable + slot, &va) || !(fn = recomp_resolve(va))) return 0;
    guest_regs_save(&regs);
    for (int i = count - 1; i >= 0; i--) PUSH32(g_esp, args[i]);
    PUSH32(g_esp, iface);
    PUSH32(g_esp, RECOMP_RETADDR);
    fn();
    g_esp = esp;
    guest_regs_restore(&regs);
    return 1;
}

static void render_state(uint32_t dev, uint32_t state, uint32_t value) {
    const uint32_t args[2] = { state, value };
    com_call(dev, SET_RENDER_STATE, args, 2);
}

static void stage_state(uint32_t dev, uint32_t state, uint32_t value) {
    const uint32_t args[3] = { 0, state, value };
    com_call(dev, SET_STAGE_STATE, args, 3);
}

/* CDirect3DRenderState's setters: the device hears of a change only, and the cache stays the game's. */
static void cached_flag(uint32_t dev, uint32_t offset, uint32_t state, uint8_t on) {
    if (rd8(STATE + offset) == on) return;
    *(uint8_t*)ADDR(STATE + offset) = on;
    render_state(dev, state, on);
}

static void cached_wrap(uint32_t dev, uint32_t offset, uint32_t stage, uint8_t on) {
    if (rd8(STATE + offset) == on) return;
    *(uint8_t*)ADDR(STATE + offset) = on;
    stage_state(dev, stage, on ? 1u : 3u);
}

static void set_addressing(uint32_t dev, uint8_t mode) {
    const uint8_t u = rd8(STATE + STATE_WRAP_U), v = rd8(STATE + STATE_WRAP_V);
    switch (mode) {
    case 0:
    case 1:
        if ((mode == 0 && (u || v)) || (mode == 1 && (!u || !v))) {
            *(uint8_t*)ADDR(STATE + STATE_WRAP_U) = mode;
            *(uint8_t*)ADDR(STATE + STATE_WRAP_V) = mode;
            stage_state(dev, TSS_ADDRESS, mode ? 1u : 3u);
        }
        return;
    case 2:
        cached_wrap(dev, STATE_WRAP_U, TSS_ADDRESSU, 1);
        cached_wrap(dev, STATE_WRAP_V, TSS_ADDRESSV, 0);
        return;
    default:
        cached_wrap(dev, STATE_WRAP_U, TSS_ADDRESSU, 0);
        cached_wrap(dev, STATE_WRAP_V, TSS_ADDRESSV, 1);
        return;
    }
}

/* bDrawPolygonD3D's states for a regular opaque or transparent polygon, then the fogged Gouraud draw's. */
static void apply_state(uint32_t dev, uint32_t iface, uint8_t address, uint8_t transparent) {
    if (rd32(STATE + STATE_TEXTURE) != iface) {
        const uint32_t args[2] = { 0, iface };
        com_call(dev, SET_TEXTURE, args, 2);
        *(uint32_t*)ADDR(STATE + STATE_TEXTURE) = iface;
    }
    cached_flag(dev, STATE_ALPHA, RS_ALPHABLEND, (uint8_t)(transparent ? rd8(TRANSPARENT_ALPHA) : 0));
    cached_flag(dev, STATE_TRANSPARENT, RS_ALPHATEST, transparent);
    if (rd8(STATE + STATE_FILTERING) != 1) {
        *(uint8_t*)ADDR(STATE + STATE_FILTERING) = 1;
        stage_state(dev, TSS_MAGFILTER, 2);
        stage_state(dev, TSS_MINFILTER, 2);
    }
    set_addressing(dev, address);
    cached_flag(dev, STATE_FOG, RS_FOG, 1);
    if (rd8(STATE + STATE_SHADED) != 1) {
        *(uint8_t*)ADDR(STATE + STATE_SHADED) = 1;
        render_state(dev, RS_SHADEMODE, 2);
    }
    cached_flag(dev, STATE_SPECULAR, RS_SPECULAR, 0);
}

/* The engine's cast of a float to an integer by its exponent, as polygon_submit.c has it. */
static uint32_t float_to_int(uint32_t bits) {
    const uint32_t shift = 0x7Eu - (bits >> 23);
    return (((bits | 0x800000u) << 8) & shift) >> (shift & 31u);
}

static uint32_t channel(uint8_t byte, float scale) {
    const double v = (double)(int32_t)byte * (double)scale + rdf(K_HALF);
    if (v >= rdf(K_ZERO)) return float_to_int(bits_of((float)v));
    return 0u - float_to_int(bits_of((float)(rdf(K_BELOW_ONE) - v)));
}

static uint32_t channels(uint32_t va, float scale) {
    return (channel(rd8(va), scale) & 0xFFu) | (channel(rd8(va + 1), scale) & 0xFFu) << 8 |
           (channel(rd8(va + 2), scale) & 0xFFu) << 16;
}

static uint32_t add_colours(uint32_t x, uint32_t y) {
    uint32_t out = 0;
    for (int shift = 0; shift < 24; shift += 8) {
        const uint32_t s = ((x >> shift) & 0xFFu) + ((y >> shift) & 0xFFu);
        out |= (s > 0xFFu ? 0xFFu : s) << shift;
    }
    return out;
}

/* CClut::ConvertToD3D for an intensity, as the Gouraud draw (0x00559240) computes it per vertex. */
static void lit_colour(uint32_t material, float intensity, uint32_t* color, uint32_t* specular) {
    const uint32_t threshold = rd32(material + 0x2C);
    if ((double)intensity > (double)(int32_t)threshold) {
        const int32_t span = (int32_t)(rd32(material + 0x14) - threshold);
        const float above = (float)(((double)intensity - (double)(int32_t)threshold) / (double)span);
        const float below = (float)(rdf(K_ONE) - (double)above);
        *color = channels(material + 8, below);
        *specular = channels(material + 8, above);
    } else {
        const float lit = (float)((double)intensity / (double)(int32_t)threshold *
                                      (*(const double*)ADDR(K_ONE_DOUBLE) - rdf(material + 0x30)) + rdf(material + 0x30));
        const float ambient = (float)(rdf(K_ONE) - (double)lit);
        *color = add_colours(channels(material + 4, ambient), channels(material + 8, lit));
        *specular = 0;
    }
}

/* The fog table at a normalised camera depth, in the specular alpha. */
static uint32_t vertex_fog(float depth) {
    const uint32_t entries = rd32(FOG_ENTRIES), table = rd32(FOG_TABLE);
    double at_depth = (double)depth * (double)(int32_t)entries, fog;
    float at = (float)at_depth, factor;
    uint32_t index, fog_bits;
    if (!entries || !table) return 0xFF000000u;
    if (!(at_depth >= rdf(K_ZERO))) at = 0.0f;
    index = float_to_int(bits_of(at));
    if (index < entries - 1u)
        fog = (rdf(table + index * 4u + 4u) - rdf(table + index * 4u)) * ((double)at - (double)(int32_t)index) + rdf(table + index * 4u);
    else
        fog = rdf(table + entries * 4u - 4u);
    factor = (float)((rdf(FOG_SCALE) * rdf(K_HALF) + rdf(K_ONE)) - fog * rdf(FOG_SCALE));
    fog_bits = bits_of(factor);
    if (fog_bits & 0x80000000u) return 0;
    if (fog_bits >= rd32(FOG_SATURATED)) return 0xFF000000u;
    return (uint32_t)(int64_t)((double)factor * rdf(K_255)) << 24;
}

static uint8_t item_address(const instance_t* in, uint32_t j) {
    return jpt_mesh_address(&in->mesh->polygons[j], in->address[j], (in->features[j] & JPT_ERF_TRANSPARENT) != 0);
}

static int item_order(const void* a, const void* b) {
    const item_t *x = (const item_t*)a, *y = (const item_t*)b;
    if (x->transparent != y->transparent) return x->transparent ? 1 : -1;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    /* Within a texture, far to near: the filtered edges blend over what lies behind; across textures the depth buffer
     * orders them, as one batch per texture needs. */
    if (x->transparent && x->depth != y->depth) return x->depth > y->depth ? -1 : 1;
    if (x->instance != y->instance) return x->instance < y->instance ? -1 : 1;
    return x->polygon < y->polygon ? -1 : x->polygon > y->polygon;
}

static uint32_t collect_items(void) {
    uint32_t n = 0;
    if (!reserve((void**)&Q.items, &Q.item_cap, Q.poly_count + 1u, sizeof *Q.items)) return 0;
    for (uint32_t i = Q.from; i < Q.instance_count; ++i) {
        const instance_t* in = &Q.instances[i];
        if (in->store) continue;
        for (uint32_t k = 0; k < in->poly_count; ++k) {
            const uint32_t j = Q.polys[in->polys + k];
            const jpt_mesh_polygon_t* p = &in->mesh->polygons[j];
            const surface_t* s = &Q.surfaces[in->surfaces + p->surface];
            item_t* it;
            if (!s->valid) {
                s_stats.evicted++;
                continue;
            }
            it = &Q.items[n++];
            it->instance = i;
            it->polygon = j;
            it->transparent = (uint8_t)((in->features[j] & JPT_ERF_TRANSPARENT) != 0);
            it->key = (uint64_t)s->iface << 8 | item_address(in, j);
            it->depth = 0.0f;
            for (uint32_t c = 0; c < p->count; ++c) {
                const float d = Q.screens[in->screens + in->mesh->vertices[in->mesh->corners[p->first + c]].point].depth;
                if (d > it->depth) it->depth = d;
            }
        }
    }
    return n;
}

static void draw_batch(uint32_t dev, uint32_t* vertices) {
    if (*vertices) {
        const uint32_t args[5] = { TRIANGLE_LIST, TL_FVF, s_buffer, *vertices, DRAW_FLAGS };
        com_call(dev, DRAW_PRIMITIVE, args, 5);
        s_stats.batches++;
    }
    *vertices = 0;
}

typedef struct {
    float cx, depth, cz, u, v, light;
} corner_t;

static void tl_vertex(const surface_t* s, int lit, const corner_t* c, float x, float y, float rhw, const uint32_t* cached,
                      uint32_t out[8]) {
    const float sx = (float)(rdf(OFFSET_X) + (double)x), sy = (float)(rdf(OFFSET_Y) + (double)y);
    const float sz = (float)((bits_of(rhw) > rd32(Z_LIMIT) ? rdf(Z_LIMIT) : (double)rhw) * rdf(K_ONE));
    uint32_t color = 0xFFFFFFFFu, specular = 0;
    if (cached) color = cached[0], specular = cached[1];
    else if (lit) lit_colour(s->material, c->light, &color, &specular);
    out[0] = bits_of(sx);
    out[1] = bits_of(sy);
    out[2] = bits_of(sz);
    out[3] = bits_of(rhw);
    out[4] = color;
    out[5] = specular | vertex_fog(c->depth);
    out[6] = bits_of(c->u);
    out[7] = bits_of(c->v);
}

/* The corner's colour from its light, worked out once until the game lights it again. */
static const uint32_t* corner_colour(const instance_t* in, const surface_t* s, uint32_t corner) {
    jpt_mesh_lighting_t* l = in->lighting;
    if (!l->colour_ok[corner]) {
        lit_colour(s->material, l->light[corner], &l->colour[2u * corner], &l->colour[2u * corner + 1u]);
        l->colour_ok[corner] = 1;
    }
    return &l->colour[2u * corner];
}

static corner_t lerp_corner(const corner_t* a, const corner_t* b, float t) {
    corner_t c;
    c.cx = a->cx + (b->cx - a->cx) * t;
    c.depth = a->depth + (b->depth - a->depth) * t;
    c.cz = a->cz + (b->cz - a->cz) * t;
    c.u = a->u + (b->u - a->u) * t;
    c.v = a->v + (b->v - a->v) * t;
    c.light = a->light + (b->light - a->light) * t;
    return c;
}

/* The polygon's TL vertices; a polygon reaching nearer than the near plane is cut there, as the game's clipper does. */
static uint32_t polygon_vertices(const instance_t* in, uint32_t j, const surface_t* s, uint32_t out[][8]) {
    const jpt_mesh_polygon_t* p = &in->mesh->polygons[j];
    const int lit = (in->features[j] & JPT_RENDER_LIGHT) != 0;
    const float near_clip = in->camera.near_clip;
    corner_t c[JPT_MESH_MAX_CORNERS], cut[JPT_MESH_MAX_CORNERS + 1u];
    uint32_t behind = 0, n = 0;
    for (uint32_t k = 0; k < p->count; ++k) {
        const jpt_mesh_vertex_t* v = &in->mesh->vertices[in->mesh->corners[p->first + k]];
        const jpt_mesh_screen_t* q = &Q.screens[in->screens + v->point];
        c[k].cx = q->cx, c[k].depth = q->depth, c[k].cz = q->cz;
        c[k].u = v->uv[0], c[k].v = v->uv[1];
        c[k].light = in->light[p->first + k];
        behind += !(q->depth >= near_clip);
    }
    if (!behind) {
        for (uint32_t k = 0; k < p->count; ++k) {
            const jpt_mesh_vertex_t* v = &in->mesh->vertices[in->mesh->corners[p->first + k]];
            const jpt_mesh_screen_t* q = &Q.screens[in->screens + v->point];
            tl_vertex(s, lit, &c[k], q->x, q->y, q->rhw, lit ? corner_colour(in, s, p->first + k) : NULL, out[k]);
        }
        return p->count;
    }
    for (uint32_t k = 0; k < p->count; ++k) {
        const corner_t *a = &c[k], *b = &c[(k + 1u) % p->count];
        const int a_in = a->depth >= near_clip, b_in = b->depth >= near_clip;
        if (a_in) cut[n++] = *a;
        if (a_in != b_in) cut[n++] = lerp_corner(a, b, (near_clip - a->depth) / (b->depth - a->depth));
    }
    for (uint32_t k = 0; k < n; ++k) {
        const float inv = 1.0f / cut[k].depth;
        const float x = cut[k].cx * (in->camera.scale[0] * inv) + in->camera.origin[0];
        const float y = cut[k].cz * (in->camera.scale[1] * inv) + in->camera.origin[1];
        tl_vertex(s, lit, &cut[k], x, y, inv * in->camera.inv_z, NULL, out[k]);
    }
    return n;
}

static void emit(uint32_t dev, uint32_t items) {
    uint8_t* const buffer = (uint8_t*)ADDR(s_buffer);
    uint32_t vertices = 0, corners[JPT_MESH_MAX_CORNERS + 1u][8];
    uint64_t state = UINT64_MAX;
    for (uint32_t i = 0; i < items; ++i) {
        const item_t* it = &Q.items[i];
        const instance_t* in = &Q.instances[it->instance];
        const jpt_mesh_polygon_t* p = &in->mesh->polygons[it->polygon];
        const surface_t* s = &Q.surfaces[in->surfaces + p->surface];
        const uint64_t next = it->key << 1 | it->transparent;
        uint32_t count;
        if (next != state) {
            draw_batch(dev, &vertices);
            apply_state(dev, s->iface, (uint8_t)(it->key & 0xFFu), it->transparent);
            state = next;
        }
        if (vertices + 3u * (p->count - 1u) > BATCH_VERTICES) draw_batch(dev, &vertices);
        count = polygon_vertices(in, it->polygon, s, corners);
        for (uint32_t t = 1; t + 1u < count; ++t) {
            memcpy(buffer + (vertices++) * TL_BYTES, corners[0], TL_BYTES);
            memcpy(buffer + (vertices++) * TL_BYTES, corners[t], TL_BYTES);
            memcpy(buffer + (vertices++) * TL_BYTES, corners[t + 1u], TL_BYTES);
        }
        s_stats.polygons++;
        if (count > 2u) s_stats.triangles += count - 2u;
    }
    draw_batch(dev, &vertices);
}

/* The render list's software polygons, the ones the occlusion pass counts as occluders. */
static void note_software(uint32_t list, uint32_t frame, unsigned world) {
    uint32_t n, base;
    SW.count = 0;
    SW.frame = frame;
    SW.world = world;
    if ((s_depth_tested && s_depth_tested()) || !guest_read32(list, &n) || !guest_read32(list + 4u, &base) || !n || n > LIST_MOST ||
        !guest_readable(base, n * POLYGON_SIZE) || !reserve((void**)&SW.rects, &SW.cap, n, sizeof *SW.rects) ||
        !reserve((void**)&SW.index, &SW.index_cap, n, sizeof *SW.index))
        return;
    SW.base = base;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t p = base + i * POLYGON_SIZE;
        jpt_mesh_rect_t* r;
        if (!rd8(p + POLYGON_ACCEPT) || rd8(p + POLYGON_PRERASTERIZED) || rd32(p + POLYGON_HARDWARE)) continue;
        SW.index[SW.count] = i;
        r = &SW.rects[SW.count++];
        r->x0 = (int32_t)rd32(p + POLYGON_SCREEN);
        r->y0 = (int32_t)rd32(p + POLYGON_SCREEN + 4u);
        r->x1 = (int32_t)rd32(p + POLYGON_SCREEN + 8u);
        r->y1 = (int32_t)rd32(p + POLYGON_SCREEN + 12u);
        r->near_depth = (float)rdf(p + POLYGON_MIN_Z);
        r->far_depth = (float)rdf(p + POLYGON_MAX_Z);
    }
}

/* This frame's software polygons came after the offers. An instance one crosses is still drawn now, and the game takes
 * it back from the next frame; one they lie wholly behind moves to the end of the queue, to wait for them (L). */
static jpt_mesh_software_t instance_relation(instance_t* in, jpt_mesh_rect_t* wait) {
    return software_relation(in->mesh, &in->rect, Q.polys + in->polys, in->poly_count, Q.screens + in->screens,
                             in->camera.near_clip, 0, wait, NULL);
}

static void sort_overlaps(uint32_t frame) {
    uint32_t early = 0;
    for (uint32_t i = 0; i < Q.instance_count; ++i) {
        instance_t* in = &Q.instances[i];
        jpt_mesh_rect_t wait;
        const jpt_mesh_software_t r = instance_relation(in, &wait);
        if (r == JPT_MESH_SOFTWARE_CROSSING || (r == JPT_MESH_SOFTWARE_BEHIND && !s_late_on)) {
            in->lighting->game_until = frame + OVERLAP_FRAMES;
            s_stats.late_overlaps++;
        }
        if (r == JPT_MESH_SOFTWARE_BEHIND && s_late_on) {
            in->wait = wait;
            continue;
        }
        if (i != early) {
            const instance_t keep = Q.instances[early];
            Q.instances[early] = *in;
            Q.instances[i] = keep;
        }
        early++;
    }
    L.first = early;
    L.count = L.waiting = 0;
    if (early == Q.instance_count) return;
    if (!reserve((void**)&L.pending, &L.cap, Q.instance_count - early, sizeof *L.pending) ||
        !reserve((void**)&L.ready, &L.ready_cap, Q.instance_count - early, sizeof *L.ready) ||
        !reserve((void**)&L.rects, &L.rect_cap, Q.instance_count - early, sizeof *L.rects)) {
        L.first = Q.instance_count;
        return;
    }
    L.count = Q.instance_count - early;
    for (uint32_t k = 0; k < L.count; ++k) {
        uint32_t behind = 0;
        L.rects[k] = Q.instances[early + k].wait;
        for (uint32_t j = 0; j < SW.count; ++j) behind += (uint32_t)jpt_mesh_rect_behind(&SW.rects[j], &L.rects[k], 0);
        L.pending[k] = behind;
    }
    L.waiting = L.count;
}

/* The game's Direct3D device in its hardware mode, 0 when there is none. */
static uint32_t scene_device(void) {
    const uint32_t one = 1;
    if (rd32(MESH_DRAW_RENDERER) != 1u) guest_call_keep(MESH_DRAW_SET_MODE, MESH_DRAW_RENDERER, &one, 1, NULL);
    return rd32(MESH_DRAW_RENDERER) == 1u ? rd32(DEVICE) : 0;
}

static void store_reset(void) {
    for (uint32_t i = 0; i < G.mesh_count; ++i) {
        free(G.meshes[i].mode);
        free(G.meshes[i].group_of);
    }
    G.mesh_count = G.vertex_count = G.index_count = G.group_count = 0;
    if (G.table) memset(G.table, 0, (size_t)G.table_cap * sizeof *G.table);
    G.serial++;
}

static uint32_t mesh_hash(const jpt_mesh_t* mesh) {
    uint64_t v = (uint64_t)(uintptr_t)mesh;
    v ^= v >> 29;
    v *= 0x9E3779B97F4A7C15ull;
    return (uint32_t)(v >> 32);
}

static int table_put(uint32_t entry) {
    uint32_t i = mesh_hash(G.meshes[entry].mesh) & (G.table_cap - 1u);
    while (G.table[i]) i = (i + 1u) & (G.table_cap - 1u);
    G.table[i] = entry + 1u;
    return 1;
}

static int entry_arrays(store_mesh_t* s, const jpt_mesh_t* mesh) {
    const uint32_t n = mesh->polygon_count ? mesh->polygon_count : 1u;
    free(s->mode);
    free(s->group_of);
    s->mode = (uint8_t*)calloc(n, 1);
    s->group_of = (uint16_t*)malloc(n * sizeof *s->group_of);
    s->mesh = mesh;
    s->id = mesh->id;
    s->group_count = 0;
    s->built = s->broken = s->rebuilds = s->fails = 0;
    s->dirty = 1;
    if (s->mode && s->group_of) return 1;
    s->broken = 1;
    return 0;
}

/* The mesh's entry, created unbuilt and laid out afresh when a new decode took the old one's address; UINT32_MAX when
 * out of memory. */
static uint32_t store_entry(const jpt_mesh_t* mesh) {
    store_mesh_t* s;
    if (G.table_cap) {
        for (uint32_t i = mesh_hash(mesh) & (G.table_cap - 1u); G.table[i]; i = (i + 1u) & (G.table_cap - 1u)) {
            s = &G.meshes[G.table[i] - 1u];
            if (s->mesh != mesh) continue;
            if (s->id != mesh->id) entry_arrays(s, mesh);
            return G.table[i] - 1u;
        }
    }
    if ((G.mesh_count + 1u) * 2u > G.table_cap) {
        const uint32_t cap = G.table_cap ? G.table_cap * 2u : 1024u;
        uint32_t* table = (uint32_t*)calloc(cap, sizeof *table);
        if (!table) return UINT32_MAX;
        free(G.table);
        G.table = table;
        G.table_cap = cap;
        for (uint32_t e = 0; e < G.mesh_count; ++e) table_put(e);
    }
    if (!reserve((void**)&G.meshes, &G.mesh_cap, G.mesh_count + 1u, sizeof *G.meshes)) return UINT32_MAX;
    s = &G.meshes[G.mesh_count];
    memset(s, 0, sizeof *s);
    if (!entry_arrays(s, mesh)) {
        free(s->mode);
        free(s->group_of);
        return UINT32_MAX;
    }
    table_put(G.mesh_count);
    return G.mesh_count++;
}

void mesh_draw_gpu_corners(const jpt_mesh_t* m, jpt_mesh_gpu_vertex_t* out) {
    for (uint32_t j = 0; j < m->polygon_count; ++j) {
        const jpt_mesh_polygon_t* p = &m->polygons[j];
        for (uint32_t k = 0; k < p->count; ++k) {
            const jpt_mesh_vertex_t* v = &m->vertices[m->corners[p->first + k]];
            jpt_mesh_gpu_vertex_t* o = &out[p->first + k];
            o->x = m->points[v->point][0];
            o->y = m->points[v->point][1];
            o->z = m->points[v->point][2];
            o->u = v->uv[0];
            o->v = v->uv[1];
            o->corner = p->first + k;
            memcpy(o->plane, p->plane, sizeof o->plane);
        }
    }
}

void mesh_draw_gpu_rows(const float m[12], float rows[3][4]) {
    for (int r = 0; r < 3; ++r) {
        rows[r][0] = m[r];
        rows[r][1] = m[3 + r];
        rows[r][2] = m[6 + r];
        rows[r][3] = m[9 + r];
    }
}

static int drawn_polygon(const jpt_mesh_polygon_t* p) { return !(p->bits & JPT_MESH_NOT_DRAWN) && p->count >= 3u; }

static uint8_t group_mode(const store_mesh_t* s, uint32_t j) {
    const uint8_t transparent = (uint8_t)(s->mode[j] & MODE_TRANSPARENT);
    return (uint8_t)(jpt_mesh_address(&s->mesh->polygons[j], (uint8_t)(s->mode[j] & MODE_ADDRESS), transparent != 0) | transparent);
}

/* Appends the mesh's corners and its groups' triangle lists; an earlier layout stays behind, unused. */
static void store_build(store_mesh_t* s) {
    const jpt_mesh_t* m = s->mesh;
    const uint32_t base = G.vertex_count;
    uint32_t triangles = 0, groups = 0;
    s->dirty = 0;
    for (uint32_t j = 0; j < m->polygon_count; ++j)
        if (drawn_polygon(&m->polygons[j])) triangles += m->polygons[j].count - 2u;
    if (s->rebuilds >= STORE_REBUILDS || G.vertex_count + m->corner_count > STORE_VERTICES_MOST ||
        G.index_count + 3u * triangles > STORE_INDICES_MOST ||
        !reserve((void**)&G.vertices, &G.vertex_cap, G.vertex_count + m->corner_count, sizeof *G.vertices) ||
        !reserve((void**)&G.indices, &G.index_cap, G.index_count + 3u * triangles, sizeof *G.indices) ||
        !reserve((void**)&G.groups, &G.group_cap, G.group_count + m->polygon_count, sizeof *G.groups)) {
        s->broken = 1;
        return;
    }
    s->rebuilds++;
    /* A polygon no instance has lit yet takes the state a lit one of its surface has: usually its own. */
    if (reserve((void**)&G.guess, &G.guess_cap, m->surface_count + 1u, 1)) {
        memset(G.guess, 0, m->surface_count);
        for (uint32_t j = m->polygon_count; j-- > 0;)
            if ((s->mode[j] & MODE_KNOWN) && m->polygons[j].surface < m->surface_count)
                G.guess[m->polygons[j].surface] = (uint8_t)(s->mode[j] & (MODE_ADDRESS | MODE_TRANSPARENT));
        for (uint32_t j = 0; j < m->polygon_count; ++j)
            if (!(s->mode[j] & MODE_KNOWN) && m->polygons[j].surface < m->surface_count) s->mode[j] = G.guess[m->polygons[j].surface];
    }
    mesh_draw_gpu_corners(m, G.vertices + base);
    for (uint32_t j = 0; j < m->polygon_count; ++j) s->group_of[j] = NO_GROUP;
    G.vertex_count += m->corner_count;
    s->group_first = G.group_count;
    for (uint32_t j = 0; j < m->polygon_count; ++j) {
        const jpt_mesh_polygon_t* p = &m->polygons[j];
        const uint8_t mode = group_mode(s, j);
        store_group_t* g;
        if (!drawn_polygon(p) || s->group_of[j] != NO_GROUP) continue;
        g = &G.groups[G.group_count + groups];
        g->first_index = G.index_count;
        g->surface = p->surface;
        g->mode = mode;
        for (uint32_t i = j; i < m->polygon_count; ++i) {
            const jpt_mesh_polygon_t* q = &m->polygons[i];
            if (!drawn_polygon(q) || s->group_of[i] != NO_GROUP || q->surface != p->surface || group_mode(s, i) != mode)
                continue;
            s->group_of[i] = (uint16_t)groups;
            for (uint32_t t = 1; t + 1u < q->count; ++t) {
                G.indices[G.index_count++] = base + q->first;
                G.indices[G.index_count++] = base + q->first + t;
                G.indices[G.index_count++] = base + q->first + t + 1u;
            }
        }
        g->index_count = G.index_count - g->first_index;
        groups++;
    }
    G.group_count += groups;
    s->group_count = groups;
    s->built = 1;
}

/* The instance's visible polygons agree with the states its mesh was laid out with; a polygon lit for the first time
 * lays the mesh out again before the GPU draws it. */
static uint32_t gpu_entry(const instance_t* in) {
    const uint32_t e = store_entry(in->mesh);
    store_mesh_t* s;
    if (e == UINT32_MAX) return 0;
    s = &G.meshes[e];
    if (s->broken || s->mesh->polygon_count > NO_GROUP) return 0;
    for (uint32_t k = 0; k < in->poly_count; ++k) {
        const uint32_t j = Q.polys[in->polys + k];
        const uint8_t mode = (uint8_t)((in->address[j] & MODE_ADDRESS) |
                                       ((in->features[j] & JPT_ERF_TRANSPARENT) ? MODE_TRANSPARENT : 0u) | MODE_KNOWN);
        if (!(s->mode[j] & MODE_KNOWN)) {
            if (!s->built || (s->mode[j] | MODE_KNOWN) != mode) s->dirty = 1;
            s->mode[j] = mode;
        } else if (s->mode[j] != mode) {
            return 0;
        }
    }
    if (s->dirty) store_build(s);
    return s->built && !s->broken ? e + 1u : 0;
}

/* The fog the Gouraud draw applies, as a vertex_shade table the vertex shader reads. */
static int mesh_fog_slot(uint32_t* slot) {
    vertex_shade_fog_params_t params;
    const uint32_t table = rd32(FOG_TABLE);
    const int previous = vertex_shade_fog.current;
    if (!rd32(FOG_ENTRIES) || !table) {
        *slot = JPT_TERRAIN_NO_FOG;
        return 1;
    }
    if (rd32(FOG_ENTRIES) != VERTEX_SHADE_FOG_ENTRIES) return 0;
    params.scale = (float)rdf(FOG_SCALE);
    params.base = (float)(rdf(FOG_SCALE) * rdf(K_HALF) + rdf(K_ONE));
    params.saturated = rd32(FOG_SATURATED);
    params.to_byte = (float)rdf(K_255);
    if (!vertex_shade_fog_select((const float*)(const void*)ADDR(table), &params)) return 0;
    *slot = (uint32_t)vertex_shade_fog.current;
    vertex_shade_fog.current = previous;
    return 1;
}

static int same_camera(const jpt_mesh_camera_t* a, const jpt_mesh_camera_t* b) { return !memcmp(a, b, sizeof *a); }

static int instance_by_entry(const void* a, const void* b) {
    const instance_t *x = &Q.instances[*(const uint32_t*)a], *y = &Q.instances[*(const uint32_t*)b];
    if (x->store != y->store) return x->store < y->store ? -1 : 1;
    return *(const uint32_t*)a < *(const uint32_t*)b ? -1 : 1;
}

/* The instance's corner colours: the game's light through the surface's colour table, white where it shades nothing. */
static void instance_colours(const instance_t* in, uint32_t* out) {
    memset(out, 0, (size_t)in->mesh->corner_count * 8u);
    for (uint32_t k = 0; k < in->poly_count; ++k) {
        const uint32_t j = Q.polys[in->polys + k];
        const jpt_mesh_polygon_t* p = &in->mesh->polygons[j];
        const surface_t* s = &Q.surfaces[in->surfaces + p->surface];
        const int lit = (in->features[j] & JPT_RENDER_LIGHT) != 0;
        for (uint32_t c = p->first; c < p->first + p->count; ++c) {
            if (lit) memcpy(&out[2u * c], corner_colour(in, s, c), 8u);
            else out[2u * c] = 0xFFFFFFFFu;
        }
    }
}

/* The instances the GPU draws from the store, one instanced draw per mesh group; 0 leaves every instance to the
 * transformed vertices. Instances it could not take keep store == 0. */
static int draw_gpu(uint32_t dev) {
    const jpt_mesh_camera_t* camera = NULL;
    jpt_mesh_gpu_store_t store;
    jpt_mesh_gpu_draw_t draw;
    uint32_t taken = 0, colours = 0, fog;
    if (s_gpu_ok < 0) {
        s_gpu_ok = s_gpu(dev, NULL, NULL) != 0;
        host_log("renderer", "static meshes from GPU buffers, one instanced draw per mesh texture: %s",
                 s_gpu_ok ? "on" : "off (the renderer cannot draw them)");
    }
    if (!s_gpu_ok || !mesh_fog_slot(&fog)) return 0;
    if (!reserve((void**)&G.order, &G.order_cap, Q.instance_count, sizeof *G.order)) return 0;
    for (uint32_t i = Q.from; i < Q.instance_count; ++i) {
        instance_t* in = &Q.instances[i];
        uint32_t bad = 0;
        in->store = 0;
        if (camera && !same_camera(camera, &in->camera)) continue;
        for (uint32_t k = 0; k < in->poly_count && !bad; ++k)
            bad = !Q.surfaces[in->surfaces + in->mesh->polygons[Q.polys[in->polys + k]].surface].valid;
        if (bad || !(in->store = gpu_entry(in))) continue;
        if (!camera) camera = &in->camera;
        G.order[taken++] = i;
        colours += in->mesh->corner_count;
    }
    if (!taken) return 0;
    if (!reserve((void**)&G.instances, &G.instance_cap, taken, sizeof *G.instances) ||
        !reserve((void**)&G.colours, &G.colour_cap, 2u * colours, sizeof *G.colours)) {
        for (uint32_t i = 0; i < taken; ++i) Q.instances[G.order[i]].store = 0;
        return 0;
    }
    qsort(G.order, taken, sizeof *G.order, instance_by_entry);
    colours = 0;
    for (uint32_t i = 0; i < taken; ++i) {
        const instance_t* in = &Q.instances[G.order[i]];
        jpt_mesh_gpu_instance_t* g = &G.instances[i];
        mesh_draw_gpu_rows(in->m, g->row);
        memcpy(g->eye, in->eye, sizeof g->eye);
        g->colour_base = colours;
        instance_colours(in, &G.colours[2u * colours]);
        colours += in->mesh->corner_count;
    }
    store.serial = G.serial;
    store.vertices = G.vertices;
    store.vertex_count = G.vertex_count;
    store.indices = G.indices;
    store.index_count = G.index_count;
    memset(&draw, 0, sizeof draw);
    draw.frame = ++G.batch;
    draw.instances = G.instances;
    draw.instance_total = taken;
    draw.colours = G.colours;
    draw.colour_total = colours;
    draw.projection[0] = camera->scale[0];
    draw.projection[1] = camera->origin[0];
    draw.projection[2] = camera->scale[1];
    draw.projection[3] = camera->origin[1];
    draw.projection[4] = camera->inv_z;
    draw.offset[0] = (float)rdf(OFFSET_X);
    draw.offset[1] = (float)rdf(OFFSET_Y);
    draw.depth_cap = (float)rdf(Z_LIMIT);
    draw.depth_scale = (float)rdf(K_ONE);
    draw.near_y = camera->near_clip;
    draw.far_y = 3.0e38f;
    draw.fog_slot = fog;
    for (uint32_t run = 0; run < taken;) {
        const uint32_t entry = Q.instances[G.order[run]].store;
        store_mesh_t* s = &G.meshes[entry - 1u];
        uint32_t end = run;
        int failed = 0;
        while (end < taken && Q.instances[G.order[end]].store == entry) end++;
        if (!reserve((void**)&G.needed, &G.needed_cap, s->group_count + 1u, sizeof *G.needed)) failed = 1;
        else memset(G.needed, 0, (size_t)s->group_count * sizeof *G.needed);
        for (uint32_t i = run; i < end && !failed; ++i) {
            const instance_t* in = &Q.instances[G.order[i]];
            for (uint32_t k = 0; k < in->poly_count; ++k) {
                const uint16_t g = s->group_of[Q.polys[in->polys + k]];
                if (g != NO_GROUP && !G.needed[g]) G.needed[g] = 1u + (i - run);
            }
        }
        for (uint32_t g = 0; g < s->group_count && !failed; ++g) {
            const store_group_t* group = &G.groups[s->group_first + g];
            const instance_t* owner;
            if (!G.needed[g] || !group->index_count) continue;
            owner = &Q.instances[G.order[run + G.needed[g] - 1u]];
            apply_state(dev, Q.surfaces[owner->surfaces + group->surface].iface, (uint8_t)(group->mode & MODE_ADDRESS),
                        (uint8_t)((group->mode & MODE_TRANSPARENT) != 0));
            draw.first_index = group->first_index;
            draw.index_count = group->index_count;
            draw.first_instance = run;
            draw.instance_count = end - run;
            if (!s_gpu(dev, &store, &draw)) failed = 1;
            else s_stats.gpu_draws++;
        }
        if (failed) {
            if (++s->fails >= GPU_FAILS_MOST) s->broken = 1;
            s_stats.gpu_refused++;
            for (uint32_t i = run; i < end; ++i) Q.instances[G.order[i]].store = 0;
        } else {
            s_stats.gpu_instances += end - run;
            for (uint32_t i = run; i < end; ++i) {
                const instance_t* in = &Q.instances[G.order[i]];
                s_stats.polygons += in->poly_count;
            }
        }
        run = end;
    }
    s_stats.store_vertices = G.vertex_count;
    return 1;
}

/* Q.instances[from, to): from the GPU store where it can, else as transformed vertices. */
static void draw_instances(uint32_t dev, uint32_t from, uint32_t to) {
    const uint32_t count = Q.instance_count, previous = stable_terrain_set_polygon(0);
    uint32_t items;
    Q.from = from;
    Q.instance_count = to;
    if (!draw_gpu(dev))
        for (uint32_t i = from; i < to; ++i) Q.instances[i].store = 0;
    items = collect_items();
    qsort(Q.items, items, sizeof *Q.items, item_order);
    emit(dev, items);
    Q.from = 0;
    Q.instance_count = count;
    stable_terrain_set_polygon(previous);
}

static void finish_queue(void) {
    s_stats.frames++;
    reset_queue(Q.frame, Q.world);
}

/* Late instance k, its software polygons drawn: the game's textures may have moved since the flush. */
static void draw_late(uint32_t dev, uint32_t k) {
    const instance_t* in = &Q.instances[L.first + k];
    for (uint32_t s = 0; s < in->mesh->surface_count; ++s) {
        surface_t* e = &Q.surfaces[in->surfaces + s];
        if (e->valid && !still_linked(e)) e->valid = 0;
    }
    L.waiting--;
    draw_instances(dev, L.first + k, L.first + k + 1u);
    s_stats.late_drawn++;
}

/* Late instances draw out of the depth sort's order as the early ones do, so they cut out as the early ones do. */
static void late_cutout(int on) {
    mesh_draw_early_phase(on);
    if (s_cutout) s_cutout(on);
}

/* The depth sort's list is drawn: what still waits (a polygon the sort split never comes by under its own address) is
 * drawn now, after everything it lies in front of. */
static void finish_late(void) {
    const int64_t begin = perf_section_begin();
    const uint32_t dev = L.waiting ? scene_device() : 0;
    if (dev) late_cutout(1);
    for (uint32_t k = 0; k < L.count && L.waiting && dev; ++k) {
        if (!L.pending[k]) continue;
        L.pending[k] = 0;
        draw_late(dev, k);
        s_stats.late_at_end++;
    }
    if (dev) late_cutout(0);
    s_stats.undrawn += L.waiting;
    finish_queue();
    s_stats.draw_ms += perf_section_ms(begin, perf_section_begin());
}

/* A new list began before the last one was drawn to its end: its late instances have lost their place. */
static void drop_late(void) {
    s_stats.undrawn += L.waiting;
    finish_queue();
}

void mesh_draw_flush(uint32_t list, uint32_t frame, unsigned world) {
    const int64_t begin = perf_section_begin();
    uint32_t dev;
    if (L.count) drop_late();
    note_software(list, frame, world);
    if (!Q.instance_count) return;
    if (frame != Q.frame || world != Q.world || !s_buffer) {
        drop_queue();
        return;
    }
    if (!(dev = scene_device())) {
        s_stats.no_scene++;
        drop_queue();
        return;
    }
    sort_overlaps(frame);
    for (uint32_t i = 0; i < Q.surface_count; ++i)
        if (Q.surfaces[i].valid && !still_linked(&Q.surfaces[i])) Q.surfaces[i].valid = 0;
    if (world != G.world_seen) {
        store_reset();
        G.world_seen = world;
    }
    if (L.first) draw_instances(dev, 0, L.first);
    if (!L.count) finish_queue();
    s_stats.draw_ms += perf_section_ms(begin, perf_section_begin());
}

void mesh_draw_polygon_drawn(uint32_t polygon) {
    uint32_t at, lo = 0, hi = SW.count, ready, dev;
    if (!L.waiting || polygon < SW.base || (polygon - SW.base) % POLYGON_SIZE) return;
    at = (polygon - SW.base) / POLYGON_SIZE;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (SW.index[mid] < at) lo = mid + 1u;
        else hi = mid;
    }
    if (lo == SW.count || SW.index[lo] != at || !(ready = jpt_mesh_late_count_off(&SW.rects[lo], L.rects, L.count, L.pending, L.ready)))
        return;
    if (!(dev = scene_device())) {
        for (uint32_t i = 0; i < ready; ++i) L.pending[L.ready[i]] = 1;
        return;
    }
    {
        const int64_t begin = perf_section_begin();
        late_cutout(1);
        for (uint32_t i = 0; i < ready; ++i) draw_late(dev, L.ready[i]);
        late_cutout(0);
        s_stats.draw_ms += perf_section_ms(begin, perf_section_begin());
    }
    if (!L.waiting) finish_queue();
}

void mesh_draw_list_drawn(void) {
    if (L.count) finish_late();
}

void mesh_draw_set_late(int on) { s_late_on = on; }

void mesh_draw_set_depth_tested(int (*tested)(void)) { s_depth_tested = tested; }

void mesh_draw_set_cutout(void (*cutout)(int on)) { s_cutout = cutout; }

void mesh_draw_cutout_state(uint32_t func, uint32_t ref, uint32_t* out_func, uint32_t* out_ref) {
    *out_func = func;
    *out_ref = ref;
    if (func != CMP_ALWAYS && func != CMP_GREATER && func != CMP_GREATEREQUAL) return;
    *out_func = CMP_GREATEREQUAL;
    if ((ref & 0xFFu) < CUTOUT_REF) *out_ref = CUTOUT_REF;
}

static struct {
    uint32_t dev, func, ref;
    int held;
} C;

void mesh_draw_early_phase(int on) {
    if (on) {
        const uint32_t dev = rd32(DEVICE);
        uint32_t args[2], func, ref;
        C.held = 0;
        if (!s_buffer || !dev || rd32(MESH_DRAW_RENDERER) != 1u) return;
        *(uint32_t*)ADDR(s_buffer) = *(uint32_t*)ADDR(s_buffer + 4u) = UINT32_MAX;
        args[0] = RS_ALPHAFUNC, args[1] = s_buffer;
        com_call(dev, GET_RENDER_STATE, args, 2);
        args[0] = RS_ALPHAREF, args[1] = s_buffer + 4u;
        com_call(dev, GET_RENDER_STATE, args, 2);
        C.func = rd32(s_buffer);
        C.ref = rd32(s_buffer + 4u);
        if (C.func == UINT32_MAX || C.ref == UINT32_MAX) return;
        mesh_draw_cutout_state(C.func, C.ref, &func, &ref);
        if (func == C.func && ref == C.ref) return;
        render_state(dev, RS_ALPHAFUNC, func);
        render_state(dev, RS_ALPHAREF, ref);
        C.dev = dev;
        C.held = 1;
        return;
    }
    if (!C.held) return;
    C.held = 0;
    if (rd32(DEVICE) != C.dev) return;
    render_state(C.dev, RS_ALPHAFUNC, C.func);
    render_state(C.dev, RS_ALPHAREF, C.ref);
}

void mesh_draw_install(int on) {
    reset_queue(0, 0);
    SW.count = 0;
    store_reset();
    s_restore_pending = s_restored = 0;
    /* On Linux and x64 it belongs to one boot's guest heap. */
    s_buffer = on ? guest_persist(BATCH_VERTICES * TL_BYTES) : 0;
    s_on = on && s_buffer;
    if (on) host_log("renderer", "static and movable meshes drawn by the host once the game has lit them: %s", s_on ? "on" : "off (no memory)");
}

int mesh_draw_enabled(void) { return s_on; }

const char* mesh_draw_outcome_name(mesh_draw_outcome_t outcome) {
    static const char* const names[MESH_DRAW_OUTCOMES] = {
        "drawn by the host", "host drawing off", "first of the frame", "refreshed by the game", "not lit yet",
        "no camera", "texture not on the card", "behind the camera", "out of memory", "over a software polygon",
        "turning or moving, not lit again", "texture level loaded by the game",
    };
    return (unsigned)outcome < MESH_DRAW_OUTCOMES ? names[outcome] : "?";
}

void mesh_draw_stats(mesh_draw_stats_t* out) { *out = s_stats; }

void mesh_draw_reset_stats(void) { memset(&s_stats, 0, sizeof s_stats); }
