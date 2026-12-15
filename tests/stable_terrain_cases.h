/* STABLE-WORLD-E7B4C9, TERRAIN-NATIVE-MATERIALS-D8F3A6: stable_terrain.c driven through its guest override and region
 * hooks on emulated frames of a level's real terrain: node mapping, the original materials, the light updates,
 * fallback, nesting and reloads. */
#include "terrain_guest_fixture.h"

typedef struct {
    uint32_t device;
    const jpt_terrain_mesh_t* mesh;
    jpt_terrain_draw_t draw;
} st_call_t;
static st_call_t st_calls[ST_MOST_CALLS];
static unsigned st_call_count;
static uint32_t st_refused_first = 0xFFFFFFFFu;
static jpt_render_vertex_t st_fan[4];
static unsigned st_fan_count;

static int st_root_tiles(void) { return sizeof(void*) >= 8 ? 32 : 16; }
static uint32_t st_material_revision(void) {
    return st_call_count && st_calls[0].draw.materials ? st_calls[0].draw.materials->revision : 0;
}

static int st_drawer(uint32_t device, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* draw) {
    if (draw->fan) {
        CHECK(!draw->page && draw->materials && draw->materials->map && draw->materials->affine && draw->materials->light);
        CHECK(draw->count >= 3 && draw->count <= 128 && draw->materials->triangles > 0 && draw->materials->side > 0);
        st_fan_count = draw->count <= 4 ? draw->count : 0;
        memcpy(st_fan, draw->fan, st_fan_count * sizeof *st_fan);
        if (!draw->page && draw->materials && s_terrain_memory) {
            const float x0 = (float)st_mesh.nodes[0].x0, x1 = x0 + (float)st_mesh.nodes[0].size;
            const float y0 = (float)st_mesh.nodes[0].y0, y1 = y0 + (float)st_mesh.nodes[0].size;
            for (unsigned i = 0; i < draw->count; ++i) {
                CHECK(draw->fan[i].tu >= x0 - .01f && draw->fan[i].tu <= x1 + .01f);
                CHECK(draw->fan[i].tv >= y0 - .01f && draw->fan[i].tv <= y1 + .01f);
            }
        }
    } else {
        CHECK(!draw->page && draw->materials && draw->uv[0] == 1.0f && draw->uv[1] == 0.0f && draw->uv[2] == 1.0f &&
              draw->uv[3] == 0.0f);
    }
    if (st_call_count < ST_MOST_CALLS) {
        st_calls[st_call_count].device = device;
        st_calls[st_call_count].mesh = mesh;
        st_calls[st_call_count].draw = *draw;
        st_calls[st_call_count].draw.fan = NULL;
    }
    ++st_call_count;
    /* As the backends and the offscreen crop do, a drawer may adjust the draw it is given. */
    draw->scale_x = draw->scale_y = 2.0f;
    draw->projection[1] -= 1536.0f;
    draw->projection[3] -= 240.0f;
    return draw->first != st_refused_first;
}

static uint32_t st_polygon(uint32_t triangle, const st_region_t* r, float lift) {
    return st_triangle(st_mesh.indices + 3u * triangle, r, lift, st_proj);
}

static uint32_t st_polygons(const st_region_t* r, int32_t except, float lift, uint32_t* out, uint32_t at) {
    const jpt_wtd_mesh_node_t* n = &st_mesh.nodes[r->node];
    const jpt_wtd_mesh_node_t* x = except >= 0 ? &st_mesh.nodes[except] : NULL;
    for (uint32_t t = n->first / 3u; t < (n->first + n->count) / 3u && at < ST_MOST_POLYGONS; ++t)
        if (!x || t < x->first / 3u || t >= (x->first + x->count) / 3u) out[at++] = st_polygon(t, r, lift);
    return at;
}

static uint32_t st_midpoint(uint32_t a, uint32_t b) {
    const uint32_t v = st_alloc(0x24);
    const unsigned fields[] = { 0, 4, 8, 0x1C, 0x20 };
    for (unsigned k = 0; k < 5; ++k) {
        const unsigned off = fields[k];
        st_putf(v + off, .5f * (st_getf(a + off) + st_getf(b + off)));
    }
    const double inv = 1.0 / st_getf(v + 4);
    st_putf(v + 12, (float)(st_getf(v) * inv * st_proj[0] + st_proj[1]));
    st_putf(v + 16, (float)(st_getf(v + 8) * inv * st_proj[2] + st_proj[3]));
    st_putf(v + 20, (float)(inv * st_proj[4]));
    return v;
}

