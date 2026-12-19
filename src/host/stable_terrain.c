#include "stable_terrain.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guest_abi.h"
#include "jpt_custom_level.h"
#include "jpt_fs.h"
#include "jpt_wtd.h"
#include "ddraw/d3d_translate.h"
#include "lift_regions.h"
#include "minimap_terrain.h"
#include "terrain_native.h"
#include "terrain_shadows.h"
#include "vertex_shade.h"

#define TRIANGLE_TEXTURE_VA GVA(0x0049FB30) /* CTexture* ptexTexture(CPolyIterator*), thiscall */
#define TRIANGLE_LIST_VA GVA(0x0049F3D0) /* CQuadRootTIN: the triangles in view, into the iterator's array; ret 0x10 */
#define TERRAIN_RENDER_VA GVA(0x0051CF90) /* the terrain's render shape into the pipeline's polygons; ret 0x1C */
#define RENDER_POLYGON_COUNT GVA(0x00732F2C)
#define HARDWARE_PRESENT GVA(0x006D0F1A)
#define HARDWARE_POLYGONS GVA(0x006D0E99)
#define TL_VERTICES GVA(0x00738340)
#define FOG_COUNT GVA(0x00732874)
#define FOG_TABLE GVA(0x00732878)
#define FOG_SCALE GVA(0x0064E734)
#define FOG_SATURATED GVA(0x0064E730)
#define FOG_HALF GVA(0x006474D4)
#define FOG_BIAS GVA(0x00645C34)
#define FOG_TO_BYTE GVA(0x0064DBCC)
#define DEPTH_CAP GVA(0x0064E72C)
#define SCREEN_OFFSET GVA(0x007382B8)
#define DEVICE_HOLDER GVA(0x006D0E9C)
#define BOUND_TEXTURE GVA(0x006D210C) /* the stage-0 texture the game last set */
#define MAIN_CAMERA_HOLDER GVA(0x0073F444)
#define HOLDER_CAMERA 0x14u
#define CAMERA_PROJECTION 0x104u /* x scale, x centre, y scale, y centre */
#define CAMERA_DEPTH 0x120u

#define TL_FAN 6u
#define TL_FVF 0x1C4u
#define MOST_POLYGON_VERTICES 0x80u
#define MOST_BATCH 0x10000u
#define RECORD_SLOTS 0x4000u
#define PAGE_SLOTS 0x800u
#define RASTER_SLOTS 0x1000u
#define RASTER_EPOCHS 64u /* a raster's page is looked at again this often: a freed raster's address can return with another page */
#define WTD_MOST (64u << 20)
#define HEIGHT_PROOF 64u
#define HEIGHT_REFUSAL 512u
#define NATIVE_ROOT_TOLERANCE 1.0f
#define REDRAW_SLACK (1.0 / 32.0) /* legacy pixels past a redrawn fan's edges, so that neighbouring fans meet */
#define REDRAW_DEPTH_MOST 1.01
#define REDRAW_RANGES 8u
#define REDRAW_LEAF_INDICES 3072u
#define LIST_ANCHORS 3u
#define LIST_DEPTH 24u /* levels of the game's quad tree: more than a 16-bit square has */
#define LIST_WAIT 8u    /* whole lists after a short one no polygon of which was seen */
#define LIST_RETRY 240u /* and after one whose frame the mesh did not draw */
#define VIEW_STEP 1.25
#define NODE_WHOLE_VIEW 0x7Fu
#define TEXTURE_AGE 6u /* int16 frames since the texture was last used; the game never expects it to wrap */
#define TEXTURE_AGE_MOST 0x7000
#define PRERASTERIZED_Z_BIAS 1.0025f /* fZBias: the depth scale of the game's redraw of a prerasterised polygon */
#define POLYGON_HARDWARE_TYPE 0x74u /* CRenderPolygon: 0 for a software polygon */
#define POLYGON_PRERASTERIZED 0x73u

typedef struct {
    double a, b, c, d, k;
} projection_t;

typedef struct {
    double x, y;
} quad_pos_t;

typedef struct {
    uint32_t epoch, texture;
    int32_t x0, y0, size, node;
    float uv[4];
    uint32_t info;
} record_t;

typedef struct {
    uint32_t epoch, texture, record;
    int multiple_maps;
} texture_slot_t;

typedef struct {
    record_t record;
    int valid;
} texture_hold_t;

typedef struct {
    uint32_t epoch, texture, device;
} covered_texture_t;

typedef struct {
    uint32_t raster, generation, epoch;
} noted_raster_t;

/* A camera-space plane as a function of the quad position: g . (qx, qy, h) + g0. */
typedef struct {
    double g[3], g0;
} quad_plane_t;

typedef struct {
    uint32_t first, end;
} index_range_t;

static int main_projection(projection_t* p);

enum { NODE_PENDING, NODE_MESH, NODE_GUEST };

static struct {
    stable_terrain_drawer_t drawer;
    stable_terrain_lights_t lights;
    stable_terrain_target_t scene_target;
    uint32_t restore_failed; /* the ground for which a software polygon's ground could not be drawn again */
    recomp_func_t texture_lifted;
    int ready, refused, native_ready;
    char refusal[96];
    jpt_wtd_mesh_t mesh;
    jpt_wtd_info_t mapping;
    terrain_native_t* native;
    const record_t* pending;
    uint32_t pending_polygon, surface_device;
    uint32_t current_polygon, covered_count;
    covered_texture_t covered[RECORD_SLOTS];
    covered_texture_t pages[PAGE_SLOTS];
    noted_raster_t rasters[RASTER_SLOTS];
    uint32_t page_count, page_generation, native_device;
    uint32_t scene, scene_epoch, native_scene;
    int native_mesh;
    jpt_terrain_draw_t native_frame;
    float pending_uv[MOST_POLYGON_VERTICES][2];
    int retail_geometry, surface_state;
    uint32_t clock, light_revision, clut_address, clut_texture, surface_fog_slot;
    int lighting_frozen, native_armed, validating, validation_seen, validation_failed, native_baked;
    uint32_t colours[8192];
    uint16_t raw[8192];
    int identity_ramp, ramp_new, default_set;
    unsigned default_light;
    float* points;
    uint32_t* lattice;
    uint32_t lattice_mask;
    uint32_t* node_epoch;
    uint32_t* node_texture;
    uint8_t* node_state;
    int32_t* node_parent;
    float* node_low;
    float* node_high;
    projection_t projection;
    int projection_valid;
    float screen_offset[2], depth_cap;
    jpt_terrain_mesh_t gpu_mesh;
    uint32_t serial;
    uint32_t epoch, batch_epoch;
    int frame_valid;
    float transform[12], near_y, far_y;
    record_t records[RECORD_SLOTS];
    texture_slot_t textures[RECORD_SLOTS];
    texture_hold_t holds[1024];
    uint32_t record_count;
    int records_full;
    int skip;
    uint32_t skip_count;
    int draw_pending;
    stable_terrain_stats_t stats;
} S;

/* The guest's terrain batch being drawn: its sorted polygon pointers and the mesh node of each. */
static struct {
    uint32_t array, total, epoch;
    int32_t last;
    int stable;
    const record_t** record;
    uint32_t capacity;
    jpt_terrain_draw_t draw;
} B;

/* The game's triangle list while the mesh draws the ground. */
static struct {
    recomp_func_t list_lifted, render_lifted, visit;
    int asked, shortened;
    uint32_t drawn_epoch; /* the terrain transform the last short list led to */
    uint32_t wait;
    uint32_t visited[LIST_ANCHORS];
    unsigned visited_count;
} L;

static float rdf(uint32_t va) {
    float f;
    memcpy(&f, (const void*)ADDR(va), 4);
    return f;
}

static uint32_t rd16(uint32_t va) {
    uint16_t v;
    memcpy(&v, (const void*)ADDR(va), 2);
    return v;
}

static uint32_t mix(uint32_t h) {
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    return h ^ (h >> 16);
}

static uint32_t record_hash(uint32_t texture, int32_t x0, int32_t y0, int32_t size) {
    return mix(texture * 0x9E3779B1u ^ (uint32_t)x0 * 0x85EBCA77u ^ (uint32_t)y0 * 0xC2B2AE3Du ^ (uint32_t)size * 0x27D4EB2Fu);
}

int stable_terrain_enabled(void) {
    const char* v = getenv("JPT_STABLE_TERRAIN");
    return !(v && v[0] == '0' && !v[1]);
}

static void refuse(const char* why) {
    if (S.refused) return;
    S.refused = 1;
    snprintf(S.refusal, sizeof S.refusal, "%s", why);
    host_log("terrain", "stable terrain off for this level: %s; the game's own terrain is drawn", why);
}

/* The terrain pages the batches bound since SetTextureMemSize last created them: unlike the polygons that use them,
 * they live as long as the level's page pool. */
static void pages_purge(void) {
    if (++S.page_generation == 0) {
        memset(S.pages, 0, sizeof S.pages);
        S.page_generation = 1;
    }
    S.page_count = 0;
}

void stable_terrain_pages_purged(void) { pages_purge(); }

static void release_mesh(void) {
    S.clock = S.light_revision = 0;
    S.clut_address = S.clut_texture = 0;
    S.native_baked = 0;
    S.identity_ramp = S.ramp_new = S.default_set = 0;
    terrain_native_close(S.native);
    S.native = NULL;
    jpt_wtd_mesh_free(&S.mesh);
    free(S.points);
    free(S.lattice);
    free(S.node_epoch);
    free(S.node_texture);
    free(S.node_state);
    free(S.node_parent);
    free(S.node_low);
    free(S.node_high);
    S.points = NULL;
    S.lattice = NULL;
    S.node_epoch = NULL;
    S.node_texture = NULL;
    S.node_state = NULL;
    S.node_parent = NULL;
    S.node_low = S.node_high = NULL;
    memset(&S.gpu_mesh, 0, sizeof S.gpu_mesh);
    S.ready = S.refused = S.native_ready = 0;
    S.frame_valid = 0;
    S.projection_valid = 0;
    S.lighting_frozen = S.native_armed = S.validating = 0;
    S.validation_seen = S.validation_failed = S.native_baked = 0;
    S.clut_texture = 0;
    S.pending = NULL;
    S.pending_polygon = 0;
    S.retail_geometry = 0;
    S.skip = 0;
    S.draw_pending = 0;
    pages_purge();
    S.native_scene = S.scene_epoch = 0;
    S.native_mesh = 0;
    L.asked = L.shortened = 0;
    L.drawn_epoch = L.wait = 0;
    B.stable = 0;
    B.array = 0;
}

/* The ground a terrain batch draws stays the picture's until the next batch: the engine can transform the terrain
 * again after drawing it, and the overlap fans, split pages and software polygons that follow still lie on it. */
static void next_scene(void) {
    if (++S.scene == 0) {
        memset(S.covered, 0, sizeof S.covered);
        S.native_scene = S.restore_failed = 0;
        S.scene = 1;
    }
    S.scene_epoch = S.epoch;
    S.covered_count = 0;
}

static int ground_drawn(uint32_t device) {
    return S.native_scene && S.native_scene == S.scene && S.native_device == device;
}

static void next_epoch(void) {
    if (++S.epoch == 0) {
        memset(S.records, 0, sizeof S.records);
        memset(S.textures, 0, sizeof S.textures);
        if (S.node_epoch) memset(S.node_epoch, 0, S.mesh.node_count * sizeof *S.node_epoch);
        S.batch_epoch = S.scene_epoch = 0;
        S.epoch = 1;
    }
    S.frame_valid = 0;
    S.projection_valid = 0;
    S.pending = NULL;
    S.surface_state = NODE_PENDING;
    S.surface_fog_slot = JPT_TERRAIN_NO_FOG;
    S.current_polygon = 0;
    S.record_count = 0;
    S.records_full = 0;
    S.skip = 0;
    S.skip_count = 0;
    S.draw_pending = 0;
    B.stable = 0;
}

static void log_summary(void) {
    static const char* const gate_names[STABLE_TERRAIN_GATES] = {
        "page while the game's ground is drawn", "page in a frame whose ground the game drew", "page not drawn as a TL fan",
        "page table full", "overlap fan without a polygon", "overlap fan before the mesh is armed",
        "overlap fan of a split or other polygon", "overlap fan of an uncovered texture", "overlap fan not the polygon's ring",
        "overlap fan neither the mesh nor the materials drew"
    };
    const stable_terrain_stats_t* s = &S.stats;
    terrain_native_stats_t n;
    char gates[640] = "";
    size_t used = 0;
    if (!s->batches && !s->nodes_drawn && !s->polygons_replaced && !s->unmapped_batches) return;
    terrain_native_stats(S.native, &n);
    for (unsigned i = 0; i < STABLE_TERRAIN_GATES && used < sizeof gates; ++i) {
        if (!s->gates[i]) continue;
        const int w = snprintf(gates + used, sizeof gates - used, "%s%s %llu", used ? ", " : "; not from the mesh: ",
                               gate_names[i], s->gates[i]);
        if (w < 0) break;
        used += (size_t)w;
    }
    host_log("terrain", "stable terrain: %llu terrain draws (%llu polygons replaced, %llu of them before the game sent them, %llu failures), %llu of "
             "%llu mesh batches from the mesh, %u material triangles on a %u grid at %.1f texels/m, %u materials, %llu light updates, "
             "%llu draws of a terrain page outside the mesh redrawn from the materials (%llu drawn by the game, %llu left "
             "out over the host's ground); ground in front of %llu software polygons drawn again from the mesh in %llu draws, %llu "
             "adaptive fans left out, %llu frames refused it (the game's fans drew there); overlap fans at the game's "
             "depth bias %llu, left out as the mesh could not redraw them %llu; %llu triangle lists with only the moving "
             "shadows' ground (%llu made whole, %llu not drawn)%s%s%s",
             s->nodes_drawn, s->polygons_replaced, s->polygons_left_out, s->draw_failures, s->stable_batches, s->batches, n.triangles, n.side,
             n.texels_per_metre, n.materials, n.light_updates, s->pages_redrawn, s->pages_fallback, s->pages_left_out,
             s->polygons_restored, s->restore_draws, s->fans_left_out, s->restore_failures, s->fans_biased,
             s->fans_dropped, s->lists_short, s->lists_repeated, s->lists_missed, gates,
             S.refused ? "; off: " : "", S.refused ? S.refusal : "");
}

static uint32_t lattice_key(uint32_t x, uint32_t y) { return x | y << 16; }

static int build_lattice(void) {
    uint32_t cap = 1;
    while (cap < S.mesh.point_count * 4u) cap <<= 1;
    S.lattice = (uint32_t*)calloc(cap, 2 * sizeof *S.lattice);
    if (!S.lattice) return 0;
    S.lattice_mask = cap - 1u;
    for (uint32_t i = 0; i < S.mesh.point_count; i++) {
        const jpt_wtd_quad_t* q = &S.mesh.quad[i];
        if (q->x < 0 || q->y < 0 || q->x > 0xFFFF || q->y > 0xFFFF) continue;
        const uint32_t key = lattice_key((uint32_t)q->x, (uint32_t)q->y);
        uint32_t h = mix(key) & S.lattice_mask;
        while (S.lattice[2 * h]) h = (h + 1u) & S.lattice_mask;
        S.lattice[2 * h] = key + 1u;
        S.lattice[2 * h + 1] = i;
    }
    return 1;
}

static int build_parents(void) {
    S.node_parent = (int32_t*)malloc(S.mesh.node_count * sizeof *S.node_parent);
    if (!S.node_parent) return 0;
    for (uint32_t i = 0; i < S.mesh.node_count; i++) S.node_parent[i] = -1;
    for (uint32_t i = 0; i < S.mesh.node_count; i++) {
        const int32_t c = S.mesh.nodes[i].child;
        if (c < 0) continue;
        if ((uint32_t)c + 4u > S.mesh.node_count || (uint32_t)c <= i) return 0;
        for (int32_t k = 0; k < 4; k++) S.node_parent[c + k] = (int32_t)i;
    }
    return 1;
}

/* Each node's height range; an inner node's triangles are exactly its four children's. */
static int build_node_heights(void) {
    S.node_low = (float*)malloc(S.mesh.node_count * sizeof *S.node_low);
    S.node_high = (float*)malloc(S.mesh.node_count * sizeof *S.node_high);
    if (!S.node_low || !S.node_high) return 0;
    for (uint32_t i = S.mesh.node_count; i-- > 0;) {
        const jpt_wtd_mesh_node_t* n = &S.mesh.nodes[i];
        float low = INFINITY, high = -INFINITY;
        if (n->first > S.mesh.index_count || n->count > S.mesh.index_count - n->first || n->count % 3u) return 0;
        if (n->child >= 0) {
            /* redraw_ranges merges in visit order: children follow their parent and split its range in order. */
            const uint32_t c = (uint32_t)n->child;
            uint32_t next = n->first;
            if (c <= i || S.mesh.node_count - c < 4u) return 0;
            for (uint32_t k = 0; k < 4u; ++k) {
                if (S.mesh.nodes[c + k].first != next) return 0;
                next += S.mesh.nodes[c + k].count;
                low = fminf(low, S.node_low[c + k]);
                high = fmaxf(high, S.node_high[c + k]);
            }
            if (next != n->first + n->count) return 0;
        } else {
            for (uint32_t k = n->first; k < n->first + n->count; ++k) {
                const uint32_t p = S.mesh.indices[k];
                if (p >= S.mesh.point_count) return 0;
                low = fminf(low, S.points[3u * p + 2u]);
                high = fmaxf(high, S.points[3u * p + 2u]);
            }
        }
        S.node_low[i] = low;
        S.node_high[i] = high;
    }
    return 1;
}

static int lattice_point(uint32_t x, uint32_t y, uint32_t* index) {
    const uint32_t key = lattice_key(x, y);
    for (uint32_t h = mix(key) & S.lattice_mask;; h = (h + 1u) & S.lattice_mask) {
        if (!S.lattice[2 * h]) return 0;
        if (S.lattice[2 * h] == key + 1u) {
            *index = S.lattice[2 * h + 1];
            return 1;
        }
    }
}

static void begin_level(void) {
    log_summary();
    release_mesh();
    memset(S.holds, 0, sizeof S.holds);
    memset(&S.stats, 0, sizeof S.stats);
    next_epoch();
}

int stable_terrain_load(const char* source, const uint8_t* bytes, size_t length) {
    char problem[128] = { 0 };
    jpt_wtd_t* wtd;
    begin_level();
    if (!S.drawer || !bytes || !length) return 0;
    wtd = jpt_wtd_open(bytes, length, problem, sizeof problem);
    if (!wtd || !jpt_wtd_mesh(wtd, &S.mesh)) {
        host_log("terrain", "%s: %s %s; the game's own terrain is drawn", source, wtd ? "cannot be meshed" : "unreadable", problem);
        jpt_wtd_close(wtd);
        release_mesh();
        return 0;
    }
    jpt_wtd_describe(wtd, &S.mapping);
    jpt_wtd_close(wtd);
    S.points = (float*)malloc((size_t)S.mesh.point_count * 3u * sizeof *S.points);
    S.node_epoch = (uint32_t*)calloc(S.mesh.node_count, sizeof *S.node_epoch);
    S.node_texture = (uint32_t*)calloc(S.mesh.node_count, sizeof *S.node_texture);
    S.node_state = (uint8_t*)calloc(S.mesh.node_count, 1);
    if (!S.mesh.node_count || !S.points || !S.node_epoch || !S.node_texture || !S.node_state || !build_lattice() || !build_parents()) {
        host_log("terrain", "%s: no usable terrain mesh; the game's own terrain is drawn", source);
        release_mesh();
        return 0;
    }
    for (uint32_t i = 0; i < S.mesh.point_count; i++) {
        S.points[3 * i] = (float)S.mesh.quad[i].x;
        S.points[3 * i + 1] = (float)S.mesh.quad[i].y;
        S.points[3 * i + 2] = -8.0f * (float)S.mesh.quad[i].s;
    }
    if (!build_node_heights()) {
        host_log("terrain", "%s: no usable terrain mesh; the game's own terrain is drawn", source);
        release_mesh();
        return 0;
    }
    S.serial++;
    S.gpu_mesh.serial = S.serial;
    S.gpu_mesh.points = S.points;
    S.gpu_mesh.point_count = S.mesh.point_count;
    S.gpu_mesh.indices = S.mesh.indices;
    S.gpu_mesh.index_count = S.mesh.index_count;
    S.stats.points = S.mesh.point_count;
    S.stats.triangles = S.mesh.index_count / 3u;
    S.stats.ready = S.ready = 1;
    host_log("terrain", "%s: terrain map of %u points, %u triangles and %u nodes", source,
             S.mesh.point_count, S.mesh.index_count / 3u, S.mesh.node_count);
    return 1;
}

int stable_terrain_materials(const char* path, const jpt_groff_t* world) {
    terrain_native_source_t source;
    terrain_native_t* native;
    terrain_materials_t* materials;
    const char* problem = NULL;
    if (!S.ready || !world) return 0;
    if (!(S.mapping.quad_to_world[0] > 0.0f) || !(S.mapping.quad_to_world[2] > 0.0f)) return 0;
    terrain_native_close(S.native);
    S.native = NULL;
    S.native_ready = 0;
    S.native_armed = S.validating = 0;
    S.clut_address = 0;
    materials = terrain_materials_open(path, world, S.mapping.world_x0, S.mapping.world_y0,
                                        S.mapping.world_w, S.mapping.world_h);
    if (!materials) {
        refuse("the level's ground materials could not be read");
        return 0;
    }
    if (!terrain_materials_native(materials, &source, &problem)) {
        terrain_materials_close(materials);
        refuse(problem);
        return 0;
    }
    native = terrain_native_open(&source, &S.mapping, S.serial);
    free(source.textures);
    free(source.triangles);
    terrain_materials_close(materials);
    if (!native) {
        refuse("cannot build the ground material grid");
        return 0;
    }
    S.native = native;
    S.native_ready = 1;
    S.lighting_frozen = 0;
    S.native_baked = 0;
    S.clut_texture = 0;
    S.validating = 1;
    S.identity_ramp = 1;
    S.ramp_new = 0;
    S.default_set = 0;
    S.default_light = 31u;
    S.validation_seen = S.validation_failed = 0;
    {
        terrain_native_stats_t n;
        terrain_native_stats(native, &n);
        S.stats.materials_triangles = n.triangles;
        S.stats.map_side = n.side;
        S.stats.map_density = n.texels_per_metre;
        host_log("terrain", "fixed terrain materials: %u triangles over %u materials on a %u grid at %.1f texels/m; "
                 "%u texels of base texture", n.triangles, n.materials, n.side, n.texels_per_metre, n.base_texels);
    }
    return 1;
}

void stable_terrain_world_loaded(const char* path, const jpt_groff_t* world) {
    char terrain[JPT_CUSTOM_LEVEL_PATH_MAX], name[JPT_CUSTOM_LEVEL_PATH_MAX + 8], file[JPT_CUSTOM_LEVEL_PATH_MAX];
    uint64_t length = 0;
    jpt_fs_file_t* f;
    uint8_t* bytes = NULL;
    begin_level();
    if (!S.drawer || !world) return;
    terrain[0] = file[0] = 0;
    jpt_groff_terrain_file(world, terrain, sizeof terrain);
    if (!terrain[0] || (size_t)snprintf(name, sizeof name, "%s.wtd", terrain) >= sizeof name) return;
    if (!jpt_custom_level_find(name, file, sizeof file) && !jpt_custom_level_game_file(name, file, sizeof file)) {
        host_log("terrain", "%s: no %s; the game's own terrain is drawn", path ? path : "world", name);
        return;
    }
    f = jpt_fs_open_read(file, &length);
    if (f && length && length <= WTD_MOST && (bytes = (uint8_t*)malloc((size_t)length)) != NULL &&
        !jpt_fs_read_at(f, 0, bytes, (size_t)length)) {
        free(bytes);
        bytes = NULL;
    }
    if (f) jpt_fs_close(f);
    if (!bytes) {
        host_log("terrain", "%s: unreadable; the game's own terrain is drawn", file);
        return;
    }
    if (stable_terrain_load(file, bytes, (size_t)length)) {
        S.retail_geometry = 1;
        stable_terrain_materials(path, world);
    }
    free(bytes);
}

static int32_t texture_node(uint32_t info) {
    uint32_t owner, v0, v1;
    if (!info || !guest_readable(info, 0x40) || !(owner = MEM32(info + 0x10)) || !guest_readable(owner, 0x30) ||
        !(v0 = MEM32(owner + 0x10)) || !(v1 = MEM32(owner + 0x14)) || !guest_readable(v0, 4) || !guest_readable(v1, 4))
        return -1;
    return jpt_wtd_mesh_node(&S.mesh, (int)rd16(v0), (int)rd16(v0 + 2), (int)rd16(v1) - (int)rd16(v0));
}

/* The terrain texture no longer sizes itself to the game's dynamic pages. */
void GHOOK(0x00492730)(void) {
}