static void st_clip_polygon(uint32_t polygon) {
    const uint32_t ring = MEM32(polygon + 4), clipped = st_alloc(16);
    MEM32(clipped) = st_midpoint(MEM32(ring), MEM32(ring + 4));
    MEM32(clipped + 4) = MEM32(ring + 4);
    MEM32(clipped + 8) = MEM32(ring + 8);
    MEM32(clipped + 12) = st_midpoint(MEM32(ring), MEM32(ring + 8));
    MEM32(polygon + 4) = clipped;
    MEM32(polygon) = 4;
}

static int32_t st_pick(int32_t avoid, int need_children) {
    for (uint32_t i = 1; i < st_mesh.node_count; ++i) {
        const jpt_wtd_mesh_node_t* n = &st_mesh.nodes[i];
        if (n->count / 3u < 80u || n->count / 3u > 400u || (need_children && n->child < 0) || n->x0 + n->size > 0xFFFF ||
            n->y0 + n->size > 0xFFFF)
            continue;
        if (avoid >= 0) {
            const jpt_wtd_mesh_node_t* a = &st_mesh.nodes[avoid];
            if (n->x0 < a->x0 + a->size && a->x0 < n->x0 + n->size && n->y0 < a->y0 + a->size && a->y0 < n->y0 + n->size)
                continue;
        }
        return (int32_t)i;
    }
    return -1;
}

static void st_check_call(const st_call_t* c, const st_region_t* r, uint32_t serial) {
    const jpt_wtd_mesh_node_t* n = &st_mesh.nodes[r->node];
    CHECK(c->device == ST_DEVICE && c->mesh && c->mesh->serial == serial && c->draw.serial == serial);
    CHECK(c->draw.first == n->first && c->draw.count == n->count && c->draw.count % 3u == 0);
    CHECK(!c->draw.page && c->draw.materials && c->draw.uv[0] == 1.0f && c->draw.uv[1] == 0.0f &&
          c->draw.uv[2] == 1.0f && c->draw.uv[3] == 0.0f);
    CHECK(!memcmp(c->draw.transform, st_m, sizeof st_m));
    for (unsigned k = 0; k < 5; ++k) CHECK(c->draw.projection[k] == (float)st_proj[k]);
    CHECK(c->draw.offset[0] == 0.5f && c->draw.offset[1] == 0.25f && c->draw.depth_cap == 0.99f);
    CHECK(c->draw.near_y == 0.05f && c->draw.far_y == 4096.0f);
    CHECK(c->draw.fog_slot < vertex_shade_fog.count && vertex_shade_fog.params[c->draw.fog_slot].scale == 1.25f);
    CHECK(c->mesh->point_count == st_mesh.point_count && c->mesh->index_count == st_mesh.index_count);
    CHECK(!memcmp(c->mesh->indices + n->first, st_mesh.indices + n->first, n->count * sizeof *st_mesh.indices));
    const uint32_t p = st_mesh.indices[n->first];
    CHECK(c->mesh->points[3u * p] == (float)st_mesh.quad[p].x && c->mesh->points[3u * p + 2u] == -8.0f * (float)st_mesh.quad[p].s);
}

/* One frame: the transform, the texture of each region's triangles, then the batch of their polygons. */
static st_result_t st_scene(const st_region_t* regions, unsigned count, float lift, int usable) {
    static uint32_t polygons[ST_MOST_POLYGONS];
    uint32_t total = 0;
    const uint32_t mark = st_top;
    st_call_count = 0;
    st_transform(usable);
    for (unsigned i = 0; i < count; ++i) st_declare(&regions[i]);
    for (unsigned i = 0; i < count; ++i) total = st_polygons(&regions[i], -1, lift, polygons, total);
    const st_result_t r = st_batch(polygons, total);
    st_top = mark;
    return r;
}

static uint32_t st_triangles(const st_region_t* regions, unsigned count) {
    uint32_t n = 0;
    for (unsigned i = 0; i < count; ++i) n += st_mesh.nodes[regions[i].node].count / 3u;
    return n;
}