static int read_ramp(uint32_t texture) {
    uint32_t holder, address;
    if (!texture || !guest_readable(texture, 0x30) || !(holder = MEM32(texture + 0x2C)) ||
        !guest_readable(holder, 12) || !(address = MEM32(holder + 8))) return 0;
    if (!guest_readable(address, sizeof(guest_clut_t))) return 0;
    const guest_clut_t* clut = (const guest_clut_t*)ADDR(address);
    if (clut->rows != 32 || clut->depths != 1 || clut->entries != 256 || clut->pixel_bytes != 2 ||
        !clut->table || !guest_readable(clut->table, sizeof S.raw)) return 0;
    const uint8_t* channels = clut->channels;
    if (channels[0] > 15 || channels[2] > 15 || channels[4] > 15 ||
        channels[1] > 7 || channels[3] > 7 || channels[5] > 7) return 0;
    if (address != S.clut_address || memcmp(S.raw, (const void*)ADDR(clut->table), sizeof S.raw)) {
        memcpy(S.raw, (const void*)ADDR(clut->table), sizeof S.raw);
        for (unsigned i = 0; i < 8192; ++i) {
            uint32_t rgb = 0;
            for (unsigned k = 0; k < 6; k += 2) {
                const unsigned mask = 255u >> channels[k + 1];
                rgb = (rgb << 8) | ((((unsigned)S.raw[i] >> channels[k]) & mask) * 255u + mask / 2u) / mask;
            }
            S.colours[i] = 0xFF000000u | rgb;
        }
        ++S.light_revision;
        S.clut_address = address;
        S.clut_texture = texture;
        S.ramp_new = 1;
        if (S.native) terrain_native_light_rows(S.native, S.colours, 32);
    }
    return 1;
}

static unsigned raster_average_light(const uint8_t* pixels, unsigned w, unsigned h, unsigned pitch) {
    unsigned long long sum = 0, count = 0;
    const unsigned step = w * h > 4096u ? 8u : 1u;
    for (unsigned r = 0; r < h; r += step) {
        const uint8_t* row = pixels + (size_t)r * pitch * 2u;
        for (unsigned c = 0; c < w; c += step) {
            sum += row[2u * c + 1u] & 31u;
            ++count;
        }
    }
    return count ? (unsigned)((sum + count / 2u) / count) : 31u;
}

static const jpt_wtd_mesh_node_t* light_leaf(int x, int y) {
    const jpt_wtd_mesh_node_t* n = S.mesh.nodes;
    if (x < n->x0 || x >= n->x0 + n->size || y < n->y0 || y >= n->y0 + n->size) return NULL;
    while (n->child >= 0) {
        const int right = x >= n->x0 + n->size / 2, top = y >= n->y0 + n->size / 2;
        n = S.mesh.nodes + n->child + (top ? (right ? 2 : 3) : (right ? 1 : 0));
    }
    return n;
}

static int edge_slope(const jpt_wtd_mesh_node_t* n, const jpt_wtd_quad_t* q, int vertical, int positive, float* slope) {
    if (!n) {
        *slope = 0;
        return 1;
    }
    const int x = n->x0 + (positive && vertical ? n->size : 0);
    const int y = n->y0 + (positive && !vertical ? n->size : 0);
    uint32_t a, b;
    if (!lattice_point((uint32_t)x, (uint32_t)y, &a) ||
        !lattice_point((uint32_t)(vertical ? x : x + n->size), (uint32_t)(vertical ? y + n->size : y), &b)) return 0;
    const double t = (double)(vertical ? q->y - y : q->x - x) / n->size;
    const double edge = S.mesh.quad[a].s * (1.0 - t) + S.mesh.quad[b].s * t;
    *slope = (float)((positive ? edge - q->s : q->s - edge) * S.mapping.coef_to_world /
                     (n->size * (double)S.mapping.quad_to_world[vertical ? 0 : 2]));
    return isfinite(*slope);
}

static int bake_light(uint32_t texture) {
    const guest_clut_t* c;
    jpt_lit_lights_t lights;
    float diffuse, gamma[514];
    if (!S.native || !S.clut_address) return 0;
    c = (const guest_clut_t*)ADDR(S.clut_address);
    if (!S.lights || !S.lights(texture, &lights, &diffuse, gamma) || !(gamma[1] > 0) ||
        !(c->shade_scale > 0) || c->shaded_rows < 2 || c->shaded_rows > 32) return 0;
    float* levels = (float*)malloc(sizeof *levels * S.mesh.point_count);
    if (!levels) return 0;
    int ok = 0;
    for (uint32_t i = 0; i < S.mesh.point_count; ++i) {
        const jpt_wtd_quad_t* q = S.mesh.quad + i;
        const jpt_wtd_mesh_node_t* leaf = light_leaf(q->x, q->y);
        float dx, dy, west, south;
        if (!edge_slope(leaf, q, 1, 1, &dx) || !edge_slope(leaf, q, 0, 1, &dy) ||
            !edge_slope(light_leaf(q->x - 1, q->y), q, 1, 0, &west) ||
            !edge_slope(light_leaf(q->x, q->y - 1), q, 0, 0, &south)) goto done;
        /* Retail d3GetNormal accumulates both preceding edges into Y. */
        dy += west + south;
        const float inv = 1.0f / sqrtf(dx * dx + dy * dy + 4);
        float value = fminf(1.0f, fmaxf(0.0f, lights.ambient));
        for (int j = 0; j < lights.count; ++j) {
            const float* l = lights.light[j].towards;
            const float dot = (2 * l[2] - dx * l[0] - dy * l[1]) * inv;
            const float strength = fminf(1.0f, fmaxf(0.0f, lights.light[j].strength));
            if (!isfinite(dot)) goto done;
            if (dot > 0) value += (1 - value) * dot * strength * .995f;
        }
        const float at = (value * diffuse + gamma[0]) * gamma[1];
        if (!(at >= 0 && at < 512)) goto done;
        const float row = fmaxf(c->start, gamma[2 + (unsigned)at]) * c->shade_scale + c->shade_offset;
        if (!(row >= 0 && row < 32)) goto done;
        levels[i] = floorf(row * 256) / 256;
    }
    ok = terrain_native_static(S.native, &S.mesh, levels, c->start * c->shade_scale + c->shade_offset >= .999f);
done:
    free(levels);
    return ok;
}

static void native_apply_light(uint32_t texture, const uint8_t* pixels, unsigned w, unsigned h, unsigned pitch) {
    if (!S.ramp_new) return;
    S.ramp_new = 0;
    if (S.identity_ramp && S.native) {
        S.identity_ramp = 0;
        if (!S.lighting_frozen && !S.default_set) {
            S.default_set = 1;
            if (bake_light(texture)) {
                S.native_baked = 1;
                return;
            }
            S.default_light = raster_average_light(pixels, w, h, pitch);
            terrain_native_default_light(S.native, S.default_light);
        }
    }
}

void GHOOK(0x00495292)(void) {
    uint32_t info, raster, w, h, pitch, pixels, texture, rect;
    int32_t id;
    if (!S.native_ready || S.refused || g_esp < 4096u || !guest_readable(g_esp, 0x38)) return;
    info = g_esi;
    raster = MEM32(g_esp + 0x30);
    rect = MEM32(g_esp + 0x34);
    id = texture_node(info);
    if (id < 0) return;
    if (!raster || !guest_readable(raster, 0x1C)) return;
    w = MEM32(raster + 8);
    h = MEM32(raster + 12);
    pitch = MEM32(raster + 0x14);
    pixels = MEM32(raster + 0x18);
    texture = MEM32(info + 0x14);
    if (w < 3u || h < 3u || w > 256u || h > 256u || pitch < w || pitch > 4096u || MEM32(raster + 0x10) != 16 ||
        w != MEM32(info + 0x38) || h != MEM32(info + 0x3C) || !pixels ||
        !guest_readable(pixels, ((h - 1u) * pitch + w) * 2u) || !read_ramp(texture)) return;
    uint32_t dirty[4];
    if (rect) {
        if (!guest_readable(rect, sizeof dirty)) return;
        memcpy(dirty, (const void*)ADDR(rect), sizeof dirty);
    } else native_apply_light(texture, (const uint8_t*)ADDR(pixels), w, h, pitch);
    terrain_native_light(S.native, S.mesh.nodes[id].x0, S.mesh.nodes[id].y0, S.mesh.nodes[id].size,
                         (const uint8_t*)ADDR(pixels), w, h, pitch, rect ? dirty : NULL, S.lighting_frozen);
    S.stats.light_updates++;
}

static void bind_material(jpt_terrain_draw_t* draw) {
    if (!S.native_ready) return;
    draw->uv[0] = 1.0f;
    draw->uv[1] = 0.0f;
    draw->uv[2] = 1.0f;
    draw->uv[3] = 0.0f;
    draw->page = NULL;
    draw->materials = terrain_native_view(S.native);
    draw->serial = S.serial;
}

static void transform_hook(void) {
    const uint32_t E = g_esp;
    uint32_t list, clip;
    float m[12];
    if (!S.ready || E < 0x1000u) return;
    list = MEM32(E + 0x10);
    if (!list || g_edx != MEM32(list + 0x14)) return;
    if (S.validating && S.validation_seen) {
        if (S.validation_failed) refuse("the terrain materials do not cover every terrain polygon");
        else {
            S.validating = 0;
            S.native_armed = 1;
        }
    }
    S.validation_seen = S.validation_failed = 0;
    next_epoch();
    clip = MEM32(E + 0x14);
    if (S.refused || !clip) return;
    for (unsigned k = 0; k < 12; k++)
        if (!isfinite(m[k] = rdf(E + 0x28 + 4 * k))) return;
    memcpy(S.transform, m, sizeof m);
    S.near_y = rdf(clip + 0x18);
    S.far_y = rdf(clip + 0x20);
    S.frame_valid = isfinite(S.near_y) && isfinite(S.far_y) && S.far_y > S.near_y;
    S.projection_valid = main_projection(&S.projection);
    S.screen_offset[0] = rdf(SCREEN_OFFSET);
    S.screen_offset[1] = rdf(SCREEN_OFFSET + 4);
    S.depth_cap = rdf(DEPTH_CAP);
    if (!isfinite(S.screen_offset[0]) || !isfinite(S.screen_offset[1]) || !isfinite(S.depth_cap)) S.projection_valid = 0;
}

static const record_t* find_record(uint32_t texture, int32_t x0, int32_t y0, int32_t size) {
    for (uint32_t h = record_hash(texture, x0, y0, size) & (RECORD_SLOTS - 1u);; h = (h + 1u) & (RECORD_SLOTS - 1u)) {
        const record_t* r = &S.records[h];
        if (r->epoch != S.epoch) return NULL;
        if (r->texture == texture && r->x0 == x0 && r->y0 == y0 && r->size == size) return r;
    }
}

static const texture_slot_t* texture_record(uint32_t texture) {
    for (uint32_t h = mix(texture) & (RECORD_SLOTS - 1u);; h = (h + 1u) & (RECORD_SLOTS - 1u)) {
        const texture_slot_t* t = &S.textures[h];
        if (t->epoch != S.epoch) return NULL;
        if (t->texture == texture) return t;
    }
}

static texture_hold_t* hold_find(uint32_t texture) {
    for (unsigned i = 0; i < sizeof S.holds / sizeof S.holds[0]; ++i)
        if (S.holds[i].valid && S.holds[i].record.texture == texture) return &S.holds[i];
    return NULL;
}

static void hold_save(const record_t* r) {
    texture_hold_t* h = hold_find(r->texture);
    if (!h) {
        for (unsigned i = 0; i < sizeof S.holds / sizeof S.holds[0]; ++i)
            if (!S.holds[i].valid) {
                h = &S.holds[i];
                break;
            }
    }
    if (!h) return;
    h->record = *r;
    h->valid = 1;
}

static void record_texture(uint32_t iterator, uint32_t texture) {
    const uint32_t triangle = MEM32(iterator + 0x24), node = triangle ? MEM32(triangle + 0x20) : 0;
    const uint32_t info = node ? MEM32(node + 0x2C) : 0;
    uint32_t v0, v1, h;
    int32_t x0, y0, size;
    record_t* r;
    if (!info || !texture || MEM32(info + 0x14) != texture) return;
    v0 = MEM32(node + 0x10);
    v1 = MEM32(node + 0x14);
    if (!v0 || !v1) return;
    x0 = (int32_t)rd16(v0);
    y0 = (int32_t)rd16(v0 + 2);
    size = (int32_t)rd16(v1) - x0;
    if (size <= 0) return;
    for (h = record_hash(texture, x0, y0, size) & (RECORD_SLOTS - 1u);; h = (h + 1u) & (RECORD_SLOTS - 1u)) {
        r = &S.records[h];
        if (r->epoch != S.epoch) break;
        if (r->texture == texture && r->x0 == x0 && r->y0 == y0 && r->size == size) return;
    }
    if (S.record_count >= RECORD_SLOTS / 2u) {
        if (!S.records_full) S.stats.records_full++;
        S.records_full = 1;
        return;
    }
    r->epoch = S.epoch;
    r->texture = texture;
    r->x0 = x0;
    r->y0 = y0;
    r->size = size;
    r->node = jpt_wtd_mesh_node(&S.mesh, x0, y0, size);
    r->info = info;
    for (unsigned k = 0; k < 4; k++) r->uv[k] = rdf(info + 0x18 + 4 * k);
    hold_save(r);
    S.record_count++;
    for (uint32_t t = mix(texture) & (RECORD_SLOTS - 1u);; t = (t + 1u) & (RECORD_SLOTS - 1u)) {
        texture_slot_t* slot = &S.textures[t];
        if (slot->epoch == S.epoch && slot->texture == texture) {
            if (memcmp(r->uv, S.records[slot->record].uv, sizeof r->uv)) slot->multiple_maps = 1;
            break;
        }
        if (slot->epoch != S.epoch) {
            slot->epoch = S.epoch;
            slot->texture = texture;
            slot->record = (uint32_t)(r - S.records);
            slot->multiple_maps = 0;
            break;
        }
    }
}

static void triangle_texture(void) {
    const uint32_t iterator = g_ecx;
    const int alias = g_alias_entry != 0;
    S.texture_lifted();
    if (!alias && S.ready && !S.refused && S.frame_valid) record_texture(iterator, g_eax);
}

static int quad_of(const float uv[4], uint32_t vertex, double* qx, double* qy) {
    if (uv[0] == 0.0f || uv[2] == 0.0f) return 0;
    *qx = ((double)rdf(vertex + 0x1C) - uv[1]) / uv[0];
    *qy = ((double)rdf(vertex + 0x20) - uv[3]) / uv[2];
    return isfinite(*qx) && isfinite(*qy);
}

static int quad_of_camera(const float m[12], const double camera[3], double* qx, double* qy) {
    double d = 0, a = 0, b = 0;
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned j = (i + 1) % 3, k = (i + 2) % 3;
        const double p = camera[i] - m[9 + i];
        const double x = (double)m[3 + j] * m[6 + k] - (double)m[3 + k] * m[6 + j];
        const double y = (double)m[6 + j] * m[k] - (double)m[6 + k] * m[j];
        d += x * m[i];
        a += x * p;
        b += y * p;
    }
    if (d == 0.0) return 0;
    *qx = a / d;
    *qy = b / d;
    return isfinite(*qx) && isfinite(*qy);
}

static int camera_quad(uint32_t vertex, double* qx, double* qy) {
    const double camera[3] = { rdf(vertex), rdf(vertex + 4), rdf(vertex + 8) };
    return quad_of_camera(S.transform, camera, qx, qy);
}

/* Page transforms change with the adaptive mesh, even at a fixed camera-space vertex. */
static int polygon_world(uint32_t polygon, const float m[12], quad_pos_t q[MOST_POLYGON_VERTICES]) {
    const uint32_t n = MEM32(polygon), vertices = MEM32(polygon + 4);
    if (n < 3 || n > MOST_POLYGON_VERTICES || !vertices) return 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t v = MEM32(vertices + 4 * i);
        const double camera[3] = { rdf(v), rdf(v + 4), rdf(v + 8) };
        if (!quad_of_camera(m, camera, &q[i].x, &q[i].y)) return 0;
    }
    return (int)n;
}

static const record_t* polygon_record(uint32_t polygon, int allow_held) {
    const uint32_t texture = MEM32(polygon + 0xC);
    const texture_slot_t* any = texture ? texture_record(texture) : NULL;
    const texture_hold_t* held = !any && allow_held ? hold_find(texture) : NULL;
    const float* base_uv = any ? S.records[any->record].uv : held ? held->record.uv : NULL;
    double lo[2] = { INFINITY, INFINITY }, hi[2] = { -INFINITY, -INFINITY }, cx = 0.0, cy = 0.0;
    const uint32_t n = MEM32(polygon), vertices = MEM32(polygon + 4);
    int32_t id = 0;
    if (!base_uv || n < 3 || n > MOST_POLYGON_VERTICES || !vertices) return NULL;
    for (uint32_t i = 0; i < n; i++) {
        double qx, qy;
        const uint32_t v = MEM32(vertices + 4 * i);
        if (any && any->multiple_maps) {
            if (!camera_quad(v, &qx, &qy)) return NULL;
        } else if (!quad_of(base_uv, v, &qx, &qy)) return NULL;
        cx += qx;
        cy += qy;
        lo[0] = qx < lo[0] ? qx : lo[0];
        lo[1] = qy < lo[1] ? qy : lo[1];
        hi[0] = qx > hi[0] ? qx : hi[0];
        hi[1] = qy > hi[1] ? qy : hi[1];
    }
    cx /= n;
    cy /= n;
    if (!any) {
        const record_t* r = &held->record;
        const double tol = r->size * 1e-3 + 0.01;
        if (r->node < 0 || lo[0] < r->x0 - tol || lo[1] < r->y0 - tol || hi[0] > r->x0 + r->size + tol ||
            hi[1] > r->y0 + r->size + tol || jpt_wtd_mesh_node(&S.mesh, r->x0, r->y0, r->size) != r->node)
            return NULL;
        return &held->record;
    }
    for (;;) {
        const jpt_wtd_mesh_node_t* node = &S.mesh.nodes[id];
        const record_t* r = find_record(texture, node->x0, node->y0, node->size);
        if (r) {
            const double tol = node->size * 1e-3 + 0.01;
            if (lo[0] < node->x0 - tol || lo[1] < node->y0 - tol || hi[0] > node->x0 + node->size + tol ||
                hi[1] > node->y0 + node->size + tol || r->node != id)
                return NULL;
            if (any->multiple_maps) {
                for (uint32_t i = 0; i < n; ++i) {
                    const uint32_t v = MEM32(vertices + 4 * i);
                    double x, y, u, w;
                    if (!camera_quad(v, &x, &y) || !quad_of(r->uv, v, &u, &w) ||
                        fabs(x - u) > tol || fabs(y - w) > tol) return NULL;
                }
            }
            return r;
        }
        if (node->child < 0) return NULL;
        const double half = node->size / 2;
        const int right = cx >= node->x0 + half, below = cy >= node->y0 + half;
        id = node->child + (right ? (below ? 2 : 1) : (below ? 3 : 0));
        if ((uint32_t)id >= S.mesh.node_count) return NULL;
    }
}

static int main_projection(projection_t* p) {
    const uint32_t holder = MEM32(MAIN_CAMERA_HOLDER), cam = holder ? MEM32(holder + HOLDER_CAMERA) : 0;
    if (!cam) return 0;
    p->a = rdf(cam + CAMERA_PROJECTION);
    p->b = rdf(cam + CAMERA_PROJECTION + 4);
    p->c = rdf(cam + CAMERA_PROJECTION + 8);
    p->d = rdf(cam + CAMERA_PROJECTION + 12);
    p->k = rdf(cam + CAMERA_DEPTH);
    return isfinite(p->a) && isfinite(p->b) && isfinite(p->c) && isfinite(p->d) && isfinite(p->k) && p->k > 0.0;
}

static int vertex_agrees(uint32_t v, const record_t* r, const projection_t* p) {
    const float* M = S.transform;
    const double cam[3] = { rdf(v), rdf(v + 4), rdf(v + 8) };
    double qx, qy, res[3], mag[3], num = 0.0, den = 0.0, h;
    if (!(cam[1] > 0.0) || !quad_of(r->uv, v, &qx, &qy)) return 0;
    {
        const double inv = 1.0 / cam[1];
        const double sx = cam[0] * inv * p->a + p->b, sy = cam[2] * inv * p->c + p->d, rhw = inv * p->k;
        const double gx = rdf(v + 0xC), gy = rdf(v + 0x10), grhw = rdf(v + 0x14);
        if (fabs(sx - gx) > 0.02 + 1e-5 * fabs(gx) || fabs(sy - gy) > 0.02 + 1e-5 * fabs(gy) ||
            fabs(rhw - grhw) > 1e-5 * fabs(rhw) + 1e-9)
            return 0;
    }
    for (unsigned i = 0; i < 3; i++) {
        res[i] = cam[i] - ((double)M[i] * qx + (double)M[3 + i] * qy + (double)M[9 + i]);
        mag[i] = fabs((double)M[i] * qx) + fabs((double)M[3 + i] * qy) + fabs((double)M[9 + i]) + fabs(cam[i]);
        num += (double)M[6 + i] * res[i];
        den += (double)M[6 + i] * M[6 + i];
    }
    if (!(den > 0.0)) return 0;
    h = num / den;
    for (unsigned i = 0; i < 3; i++)
        if (fabs(res[i] - (double)M[6 + i] * h) > 2e-5 * (mag[i] + fabs((double)M[6 + i] * h)) + 1e-6) return 0;
    {
        const double rx = floor(qx + 0.5), ry = floor(qy + 0.5);
        uint32_t at;
        if (fabs(qx - rx) < 1e-3 && fabs(qy - ry) < 1e-3 && rx >= 0.0 && ry >= 0.0 && rx <= 65535.0 && ry <= 65535.0 &&
            lattice_point((uint32_t)rx, (uint32_t)ry, &at)) {
            S.stats.height_samples++;
            if (fabs(h - (double)S.points[3 * at + 2]) <= 8.0) S.stats.height_matches++;
        }
    }
    return 1;
}

static int batch_agrees(const projection_t* p) {
    const uint32_t step = B.total / 24u + 1u;
    for (uint32_t i = 0; i < B.total; i += step) {
        const uint32_t polygon = MEM32(B.array + 4 * i), n = MEM32(polygon), vertices = MEM32(polygon + 4);
        for (uint32_t k = 0; k < n; k++)
            if (!vertex_agrees(MEM32(vertices + 4 * k), B.record[i], p)) return 0;
    }
    if (S.stats.height_samples >= HEIGHT_REFUSAL && S.stats.height_matches * 4u < S.stats.height_samples) {
        refuse("the game's terrain heights do not match the terrain file's");
        return 0;
    }
    return S.stats.height_samples >= HEIGHT_PROOF && S.stats.height_matches * 4u >= S.stats.height_samples;
}

static int fog_slot(uint32_t* slot) {
    vertex_shade_fog_params_t params;
    const uint32_t table = MEM32(FOG_TABLE);
    const int previous = vertex_shade_fog.current;
    if (MEM32(FOG_COUNT) != VERTEX_SHADE_FOG_ENTRIES || !table) return 0;
    params.scale = rdf(FOG_SCALE);
    params.base = (float)((double)params.scale * rdf(FOG_HALF) + rdf(FOG_BIAS));
    params.saturated = MEM32(FOG_SATURATED);
    params.to_byte = rdf(FOG_TO_BYTE);
    if (!vertex_shade_fog_select((const float*)(const void*)ADDR(table), &params)) return 0;
    *slot = (uint32_t)vertex_shade_fog.current;
    vertex_shade_fog.current = previous;
    return 1;
}

static void keep_nested_nodes(void) {
    for (uint32_t i = 0; i < B.total; i++) {
        const record_t* r = B.record[i];
        const int32_t node = r->node;
        if (S.node_epoch[node] == S.epoch) {
            if (S.node_texture[node] != r->texture) S.node_state[node] = NODE_GUEST;
            continue;
        }
        S.node_texture[node] = r->texture;
        S.node_epoch[node] = S.epoch;
        S.node_state[node] = NODE_PENDING;
    }
    for (uint32_t i = 0; i < B.total; i++) {
        const int32_t node = B.record[i]->node;
        for (int32_t up = S.node_parent[node]; up >= 0; up = S.node_parent[up])
            if (S.node_epoch[up] == S.epoch) S.node_state[node] = S.node_state[up] = NODE_GUEST;
    }
}

static void set_projection(jpt_terrain_draw_t* draw, const projection_t* p) {
    memcpy(draw->transform, S.transform, sizeof draw->transform);
    draw->projection[0] = (float)p->a;
    draw->projection[1] = (float)p->b;
    draw->projection[2] = (float)p->c;
    draw->projection[3] = (float)p->d;
    draw->projection[4] = (float)p->k;
    draw->offset[0] = rdf(SCREEN_OFFSET);
    draw->offset[1] = rdf(SCREEN_OFFSET + 4);
    draw->depth_cap = rdf(DEPTH_CAP);
    draw->near_y = S.near_y;
    draw->far_y = S.far_y;
    draw->serial = S.serial;
}

static void batch_begin(uint32_t array, uint32_t total) {
    projection_t p;
    const int first = S.batch_epoch != S.epoch;
    B.array = array;
    B.total = total;
    B.epoch = S.epoch;
    B.last = -1;
    B.stable = 0;
    S.batch_epoch = S.epoch;
    S.stats.batches++;
    if (!first || !S.frame_valid || S.records_full || total > MOST_BATCH) {
        S.stats.refused_batches++;
        return;
    }
    if (B.capacity < total) {
        const record_t** grown = (const record_t**)realloc(B.record, total * sizeof *B.record);
        if (!grown) return;
        B.record = grown;
        B.capacity = total;
    }
    for (uint32_t i = 0; i < total; i++) {
        const record_t* r = polygon_record(MEM32(array + 4 * i), 0);
        if (!r || r->node < 0) {
            S.stats.unmapped_batches++;
            return;
        }
        B.record[i] = r;
    }
    if (!main_projection(&p) || !batch_agrees(&p) || !fog_slot(&B.draw.fog_slot)) {
        S.stats.refused_batches++;
        return;
    }
    keep_nested_nodes();
    set_projection(&B.draw, &p);
    B.stable = 1;
    S.stats.stable_batches++;
}