/* The level's world, which the original ground materials come from. */
static jpt_groff_t* st_world_file;
static uint8_t* st_world_bytes;
static int st_world_level = -1;

static void st_world_release(void) {
    if (st_world_file) jpt_groff_close(st_world_file);
    st_world_file = NULL;
    free(st_world_bytes);
    st_world_bytes = NULL;
    st_world_level = -1;
}

static int st_world_load(int beach) {
    if (st_world_file && st_world_level == beach) return 1;
    st_world_release();
    jpt_custom_level_set_game(tf_game_file);
    st_world_file = tf_world(beach, &st_world_bytes);
    jpt_custom_level_set_game(NULL);
    if (!st_world_file) return 0;
    st_world_level = beach;
    return 1;
}

/* The terrain mesh and the ground materials of one level, as the game loads both. */
static int st_level_load(const char* level, const uint8_t* bytes, size_t length, int beach) {
    if (!st_world_load(beach)) return 0;
    jpt_custom_level_set_game(tf_game_file);
    const int ok = stable_terrain_load(level, bytes, length) &&
                   stable_terrain_materials(beach ? "be.GRF" : "ij.GRF", st_world_file);
    jpt_custom_level_set_game(NULL);
    return ok;
}

static void st_material_frames(int32_t a, int beach) {
    CHECK(st_world_load(beach));
    if (!st_world_file) return;
    jpt_custom_level_set_game(tf_game_file);
    stable_terrain_world_loaded(beach ? "be.GRF" : "ij.GRF", st_world_file);
    jpt_custom_level_set_game(NULL);
    st_world_release();
    stable_terrain_stats_t stats;
    stable_terrain_stats(&stats);
    CHECK(stats.ready && !stats.refused && stats.materials_triangles > 0);
    if (!strcmp(tf_version, "en-116")) CHECK(stats.materials_triangles >= (beach ? 5187u : 11380u));
    CHECK(stats.map_side == 2048 && stats.map_density == 1.0f);
    if (!stats.materials_triangles) return;

    s_terrain_memory = 1;
    const uint32_t mark = st_top, tex = st_light_texture(0);
    if (a < 0 || !st_mesh.nodes[a].count) { st_top = mark; s_terrain_memory = 0; return; }
    st_region_t region = st_region(a, tex, 3.0f, -5.0f);
    st_camera_for(&st_mesh.nodes[a]);
    st_transform(1);
    st_declare(&region);
    uint32_t polygon = st_polygon(st_mesh.nodes[a].first / 3u, &region, 0);
    st_call_count = 0;
    st_result_t r = st_batch(&polygon, 1);
    CHECK(r.guest == 1 && r.skipped == 0 && st_call_count == 0);
    const uint32_t page = st_alloc(0x10), copy = st_alloc(3u * sizeof(jpt_render_vertex_t));
    st_transform(1);
    st_declare(&region);
    polygon = st_polygon(st_mesh.nodes[a].first / 3u, &region, 0);
    st_call_count = 0;
    MEM32(GVA(0x006D210C)) = page;
    r = st_batch(&polygon, 1);
    CHECK(r.guest == 0 && r.skipped == 1 && st_call_count == 1);
    CHECK(st_call_count && !st_calls[0].draw.page && st_calls[0].draw.materials);
    if (!st_call_count || !st_calls[0].draw.materials) {
        MEM32(GVA(0x006D210C)) = 0;
        st_top = mark;
        s_terrain_memory = 0;
        return;
    }
    const uint32_t revision = st_material_revision();
    CHECK(revision != 0 && st_calls[0].draw.materials->map && st_calls[0].draw.materials->affine &&
          st_calls[0].draw.materials->light && st_calls[0].draw.materials->materials);

    /* The page the batch bound, drawn again outside it, shows the materials of the ground under the fan. */
    {
        const jpt_terrain_draw_t surface = st_calls[0].draw;
        const jpt_wtd_mesh_node_t* n = &st_mesh.nodes[a];
        const float x0 = (float)n->x0, y0 = (float)n->y0, quarter = (float)n->size / 4;
        const float q[3][2] = { { x0 + quarter, y0 + quarter }, { x0 + 3 * quarter, y0 + quarter },
                                { x0 + quarter, y0 + 3 * quarter } };
        const uint32_t ring = MEM32(st_polygon_at(q, 3, 0, &region) + 4u);
        jpt_render_vertex_t fan[3];
        stable_terrain_stats_t before, after;
        for (unsigned k = 0; k < 3; ++k) {
            const uint32_t v = MEM32(ring + 4u * k);
            const float rhw = st_getf(v + 20);
            const jpt_render_vertex_t tl = { st_getf(v + 12) + .5f, st_getf(v + 16) + .25f, fminf(.99f, rhw), rhw,
                                             0xFFFFFFFFu, (100u + k) << 24, st_getf(v + 28), st_getf(v + 32) };
            fan[k] = tl;
        }
        memcpy((void*)ADDR(copy), fan, sizeof fan);
        memcpy((void*)ADDR(GVA(0x00738340)), fan, sizeof fan);
        stable_terrain_stats(&before);
        for (unsigned path = 0; path < 2; ++path) {
            st_call_count = st_fan_count = 0;
            CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, path ? GVA(0x00738340) : copy, 3));
            CHECK(st_call_count == 1 && st_fan_count == 3);
            if (st_call_count != 1) continue;
            const jpt_terrain_draw_t* d = &st_calls[0].draw;
            CHECK(st_calls[0].device == ST_DEVICE && d->first == 0 && d->count == 3 && d->fog_slot == surface.fog_slot);
            CHECK(!memcmp(d->transform, st_m, sizeof d->transform));
            for (unsigned k = 0; k < 5; ++k) CHECK(d->projection[k] == (float)st_proj[k]);
            CHECK(d->offset[0] == .5f && d->offset[1] == .25f && d->scale_x == 0 && d->scale_y == 0);
            for (unsigned k = 0; k < st_fan_count; ++k) {
                CHECK(st_fan[k].sx == fan[k].sx && st_fan[k].sy == fan[k].sy && st_fan[k].rhw == fan[k].rhw &&
                      st_fan[k].specular == fan[k].specular);
                CHECK(fabsf(st_fan[k].tu - q[k][0]) < .01f && fabsf(st_fan[k].tv - q[k][1]) < .01f);
            }
        }
        st_call_count = 0;
        MEM32(GVA(0x006D210C)) = page + 0x10u;
        CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, copy, 3) && st_call_count == 0);
        MEM32(GVA(0x006D210C)) = page;
        MEM32(GVA(0x006D0E9C)) = ST_DEVICE + 1u;
        CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, copy, 3) && st_call_count == 0);
        MEM32(GVA(0x006D0E9C)) = ST_DEVICE;
        /* Over the host's ground a page neither path can draw is left out, never drawn by the game. */
        st_refused_first = 0;
        CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, copy, 3) && st_call_count == 1);
        CHECK(!memcmp((const void*)ADDR(copy), fan, sizeof fan));
        st_refused_first = 0xFFFFFFFFu;
        stable_terrain_stats(&after);
        CHECK(after.pages_redrawn == before.pages_redrawn + 2u && after.pages_left_out == before.pages_left_out + 1u &&
              after.pages_fallback == before.pages_fallback);
        st_call_count = 0;
        CHECK(stable_terrain_skip_draw(5, ST_TL_FVF, copy, 3) && st_call_count == 0);
        stable_terrain_stats(&before);
        CHECK(before.pages_left_out == after.pages_left_out + 1u &&
              before.gates[STABLE_TERRAIN_GATE_PAGE_PRIMITIVE] == after.gates[STABLE_TERRAIN_GATE_PAGE_PRIMITIVE] + 1u);
    }

    /* A terrain transform that starts no batch keeps the picture's ground, so a page drawn after it is still the
     * host's; the next batch ends that ground, even one left to the game. */
    {
        stable_terrain_stats_t before, after;
        stable_terrain_stats(&before);
        st_transform(1);
        st_call_count = 0;
        CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, copy, 3) && st_call_count >= 1);
        stable_terrain_stats(&after);
        CHECK(after.pages_redrawn == before.pages_redrawn + 1u && after.pages_fallback == before.pages_fallback);
        st_transform(0);
        polygon = st_polygon(st_mesh.nodes[a].first / 3u, &region, 0);
        r = st_batch(&polygon, 1);
        CHECK(r.guest == 1 && !r.skipped && !stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, copy, 3));
    }

    /* The native fan can consume a cached page without entering the mesh batch. */
    st_transform(1);
    MEM32(GVA(0x006D210C)) = 0;
    polygon = st_polygon(st_mesh.nodes[a].first / 3u, &region, 0);
    st_call_count = 0;
    r = st_batch(&polygon, 1);
    CHECK(r.guest == 0 && r.skipped == 1 && st_call_count == 1 && st_material_revision() == revision);

    /* A page the batch bound in an earlier frame is still a page in this one; once SetTextureMemSize released the
     * pages, its handle is the game's again. */
    {
        stable_terrain_stats_t before, after;
        stable_terrain_stats(&before);
        MEM32(GVA(0x006D210C)) = page;
        st_call_count = 0;
        CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, copy, 3) && st_call_count >= 1);
        stable_terrain_pages_purged();
        st_call_count = 0;
        CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, copy, 3) && st_call_count == 0);
        MEM32(GVA(0x006D210C)) = 0;
        stable_terrain_stats(&after);
        CHECK(after.pages_redrawn == before.pages_redrawn + 1u && after.pages_fallback == before.pages_fallback);
    }

    st_camera_for(&st_mesh.nodes[a]);
    st_m[9] += 0.5f;
    st_m[11] += 0.25f;
    st_transform(1);
    st_declare(&region);
    polygon = st_polygon(st_mesh.nodes[a].first / 3u, &region, 0);
    st_call_count = 0;
    r = st_batch(&polygon, 1);
    CHECK(r.guest == 0 && r.skipped == 1 && st_call_count == 1 && st_material_revision() == revision);

    st_camera_for(&st_mesh.nodes[a]);
    {
        const float scale = 1.0f / 1024.0f, c = 0.8660254f, s = 0.5f;
        st_m[0] = c * scale;
        st_m[3] = s * scale;
        st_m[2] = -s * scale;
        st_m[5] = c * scale;
    }
    st_transform(1);
    st_declare(&region);
    polygon = st_polygon(st_mesh.nodes[a].first / 3u, &region, 0);
    st_call_count = 0;
    r = st_batch(&polygon, 1);
    CHECK(r.guest == 0 && r.skipped == 1 && st_call_count == 1 && st_material_revision() == revision);

    /* a polygon over several nodes: one fan, the whole of it, no page to split at */
    {
        const int32_t t = st_mesh.nodes[0].size / st_root_tiles();
        const float q[3][2] = { { (float)(t / 8), (float)(t / 8) }, { (float)(3 * t / 2), (float)(t / 8) },
                                { (float)(t / 8), (float)(3 * t / 2) } };
        jpt_wtd_mesh_node_t view = { 0, 0, 2 * t, 0, 0, -1 };
        st_region_t root = st_region(0, tex, 0.0f, 0.0f);
        st_camera_for(&view);
        st_transform(1);
        st_declare(&root);
        const uint32_t across = st_polygon_at(q, 3, 0, &root);
        st_call_count = 0;
        const st_result_t split = st_batch(&across, 1);
        CHECK(split.guest == 0 && split.skipped == 1 && st_call_count == 1);
    }

    st_camera_for(&st_mesh.nodes[a]);
    st_light_node(a, tex, 32, 20, 0);
    const uint32_t lit = st_material_revision();
    st_light_node(a, tex, 32, 20, 0);
    CHECK(st_material_revision() == lit);
    st_light_node(a, tex, 32, 5, 1);
    CHECK(st_material_revision() != lit);
    const uint32_t shadow = st_material_revision();
    st_light_node(a, tex, 32, 5, 1);
    CHECK(st_material_revision() == shadow);
    st_light_node(a, tex, 32, 20, 1);
    CHECK(st_material_revision() != shadow);

    st_putf(st_stack + 8, 12.0f);
    st_putf(st_stack + 12, 13.0f);
    MEM32(st_stack + 16) = 0;
    g_ecx = tex;
    GHOOK(0x00492730)();
    CHECK(st_getf(st_stack + 8) == 12.0f && st_getf(st_stack + 12) == 13.0f);

    st_top = mark;
    s_terrain_memory = 0;
}