static covered_texture_t* page_slot(uint32_t texture, uint32_t device) {
    if (!S.page_generation) pages_purge();
    uint32_t h = mix(texture ^ device) & (PAGE_SLOTS - 1u);
    while (S.pages[h].epoch == S.page_generation && (S.pages[h].texture != texture || S.pages[h].device != device))
        h = (h + 1u) & (PAGE_SLOTS - 1u);
    return &S.pages[h];
}

static int known_page(uint32_t texture, uint32_t device) {
    return texture && page_slot(texture, device)->epoch == S.page_generation;
}

/* The texture the terrain batch binds for a polygon: one of the level's terrain pages, which nothing else draws with. */
static void note_page(uint32_t texture, uint32_t device) {
    covered_texture_t* p;
    if (!texture) return;
    p = page_slot(texture, device);
    if (p->epoch == S.page_generation) return;
    if (S.page_count >= PAGE_SLOTS / 2u) {
        S.stats.gates[STABLE_TERRAIN_GATE_PAGES_FULL]++;
        return;
    }
    p->epoch = S.page_generation;
    p->texture = texture;
    p->device = device;
    ++S.page_count;
}

/* The raster the terrain batch binds for a polygon; 0: none. */
static uint32_t polygon_raster(uint32_t polygon) {
    const uint32_t texture = MEM32(polygon + 0xC);
    return texture && MEM32(texture + 0x20) ? MEM32(texture + 8) : 0;
}

static void note_raster(uint32_t raster) {
    noted_raster_t* r = &S.rasters[mix(raster) & (RASTER_SLOTS - 1u)];
    r->raster = raster;
    r->generation = S.page_generation;
    r->epoch = S.epoch;
}

static int raster_noted(uint32_t raster) {
    const uint32_t slot = mix(raster) & (RASTER_SLOTS - 1u);
    const noted_raster_t* r = &S.rasters[slot];
    if (!raster) return 1;
    return r->raster == raster && r->generation == S.page_generation &&
           (r->epoch == S.epoch || (S.epoch + slot) % RASTER_EPOCHS);
}

/* The mesh drawn at the batch's first polygon is the whole ground; the others would be lit, sent and dropped one by one.
 * Moves the lifted loop's cursor [ebp-4] and count [ebp-0x10] on to the last polygon before one whose page is not known
 * yet, or before the end. */
static void leave_out_covered(uint32_t ebp, uint32_t cursor, uint32_t remaining) {
    uint32_t left = 0;
    if (!S.native_armed || !S.lighting_frozen || S.surface_state != NODE_MESH || S.surface_device != MEM32(DEVICE_HOLDER) ||
        remaining > MOST_BATCH)
        return;
    while (left + 1u < remaining && raster_noted(polygon_raster(MEM32(cursor + 4u * (left + 1u))))) ++left;
    MEM32(ebp - 4) = cursor + 4u * left;
    MEM32(ebp - 0x10) = remaining - left;
    S.stats.polygons_replaced += left;
    S.stats.polygons_left_out += left;
}

static void vertices_hook(void) {
    const uint32_t ebp = g_ebp;
    uint32_t cursor, remaining, index, node;
    S.skip = 0;
    S.draw_pending = 0;
    S.pending = NULL;
    if (!S.ready || S.refused || !S.drawer || ebp < 0x1000u) return;
    cursor = MEM32(ebp - 4);
    remaining = MEM32(ebp - 0x10);
    if (!cursor || !remaining || !g_edi || MEM32(cursor) != g_edi) return;
    if (S.scene_epoch != S.epoch) next_scene();
    note_page(MEM32(BOUND_TEXTURE), MEM32(DEVICE_HOLDER));
    if (S.retail_geometry) {
        if (!S.native_ready || !S.frame_valid) {
            S.skip_count = 0;
            return;
        }
        note_raster(polygon_raster(g_edi));
        leave_out_covered(ebp, cursor, remaining);
        if (!S.projection_valid) {
            S.projection_valid = main_projection(&S.projection);
            S.screen_offset[0] = rdf(SCREEN_OFFSET);
            S.screen_offset[1] = rdf(SCREEN_OFFSET + 4);
            S.depth_cap = rdf(DEPTH_CAP);
            if (!isfinite(S.screen_offset[0]) || !isfinite(S.screen_offset[1]) || !isfinite(S.depth_cap))
                S.projection_valid = 0;
        }
        S.skip_count = MEM32(g_edi);
        S.draw_pending = 1;
        S.pending_polygon = g_edi;
        S.pending = polygon_record(g_edi, 1);
        if (S.pending) {
            const uint32_t ring = MEM32(g_edi + 4);
            for (uint32_t i = 0; i < S.skip_count && i < MOST_POLYGON_VERTICES; ++i) {
                const uint32_t v = MEM32(ring + 4 * i);
                S.pending_uv[i][0] = rdf(v + 0x1C);
                S.pending_uv[i][1] = rdf(v + 0x20);
            }
        }
        return;
    }
    if (B.epoch == S.epoch && B.array && remaining < B.total && B.total <= MOST_BATCH &&
        cursor == B.array + 4u * (B.total - remaining) && (int32_t)(B.total - remaining) == B.last + 1) {
        index = B.total - remaining;
    } else {
        if (cursor != MEM32(ebp - 8) || remaining > (UINT32_MAX - cursor) / 4u) return;
        batch_begin(cursor, remaining);
        index = 0;
    }
    B.last = (int32_t)index;
    if (!B.stable || index >= B.total) return;
    {
        const record_t* r = B.record[index];
        node = (uint32_t)r->node;
        if (S.node_state[node] == NODE_PENDING) {
            const jpt_wtd_mesh_node_t* n = &S.mesh.nodes[node];
            jpt_terrain_draw_t d = B.draw;
            memcpy(d.uv, r->uv, sizeof d.uv);
            d.first = n->first;
            d.count = n->count;
            bind_material(&d);
            S.node_state[node] = d.count && S.drawer(MEM32(DEVICE_HOLDER), &S.gpu_mesh, &d) ? NODE_MESH : NODE_GUEST;
            if (S.node_state[node] == NODE_MESH) {
                S.surface_fog_slot = d.fog_slot;
                S.stats.nodes_drawn++;
            }
            else S.stats.draw_failures++;
        }
    }
    if (S.node_state[node] != NODE_MESH) return;
    S.skip = 1;
    S.skip_count = MEM32(g_edi);
    S.draw_pending = 1;
    S.stats.polygons_replaced++;
}

static int surface_camera(void) {
    const float* m = S.transform;
    const double sx = S.mapping.quad_to_world[0], sy = S.mapping.quad_to_world[2];
    const double sz = -S.mapping.coef_to_world / 8.0;
    double axis[3][3], scale = 0;
    if (!S.projection_valid || !(S.projection.a > 0 && S.projection.c < 0 && S.depth_cap > 0) ||
        !(sx > 0 && sy > 0 && sz < 0 && S.near_y > 0)) return 0;
    /* Camera rows can have different projection scales, but are orthogonal in metres. */
    for (unsigned i = 0; i < 3; ++i) {
        double x = m[i] / sx, y = m[i + 3] / sy, z = m[i + 6] / sz;
        double length = sqrt(x * x + y * y + z * z);
        if (!(length > 0) || !isfinite(length)) return 0;
        if (!i) scale = length;
        if (length > 32 * scale || length * 32 < scale) return 0;
        axis[i][0] = x / length;
        axis[i][1] = y / length;
        axis[i][2] = z / length;
        for (unsigned j = 0; j < i; ++j)
            if (fabs(x * axis[j][0] + y * axis[j][1] + z * axis[j][2]) > 0.001 * length) return 0;
    }
    return 1;
}

/* Kept from the draw as built: drawers may adjust the draw they are given for their own target. */
static void keep_native_frame(const jpt_terrain_draw_t* d, uint32_t device, int mesh) {
    S.native_frame = *d;
    S.native_frame.fan = NULL;
    S.native_frame.first = S.native_frame.count = 0;
    memset(S.native_frame.uv, 0, sizeof S.native_frame.uv);
    S.native_device = device;
    S.native_scene = S.scene;
    S.native_mesh = mesh;
}

static void frame_camera(jpt_terrain_draw_t* d, const jpt_terrain_draw_t* from) {
    memcpy(d->transform, from->transform, sizeof d->transform);
    memcpy(d->projection, from->projection, sizeof d->projection);
    memcpy(d->offset, from->offset, sizeof d->offset);
    d->depth_cap = from->depth_cap;
    d->near_y = from->near_y;
    d->far_y = from->far_y;
}

static int draw_surface(uint32_t polygon, uint32_t device) {
    jpt_terrain_draw_t d = {0};
    const projection_t* p = &S.projection;
    if (!surface_camera() || !S.gpu_mesh.index_count) return 0;
    const uint32_t ring = MEM32(polygon + 4);
    for (uint32_t i = 0; i < MEM32(polygon); ++i) {
        const uint32_t v = MEM32(ring + 4 * i);
        const double y = rdf(v + 4);
        if (!(y > 0) || !(fabs(rdf(v) * p->a / y + p->b - rdf(v + 12)) < 0.1) ||
            !(fabs(rdf(v + 8) * p->c / y + p->d - rdf(v + 16)) < 0.1) ||
            !(fabs(rdf(v + 20) * y - p->k) < p->k * 1e-4)) return 0;
    }
    if (!fog_slot(&d.fog_slot)) return 0;
    set_projection(&d, p);
    d.count = S.gpu_mesh.index_count;
    bind_material(&d);
    const jpt_terrain_draw_t frame = d;
    if (!S.drawer(device, &S.gpu_mesh, &d)) return 0;
    S.surface_fog_slot = frame.fog_slot;
    keep_native_frame(&frame, device, 1);
    return 1;
}

static quad_plane_t quad_plane(const float m[12], double ax, double az, double ay, double constant) {
    quad_plane_t p;
    p.g[0] = ax * m[0] + az * m[2] + ay * m[1];
    p.g[1] = ax * m[3] + az * m[5] + ay * m[4];
    p.g[2] = ax * m[6] + az * m[8] + ay * m[7];
    p.g0 = ax * m[9] + az * m[11] + ay * m[10] + constant;
    return p;
}

static int node_outside(const jpt_wtd_mesh_node_t* n, uint32_t id, const quad_plane_t* planes, unsigned count) {
    const double lo[3] = { n->x0, n->y0, S.node_low[id] };
    const double hi[3] = { (double)n->x0 + n->size, (double)n->y0 + n->size, S.node_high[id] };
    for (unsigned i = 0; i < count; ++i) {
        const quad_plane_t* p = planes + i;
        double most = p->g0, scale = fabs(p->g0);
        for (unsigned k = 0; k < 3; ++k) {
            most += fmax(p->g[k] * lo[k], p->g[k] * hi[k]);
            scale += fabs(p->g[k]) * fmax(fabs(lo[k]), fabs(hi[k]));
        }
        if (most < -1e-5 * scale) return 1;
    }
    return 0;
}

/* The mesh's index ranges whose nodes can reach inside the planes, in index order. */
static unsigned redraw_ranges(const quad_plane_t* planes, unsigned count, index_range_t out[REDRAW_RANGES]) {
    int32_t stack[128];
    unsigned depth = 0, ranges = 0;
    uint32_t low = UINT32_MAX, high = 0;
    int overflow = 0;
    stack[depth++] = 0;
    while (depth) {
        const int32_t id = stack[--depth];
        const jpt_wtd_mesh_node_t* n = &S.mesh.nodes[id];
        if (!n->count || node_outside(n, (uint32_t)id, planes, count)) continue;
        if (n->child >= 0 && n->count > REDRAW_LEAF_INDICES && depth + 4u <= sizeof stack / sizeof *stack) {
            for (int32_t k = 3; k >= 0; --k) stack[depth++] = n->child + k;
            continue;
        }
        const uint32_t end = n->first + n->count;
        low = n->first < low ? n->first : low;
        high = end > high ? end : high;
        if (ranges && out[ranges - 1].end + REDRAW_LEAF_INDICES >= n->first) out[ranges - 1].end = end;
        else if (ranges < REDRAW_RANGES) {
            out[ranges].first = n->first;
            out[ranges++].end = end;
        } else overflow = 1;
    }
    if (overflow) {
        out[0].first = low;
        out[0].end = high;
        return 1;
    }
    return ranges;
}

/* The depth the game gave the fan over the plain vertex depth, min(rhw, cap): the overlap pass biases it by 1.0025.
 * A fan clipped at the screen's edge interpolates sz past the cap, so its ratios differ: it takes the game's bias. */
static int fan_depth_scale(const jpt_render_vertex_t* fan, uint32_t count, float cap, float* scale) {
    double first = 0;
    int same = 1;
    for (uint32_t i = 0; i < count; ++i) {
        const double z = fmin((double)fan[i].rhw, (double)cap);
        if (!(z > 0)) return 0;
        const double ratio = fan[i].sz / z;
        if (!i) first = ratio;
        else if (!(fabs(ratio - first) <= 1e-5 * first)) same = 0;
    }
    if (same && first >= 1.0 - 1e-6 && first <= REDRAW_DEPTH_MOST) {
        *scale = (float)first;
        return 1;
    }
    *scale = PRERASTERIZED_Z_BIAS;
    S.stats.fans_biased++;
    return 1;
}

/* A fan the game draws again over its terrain shows the mesh this frame drew, clipped to the fan's screen polygon at
 * the fan's own depth: the same ground in the same place, never the game's adaptive geometry. Pieces of at most
 * JPT_TERRAIN_CLIP_PLANES edges share their diagonals. 1 drawn, 0 not a fan the mesh can redraw, -1 the drawer
 * refused it. */
static int redraw_surface(uint32_t vertices, uint32_t count, uint32_t device) {
    jpt_render_vertex_t fan[MOST_POLYGON_VERTICES];
    const jpt_terrain_draw_t* frame = &S.native_frame;
    const float* p = frame->projection;
    const double cx = (double)p[1] + frame->offset[0], cy = (double)p[3] + frame->offset[1];
    double area = 0;
    float depth_scale;
    if (!ground_drawn(device) || !S.native_mesh || !S.node_low || !S.native || count < 3 || count > MOST_POLYGON_VERTICES ||
        p[0] == 0.0f || p[2] == 0.0f || !(p[4] > 0.0f) || !(frame->far_y > frame->near_y) ||
        !guest_readable(vertices, count * (uint32_t)sizeof *fan)) return 0;
    memcpy(fan, (const void*)ADDR(vertices), count * sizeof *fan);
    for (uint32_t i = 0; i < count; ++i)
        if (!isfinite(fan[i].sx) || !isfinite(fan[i].sy) || !isfinite(fan[i].sz) || !(fan[i].rhw > 0.0f) ||
            !isfinite(fan[i].rhw)) return 0;
    if (!fan_depth_scale(fan, count, frame->depth_cap, &depth_scale)) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        const jpt_render_vertex_t *a = fan + i, *b = fan + (i + 1u) % count;
        area += (double)a->sx * b->sy - (double)b->sx * a->sy;
    }
    if (!isfinite(area)) return 0;
    if (fabs(area) < 1e-6) return 1;
    const double turn = area > 0 ? 1.0 : -1.0;
    for (uint32_t i = 0; i < count; ++i) {
        const jpt_render_vertex_t *a = fan + (i + count - 1u) % count, *b = fan + i, *c = fan + (i + 1u) % count;
        const double ux = (double)b->sx - a->sx, uy = (double)b->sy - a->sy;
        const double vx = (double)c->sx - b->sx, vy = (double)c->sy - b->sy;
        if ((ux * vy - uy * vx) * turn < -1e-3 * hypot(ux, uy) * hypot(vx, vy)) return 0;
    }
    const uint32_t step = JPT_TERRAIN_CLIP_PLANES - 2u;
    for (uint32_t start = 1; start + 1u < count; start += step) {
        const uint32_t last = start + step < count - 1u ? start + step : count - 1u;
        uint32_t ring[JPT_TERRAIN_CLIP_PLANES], corners = 0;
        quad_plane_t cull[JPT_TERRAIN_CLIP_PLANES + 2u];
        index_range_t ranges[REDRAW_RANGES];
        jpt_terrain_draw_t d = *frame;
        ring[corners++] = 0;
        for (uint32_t i = start; i <= last; ++i) ring[corners++] = i;
        d.depth_scale = depth_scale;
        d.clip_count = 0;
        cull[0] = quad_plane(frame->transform, 0, 0, 1, -(double)frame->near_y);
        cull[1] = quad_plane(frame->transform, 0, 0, -1, frame->far_y);
        for (uint32_t i = 0; i < corners; ++i) {
            const jpt_render_vertex_t *a = fan + ring[i], *b = fan + ring[(i + 1u) % corners];
            const double dx = (double)b->sx - a->sx, dy = (double)b->sy - a->sy, length = hypot(dx, dy);
            if (!(length > 1e-9)) continue;
            const double nx = -turn * dy / length, ny = turn * dx / length;
            const double ax = nx * p[0], az = ny * p[2], ay = nx * (cx - a->sx) + ny * (cy - a->sy) + REDRAW_SLACK;
            d.clip[d.clip_count][0] = (float)ax;
            d.clip[d.clip_count][1] = (float)az;
            d.clip[d.clip_count][2] = (float)ay;
            d.clip[d.clip_count][3] = 0.0f;
            cull[2u + d.clip_count++] = quad_plane(frame->transform, ax, az, ay, 0);
        }
        if (d.clip_count < 3u) continue;
        bind_material(&d);
        const unsigned n = redraw_ranges(cull, 2u + d.clip_count, ranges);
        for (unsigned r = 0; r < n; ++r) {
            jpt_terrain_draw_t one = d;
            one.fan = NULL;
            one.first = ranges[r].first;
            one.count = ranges[r].end - ranges[r].first;
            if (!S.drawer(device, &S.gpu_mesh, &one)) return -1;
            S.stats.nodes_drawn++;
        }
    }
    return 1;
}

/* Whether a leaf of the mesh reaches inside every plane. */
static int ground_inside(const quad_plane_t* planes, unsigned count) {
    int32_t stack[128];
    unsigned depth = 0;
    stack[depth++] = 0;
    while (depth) {
        const int32_t id = stack[--depth];
        const jpt_wtd_mesh_node_t* n = &S.mesh.nodes[id];
        if (!n->count || node_outside(n, (uint32_t)id, planes, count)) continue;
        if (n->child < 0 || depth + 4u > sizeof stack / sizeof *stack) return 1;
        for (int32_t k = 3; k >= 0; --k) stack[depth++] = n->child + k;
    }
    return 0;
}

/* The frame draws the ground in front of each software polygon from its own mesh, so the game's adaptive fans that
 * would restore that occlusion are left out. */
static int (*s_depth_tested)(void);

void stable_terrain_set_depth_tested(int (*tested)(void)) { s_depth_tested = tested; }

static int depth_tested(void) { return s_depth_tested && s_depth_tested(); }

static int restoring(uint32_t device) {
    if (!S.native_armed || !S.native_ready || S.refused || !ground_drawn(device) || !S.native_mesh) return 0;
    return depth_tested() || (S.scene_target && S.node_low && S.restore_failed != S.scene);
}

/* A software polygon the game rasterised over the ground: the mesh on the eye's side of the polygon's plane, inside its
 * screen polygon, drawn again over it as the game's redraw of a prerasterised fan would be, but against the mesh the
 * frame shows, so the occlusion does not follow the game's adaptive fans. 1 drawn, 0 no ground in front, -1 refused. */
static int restore_ground(uint32_t polygon, uint32_t device) {
    double cam[MOST_POLYGON_VERTICES][3], scr[MOST_POLYGON_VERTICES][2];
    const jpt_terrain_draw_t* frame = &S.native_frame;
    const float* p = frame->projection;
    const uint32_t count = MEM32(polygon), ring = MEM32(polygon + 4);
    double normal[3] = { 0, 0, 0 }, centre[3] = { 0, 0, 0 }, area = 0;
    int drew = 0;
    if (count < 3) return 0;
    if (count > MOST_POLYGON_VERTICES || !ring || !guest_readable(ring, count * 4u) || !frame->materials || p[0] == 0.0f ||
        p[2] == 0.0f || !(p[4] > 0.0f) || !(frame->far_y > frame->near_y)) return -1;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t v = MEM32(ring + 4 * i);
        if (!guest_readable(v, 0x14)) return -1;
        for (unsigned k = 0; k < 3; ++k) cam[i][k] = rdf(v + 4 * k);
        scr[i][0] = rdf(v + 0xC);
        scr[i][1] = rdf(v + 0x10);
        if (!(cam[i][1] > 0) || !isfinite(cam[i][0]) || !isfinite(cam[i][1]) || !isfinite(cam[i][2]) ||
            !(fabs(cam[i][0] * p[0] / cam[i][1] + p[1] - scr[i][0]) < 0.5) ||
            !(fabs(cam[i][2] * p[2] / cam[i][1] + p[3] - scr[i][1]) < 0.5)) return -1;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const double *a = cam[i], *b = cam[(i + 1u) % count];
        normal[0] += (a[1] - b[1]) * (a[2] + b[2]);
        normal[1] += (a[2] - b[2]) * (a[0] + b[0]);
        normal[2] += (a[0] - b[0]) * (a[1] + b[1]);
        for (unsigned k = 0; k < 3; ++k) centre[k] += a[k] / count;
        area += scr[i][0] * scr[(i + 1u) % count][1] - scr[(i + 1u) % count][0] * scr[i][1];
    }
    const double length = sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    if (!(length > 0) || !isfinite(length) || !isfinite(area)) return 0;
    for (unsigned k = 0; k < 3; ++k) normal[k] /= length;
    double w = -(normal[0] * centre[0] + normal[1] * centre[1] + normal[2] * centre[2]);
    /* Seen edge on, or no pixels: nothing of the polygon to cover. */
    if (fabs(area) < 1e-6 || !(fabs(w) > 1e-6 * sqrt(centre[0] * centre[0] + centre[1] * centre[1] + centre[2] * centre[2])))
        return 0;
    if (w < 0) {
        for (unsigned k = 0; k < 3; ++k) normal[k] = -normal[k];
        w = -w;
    }
    const double turn = area > 0 ? 1.0 : -1.0;
    for (uint32_t i = 0; i < count; ++i) {
        const double *a = scr[(i + count - 1u) % count], *b = scr[i], *c = scr[(i + 1u) % count];
        const double ux = b[0] - a[0], uy = b[1] - a[1], vx = c[0] - b[0], vy = c[1] - b[1];
        if ((ux * vy - uy * vx) * turn < -1e-3 * hypot(ux, uy) * hypot(vx, vy)) return -1;
    }
    /* Pieces of the fan share their diagonals; each keeps one plane for the polygon's own. */
    const uint32_t step = JPT_TERRAIN_CLIP_PLANES - 3u;
    for (uint32_t start = 1; start + 1u < count; start += step) {
        const uint32_t last = start + step < count - 1u ? start + step : count - 1u;
        uint32_t corners[JPT_TERRAIN_CLIP_PLANES], n = 0;
        quad_plane_t cull[JPT_TERRAIN_CLIP_PLANES + 2u];
        index_range_t ranges[REDRAW_RANGES];
        jpt_terrain_draw_t d = *frame;
        corners[n++] = 0;
        for (uint32_t i = start; i <= last; ++i) corners[n++] = i;
        d.fan = NULL;
        d.depth_scale = PRERASTERIZED_Z_BIAS;
        d.keep_depth = 1;
        d.clip_count = 0;
        cull[0] = quad_plane(frame->transform, 0, 0, 1, -(double)frame->near_y);
        cull[1] = quad_plane(frame->transform, 0, 0, -1, frame->far_y);
        for (uint32_t i = 0; i < n; ++i) {
            const double *a = scr[corners[i]], *b = scr[corners[(i + 1u) % n]];
            const double dx = b[0] - a[0], dy = b[1] - a[1], edge = hypot(dx, dy);
            if (!(edge > 1e-9)) continue;
            const double nx = -turn * dy / edge, ny = turn * dx / edge;
            const double ax = nx * p[0], az = ny * p[2], ay = nx * (p[1] - a[0]) + ny * (p[3] - a[1]) + REDRAW_SLACK;
            d.clip[d.clip_count][0] = (float)ax;
            d.clip[d.clip_count][1] = (float)az;
            d.clip[d.clip_count][2] = (float)ay;
            d.clip[d.clip_count][3] = 0.0f;
            cull[2u + d.clip_count++] = quad_plane(frame->transform, ax, az, ay, 0);
        }
        if (d.clip_count < 3u) continue;
        d.clip[d.clip_count][0] = (float)normal[0];
        d.clip[d.clip_count][1] = (float)normal[2];
        d.clip[d.clip_count][2] = (float)normal[1];
        d.clip[d.clip_count][3] = (float)w;
        cull[2u + d.clip_count++] = quad_plane(frame->transform, normal[0], normal[2], normal[1], w);
        if (!ground_inside(cull, 2u + d.clip_count)) continue;
        bind_material(&d);
        const unsigned ranges_count = redraw_ranges(cull, 2u + d.clip_count, ranges);
        for (unsigned r = 0; r < ranges_count; ++r) {
            jpt_terrain_draw_t one = d;
            one.first = ranges[r].first;
            one.count = ranges[r].end - ranges[r].first;
            if (!S.drawer(device, &S.gpu_mesh, &one)) return -1;
            S.stats.restore_draws++;
            drew = 1;
        }
    }
    return drew;
}