static void test_stable_terrain_hooks(const jpt_game_version_t* version) {
    char path[180], error[250];
    uint8_t *bytes = NULL, *other = NULL;
    size_t length = 0, other_length = 0;
    tf_version = version->id;
    snprintf(path, sizeof path, "game/versions/%s/data/ij.wtd", version->id);
    if (!st_read(path, &bytes, &length)) {
        printf("Retail terrain fixture unavailable for %s\n", version->id);
        return;
    }
    jpt_profile_reset();
    CHECK(jpt_profile_activate(version, error, sizeof error));
    if (!jpt_active_profile() || !st_mesh_of(bytes, length)) {
        CHECK(0);
        free(bytes);
        return;
    }
    if (!st_arena) st_arena = (uint8_t*)malloc(ST_SIZE);
    CHECK(st_arena != NULL);
    if (!st_arena) return;
    memset(st_arena, 0, ST_SIZE);
    g_mem_base = (ptrdiff_t)((uintptr_t)st_arena - (uintptr_t)ST_BASE);
    st_top = ST_HEAP;
    CHECK(st_globals());

    st_setenv("0");
    CHECK(!stable_terrain_enabled());
    st_setenv("1");
    CHECK(stable_terrain_enabled());
    s_terrain_texture = NULL;
    stable_terrain_install(st_drawer, NULL);
    CHECK(s_terrain_texture && lift_region_terrain_transform_hook && lift_region_terrain_vertices_hook);
    if (!s_terrain_texture || !lift_region_terrain_transform_hook || !lift_region_terrain_vertices_hook) return;

    stable_terrain_stats_t stats;
    CHECK(st_level_load("ij.wtd", bytes, length, 0));
    stable_terrain_stats(&stats);
    CHECK(stats.ready && !stats.refused && stats.points == 60637u && stats.triangles == 121159u);

    const int32_t a = st_pick(-1, 1), b = a >= 0 ? st_pick(a, 0) : -1;
    CHECK(a >= 0 && b >= 0);
    if (a < 0 || b < 0) return;
    st_camera_for(&st_mesh.nodes[a]);
    st_region_t two[2];
    two[0] = st_region(a, 0x00A10000u, 3.0f, -5.0f);
    two[1] = st_region(b, 0x00A20000u, -7.0f, 2.0f);
    const uint32_t total = st_triangles(two, 2), only_b = st_triangles(&two[1], 1);
    uint32_t serial;

    /* the first frame draws each node once and skips every polygon the guest would draw */
    st_result_t r = st_scene(two, 2, 0.0f, 1);
    stable_terrain_stats(&stats);
    CHECK(stats.batches == 1 && stats.stable_batches == 1 && stats.refused_batches == 0 && stats.polygons_replaced == total);
    CHECK(st_call_count == 2 && r.skipped == total && !r.guest);
    if (st_call_count == 2) {
        serial = st_calls[0].mesh->serial;
        st_check_call(&st_calls[0], &two[0], serial);
        st_check_call(&st_calls[1], &two[1], serial);
    } else {
        serial = 0;
    }
    const jpt_terrain_mesh_t* first_mesh = st_call_count ? st_calls[0].mesh : NULL;

    /* the next frame: the same persistent mesh, drawn again */
    r = st_scene(two, 2, 0.0f, 1);
    CHECK(st_call_count == 2 && r.skipped == total && st_calls[0].mesh == first_mesh && st_calls[0].mesh->serial == serial);

    /* a second batch in the same frame is the guest's: nothing of the first one is skipped twice or left out */
    {
        static uint32_t polygons[ST_MOST_POLYGONS];
        const uint32_t mark = st_top;
        st_call_count = 0;
        const uint32_t n = st_polygons(&two[0], -1, 0.0f, polygons, 0);
        r = st_batch(polygons, n);
        CHECK(!st_call_count && !r.skipped && r.guest == n);
        st_top = mark;
    }

    /* an unusable transform starts a frame of the guest's own terrain */
    r = st_scene(two, 2, 0.0f, 0);
    CHECK(!st_call_count && !r.skipped && r.guest == total);

    {
        const st_region_t conflict[] = { two[0], st_region(a, 0x00A40000u, -7, 3), two[1] };
        r = st_scene(conflict, 3, 0, 1);
        CHECK(st_call_count == 1 && r.skipped == only_b && r.guest == 2u * (total - only_b));
    }

    /* A cached texture from the previous frame cannot index the current mesh batch. */
    {
        static uint32_t polygons[ST_MOST_POLYGONS];
        const uint32_t mark = st_top;
        st_transform(1);
        st_declare(&two[1]);
        stable_terrain_stats(&stats);
        const unsigned long long unmapped = stats.unmapped_batches;
        st_call_count = 0;
        st_transform(1);
        st_declare(&two[0]);
        const uint32_t n = st_polygons(&two[1], -1, 0.0f, polygons, st_polygons(&two[0], -1, 0.0f, polygons, 0));
        r = st_batch(polygons, n);
        CHECK(!st_call_count && !r.skipped && r.guest == total);
        stable_terrain_stats(&stats);
        CHECK(stats.unmapped_batches == unmapped + 1);
        st_top = mark;
    }

    {
        static uint32_t polygons[ST_MOST_POLYGONS];
        const uint32_t mark = st_top;
        st_call_count = 0;
        st_transform(1);
        st_declare(&two[0]);
        st_declare(&two[1]);
        const uint32_t n = st_polygons(&two[1], -1, 0.0f, polygons, st_polygons(&two[0], -1, 0.0f, polygons, 0));
        st_clip_polygon(polygons[0]);
        r = st_batch(polygons, n);
        CHECK(st_call_count == 2 && r.skipped == total && !r.guest);
        st_top = mark;
    }

    /* a projection the mesh would not reproduce keeps the batch the guest's */
    {
        static uint32_t polygons[ST_MOST_POLYGONS];
        const uint32_t mark = st_top;
        st_call_count = 0;
        st_transform(1);
        st_declare(&two[0]);
        st_declare(&two[1]);
        const uint32_t n = st_polygons(&two[1], -1, 0.0f, polygons, st_polygons(&two[0], -1, 0.0f, polygons, 0));
        const uint32_t v = MEM32(MEM32(polygons[0] + 4u));
        st_putf(v + 0xCu, st_getf(v + 0xCu) + 2.0f);
        r = st_batch(polygons, n);
        CHECK(!st_call_count && !r.skipped && r.guest == total);
        st_top = mark;
    }

    /* no fog table: the guest's terrain */
    MEM32(GVA(0x00732874)) = 0;
    r = st_scene(two, 2, 0.0f, 1);
    CHECK(!st_call_count && !r.skipped && r.guest == total);
    MEM32(GVA(0x00732874)) = VERTEX_SHADE_FOG_ENTRIES;

    /* a node the renderer refuses stays the guest's; the other is still drawn once from the mesh */
    st_refused_first = st_mesh.nodes[a].first;
    r = st_scene(two, 2, 0.0f, 1);
    CHECK(st_call_count == 2 && r.skipped == only_b && r.guest == total - only_b);
    st_refused_first = 0xFFFFFFFFu;

    /* the DrawPrimitive skipped is only the polygon's own */
    {
        static uint32_t polygons[ST_MOST_POLYGONS];
        const uint32_t mark = st_top;
        st_transform(1);
        st_declare(&two[0]);
        st_declare(&two[1]);
        const uint32_t n = st_polygons(&two[1], -1, 0.0f, polygons, st_polygons(&two[0], -1, 0.0f, polygons, 0));
        const uint32_t array = st_alloc(4u * n);
        for (uint32_t i = 0; i < n; ++i) MEM32(array + 4u * i) = polygons[i];
        MEM32(st_frame - 8u) = array;
        g_ebp = st_frame;
        for (uint32_t i = 0; i < 4; ++i) {
            MEM32(st_frame - 4u) = array + 4u * i;
            MEM32(st_frame - 0x10u) = n - i;
            g_edi = polygons[i];
            lift_region_terrain_vertices_hook();
            if (i == 0) {
                CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, GVA(0x00738340) + 0x20u, 3));
                CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, GVA(0x00738340), 3));
            }
            if (i == 1) CHECK(!stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, GVA(0x00738340), 4));
            if (i == 2) CHECK(!stable_terrain_skip_draw(5, ST_TL_FVF, GVA(0x00738340), 3));
            if (i == 3) CHECK(stable_terrain_skip_draw(ST_TL_FAN, ST_TL_FVF, GVA(0x00738340), 3));
        }
        st_top = mark;
    }

    /* a node with a descendant in the same batch: neither is drawn from the mesh, so no ground is drawn twice */
    {
        static uint32_t polygons[ST_MOST_POLYGONS];
        int32_t child = st_mesh.nodes[a].child;
        for (int32_t k = 1; k < 4; ++k)
            if (st_mesh.nodes[st_mesh.nodes[a].child + k].count > st_mesh.nodes[child].count) child = st_mesh.nodes[a].child + k;
        const st_region_t inner = st_region(child, 0x00A30000u, 11.0f, 13.0f);
        const uint32_t mark = st_top;
        st_call_count = 0;
        st_transform(1);
        st_declare(&two[0]);
        st_declare(&inner);
        st_declare(&two[1]);
        uint32_t n = st_polygons(&two[0], child, 0.0f, polygons, 0);
        n = st_polygons(&inner, -1, 0.0f, polygons, n);
        n = st_polygons(&two[1], -1, 0.0f, polygons, n);
        r = st_batch(polygons, n);
        CHECK(st_call_count == 1 && r.skipped == only_b && r.guest == n - only_b);
        if (st_call_count == 1) st_check_call(&st_calls[0], &two[1], serial);
        st_top = mark;
    }

    /* the same level loaded again (restart, level change, saved game): a new mesh serial, nothing of the old frame */
    CHECK(st_level_load("ij.wtd", bytes, length, 0));
    {
        static uint32_t polygons[ST_MOST_POLYGONS];
        const uint32_t mark = st_top;
        st_call_count = 0;
        const uint32_t n = st_polygons(&two[0], -1, 0.0f, polygons, 0);
        r = st_batch(polygons, n);
        CHECK(!st_call_count && !r.skipped && r.guest == n);
        st_top = mark;
    }
    r = st_scene(two, 2, 0.0f, 1);
    CHECK(st_call_count == 2 && r.skipped == total);
    if (st_call_count == 2) st_check_call(&st_calls[0], &two[0], serial + 1u);

    /* heights other than the terrain file's: never drawn from the mesh, then refused for the level */
    CHECK(st_level_load("ij.wtd", bytes, length, 0));
    for (unsigned frame = 0; frame < 12; ++frame) {
        r = st_scene(two, 2, 64.0f, 1);
        CHECK(!st_call_count && !r.skipped && r.guest == total);
    }
    stable_terrain_stats(&stats);
    CHECK(stats.refused);
    r = st_scene(two, 2, 0.0f, 1);
    CHECK(!st_call_count && !r.skipped && r.guest == total);

    /* an unreadable terrain file or a world without one: the guest's terrain */
    CHECK(!stable_terrain_load("broken.wtd", bytes, 16));
    r = st_scene(two, 2, 0.0f, 1);
    CHECK(!st_call_count && !r.skipped && r.guest == total);
    stable_terrain_world_loaded("no world", NULL);
    stable_terrain_stats(&stats);
    CHECK(!stats.ready);
    r = st_scene(two, 2, 0.0f, 1);
    CHECK(!st_call_count && !r.skipped && r.guest == total);

    st_material_frames(a, 0);

    /* another level's terrain, the way a custom level's own file is read */
    snprintf(path, sizeof path, "game/versions/%s/data/be.wtd", version->id);
    if (st_read(path, &other, &other_length)) {
        jpt_wtd_mesh_free(&st_mesh);
        CHECK(st_mesh_of(other, other_length));
        CHECK(st_level_load("be.wtd", other, other_length, 1));
        const int32_t c = st_pick(-1, 1), d = c >= 0 ? st_pick(c, 0) : -1;
        CHECK(c >= 0 && d >= 0);
        if (c >= 0 && d >= 0) {
            st_camera_for(&st_mesh.nodes[c]);
            st_region_t level[2];
            level[0] = st_region(c, 0x00B10000u, 0.0f, 0.0f);
            level[1] = st_region(d, 0x00B20000u, 1.0f, 1.0f);
            r = st_scene(level, 2, 0.0f, 1);
            CHECK(st_call_count == 2 && r.skipped == st_triangles(level, 2) && !r.guest);
            if (st_call_count == 2) st_check_call(&st_calls[1], &level[1], st_calls[1].mesh->serial);
            st_material_frames(c, 1);
        }
        free(other);
    }
    stable_terrain_world_loaded("end", NULL);
    st_world_release();
    jpt_wtd_mesh_free(&st_mesh);
    free(bytes);
    printf("Stable terrain hooks %s: nodes %d and %d, %u polygons\n", version->id, a, b, total);
}