static void restore_refused(void) {
    /* The rest of the frame keeps the fans that cover this polygon and every later one. */
    if (S.restore_failed == S.scene) return;
    S.restore_failed = S.scene;
    S.stats.restore_failures++;
}

void stable_terrain_polygon_drawn(uint32_t polygon, uint32_t surface) {
    if (depth_tested() || !S.drawer || !S.scene_target || !S.native_armed || S.refused || !polygon || !guest_readable(polygon, 0x7C) ||
        MEM8(polygon + POLYGON_PRERASTERIZED))
        return;
    /* Drawn through Direct3D, or rasterised without a Lock: its pixels land after any ground drawn here. */
    if (MEM32(polygon + POLYGON_HARDWARE_TYPE) || !surface) {
        restore_refused();
        return;
    }
    const uint32_t device = MEM32(DEVICE_HOLDER);
    if (S.restore_failed == S.scene || !ground_drawn(device) || !S.scene_target(device, surface)) return;
    const int restored = restoring(device) ? restore_ground(polygon, device) : -1;
    if (restored > 0) S.stats.polygons_restored++;
    if (restored < 0) restore_refused();
}

void stable_terrain_set_scene_target(stable_terrain_target_t scene_target) { S.scene_target = scene_target; }

uint32_t stable_terrain_set_polygon(uint32_t polygon) {
    const uint32_t previous = S.current_polygon;
    S.current_polygon = polygon;
    return previous;
}

/* Depth sorting can replace both vertex rings and allocate a new polygon, but keeps the terrain texture. */
static covered_texture_t* covered_slot(uint32_t texture, uint32_t device) {
    uint32_t h = mix(texture ^ device) & (RECORD_SLOTS - 1u);
    while (S.covered[h].epoch == S.scene &&
           (S.covered[h].texture != texture || S.covered[h].device != device))
        h = (h + 1u) & (RECORD_SLOTS - 1u);
    return &S.covered[h];
}

static int submit_material(uint32_t polygon, const record_t* r, uint32_t count, uint32_t vertices) {
    quad_pos_t q[MOST_POLYGON_VERTICES];
    jpt_render_vertex_t fan[MOST_POLYGON_VERTICES];
    jpt_terrain_draw_t d = {0};
    const int redraw = vertices != TL_VERTICES;
    if (!S.native_ready || count < 3 || count > MOST_POLYGON_VERTICES || MEM32(polygon) != count ||
        !MEM32(polygon + 4) ||
        !guest_readable(vertices, count * (uint32_t)sizeof *fan)) return 0;
    memcpy(fan, (const void*)ADDR(vertices), count * sizeof *fan);
    for (unsigned i = 0; i < count; ++i) {
        if (redraw) {
            const uint32_t v = MEM32(MEM32(polygon + 4) + 4 * i);
            if (!guest_readable(v, 0x24) || fan[i].rhw != rdf(v + 0x14) ||
                fan[i].tu != rdf(v + 0x1C) || fan[i].tv != rdf(v + 0x20)) return 0;
        }
        if ((r && (fan[i].tu != S.pending_uv[i][0] || fan[i].tv != S.pending_uv[i][1])) ||
            !isfinite(fan[i].sx) || !isfinite(fan[i].sy) || !isfinite(fan[i].sz) ||
            !(fan[i].rhw > 0.0f) || !isfinite(fan[i].rhw)) return 0;
    }
    if (!S.native_armed) return polygon_world(polygon, S.transform, q);
    const uint32_t device = MEM32(DEVICE_HOLDER);
    /* Only a successful draw of the entire root can cover subsequent fans. */
    if (!redraw && S.surface_state == NODE_PENDING) {
        S.stats.batches++;
        if (draw_surface(polygon, device)) {
            S.surface_state = NODE_MESH;
            S.surface_device = device;
            S.stats.nodes_drawn++;
            S.stats.stable_batches++;
        } else {
            S.surface_state = NODE_GUEST;
            S.stats.refused_batches++;
        }
    }
    if (!redraw && S.surface_state == NODE_MESH && S.surface_device == device) return 1;
    /* A redraw lies on the ground already drawn, whose camera a later terrain transform does not change. */
    const int carried = redraw && ground_drawn(device);
    if (!polygon_world(polygon, carried ? S.native_frame.transform : S.transform, q)) return 0;
    for (unsigned i = 0; i < count; ++i) {
        fan[i].tu = (float)q[i].x;
        fan[i].tv = (float)q[i].y;
    }
    d.serial = S.serial;
    d.page = NULL;
    d.materials = terrain_native_view(S.native);
    d.fog_slot = carried ? S.native_frame.fog_slot : redraw ? S.surface_fog_slot : JPT_TERRAIN_NO_FOG;
    if (carried) frame_camera(&d, &S.native_frame);
    else if (redraw && S.projection_valid) set_projection(&d, &S.projection);
    d.fan = fan;
    d.count = count;
    const int keep = !redraw && S.native_scene != S.scene && S.projection_valid;
    jpt_terrain_draw_t frame = d;
    if (keep) set_projection(&frame, &S.projection);
    if (!S.drawer(device, &S.gpu_mesh, &d)) return 0;
    S.stats.nodes_drawn++;
    if (keep) keep_native_frame(&frame, device, 0);
    return 1;
}

/* The TL buffer holds this polygon's fan: its vertices carry the ring's depth and texture coordinates. */
static int fan_of_polygon(uint32_t polygon, uint32_t vertices, uint32_t count) {
    const uint32_t ring = MEM32(polygon + 4);
    if (!guest_readable(vertices, count * (uint32_t)sizeof(jpt_render_vertex_t))) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        jpt_render_vertex_t v;
        const uint32_t g = MEM32(ring + 4 * i);
        memcpy(&v, (const void*)ADDR(vertices + i * (uint32_t)sizeof v), sizeof v);
        if (!guest_readable(g, 0x24) || v.rhw != rdf(g + 0x14) || v.tu != rdf(g + 0x1C) || v.tv != rdf(g + 0x20)) return 0;
    }
    return 1;
}

/* Counted only for a draw known to be of the ground; 0 hands it on to the page path. */
static int fan_gate(int ground, unsigned gate) {
    if (ground) S.stats.gates[gate]++;
    return 0;
}

/* The software overlap pass restores occlusion with a biased fan in a separate TL buffer. */
static int redraw_material(uint32_t vertices, uint32_t count, int page) {
    const uint32_t p = S.current_polygon, device = MEM32(DEVICE_HOLDER);
    if (!p) return fan_gate(page, STABLE_TERRAIN_GATE_FAN_NO_POLYGON);
    if (count < 3 || count > MOST_POLYGON_VERTICES || !guest_readable(p, 0x7C) || MEM32(p) != count ||
        !MEM8(p + 0x71) || !MEM8(p + 0x73) || MEM32(p + 0x74) != 1)
        return fan_gate(page, STABLE_TERRAIN_GATE_FAN_SHAPE);
    /* A terrain polygon of this frame: whatever it binds, the game would draw its coarse fan over the mesh. */
    const int mesh_ground = ground_drawn(device) && S.native_mesh;
    if (!S.native_armed || !S.native_ready || S.refused ||
        (!mesh_ground && (!S.covered_count || !S.frame_valid)))
        return fan_gate(1, STABLE_TERRAIN_GATE_FAN_STATE);
    const uint32_t texture = MEM32(p + 0xC), ring = MEM32(p + 4);
    /* The whole mesh lies under this frame's terrain, so no polygon of it needs its texture covered. */
    if (!mesh_ground && (!texture || covered_slot(texture, device)->epoch != S.scene))
        return fan_gate(1, STABLE_TERRAIN_GATE_FAN_UNCOVERED);
    if (!ring || !guest_readable(ring, count * 4u) || !fan_of_polygon(p, vertices, count))
        return fan_gate(1, STABLE_TERRAIN_GATE_FAN_RING);
    if (restoring(device)) {
        S.stats.fans_left_out++;
        return 1;
    }
    const int mesh = redraw_surface(vertices, count, device);
    /* Over the mesh this frame drew, the fan's coarse geometry would cut through the ground in wedges: only a drawer
     * that refuses the clipped mesh falls back to it. */
    if (!mesh && ground_drawn(device) && S.native_mesh) {
        S.stats.fans_dropped++;
        return 1;
    }
    if (mesh <= 0 && !submit_material(p, NULL, count, vertices)) return fan_gate(1, STABLE_TERRAIN_GATE_FAN_DRAW);
    S.stats.polygons_replaced++;
    return 1;
}

/* The fan as drawn, placed on the ground through the camera of this frame's native terrain. */
static int screen_material(uint32_t vertices, uint32_t count, uint32_t device) {
    jpt_render_vertex_t fan[MOST_POLYGON_VERTICES];
    jpt_terrain_draw_t d = S.native_frame;
    const float* p = d.projection;
    if (count < 3 || count > MOST_POLYGON_VERTICES || p[0] == 0.0f || p[2] == 0.0f || !(p[4] > 0.0f) ||
        !guest_readable(vertices, count * (uint32_t)sizeof *fan)) return 0;
    memcpy(fan, (const void*)ADDR(vertices), count * sizeof *fan);
    for (unsigned i = 0; i < count; ++i) {
        double camera[3], qx, qy;
        if (!(fan[i].rhw > 0.0f) || !isfinite(fan[i].rhw) || !isfinite(fan[i].sx) || !isfinite(fan[i].sy) ||
            !isfinite(fan[i].sz)) return 0;
        camera[1] = (double)p[4] / fan[i].rhw;
        camera[0] = ((double)fan[i].sx - d.offset[0] - p[1]) / p[0] * camera[1];
        camera[2] = ((double)fan[i].sy - d.offset[1] - p[3]) / p[2] * camera[1];
        if (!quad_of_camera(d.transform, camera, &qx, &qy)) return 0;
        fan[i].tu = (float)qx;
        fan[i].tv = (float)qy;
    }
    d.serial = S.serial;
    d.materials = terrain_native_view(S.native);
    d.fan = fan;
    d.count = count;
    if (!d.materials || !S.drawer(device, &S.gpu_mesh, &d)) return 0;
    S.stats.nodes_drawn++;
    return 1;
}

/* Whether this frame's ground on `device` was drawn by the host, from its mesh or its materials, so that no page of
 * the game may show on it. Otherwise the gate the page passes to the game by is counted. */
static int native_ground(uint32_t device) {
    if (!S.native_ready || !S.native_armed || S.refused) {
        S.stats.gates[STABLE_TERRAIN_GATE_PAGE_INACTIVE]++;
        return 0;
    }
    if (!ground_drawn(device)) {
        S.stats.gates[STABLE_TERRAIN_GATE_PAGE_NO_MESH]++;
        return 0;
    }
    return 1;
}

/* A terrain page drawn again outside the mesh batch shows the mesh, or failing that the native materials. Over the
 * host's ground the game's page never draws: one neither can draw is left out, as that ground is already drawn. */
static int page_draw(uint32_t vertices, uint32_t count) {
    const uint32_t device = MEM32(DEVICE_HOLDER);
    if (!known_page(MEM32(BOUND_TEXTURE), device)) return 0;
    if (!native_ground(device)) {
        S.stats.pages_fallback++;
        return 0;
    }
    if (redraw_surface(vertices, count, device) > 0 || screen_material(vertices, count, device)) {
        S.stats.pages_redrawn++;
        return 1;
    }
    S.stats.pages_left_out++;
    return 1;
}

int stable_terrain_skip_draw(uint32_t type, uint32_t fvf, uint32_t vertices_va, uint32_t count) {
    const int skip = S.skip;
    const record_t* pending = S.pending;
    const uint32_t polygon = S.pending_polygon;
    const uint32_t want = S.skip_count;
    const int prepared = S.draw_pending;
    S.pending = NULL;
    S.pending_polygon = 0;
    S.skip = 0;
    S.skip_count = 0;
    S.draw_pending = 0;
    const uint32_t device = MEM32(DEVICE_HOLDER);
    const int page = known_page(MEM32(BOUND_TEXTURE), device);
    if (type != TL_FAN || fvf != TL_FVF) {
        if (!page) return 0;
        S.stats.gates[STABLE_TERRAIN_GATE_PAGE_PRIMITIVE]++;
        if (!native_ground(device)) {
            S.stats.pages_fallback++;
            return 0;
        }
        S.stats.pages_left_out++;
        return 1;
    }
    if (!prepared && vertices_va != TL_VERTICES && redraw_material(vertices_va, count, page)) return 1;
    if (!prepared || vertices_va != TL_VERTICES || count != want) return page_draw(vertices_va, count);
    if (!S.retail_geometry) return skip;
    if (!S.native_armed) {
        if (S.validating) {
            S.validation_seen = 1;
            if (!polygon || !submit_material(polygon, pending, count, vertices_va)) S.validation_failed = 1;
        }
        return 0;
    }
    if (!polygon || !S.native_ready) {
        if (S.native_ready) refuse("a terrain polygon has no fixed material");
        return 0;
    }
    if (!S.lighting_frozen) {
        S.lighting_frozen = 1;
        if (S.native && !S.native_baked) {
            const uint32_t first = pending ? pending->texture : 0, second = S.clut_texture;
            if ((first && bake_light(first)) || (second && second != first && bake_light(second))) {
                S.native_baked = 1;
                host_log("terrain", "terrain light: the level's own lighting over the whole grid");
            } else {
                host_log("terrain", "terrain light: the level's lights are not readable; the game's rasters fill the grid");
            }
        }
        terrain_native_freeze(S.native);
        host_log("terrain", "lighting fixed after load; the game's rasters now update moving shadows only");
    }
    if (!submit_material(polygon, pending, count, vertices_va)) {
        S.stats.draw_failures++;
        refuse("the terrain materials could not draw a polygon");
        return 0;
    }
    if (MEM32(polygon + 0xC) && S.covered_count < RECORD_SLOTS / 2u) {
        const uint32_t texture = MEM32(polygon + 0xC);
        covered_texture_t* f = covered_slot(texture, device);
        if (f->epoch != S.scene) ++S.covered_count;
        f->epoch = S.scene;
        f->texture = texture;
        f->device = device;
    }
    S.stats.polygons_replaced++;
    return 1;
}

static int quad_of_view(const float m[12], const double camera[3], double q[3]) {
    double along = 0, length = 0;
    if (!quad_of_camera(m, camera, &q[0], &q[1])) return 0;
    for (unsigned i = 0; i < 3; ++i) {
        along += (camera[i] - m[i] * q[0] - m[3 + i] * q[1] - m[9 + i]) * m[6 + i];
        length += (double)m[6 + i] * m[6 + i];
    }
    if (!(length > 0)) return 0;
    q[2] = along / length;
    return isfinite(q[2]);
}

static int under_ground(const double eye[3], const double ahead[3], double y, double q[3]) {
    for (unsigned k = 0; k < 3; ++k) q[k] = eye[k] + (ahead[k] - eye[k]) * y;
    if (!(fabs(q[0]) < 1e6) || !(fabs(q[1]) < 1e6)) return -1;
    const jpt_wtd_mesh_node_t* leaf = light_leaf((int)floor(q[0]), (int)floor(q[1]));
    if (!leaf) return -1;
    const ptrdiff_t id = leaf - S.mesh.nodes;
    /* Heights of the mesh grow downwards. */
    return q[2] > 0.5 * ((double)S.node_low[id] + S.node_high[id]);
}

/* The ground first met, in the last frame the mesh drew, behind a point of the screen at -1..1 across and down. */
static int ground_seen(double across, double down, double* qx, double* qy) {
    const jpt_terrain_draw_t* f = &S.native_frame;
    const float* p = f->projection;
    const double origin[3] = { 0, 0, 0 }, view[3] = { across * p[1] / p[0], 1, down * p[3] / p[2] };
    double eye[3], ahead[3], q[3], low = 0, high = 0;
    if (!(f->near_y > 0) || !isfinite(view[0]) || !isfinite(view[2]) || !quad_of_view(f->transform, origin, eye) ||
        !quad_of_view(f->transform, view, ahead) || under_ground(eye, ahead, f->near_y, q) > 0) return 0;
    for (double y = f->near_y * VIEW_STEP; y < f->far_y; y *= VIEW_STEP) {
        if (under_ground(eye, ahead, y, q) > 0) {
            high = y;
            break;
        }
        low = y;
    }
    if (!(high > 0)) return 0;
    for (unsigned i = 0; i < 4; ++i) {
        const double middle = 0.5 * (low + high);
        if (under_ground(eye, ahead, middle, q) > 0) high = middle;
        else low = middle;
    }
    if (under_ground(eye, ahead, high, q) <= 0) return 0;
    *qx = q[0];
    *qy = q[1];
    return 1;
}

static int node_square(uint32_t node, int* x0, int* y0, int* size) {
    const uint32_t v0 = MEM32(node + 0x10), v1 = MEM32(node + 0x14);
    if (!v0 || !v1) return 0;
    *x0 = (int)rd16(v0);
    *y0 = (int)rd16(v0 + 2);
    *size = (int)rd16(v1) - *x0;
    return *size > 0;
}

/* Whether the game must look at a texture of the ground this frame: a moving shadow lies on it, lay on it in the last
 * one, or is still on the host's ground although the game has thrown its texture away. */
static int texture_moves(uint32_t node, uint32_t info) {
    int x0, y0, size;
    if (MEM8(info) && (int16_t)rd16(info + TEXTURE_AGE) > TEXTURE_AGE_MOST) {
        const int16_t age = TEXTURE_AGE_MOST;
        memcpy((void*)ADDR(info + TEXTURE_AGE), &age, sizeof age);
    }
    if (MEM32(info + 0x5C) || MEM32(info + 0x64)) return 1;
    return !node_square(node, &x0, &y0, &size) || terrain_native_moving(S.native, x0, y0, size);
}

static int node_is_leaf(uint32_t node) { return MEM8(node + 1) & 6; }

/* The leaf, or the texture a moving shadow is on, at a place of the ground. */
static uint32_t node_at(uint32_t node, double qx, double qy) {
    for (unsigned depth = 0; depth < LIST_DEPTH; ++depth) {
        const uint32_t info = MEM32(node + 0x2C);
        uint32_t child;
        unsigned k = 0;
        if (node_is_leaf(node) || (info && texture_moves(node, info))) return node;
        for (child = MEM32(node + 8); child && k < 4; child = MEM32(child + 0xC), ++k) {
            int x0, y0, size;
            if (node_square(child, &x0, &y0, &size) && qx >= x0 && qy >= y0 && qx < (double)x0 + size && qy < (double)y0 + size)
                break;
        }
        if (!child || k == 4) return 0;
        node = child;
    }
    return 0;
}

static void visit_node(uint32_t node, uint32_t context) {
    g_esp = context;
    PUSH32(g_esp, NODE_WHOLE_VIEW);
    PUSH32(g_esp, context);
    PUSH32(g_esp, RECOMP_RETADDR);
    g_ecx = node;
    L.visit();
}

static int node_visited(uint32_t node) {
    for (unsigned i = 0; i < L.visited_count; ++i)
        if (L.visited[i] == node) return 1;
    return 0;
}

/* Ground that was in view in the last frame: one polygon of it reaching the batch draws the mesh. */
static int visit_anchors(uint32_t root, uint32_t context, uint32_t triangles) {
    static const float places[][2] = { { 0, .5f }, { -.5f, .65f }, { .5f, .65f }, { 0, .2f }, { -.7f, .3f }, { .7f, .3f }, { 0, .9f } };
    L.visited_count = 0;
    for (unsigned i = 0; i < sizeof places / sizeof *places && L.visited_count < LIST_ANCHORS; ++i) {
        const uint32_t before = MEM32(triangles + 4);
        double qx, qy;
        uint32_t node;
        if (!ground_seen(places[i][0], places[i][1], &qx, &qy) || !(node = node_at(root, qx, qy)) || node_visited(node)) continue;
        visit_node(node, context);
        if (MEM32(triangles + 4) != before) L.visited[L.visited_count++] = node;
    }
    return L.visited_count != 0;
}

/* 0: a part of the tree without the textures it should have. */
static int visit_moving(uint32_t node, uint32_t context, unsigned depth) {
    const uint32_t info = MEM32(node + 0x2C);
    uint32_t child;
    if (info) {
        if (texture_moves(node, info) && !node_visited(node)) visit_node(node, context);
        return 1;
    }
    if (node_is_leaf(node) || depth == LIST_DEPTH) return 0;
    child = MEM32(node + 8);
    for (unsigned k = 0; k < 4; ++k, child = MEM32(child + 0xC))
        if (!child || !visit_moving(child, context, depth + 1u)) return 0;
    return 1;
}

static void triangle_list(void) {
    const uint32_t esp = g_esp, root = g_ecx, context = esp - 0x14u;
    const int asked = L.asked;
    uint32_t triangles, before;
    L.asked = 0;
    if (!asked || g_alias_entry || !MEM32(root + 8)) {
        L.list_lifted();
        return;
    }
    triangles = MEM32(esp + 4);
    before = MEM32(triangles + 4);
    MEM32(context) = triangles;
    MEM32(context + 4) = root;
    MEM32(context + 8) = MEM32(esp + 8);
    MEM32(context + 0xC) = MEM32(esp + 0xC);
    MEM32(context + 0x10) = MEM32(esp + 0x10);
    if (!visit_anchors(root, context, triangles) || !visit_moving(root, context, 0)) {
        MEM32(triangles + 4) = before;
        g_esp = esp;
        g_ecx = root;
        L.list_lifted();
        return;
    }
    L.shortened = 1;
    g_esp = esp + 0x14u;
}

static int hardware_ground(uint32_t esp) {
    const uint32_t settings = MEM32(MEM32(MEM32(esp + 0xC)));
    return MEM8(HARDWARE_PRESENT) && MEM8(HARDWARE_POLYGONS) && !MEM8(settings + 0x3B) && !MEM8(settings + 0x39) &&
           (MEM32(MEM32(esp + 8) + 0x10) & 0x10000u);
}

static int short_list_wanted(uint32_t esp) {
    if (!L.visit || !S.ready || S.refused || !S.retail_geometry || !S.native_ready || !S.native_armed || !S.lighting_frozen ||
        !S.node_low || !depth_tested()) return 0;
    const int drawn = ground_drawn(MEM32(DEVICE_HOLDER)) && S.native_mesh;
    if (L.drawn_epoch && L.drawn_epoch == S.scene_epoch && !drawn) {
        S.stats.lists_missed++;
        L.wait = LIST_RETRY;
    }
    L.drawn_epoch = 0;
    if (L.wait) {
        --L.wait;
        return 0;
    }
    return drawn && hardware_ground(esp);
}

static void terrain_render(void) {
    const uint32_t esp = g_esp, shape = g_ecx;
    uint32_t frame[8], before;
    if (g_alias_entry || !short_list_wanted(esp)) {
        L.render_lifted();
        return;
    }
    memcpy(frame, (const void*)ADDR(esp), sizeof frame);
    before = MEM32(RENDER_POLYGON_COUNT);
    L.asked = 1;
    L.shortened = 0;
    L.render_lifted();
    L.asked = 0;
    if (!L.shortened) return;
    L.shortened = 0;
    S.stats.lists_short++;
    if (MEM32(RENDER_POLYGON_COUNT) != before) {
        L.drawn_epoch = S.epoch;
        return;
    }
    /* Nothing of the short list is in view: the whole one, before anything is drawn. */
    S.stats.lists_repeated++;
    L.wait = LIST_WAIT;
    memcpy((void*)ADDR(esp), frame, sizeof frame);
    g_esp = esp;
    g_ecx = shape;
    L.render_lifted();
}

void stable_terrain_install_lists(void (*visit)(void)) {
    if (!S.drawer || !visit) return;
    if (!guest_override_install(TRIANGLE_LIST_VA, triangle_list, &L.list_lifted) ||
        !guest_override_install(TERRAIN_RENDER_VA, terrain_render, &L.render_lifted)) {
        host_log("terrain", "stable terrain: the game lists every triangle of the ground (its overrides are not in this lift)");
        return;
    }
    L.visit = visit;
}

void stable_terrain_install(stable_terrain_drawer_t drawer, stable_terrain_lights_t lights) {
    if (!drawer || !stable_terrain_enabled()) {
        host_log("terrain", "stable terrain: off (%s)", drawer ? "JPT_STABLE_TERRAIN" : "no GPU mesh path in this build");
        return;
    }
    if (!guest_override_install(TRIANGLE_TEXTURE_VA, triangle_texture, &S.texture_lifted)) {
        host_log("terrain", "stable terrain: off (the terrain texture override is not available in this lift)");
        return;
    }
    S.drawer = drawer;
    S.lights = lights;
    lift_region_terrain_transform_hook = transform_hook;
    lift_region_terrain_vertices_hook = vertices_hook;
    host_log("terrain", "stable terrain: on (fixed world-space terrain materials)");
}

void stable_terrain_stats(stable_terrain_stats_t* out) {
    *out = S.stats;
    out->ready = S.ready;
    out->refused = S.refused;
}

void stable_terrain_shutdown(void) {
    log_summary();
    release_mesh();
}
